#include "drivers/ps2.h"

#include <stdbool.h>
#include <stdint.h>

#include "boot/gdt_idt.h"
#include "drivers/io.h"
#include "drivers/serial.h"

#define PS2_DATA_PORT   0x60U
#define PS2_STATUS_PORT 0x64U
#define PS2_CMD_PORT    0x64U

#define PS2_RING_SIZE   128U
#define PS2_RING_MASK   (PS2_RING_SIZE - 1U)

static volatile uint8_t  g_kbd_ring[PS2_RING_SIZE];
static volatile uint32_t g_kbd_head = 0;
static volatile uint32_t g_kbd_tail = 0;
static volatile uint32_t g_kbd_irq_count = 0;

static volatile ps2_mouse_event_t g_mouse_ring[PS2_RING_SIZE];
static volatile uint32_t g_mouse_head = 0;
static volatile uint32_t g_mouse_tail = 0;
static volatile uint32_t g_mouse_irq_count = 0;

static uint8_t g_mouse_cycle = 0;
static uint8_t g_mouse_pkt[3];

static bool ps2_wait_write(void) {
    for (uint32_t i = 0; i < 100000U; i++) {
        if ((inb(PS2_STATUS_PORT) & 0x02U) == 0U) {
            return true;
        }
    }
    return false;
}

static bool ps2_wait_read(void) {
    for (uint32_t i = 0; i < 100000U; i++) {
        if ((inb(PS2_STATUS_PORT) & 0x01U) != 0U) {
            return true;
        }
    }
    return false;
}

static void ps2_mouse_write(uint8_t val) {
    ps2_wait_write();
    outb(PS2_CMD_PORT, 0xD4);
    ps2_wait_write();
    outb(PS2_DATA_PORT, val);
}

static uint8_t ps2_mouse_read(void) {
    if (ps2_wait_read()) {
        return inb(PS2_DATA_PORT);
    }
    return 0;
}

static void ps2_kbd_irq_handler(const x86_regs_t *regs) {
    (void)regs;
    uint8_t status = inb(PS2_STATUS_PORT);
    if ((status & 0x01U) == 0U) {
        return;
    }
    /* Ignore if byte is tagged as AUX mouse data */
    if ((status & 0x20U) != 0U) {
        return;
    }

    uint8_t sc = inb(PS2_DATA_PORT);
    g_kbd_irq_count++;

    uint32_t next = (g_kbd_head + 1U) & PS2_RING_MASK;
    if (next != g_kbd_tail) {
        g_kbd_ring[g_kbd_head] = sc;
        g_kbd_head = next;
    }
}

static void ps2_mouse_irq_handler(const x86_regs_t *regs) {
    (void)regs;
    uint8_t status = inb(PS2_STATUS_PORT);
    if ((status & 0x21U) != 0x21U) {
        return;
    }

    uint8_t data = inb(PS2_DATA_PORT);
    g_mouse_irq_count++;

    if (g_mouse_cycle == 0U && (data & 0x08U) == 0U) {
        /* Re-sync on bit 3 (always 1 in first byte of PS/2 mouse packet) */
        return;
    }

    g_mouse_pkt[g_mouse_cycle++] = data;
    if (g_mouse_cycle < 3U) {
        return;
    }
    g_mouse_cycle = 0U;

    /* Discard overflow packets */
    if ((g_mouse_pkt[0] & 0xC0U) != 0U) {
        return;
    }

    int16_t dx = (int16_t)((g_mouse_pkt[0] & 0x10U)
                               ? (int16_t)(g_mouse_pkt[1] | 0xFF00U)
                               : (int16_t)g_mouse_pkt[1]);
    int16_t dy = (int16_t)((g_mouse_pkt[0] & 0x20U)
                               ? (int16_t)(g_mouse_pkt[2] | 0xFF00U)
                               : (int16_t)g_mouse_pkt[2]);
    uint8_t btns = g_mouse_pkt[0] & 0x07U;

    uint32_t next = (g_mouse_head + 1U) & PS2_RING_MASK;
    if (next != g_mouse_tail) {
        g_mouse_ring[g_mouse_head].dx = dx;
        /* PS/2 +Y is up; Mac QuickDraw +Y is down */
        g_mouse_ring[g_mouse_head].dy = (int16_t)(-dy);
        g_mouse_ring[g_mouse_head].buttons = btns;
        g_mouse_head = next;
    }
}

void ps2_init(void) {
    g_kbd_head = g_kbd_tail = 0;
    g_mouse_head = g_mouse_tail = 0;
    g_kbd_irq_count = 0;
    g_mouse_irq_count = 0;
    g_mouse_cycle = 0;

    /* Flush any stale bytes from controller buffer */
    for (uint32_t i = 0; i < 16U && (inb(PS2_STATUS_PORT) & 0x01U); i++) {
        (void)inb(PS2_DATA_PORT);
    }

    /* Enable auxiliary PS/2 port (mouse) */
    ps2_wait_write();
    outb(PS2_CMD_PORT, 0xA8);

    /* Read controller configuration byte */
    ps2_wait_write();
    outb(PS2_CMD_PORT, 0x20);
    uint8_t cfg = ps2_wait_read() ? inb(PS2_DATA_PORT) : 0x01U;

    /* Enable IRQ1 (bit 0) and IRQ12 (bit 1), clear disable-clock bits (4, 5) */
    cfg |= 0x03U;
    cfg &= (uint8_t)~0x30U;

    ps2_wait_write();
    outb(PS2_CMD_PORT, 0x60);
    ps2_wait_write();
    outb(PS2_DATA_PORT, cfg);

    /* Configure PS/2 mouse defaults and enable data reporting */
    ps2_mouse_write(0xF6); /* Set defaults */
    (void)ps2_mouse_read();
    ps2_mouse_write(0xF4); /* Enable packet streaming */
    (void)ps2_mouse_read();

    /* Register IRQ1 (Keyboard) and IRQ12 (Mouse) handlers and unmask them */
    irq_register_handler(1, ps2_kbd_irq_handler);
    irq_register_handler(12, ps2_mouse_irq_handler);
    pic_unmask_irq(1);
    pic_unmask_irq(12);

    kprintf("[PS/2] Keyboard (IRQ1) and Mouse (IRQ12) ring buffers initialized.\n");
}

bool ps2_kbd_pop(uint8_t *scancode_out) {
    if (g_kbd_tail == g_kbd_head) {
        return false;
    }
    if (scancode_out) {
        *scancode_out = g_kbd_ring[g_kbd_tail];
    }
    g_kbd_tail = (g_kbd_tail + 1U) & PS2_RING_MASK;
    return true;
}

bool ps2_mouse_pop(ps2_mouse_event_t *evt_out) {
    if (g_mouse_tail == g_mouse_head) {
        return false;
    }
    if (evt_out) {
        evt_out->dx      = g_mouse_ring[g_mouse_tail].dx;
        evt_out->dy      = g_mouse_ring[g_mouse_tail].dy;
        evt_out->buttons = g_mouse_ring[g_mouse_tail].buttons;
    }
    g_mouse_tail = (g_mouse_tail + 1U) & PS2_RING_MASK;
    return true;
}

uint32_t ps2_get_kbd_irq_count(void) {
    return g_kbd_irq_count;
}

uint32_t ps2_get_mouse_irq_count(void) {
    return g_mouse_irq_count;
}
