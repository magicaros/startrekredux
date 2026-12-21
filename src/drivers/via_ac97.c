#include "drivers/via_ac97.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drivers/io.h"
#include "drivers/pci.h"
#include "drivers/serial.h"
#include "libc/string.h"

/* PCI Configuration Space registers for VIA VT8233 / VT8235 AC'97 */
#define VIA_PCI_ACLINK_STAT         0x40U
#define VIA_PCI_ACLINK_CTRL         0x41U

#define VIA_ACLINK_C00_READY        0x01U /* Primary Codec Ready */
#define VIA_ACLINK_CTRL_ENABLE      0x80U /* AC-Link interface enable */
#define VIA_ACLINK_CTRL_RESET       0x40U /* 1 = deassert cold reset */
#define VIA_ACLINK_CTRL_VRA         0x08U /* Variable Rate Audio enable */
#define VIA_ACLINK_CTRL_PCM         0x04U /* SGD / PCM data out enable */
#define VIA_ACLINK_CTRL_INIT        (VIA_ACLINK_CTRL_ENABLE | VIA_ACLINK_CTRL_RESET | \
                                     VIA_ACLINK_CTRL_VRA | VIA_ACLINK_CTRL_PCM) /* 0xCC */

/* BAR0 I/O register offsets for DXS0 Playback SGD Channel (0x00..0x0F) */
#define VIA_REG_DXS0_STATUS         0x00U /* byte: FLAG(0), EOL(1), STOP_IDX(2), ACTIVE(7) */
#define VIA_REG_DXS0_CONTROL        0x01U /* byte: START(7), TERMINATE(6), AUTOSTART(5) */
#define VIA_REG_DXS0_VOL_L          0x02U /* byte: 0x00 = 0 dB, 0x1F = mute */
#define VIA_REG_DXS0_VOL_R          0x03U /* byte: 0x00 = 0 dB, 0x1F = mute */
#define VIA_REG_DXS0_TABLE_PTR      0x04U /* dword: physical address of SGD table */
#define VIA_REG_DXS0_STOP_IDX       0x08U /* dword: stop_idx[31:24] | type[23:20] | rate[19:0] */
#define VIA_REG_DXS0_CURR_COUNT     0x0CU /* dword: curr_idx[31:24] | rem_bytes[23:0] */

#define VIA_REG_STAT_CLEAR_MASK     0x07U /* Clear FLAG | EOL | STOP_IDX */
#define VIA_REG_CTRL_START          0x80U
#define VIA_REG_CTRL_TERMINATE      0x40U
#define VIA_REG_CTRL_AUTOSTART      0x20U

/* VT8233 / VT8235 DXS STOP_IDX format bits */
#define VIA8233_STOP_IDX_NONE       0xFF000000U
#define VIA8233_REG_TYPE_16BIT      0x00200000U
#define VIA8233_REG_TYPE_STEREO     0x00100000U

/* BAR0 + 0x80: 32-bit AC'97 Codec Command/Status port */
#define VIA_REG_AC97                0x80U
#define VIA_REG_AC97_PRIMARY_VALID  0x02000000U
#define VIA_REG_AC97_BUSY           0x01000000U
#define VIA_REG_AC97_READ           0x00800000U
#define VIA_REG_AC97_CMD_SHIFT      16U

/* Standard AC'97 Codec Mixer registers */
#define AC97_REG_RESET              0x00U
#define AC97_REG_MASTER_VOL         0x02U
#define AC97_REG_HEADPHONE_VOL      0x04U
#define AC97_REG_MONO_VOL           0x06U
#define AC97_REG_PCM_VOL            0x18U
#define AC97_REG_EXT_AUDIO_ID       0x28U
#define AC97_REG_EXT_AUDIO_CTRL     0x2AU
#define AC97_REG_PCM_FRONT_RATE     0x2CU
#define AC97_REG_VENDOR_ID1         0x7CU
#define AC97_REG_VENDOR_ID2         0x7EU

/* Scatter-Gather Descriptor (SGD) table flags */
#define VIA_SGD_FLAG_EOL            (1U << 31)
#define VIA_SGD_FLAG_FLAG           (1U << 30)

