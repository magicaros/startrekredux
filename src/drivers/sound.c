#include "drivers/sound.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot/gdt_idt.h"
#include "drivers/io.h"
#include "drivers/pci.h"
#include "drivers/serial.h"
#include "libc/string.h"

/* Sound Blaster 16 ISA I/O ports (base 0x220) */
#define SB16_BASE        0x220U
#define SB16_MIXER_ADDR  (SB16_BASE + 0x04U)
#define SB16_MIXER_DATA  (SB16_BASE + 0x05U)
#define SB16_DSP_RESET   (SB16_BASE + 0x06U)
#define SB16_DSP_READ    (SB16_BASE + 0x0AU)
#define SB16_DSP_WRITE   (SB16_BASE + 0x0CU)
#define SB16_DSP_RSTAT   (SB16_BASE + 0x0EU)
#define SB16_DSP_ACK16   (SB16_BASE + 0x0FU)

/* AC'97 Buffer Descriptor List entry */
typedef struct {
    uint32_t phys_addr;
    uint16_t sample_count; /* in 16-bit samples */
    uint16_t flags;        /* bit 15 = IOC, bit 14 = BUP */
} __attribute__((packed)) ac97_bdl_entry_t;

#define SOUND_DMA_MAX_SAMPLES 16384U /* 32 KB, < 64 KB ISA DMA page */

/* Static low-memory (<16 MB), 64 KB-aligned DMA buffer for SB16 & AC'97 */
static int16_t          g_dma_pcm[SOUND_DMA_MAX_SAMPLES] __attribute__((aligned(65536)));
static ac97_bdl_entry_t g_ac97_bdl[32]                   __attribute__((aligned(64)));

static sound_hw_t        g_sound_hw    = SOUND_HW_NONE;
static uint16_t          g_ac97_nambar = 0;
static uint16_t          g_ac97_nabm   = 0;
static volatile uint32_t g_sound_irqs  = 0;

/* ========================================================================
 * Sound Blaster 16 (ISA 0x220)
 * ======================================================================== */

static bool sb16_dsp_write(uint8_t val) {
    for (uint32_t i = 0; i < 100000U; i++) {
        if ((inb(SB16_DSP_WRITE) & 0x80U) == 0U) {
            outb(SB16_DSP_WRITE, val);
            return true;
        }
    }
    return false;
}

static bool sb16_dsp_read(uint8_t *out) {
    for (uint32_t i = 0; i < 100000U; i++) {
        if ((inb(SB16_DSP_RSTAT) & 0x80U) != 0U) {
            *out = inb(SB16_DSP_READ);
            return true;
        }
    }
    return false;
}

static bool sb16_reset_dsp(void) {
    outb(SB16_DSP_RESET, 1U);
    for (uint32_t i = 0; i < 1000U; i++) {
        io_wait();
    }
    outb(SB16_DSP_RESET, 0U);

    uint8_t ready = 0;
    if (sb16_dsp_read(&ready) && ready == 0xAAU) {
        return true;
    }
    return false;
}

static void sb16_irq_handler(const x86_regs_t *regs) {
    (void)regs;
    g_sound_irqs++;
    /* Acknowledge both 8-bit and 16-bit SB16 DSP interrupts */
    (void)inb(SB16_DSP_RSTAT);
    (void)inb(SB16_DSP_ACK16);
}

static bool sb16_init(void) {
    if (!sb16_reset_dsp()) {
        return false;
    }

    uint8_t ver_maj = 0, ver_min = 0;
    if (sb16_dsp_write(0xE1U)) {
        (void)sb16_dsp_read(&ver_maj);
        (void)sb16_dsp_read(&ver_min);
    }

    /* Turn speaker on (0xD1) and set master/voice mixer volumes */
    (void)sb16_dsp_write(0xD1U);
    outb(SB16_MIXER_ADDR, 0x22U); outb(SB16_MIXER_DATA, 0xEEU); /* Master volume */
    outb(SB16_MIXER_ADDR, 0x04U); outb(SB16_MIXER_DATA, 0xEEU); /* Voice volume */

    /* Configure SB16 IRQ5 (0x02) & DMA channels 1 (8-bit) and 5 (16-bit) */
    outb(SB16_MIXER_ADDR, 0x80U); outb(SB16_MIXER_DATA, 0x02U); /* IRQ5 */
    outb(SB16_MIXER_ADDR, 0x81U); outb(SB16_MIXER_DATA, 0x22U); /* DMA1 + DMA5 */

    irq_register_handler(5, sb16_irq_handler);
    irq_register_handler(7, sb16_irq_handler);
    pic_unmask_irq(5);
    pic_unmask_irq(7);

    g_sound_hw = SOUND_HW_SB16;
    kprintf("[SOUND] Sound Blaster 16 detected @ 0x%03X (DSP v%u.%02u, DMA5, IRQ5)\n",
            SB16_BASE, (uint32_t)ver_maj, (uint32_t)ver_min);
    return true;
}

