#include "mac/via_timer.h"

#include <stdbool.h>
#include <stdint.h>

#include "boot/gdt_idt.h"
#include "cpu/musashi/m68k.h"
#include "drivers/serial.h"
#include "mac/audio_driver.h"
#include "mac/ether_driver.h"
#include "mac/memory.h"
#include "mac/time_mgr.h"

/* Classic Mac epoch offset: 1904-01-01 to 1998-01-01 (Mac OS 8.1 era) */
#define MAC_DEFAULT_EPOCH_SECS 0xB0DC8600U

static volatile uint32_t g_pending_vbl = 0;
static uint32_t g_vbl_delivered = 0;
static uint32_t g_sec_accum     = 0;

/* Minimal VIA1 / VIA2 register state */
static uint8_t g_via1_bufa = 0x10U; /* bit 4 = vOverlay */
static uint8_t g_via1_bufb = 0x00U;
static uint8_t g_via1_ddra = 0x00U;
static uint8_t g_via1_ddrb = 0x00U;
static uint8_t  g_via1_ifr  = 0x00U;
static uint8_t  g_via1_ier  = 0x82U; /* VBL enabled */
static uint16_t g_via1_t1   = 0xFFFFU;
static uint16_t g_via1_t2   = 0xFFFFU;
static uint64_t g_cpu_cycles_base = 0;
static uint64_t g_via1_t1_start   = 0;
static uint64_t g_via1_t2_start   = 0;

void via_timer_add_cycles(uint32_t cycles) {
    g_cpu_cycles_base += (uint64_t)cycles;
}

uint64_t via_timer_get_cycles(void) {
    return g_cpu_cycles_base + (uint64_t)m68k_cycles_run();
}

static inline uint64_t via_now_cycles(void) {
    return via_timer_get_cycles();
}

static uint16_t via_current_t1(void) {
    uint64_t elapsed = (via_now_cycles() - g_via1_t1_start) >> 4;
    if (elapsed >= (uint64_t)g_via1_t1) {
        g_via1_ifr |= 0xC0U;
    }
    return (uint16_t)((uint32_t)g_via1_t1 - (uint32_t)elapsed);
}

static uint16_t via_current_t2(void) {
    uint64_t elapsed = (via_now_cycles() - g_via1_t2_start) >> 4;
    if (elapsed >= (uint64_t)g_via1_t2) {
        g_via1_ifr |= 0xA0U;
    }
    return (uint16_t)((uint32_t)g_via1_t2 - (uint32_t)elapsed);
}

static uint8_t g_via2_ifr  = 0x00U;
static uint8_t g_via2_ier  = 0x80U;

static void pit_vbl_irq0_handler(const x86_regs_t *regs) {
    (void)regs;
    g_pending_vbl++;
}

void via_timer_init(void) {
    g_pending_vbl   = 0;
    g_vbl_delivered = 0;
    g_sec_accum     = 0;

    /* Register IRQ0 callback and program PIT channel 0 to 60.15 Hz */
    irq_register_handler(0, pit_vbl_irq0_handler);
    pit_init_centihz(6015U);

    kprintf("[VIA] 60.15 Hz VBL Timer bound to x86 PIT IRQ0 -> 68040 Level-1 IRQ.\n");
}

bool via_timer_service_pending_vbl(void) {
    if (g_pending_vbl == 0U) {
        return false;
    }

    g_pending_vbl--;
    g_vbl_delivered++;

    /* Increment Mac low-memory Ticks (0x016A) */
    uint32_t ticks = mac_mem_read32(MAC_LM_TICKS) + 1U;
    mac_mem_write32(MAC_LM_TICKS, ticks);

    /* Increment Mac Time (0x020C) once per 60 ticks */
    g_sec_accum++;
    if (g_sec_accum >= 60U) {
        g_sec_accum = 0U;
        uint32_t secs = mac_mem_read32(MAC_LM_TIME);
        if (secs == 0U) {
            secs = MAC_DEFAULT_EPOCH_SECS;
        }
        mac_mem_write32(MAC_LM_TIME, secs + 1U);
    }

    /* Tick Mac OS Time Manager tasks, VBLQueue (0x0160), and audio DMA ring (~16.625 ms per VBL) */
    time_mgr_tick_vbl();
    time_mgr_service_vbl_queue();
    audio_driver_vbl_tick();
    ether_driver_poll();

    /* Latch VIA1 VBL interrupt flag (bit 1) and assert 68040 Level-1 IRQ */
    g_via1_ifr |= 0x82U;
    m68k_set_irq(1);
    return true;
}