#define VIA_SGD_PERIODS             16U
#define VIA_SGD_PERIOD_BYTES        2048U
#define VIA_SGD_PERIOD_FRAMES       (VIA_SGD_PERIOD_BYTES / 4U) /* 512 stereo 16-bit frames */
#define VIA_RING_TOTAL_FRAMES       (VIA_SGD_PERIODS * VIA_SGD_PERIOD_FRAMES) /* 8192 frames */
#define VIA_RING_TOTAL_SAMPLES      (VIA_RING_TOTAL_FRAMES * 2U)              /* 16384 int16_t */

/* Lock-free software staging FIFO (32768 stereo frames = ~0.74 s @ 44.1 kHz) */
#define VIA_SW_FIFO_FRAMES          32768U
#define VIA_SW_FIFO_MASK            (VIA_SW_FIFO_FRAMES - 1U)

typedef struct {
    uint32_t phys_addr;
    uint32_t flags;
} __attribute__((packed)) via_sgd_entry_t;

/* 32-byte aligned static DMA ring buffer (32 KB) and 16-entry SGD table */
static int16_t         g_via_dma_ring[VIA_RING_TOTAL_SAMPLES] __attribute__((aligned(32)));
static via_sgd_entry_t g_via_sgd_table[VIA_SGD_PERIODS]       __attribute__((aligned(32)));
static int16_t         g_via_sw_fifo[VIA_SW_FIFO_FRAMES * 2U];

static bool     g_via_present     = false;
static uint16_t g_via_iobase      = 0;
static uint32_t g_via_sample_rate = 48000U;
static uint32_t g_via_sw_read     = 0;
static uint32_t g_via_sw_write    = 0;
static uint32_t g_via_hw_filled_period = 0;
static uint32_t g_via_last_hw_period   = 0;

static void via_delay_io(uint32_t loops) {
    for (uint32_t i = 0; i < loops; i++) {
        io_wait();
    }
}

static bool via_ac97_wait_not_busy(void) {
    for (uint32_t i = 0; i < 100000U; i++) {
        if ((inl((uint16_t)(g_via_iobase + VIA_REG_AC97)) & VIA_REG_AC97_BUSY) == 0U) {
            return true;
        }
        io_wait();
    }
    return false;
}

bool via_ac97_write_reg(uint8_t reg, uint16_t val) {
    if (g_via_iobase == 0U) {
        return false;
    }
    if (!via_ac97_wait_not_busy()) {
        return false;
    }
    uint32_t cmd = ((uint32_t)(reg & 0x7FU) << VIA_REG_AC97_CMD_SHIFT) | (uint32_t)val;
    outl((uint16_t)(g_via_iobase + VIA_REG_AC97), cmd);
    return via_ac97_wait_not_busy();
}

uint16_t via_ac97_read_reg(uint8_t reg) {
    if (g_via_iobase == 0U) {
        return 0xFFFFU;
    }
    if (!via_ac97_wait_not_busy()) {
        return 0xFFFFU;
    }
    /* Set PRIMARY_VALID (bit 25) to clear any sticky valid latch before issuing read */
    uint32_t cmd = VIA_REG_AC97_PRIMARY_VALID |
                   VIA_REG_AC97_READ |
                   ((uint32_t)(reg & 0x7FU) << VIA_REG_AC97_CMD_SHIFT);
    outl((uint16_t)(g_via_iobase + VIA_REG_AC97), cmd);

    for (uint32_t i = 0; i < 100000U; i++) {
        uint32_t v = inl((uint16_t)(g_via_iobase + VIA_REG_AC97));
        if ((v & VIA_REG_AC97_BUSY) == 0U && (v & VIA_REG_AC97_PRIMARY_VALID) != 0U) {
            return (uint16_t)(v & 0xFFFFU);
        }
        io_wait();
    }
    return 0xFFFFU;
}

static uint32_t via_ac97_hw_period_idx(void) {
    uint32_t cur = inl((uint16_t)(g_via_iobase + VIA_REG_DXS0_CURR_COUNT));
    uint32_t idx = (cur >> 24) & 0xFFU;
    return idx % VIA_SGD_PERIODS;
}

static void via_ac97_fill_period(uint32_t period_idx) {
    uint32_t p = period_idx % VIA_SGD_PERIODS;
    int16_t *dst = &g_via_dma_ring[p * VIA_SGD_PERIOD_FRAMES * 2U];

    uint32_t avail = (g_via_sw_write - g_via_sw_read) & VIA_SW_FIFO_MASK;
    uint32_t n = (avail < VIA_SGD_PERIOD_FRAMES) ? avail : VIA_SGD_PERIOD_FRAMES;

    uint32_t r = g_via_sw_read;
    for (uint32_t i = 0; i < n; i++) {
        dst[i * 2U]      = g_via_sw_fifo[r * 2U];
        dst[i * 2U + 1U] = g_via_sw_fifo[r * 2U + 1U];
        r = (r + 1U) & VIA_SW_FIFO_MASK;
    }
    g_via_sw_read = r;

    if (n < VIA_SGD_PERIOD_FRAMES) {
        memset(&dst[n * 2U], 0, (VIA_SGD_PERIOD_FRAMES - n) * 4U);
    }
}