static bool sb16_play_dma16(const int16_t *samples, uint32_t count, uint32_t rate) {
    if (count == 0U) {
        return false;
    }
    if (count > SOUND_DMA_MAX_SAMPLES) {
        count = SOUND_DMA_MAX_SAMPLES;
    }
    memcpy(g_dma_pcm, samples, count * sizeof(int16_t));

    uint32_t phys = (uint32_t)(uintptr_t)g_dma_pcm;
    if (phys >= 0x01000000U) {
        return false; /* ISA DMA requires < 16 MB physical address */
    }

    /* Program ISA 16-bit DMA Channel 5 (single-cycle read from RAM to SB16) */
    uint8_t  page   = (uint8_t)((phys >> 16) & 0xFEU);
    uint16_t offset = (uint16_t)((phys >> 1) & 0xFFFFU);
    uint16_t words  = (uint16_t)(count - 1U);

    outb(0xD4U, 0x05U); /* Mask DMA channel 5 (4 + 1) */
    outb(0xD8U, 0x00U); /* Clear byte pointer flip-flop */
    outb(0xD6U, 0x49U); /* Mode: single, addr inc, non-autoinit, read (RAM->dev), ch 1 (DMA5) */
    outb(0x8BU, page);
    outb(0xC4U, (uint8_t)(offset & 0xFFU));
    outb(0xC4U, (uint8_t)((offset >> 8) & 0xFFU));
    outb(0xC6U, (uint8_t)(words & 0xFFU));
    outb(0xC6U, (uint8_t)((words >> 8) & 0xFFU));
    outb(0xD4U, 0x01U); /* Unmask DMA channel 5 */

    /* Program SB16 output sample rate (0x41 hi, lo) */
    (void)sb16_dsp_write(0x41U);
    (void)sb16_dsp_write((uint8_t)((rate >> 8) & 0xFFU));
    (void)sb16_dsp_write((uint8_t)(rate & 0xFFU));

    /* 16-bit single-cycle FIFO PCM output (0xB0), signed mono (0x10) */
    (void)sb16_dsp_write(0xB0U);
    (void)sb16_dsp_write(0x10U);
    (void)sb16_dsp_write((uint8_t)(words & 0xFFU));
    (void)sb16_dsp_write((uint8_t)((words >> 8) & 0xFFU));
    return true;
}

/* ========================================================================
 * Intel ICH AC'97 (PCI Class 0x04, Subclass 0x01)
 * ======================================================================== */

