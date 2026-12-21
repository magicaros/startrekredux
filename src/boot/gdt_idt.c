#include "boot/gdt_idt.h"

#include <stddef.h>
#include <stdint.h>

#include "drivers/io.h"
#include "drivers/serial.h"
#include "libc/string.h"

#define PIC1_CMD  0x20U
#define PIC1_DATA 0x21U
#define PIC2_CMD  0xA0U
#define PIC2_DATA 0xA1U
#define PIC_EOI   0x20U

#define PIT_CH0_DATA 0x40U
#define PIT_CMD      0x43U
#define PIT_BASE_HZ  1193182U

typedef struct {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  granularity;
    uint8_t  base_high;
} __attribute__((packed)) gdt_entry_t;

typedef struct {
    uint16_t limit;
    uint32_t base;
} __attribute__((packed)) gdt_ptr_t;

typedef struct {
    uint16_t base_low;
    uint16_t sel;
    uint8_t  always0;
    uint8_t  flags;
    uint16_t base_high;
} __attribute__((packed)) idt_entry_t;

typedef struct {
    uint16_t limit;
    uint32_t base;
} __attribute__((packed)) idt_ptr_t;

static gdt_entry_t g_gdt[3];
static gdt_ptr_t   g_gdt_ptr;

static idt_entry_t g_idt[256];
static idt_ptr_t   g_idt_ptr;

static irq_handler_t g_irq_handlers[16];
static volatile uint32_t g_pit_ticks = 0;

extern void gdt_flush(uint32_t gdt_ptr_addr);
extern void idt_flush(uint32_t idt_ptr_addr);

extern void isr0(void);  extern void isr1(void);  extern void isr2(void);  extern void isr3(void);
extern void isr4(void);  extern void isr5(void);  extern void isr6(void);  extern void isr7(void);
extern void isr8(void);  extern void isr9(void);  extern void isr10(void); extern void isr11(void);
extern void isr12(void); extern void isr13(void); extern void isr14(void); extern void isr15(void);
extern void isr16(void); extern void isr17(void); extern void isr18(void); extern void isr19(void);
extern void isr20(void); extern void isr21(void); extern void isr22(void); extern void isr23(void);
extern void isr24(void); extern void isr25(void); extern void isr26(void); extern void isr27(void);
extern void isr28(void); extern void isr29(void); extern void isr30(void); extern void isr31(void);

extern void irq0(void);  extern void irq1(void);  extern void irq2(void);  extern void irq3(void);
extern void irq4(void);  extern void irq5(void);  extern void irq6(void);  extern void irq7(void);
extern void irq8(void);  extern void irq9(void);  extern void irq10(void); extern void irq11(void);
extern void irq12(void); extern void irq13(void); extern void irq14(void); extern void irq15(void);

static void gdt_set_gate(int num, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran) {
    g_gdt[num].base_low    = (uint16_t)(base & 0xFFFFU);
    g_gdt[num].base_mid    = (uint8_t)((base >> 16) & 0xFFU);
    g_gdt[num].base_high   = (uint8_t)((base >> 24) & 0xFFU);
    g_gdt[num].limit_low   = (uint16_t)(limit & 0xFFFFU);
    g_gdt[num].granularity = (uint8_t)(((limit >> 16) & 0x0FU) | (gran & 0xF0U));
    g_gdt[num].access      = access;
}

static void idt_set_gate(uint8_t num, uint32_t base, uint16_t sel, uint8_t flags) {
    g_idt[num].base_low  = (uint16_t)(base & 0xFFFFU);
    g_idt[num].base_high = (uint16_t)((base >> 16) & 0xFFFFU);
    g_idt[num].sel       = sel;
    g_idt[num].always0   = 0;
    g_idt[num].flags     = flags;
}

void pic_remap(void) {
    /* ICW1: start initialization in cascade mode */
    outb(PIC1_CMD, 0x11);
    io_wait();
    outb(PIC2_CMD, 0x11);
    io_wait();

    /* ICW2: vector offsets (Master -> 0x20, Slave -> 0x28) */
    outb(PIC1_DATA, 0x20);
    io_wait();
    outb(PIC2_DATA, 0x28);
    io_wait();

    /* ICW3: tell Master PIC there is a slave at IRQ2, and Slave its cascade identity */
    outb(PIC1_DATA, 0x04);
    io_wait();
    outb(PIC2_DATA, 0x02);
    io_wait();

    /* ICW4: 8086/88 mode */
    outb(PIC1_DATA, 0x01);
    io_wait();
    outb(PIC2_DATA, 0x01);
    io_wait();

    /* Mask all IRQs initially except cascade IRQ2 on Master */
    outb(PIC1_DATA, 0xFB);
    outb(PIC2_DATA, 0xFF);
}

void pic_unmask_irq(uint8_t irq) {
    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    uint8_t  bit  = (irq < 8) ? irq : (uint8_t)(irq - 8);
    uint8_t  mask = inb(port) & (uint8_t)~(1U << bit);
    outb(port, mask);
}

void pic_mask_irq(uint8_t irq) {
    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    uint8_t  bit  = (irq < 8) ? irq : (uint8_t)(irq - 8);
    uint8_t  mask = inb(port) | (uint8_t)(1U << bit);
    outb(port, mask);
}