static void via_ac97_pump_hw(void) {
    uint32_t hw_period = via_ac97_hw_period_idx();

    /* Keep 4 periods (~46 ms) queued ahead of the hardware SGD playhead */
    uint32_t target_period = (hw_period + 4U) % VIA_SGD_PERIODS;

    /* If we fell behind or wrapped, re-anchor just ahead of the hardware playhead */
    uint32_t queued = (g_via_hw_filled_period + VIA_SGD_PERIODS - hw_period) % VIA_SGD_PERIODS;
    if (queued == 0U || queued > (VIA_SGD_PERIODS - 2U)) {
        g_via_hw_filled_period = (hw_period + 1U) % VIA_SGD_PERIODS;
    }

    uint32_t guard = 0U;
    while (g_via_hw_filled_period != target_period && guard < VIA_SGD_PERIODS) {
        via_ac97_fill_period(g_via_hw_filled_period);
        g_via_hw_filled_period = (g_via_hw_filled_period + 1U) % VIA_SGD_PERIODS;
        guard++;
    }

    /* Zero any periods the hardware DMA engine has already finished playing */
    uint32_t p = g_via_last_hw_period;
    guard = 0U;
    while (p != hw_period && guard < VIA_SGD_PERIODS) {
        memset(&g_via_dma_ring[p * VIA_SGD_PERIOD_FRAMES * 2U], 0, VIA_SGD_PERIOD_BYTES);
        p = (p + 1U) % VIA_SGD_PERIODS;
        guard++;
    }
    g_via_last_hw_period = hw_period;
}