static bool ac97_init(void) {
    const pci_device_t *dev = pci_find_class(0x04U, 0x01U, 0);
    if (!dev) {
        return false;
    }

    pci_enable_bus_master(dev);
    uint16_t nambar = (uint16_t)(dev->bar[0] & 0xFFFCU);
    uint16_t nabm   = (uint16_t)(dev->bar[1] & 0xFFFCU);
    if (nambar == 0U || nabm == 0U) {
        return false;
    }

    g_ac97_nambar = nambar;
    g_ac97_nabm   = nabm;

    /* Cold reset AC'97 link via GLOB_CNT (+0x2C) */
    outl((uint16_t)(nabm + 0x2CU), 0x00000002U);
    for (uint32_t i = 0; i < 10000U; i++) {
        io_wait();
    }

    /* Reset mixer & unmute Master (+0x02) and PCM Out (+0x18) */
    outw((uint16_t)(nambar + 0x00U), 0x0000U);
    outw((uint16_t)(nambar + 0x02U), 0x0000U);
    outw((uint16_t)(nambar + 0x18U), 0x0808U);

    /* Enable Variable Rate Audio (VRA) if supported and set 44100 Hz */
    uint16_t ext_id = inw((uint16_t)(nambar + 0x28U));
    if (ext_id & 0x0001U) {
        outw((uint16_t)(nambar + 0x2AU), 0x0001U);
        outw((uint16_t)(nambar + 0x2CU), 44100U);
    }

    /* Reset PCM Out bus-master channel (+0x1B = 0x02) */
    outb((uint16_t)(nabm + 0x1BU), 0x02U);
    for (uint32_t i = 0; i < 10000U && (inb((uint16_t)(nabm + 0x1BU)) & 0x02U); i++) {
    }

    g_sound_hw = SOUND_HW_AC97;
    kprintf("[SOUND] Intel ICH AC'97 detected (%04X:%04X, NAMBAR=0x%04X, NABMBAR=0x%04X)\n",
            (uint32_t)dev->vendor_id, (uint32_t)dev->device_id,
            (uint32_t)nambar, (uint32_t)nabm);
    return true;
}

static bool ac97_play_pcm16_mono(const int16_t *samples, uint32_t count, uint32_t rate) {
    if (count == 0U) {
        return false;
    }
    /* Expand mono -> stereo interleaved for AC'97 PCM Out */
    uint32_t max_mono = SOUND_DMA_MAX_SAMPLES / 2U;
    if (count > max_mono) {
        count = max_mono;
    }
    for (uint32_t i = 0; i < count; i++) {
        g_dma_pcm[i * 2U]      = samples[i];
        g_dma_pcm[i * 2U + 1U] = samples[i];
    }

    uint16_t ext_id = inw((uint16_t)(g_ac97_nambar + 0x28U));
    if (ext_id & 0x0001U) {
        outw((uint16_t)(g_ac97_nambar + 0x2CU), (uint16_t)rate);
    }

    memset(g_ac97_bdl, 0, sizeof(g_ac97_bdl));
    g_ac97_bdl[0].phys_addr    = (uint32_t)(uintptr_t)g_dma_pcm;
    g_ac97_bdl[0].sample_count = (uint16_t)(count * 2U);
    g_ac97_bdl[0].flags        = 0x4000U; /* BUP */

    outb((uint16_t)(g_ac97_nabm + 0x1BU), 0x02U); /* Reset PO */
    for (uint32_t i = 0; i < 10000U && (inb((uint16_t)(g_ac97_nabm + 0x1BU)) & 0x02U); i++) {
    }
    outl((uint16_t)(g_ac97_nabm + 0x10U), (uint32_t)(uintptr_t)g_ac97_bdl);
    outb((uint16_t)(g_ac97_nabm + 0x15U), 0U);    /* LVI = 0 */
    outb((uint16_t)(g_ac97_nabm + 0x1BU), 0x01U); /* Start DMA */
    return true;
}

bool sound_init(void) {
    g_sound_hw   = SOUND_HW_NONE;
    g_sound_irqs = 0;

    if (ac97_init()) {
        return true;
    }
    if (sb16_init()) {
        return true;
    }

    kprintf("[SOUND] No AC'97 or Sound Blaster 16 hardware detected (audio muted).\n");
    return false;
}

sound_hw_t sound_get_hw(void) {
    return g_sound_hw;
}

const char *sound_get_hw_name(void) {
    switch (g_sound_hw) {
        case SOUND_HW_SB16: return "Sound Blaster 16 (ISA)";
        case SOUND_HW_AC97: return "Intel ICH AC'97 (PCI)";
        default:            return "None";
    }
}

bool sound_play_pcm16_mono(const int16_t *samples, uint32_t sample_count, uint32_t sample_rate) {
    if (g_sound_hw == SOUND_HW_SB16) {
        return sb16_play_dma16(samples, sample_count, sample_rate);
    }
    if (g_sound_hw == SOUND_HW_AC97) {
        return ac97_play_pcm16_mono(samples, sample_count, sample_rate);
    }
    return false;
}

uint32_t sound_get_irq_count(void) {
    return g_sound_irqs;
}