void via_timer_handle_vbl_isr(void) {
    /* Clear VIA1 VBL flag and deassert Level-1 IRQ line */
    g_via1_ifr &= (uint8_t)~0x02U;
    if ((g_via1_ifr & 0x7FU) == 0U) {
        g_via1_ifr = 0U;
    }
    m68k_set_irq(0);
}

uint8_t via_timer_read8(uint32_t addr) {
    uint32_t off = addr & 0x000FFFFFU;
    if (off < 0x02000U) {
        /* VIA1 registers (spaced at 0x200 intervals) */
        uint32_t reg = (off >> 9) & 0x0FU;
        switch (reg) {
            case 0x0U: return g_via1_bufb;
            case 0x2U: return g_via1_ddrb;
            case 0x3U: return g_via1_ddra;
            case 0x4U: /* T1CL: cycle-accurate VIA1 Timer 1 counter */
                return (uint8_t)(via_current_t1() & 0xFFU);
            case 0x5U:
                return (uint8_t)(via_current_t1() >> 8);
            case 0x8U: /* T2CL: cycle-accurate VIA1 Timer 2 counter */
                return (uint8_t)(via_current_t2() & 0xFFU);
            case 0x9U:
                return (uint8_t)(via_current_t2() >> 8);
            case 0xDU:
                (void)via_current_t1();
                (void)via_current_t2();
                return g_via1_ifr;
            case 0xEU: return g_via1_ier | 0x82U; /* Always keep 60.15 Hz VBL (bit 1) enabled */
            case 0xFU: return g_via1_bufa;
            default:   return 0x00U;
        }
    } else if (off < 0x04000U) {
        /* VIA2 registers */
        uint32_t reg = (off >> 9) & 0x0FU;
        switch (reg) {
            case 0xDU: return g_via2_ifr;
            case 0xEU: return g_via2_ier | 0x80U;
            default:   return 0x00U;
        }
    }
    return 0x00U;
}

void via_timer_write8(uint32_t addr, uint8_t val) {
    uint32_t off = addr & 0x000FFFFFU;
    if (off < 0x02000U) {
        uint32_t reg = (off >> 9) & 0x0FU;
        switch (reg) {
            case 0x0U: g_via1_bufb = val; break;
            case 0x2U: g_via1_ddrb = val; break;
            case 0x3U: g_via1_ddra = val; break;
            case 0x4U: g_via1_t1 = (uint16_t)((g_via1_t1 & 0xFF00U) | val); break;
            case 0x5U:
                g_via1_t1 = (uint16_t)((g_via1_t1 & 0x00FFU) | ((uint16_t)val << 8));
                g_via1_t1_start = via_now_cycles();
                g_via1_ifr &= (uint8_t)~0x40U;
                break;
            case 0x8U: g_via1_t2 = (uint16_t)((g_via1_t2 & 0xFF00U) | val); break;
            case 0x9U:
                g_via1_t2 = (uint16_t)((g_via1_t2 & 0x00FFU) | ((uint16_t)val << 8));
                g_via1_t2_start = via_now_cycles();
                g_via1_ifr &= (uint8_t)~0x20U;
                break;
            case 0xDU:
                g_via1_ifr &= (uint8_t)~(val & 0x7FU);
                if ((g_via1_ifr & 0x7FU) == 0U) {
                    g_via1_ifr = 0U;
                    m68k_set_irq(0);
                }
                break;
            case 0xEU:
                if (val & 0x80U) {
                    g_via1_ier |= (val & 0x7FU);
                } else {
                    g_via1_ier &= (uint8_t)~(val & 0x7FU);
                }
                break;
            case 0xFU: g_via1_bufa = val; break;
            default:   break;
        }
    } else if (off < 0x04000U) {
        uint32_t reg = (off >> 9) & 0x0FU;
        if (reg == 0xDU) {
            g_via2_ifr &= (uint8_t)~(val & 0x7FU);
        } else if (reg == 0xEU) {
            if (val & 0x80U) {
                g_via2_ier |= (val & 0x7FU);
            } else {
                g_via2_ier &= (uint8_t)~(val & 0x7FU);
            }
        }
    }
}

uint32_t via_timer_get_vbl_count(void) {
    return g_vbl_delivered;
}