bool via_ac97_init(void) {
    g_via_present = false;
    g_via_iobase  = 0;

    const pci_device_t *dev = pci_find_vendor_device(VIA_AC97_VENDOR_ID,
                                                     VIA_AC97_DEVICE_ID, 0);
    if (!dev) {
        return false;
    }

    /* Enable PCI I/O Space (bit 0) and Bus Mastering (bit 2) */
    uint16_t pci_cmd = pci_config_read16(dev->bus, dev->slot, dev->func, 0x04U);
    pci_cmd |= 0x0005U;
    pci_config_write16(dev->bus, dev->slot, dev->func, 0x04U, pci_cmd);

    uint16_t iobase = (uint16_t)(dev->bar[0] & 0xFFFCU);
    if (iobase == 0U) {
        kprintf("[VIA-AC97] Found 1106:3059 but BAR0 is 0; skipping.\n");
        return false;
    }
    g_via_iobase = iobase;

    /* Wake AC-Link: enable interface, deassert cold reset, enable VRA + SGD/PCM */
    pci_config_write8(dev->bus, dev->slot, dev->func, VIA_PCI_ACLINK_CTRL, VIA_ACLINK_CTRL_INIT);
    via_delay_io(1000U);

    bool codec_ready = false;
    for (uint32_t i = 0; i < 50000U; i++) {
        if (pci_config_read8(dev->bus, dev->slot, dev->func, VIA_PCI_ACLINK_STAT) & VIA_ACLINK_C00_READY) {
            codec_ready = true;
            break;
        }
        io_wait();
    }

    /* If primary codec wasn't ready yet, issue a clean cold reset pulse */
    if (!codec_ready) {
        pci_config_write8(dev->bus, dev->slot, dev->func, VIA_PCI_ACLINK_CTRL, VIA_ACLINK_CTRL_ENABLE);
        via_delay_io(5000U);
        pci_config_write8(dev->bus, dev->slot, dev->func, VIA_PCI_ACLINK_CTRL, VIA_ACLINK_CTRL_INIT);
        for (uint32_t i = 0; i < 100000U; i++) {
            if (pci_config_read8(dev->bus, dev->slot, dev->func, VIA_PCI_ACLINK_STAT) & VIA_ACLINK_C00_READY) {
                codec_ready = true;
                break;
            }
            io_wait();
        }
    }

    if (!codec_ready) {
        kprintf_always("[VIA-AC97] 1106:3059 @ I/O 0x%04X: Primary AC'97 codec timeout (stat=0x%02X).\n",
                       (uint32_t)iobase,
                       (uint32_t)pci_config_read8(dev->bus, dev->slot, dev->func, VIA_PCI_ACLINK_STAT));
        g_via_iobase = 0;
        return false;
    }

    /* Reset AC'97 codec mixer and unmute output channels */
    (void)via_ac97_write_reg(AC97_REG_RESET, 0x0000U);
    via_delay_io(5000U);

    (void)via_ac97_write_reg(AC97_REG_MASTER_VOL,    0x0000U); /* 0 dB, unmuted */
    (void)via_ac97_write_reg(AC97_REG_HEADPHONE_VOL, 0x0000U); /* 0 dB, unmuted */
    (void)via_ac97_write_reg(AC97_REG_MONO_VOL,      0x0000U); /* 0 dB, unmuted */
    (void)via_ac97_write_reg(AC97_REG_PCM_VOL,       0x0808U); /* Unity gain, unmuted */

    /* Configure Variable Rate Audio (VRA) for 44100 Hz if supported, else 48000 Hz */
    uint16_t ext_id = via_ac97_read_reg(AC97_REG_EXT_AUDIO_ID);
    g_via_sample_rate = 48000U;
    if (ext_id != 0xFFFFU && (ext_id & 0x0001U) != 0U) {
        uint16_t ext_ctrl = via_ac97_read_reg(AC97_REG_EXT_AUDIO_CTRL);
        (void)via_ac97_write_reg(AC97_REG_EXT_AUDIO_CTRL, (uint16_t)(ext_ctrl | 0x0001U));
        (void)via_ac97_write_reg(AC97_REG_PCM_FRONT_RATE, 44100U);
        uint16_t actual_rate = via_ac97_read_reg(AC97_REG_PCM_FRONT_RATE);
        if (actual_rate == 44100U) {
            g_via_sample_rate = 44100U;
        }
    }

    uint16_t vid1 = via_ac97_read_reg(AC97_REG_VENDOR_ID1);
    uint16_t vid2 = via_ac97_read_reg(AC97_REG_VENDOR_ID2);

    /* Clear DMA ring buffer and build 16-entry Scatter-Gather Descriptor table */
    memset(g_via_dma_ring, 0, sizeof(g_via_dma_ring));
    for (uint32_t i = 0; i < VIA_SGD_PERIODS; i++) {
        uint32_t phys = (uint32_t)(uintptr_t)&g_via_dma_ring[i * VIA_SGD_PERIOD_FRAMES * 2U];
        g_via_sgd_table[i].phys_addr = phys;
        if (i == (VIA_SGD_PERIODS - 1U)) {
            g_via_sgd_table[i].flags = VIA_SGD_PERIOD_BYTES | VIA_SGD_FLAG_EOL;
        } else {
            g_via_sgd_table[i].flags = VIA_SGD_PERIOD_BYTES | VIA_SGD_FLAG_FLAG;
        }
    }

    /* Program DXS0 Playback SGD Channel (BAR0 + 0x00) */
    outb((uint16_t)(iobase + VIA_REG_DXS0_CONTROL), VIA_REG_CTRL_TERMINATE);
    via_delay_io(200U);
    outb((uint16_t)(iobase + VIA_REG_DXS0_STATUS), VIA_REG_STAT_CLEAR_MASK);

    /* Unmute VT8233/VT8235 DXS0 Left/Right volume registers (0x00 = 0 dB attenuation) */
    outb((uint16_t)(iobase + VIA_REG_DXS0_VOL_L), 0x00U);
    outb((uint16_t)(iobase + VIA_REG_DXS0_VOL_R), 0x00U);

    /* Load physical SGD table pointer */
    outl((uint16_t)(iobase + VIA_REG_DXS0_TABLE_PTR), (uint32_t)(uintptr_t)g_via_sgd_table);

    /* Configure 16-bit stereo format + DXS sample rate in STOP_IDX (+0x08) */
    uint32_t rate_reg;
    if (g_via_sample_rate == 48000U) {
        rate_reg = 0x000FFFFFU;
    } else {
        rate_reg = (uint32_t)(((uint64_t)g_via_sample_rate * 0x100000ULL) / 48000ULL) & 0x000FFFFFU;
    }
    uint32_t stop_idx = VIA8233_STOP_IDX_NONE |
                        VIA8233_REG_TYPE_16BIT |
                        VIA8233_REG_TYPE_STEREO |
                        rate_reg;
    outl((uint16_t)(iobase + VIA_REG_DXS0_STOP_IDX), stop_idx);

    /* Start continuous looping SGD playback (START | AUTOSTART) */
    outb((uint16_t)(iobase + VIA_REG_DXS0_CONTROL),
         (uint8_t)(VIA_REG_CTRL_START | VIA_REG_CTRL_AUTOSTART));

    g_via_sw_read          = 0U;
    g_via_sw_write         = 0U;
    g_via_last_hw_period   = 0U;
    g_via_hw_filled_period = 1U;
    g_via_present          = true;

    kprintf_always("[VIA-AC97] VT8233/VT8235 Vinyl AC'97 online @ I/O 0x%04X (Codec %04X:%04X, %u Hz, 32 KB SGD ring)\n",
                   (uint32_t)iobase, (uint32_t)vid1, (uint32_t)vid2, g_via_sample_rate);
    return true;
}