void pic_send_eoi(uint8_t irq) {
    if (irq >= 8) {
        outb(PIC2_CMD, PIC_EOI);
    }
    outb(PIC1_CMD, PIC_EOI);
}

void irq_register_handler(uint8_t irq, irq_handler_t handler) {
    if (irq < 16) {
        g_irq_handlers[irq] = handler;
    }
}

void gdt_idt_init(void) {
    memset(g_gdt, 0, sizeof(g_gdt));
    memset(g_idt, 0, sizeof(g_idt));
    memset(g_irq_handlers, 0, sizeof(g_irq_handlers));

    /* Flat 4 GB protected-mode segments */
    gdt_set_gate(0, 0, 0, 0, 0);
    gdt_set_gate(1, 0, 0xFFFFFFFFU, 0x9AU, 0xCFU); /* Code: 0x08 */
    gdt_set_gate(2, 0, 0xFFFFFFFFU, 0x92U, 0xCFU); /* Data: 0x10 */

    g_gdt_ptr.limit = (uint16_t)(sizeof(g_gdt) - 1U);
    g_gdt_ptr.base  = (uint32_t)(uintptr_t)&g_gdt[0];
    gdt_flush((uint32_t)(uintptr_t)&g_gdt_ptr);

    /* Remap 8259A PICs before enabling IDT */
    pic_remap();

    /* Install CPU exception ISRs 0..31 */
    void (*const isr_table[32])(void) = {
        isr0,  isr1,  isr2,  isr3,  isr4,  isr5,  isr6,  isr7,
        isr8,  isr9,  isr10, isr11, isr12, isr13, isr14, isr15,
        isr16, isr17, isr18, isr19, isr20, isr21, isr22, isr23,
        isr24, isr25, isr26, isr27, isr28, isr29, isr30, isr31
    };
    for (uint8_t i = 0; i < 32; i++) {
        idt_set_gate(i, (uint32_t)(uintptr_t)isr_table[i], 0x08U, 0x8EU);
    }

    /* Install hardware IRQ ISRs 32..47 */
    void (*const irq_table[16])(void) = {
        irq0,  irq1,  irq2,  irq3,  irq4,  irq5,  irq6,  irq7,
        irq8,  irq9,  irq10, irq11, irq12, irq13, irq14, irq15
    };
    for (uint8_t i = 0; i < 16; i++) {
        idt_set_gate((uint8_t)(32U + i), (uint32_t)(uintptr_t)irq_table[i], 0x08U, 0x8EU);
    }

    g_idt_ptr.limit = (uint16_t)(sizeof(g_idt) - 1U);
    g_idt_ptr.base  = (uint32_t)(uintptr_t)&g_idt[0];
    idt_flush((uint32_t)(uintptr_t)&g_idt_ptr);

    kprintf("[X86] GDT, IDT (256 gates), and 8259A PIC remapped (IRQ0-15 -> INT 32-47).\n");
}

void pit_init_centihz(uint32_t centihz) {
    if (centihz == 0) {
        centihz = 6015U; /* 60.15 Hz Mac VBL */
    }
    /* divisor = (1193182 * 100 + centihz/2) / centihz */
    uint32_t divisor = (uint32_t)(((uint64_t)PIT_BASE_HZ * 100ULL + (centihz / 2U)) / centihz);
    if (divisor < 1U) {
        divisor = 1U;
    }
    if (divisor > 65535U) {
        divisor = 65535U;
    }

    /* Channel 0, lobyte/hibyte, mode 3 (square wave), binary */
    outb(PIT_CMD, 0x36);
    outb(PIT_CH0_DATA, (uint8_t)(divisor & 0xFFU));
    outb(PIT_CH0_DATA, (uint8_t)((divisor >> 8) & 0xFFU));

    g_pit_ticks = 0;
    pic_unmask_irq(0);

    kprintf("[PIT] Channel 0 programmed: divisor=%u (~%u.%02u Hz, IRQ0 unmasked).\n",
            divisor, centihz / 100U, centihz % 100U);
}

uint32_t pit_get_ticks(void) {
    return g_pit_ticks;
}

void x86_isr_dispatch(const x86_regs_t *regs) {
    kprintf_always("\n[X86 EXCEPTION #%u] err=0x%08X EIP=0x%08X CS=0x%04X EFLAGS=0x%08X\n",
                   regs->int_no, regs->err_code, regs->eip, regs->cs & 0xFFFFU, regs->eflags);
    kprintf_always("  EAX=0x%08X EBX=0x%08X ECX=0x%08X EDX=0x%08X\n",
                   regs->eax, regs->ebx, regs->ecx, regs->edx);
    for (;;) {
        __asm__ volatile ("cli; hlt");
    }
}

void x86_irq_dispatch(const x86_regs_t *regs) {
    uint8_t irq = (uint8_t)(regs->int_no - 32U);
    if (irq == 0U) {
        g_pit_ticks++;
    }
    if (irq < 16U && g_irq_handlers[irq] != NULL) {
        g_irq_handlers[irq](regs);
    }
    pic_send_eoi(irq);
}