bool via_ac97_is_present(void) {
    return g_via_present;
}

uint32_t via_ac97_get_sample_rate(void) {
    return g_via_sample_rate;
}

bool via_ac97_write_pcm(const int16_t *samples,
                        uint32_t frames,
                        uint32_t sample_rate,
                        bool stereo) {
    if (!g_via_present || !samples || frames == 0U) {
        return false;
    }
    if (sample_rate == 0U) {
        sample_rate = g_via_sample_rate;
    }

    /* Resample with 16.16 fixed-point linear interpolation into active codec sample rate */
    uint32_t out_frames = (uint32_t)(((uint64_t)frames * (uint64_t)g_via_sample_rate +
                                      (uint64_t)(sample_rate / 2U)) / (uint64_t)sample_rate);
    if (out_frames == 0U) {
        return true;
    }

    uint32_t used = (g_via_sw_write - g_via_sw_read) & VIA_SW_FIFO_MASK;
    uint32_t free_frames = (VIA_SW_FIFO_FRAMES - 1U) - used;
    if (out_frames > free_frames) {
        out_frames = free_frames;
    }

    uint32_t step_fp = (uint32_t)(((uint64_t)sample_rate << 16) / (uint64_t)g_via_sample_rate);
    if (step_fp == 0U) {
        step_fp = 0x00010000U;
    }

    uint32_t src_fp = 0U;
    uint32_t w = g_via_sw_write;

    for (uint32_t i = 0; i < out_frames; i++) {
        uint32_t idx0 = src_fp >> 16;
        uint32_t frac = src_fp & 0xFFFFU;
        if (idx0 >= frames) {
            idx0 = frames - 1U;
        }
        uint32_t idx1 = (idx0 + 1U < frames) ? (idx0 + 1U) : idx0;

        int32_t l0, r0, l1, r1;
        if (stereo) {
            l0 = samples[idx0 * 2U];
            r0 = samples[idx0 * 2U + 1U];
            l1 = samples[idx1 * 2U];
            r1 = samples[idx1 * 2U + 1U];
        } else {
            l0 = r0 = samples[idx0];
            l1 = r1 = samples[idx1];
        }

        int32_t out_l = l0 + (((l1 - l0) * (int32_t)frac) >> 16);
        int32_t out_r = r0 + (((r1 - r0) * (int32_t)frac) >> 16);

        g_via_sw_fifo[w * 2U]      = (int16_t)out_l;
        g_via_sw_fifo[w * 2U + 1U] = (int16_t)out_r;

        w = (w + 1U) & VIA_SW_FIFO_MASK;
        src_fp += step_fp;
    }

    g_via_sw_write = w;

    /* Immediately prime hardware DMA periods ahead of playhead */
    via_ac97_pump_hw();
    return true;
}

void via_ac97_poll(void) {
    if (!g_via_present) {
        return;
    }

    /* Acknowledge any pending FLAG/EOL status bits cleanly */
    uint8_t st = inb((uint16_t)(g_via_iobase + VIA_REG_DXS0_STATUS));
    if (st & VIA_REG_STAT_CLEAR_MASK) {
        outb((uint16_t)(g_via_iobase + VIA_REG_DXS0_STATUS), (uint8_t)(st & VIA_REG_STAT_CLEAR_MASK));
    }

    via_ac97_pump_hw();
}
