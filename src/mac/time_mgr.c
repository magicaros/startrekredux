#include "mac/time_mgr.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cpu/musashi/m68k.h"
#include "drivers/serial.h"
#include "libc/string.h"
#include "mac/memory.h"
#include "mac/traps.h"
#include "mac/via_timer.h"

#define TIME_MGR_MAX_TASKS    32U
#define CPU_CYCLES_PER_USEC   25ULL /* 25 MHz 68040 Quadra 650 clock scale */

/*
 * Classic Mac OS TMTask / ExtendedTMTask layout (big-endian in Mac RAM):
 *   +0x00 qLink      (4)
 *   +0x04 qType      (2)  bit 15 = active (0x8000)
 *   +0x06 tmAddr     (4)  completion ProcPtr (called with A1 = TMTask*)
 *   +0x0A tmCount    (4)  signed: positive = ms, negative = negated us
 *   +0x0E tmWakeUp   (4)  extended TM
 *   +0x12 tmReserved (4)
 */
typedef struct {
    bool     in_use;
    bool     active;
    bool     extended;
    bool     is_usec;
    uint32_t task_addr;
    uint64_t start_cycles;
    int64_t  target_us;
} tm_slot_t;

static tm_slot_t g_tm_slots[TIME_MGR_MAX_TASKS];
static uint32_t  g_tm_fired_count = 0;

void time_mgr_init(void) {
    memset(g_tm_slots, 0, sizeof(g_tm_slots));
    g_tm_fired_count = 0;
}

static tm_slot_t *find_slot(uint32_t addr) {
    for (uint32_t i = 0; i < TIME_MGR_MAX_TASKS; i++) {
        if (g_tm_slots[i].in_use && g_tm_slots[i].task_addr == addr) {
            return &g_tm_slots[i];
        }
    }
    return NULL;
}

void time_mgr_ins_time(uint32_t tm_task_addr, bool extended) {
    if (tm_task_addr == 0U || tm_task_addr >= MAC_RAM_SIZE) {
        return;
    }

    tm_slot_t *slot = find_slot(tm_task_addr);
    if (!slot) {
        for (uint32_t i = 0; i < TIME_MGR_MAX_TASKS; i++) {
            if (!g_tm_slots[i].in_use) {
                slot = &g_tm_slots[i];
                break;
            }
        }
    }
    if (!slot) {
        return;
    }

    slot->in_use       = true;
    slot->active       = false;
    slot->extended     = extended;
    slot->is_usec      = false;
    slot->task_addr    = tm_task_addr;
    slot->start_cycles = 0ULL;
    slot->target_us    = 0LL;

    /* Clear active bit (bit 15) in qType, zero tmCount */
    uint16_t qtype = mac_mem_read16(tm_task_addr + 0x04U);
    mac_mem_write16(tm_task_addr + 0x04U, (uint16_t)(qtype & 0x7FFFU));
    mac_mem_write32(tm_task_addr + 0x0AU, 0U);
    if (extended) {
        mac_mem_write32(tm_task_addr + 0x0EU, 0U);
        mac_mem_write32(tm_task_addr + 0x12U, 0U);
    }
}

void time_mgr_prime_time(uint32_t tm_task_addr, int32_t count) {
    if (tm_task_addr == 0U || tm_task_addr >= MAC_RAM_SIZE) {
        return;
    }

    tm_slot_t *slot = find_slot(tm_task_addr);
    if (!slot) {
        time_mgr_ins_time(tm_task_addr, false);
        slot = find_slot(tm_task_addr);
        if (!slot) {
            return;
        }
    }

    /* Positive count = milliseconds, negative count = negated microseconds */
    slot->is_usec      = (count < 0);
    slot->target_us    = slot->is_usec ? (-(int64_t)count) : ((int64_t)count * 1000LL);
    slot->start_cycles = via_timer_get_cycles();
    slot->active       = true;

    uint16_t qtype = mac_mem_read16(tm_task_addr + 0x04U);
    mac_mem_write16(tm_task_addr + 0x04U, (uint16_t)(qtype | 0x8000U));
    mac_mem_write32(tm_task_addr + 0x0AU, (uint32_t)count);
}

void time_mgr_rmv_time(uint32_t tm_task_addr) {
    if (tm_task_addr == 0U || tm_task_addr >= MAC_RAM_SIZE) {
        return;
    }

    tm_slot_t *slot = find_slot(tm_task_addr);
    if (!slot) {
        uint16_t qtype = mac_mem_read16(tm_task_addr + 0x04U);
        mac_mem_write16(tm_task_addr + 0x04U, (uint16_t)(qtype & 0x7FFFU));
        mac_mem_write32(tm_task_addr + 0x0AU, 0U);
        return;
    }

    int32_t rem_val = 0;
    if (slot->active) {
        uint64_t now = via_timer_get_cycles();
        uint64_t delta_cyc = (now >= slot->start_cycles) ? (now - slot->start_cycles) : 0ULL;
        uint64_t elapsed_us = delta_cyc / CPU_CYCLES_PER_USEC;
        if (elapsed_us == 0ULL) {
            elapsed_us = 1ULL; /* Always report >= 1 us elapsed so calibration never divides by 0 */
        }
        int64_t rem_us = slot->target_us - (int64_t)elapsed_us;
        if (rem_us < 0LL) {
            rem_us = 0LL;
        }
        if (slot->is_usec) {
            rem_val = (rem_us > 0LL) ? (int32_t)(-rem_us) : 0;
        } else {
            rem_val = (int32_t)(rem_us / 1000LL);
        }
    }

    mac_mem_write32(tm_task_addr + 0x0AU, (uint32_t)rem_val);
    uint16_t qtype = mac_mem_read16(tm_task_addr + 0x04U);
    mac_mem_write16(tm_task_addr + 0x04U, (uint16_t)(qtype & 0x7FFFU));

    slot->in_use = false;
    slot->active = false;
}

static bool is_valid_code_ptr(uint32_t addr) {
    if (addr >= 0x400U && addr < MAC_RAM_SIZE) {
        return true;
    }
    if (addr >= MAC_ROM_BASE && addr < (MAC_ROM_BASE + MAC_ROM_SIZE)) {
        return true;
    }
    return false;
}

static void invoke_68k_callback_regs(uint32_t proc_addr, uint32_t d0_val,
                                     uint32_t a0_val, uint32_t a1_val) {
    if (!is_valid_code_ptr(proc_addr)) {
        return;
    }

    /* Save all 68k CPU registers before executing completion routine */
    uint32_t saved_d[8], saved_a[8];
    for (int i = 0; i < 8; i++) {
        saved_d[i] = m68k_get_reg(NULL, (m68k_register_t)(M68K_REG_D0 + i));
        saved_a[i] = m68k_get_reg(NULL, (m68k_register_t)(M68K_REG_A0 + i));
    }
    uint32_t saved_pc = m68k_get_reg(NULL, M68K_REG_PC);
    uint32_t saved_sr = m68k_get_reg(NULL, M68K_REG_SR);

    /* Immutable return sentinel (`bra.s *` = 0x60FE) placed in read-only Quadra ROM padding */
    const uint32_t sentinel = MAC_ROM_BASE + 0x0E76B0U;

    uint32_t new_sp = saved_a[7] - 4U;
    mac_mem_write32(new_sp, sentinel);
    m68k_set_reg(M68K_REG_SP, new_sp);
    m68k_set_reg(M68K_REG_D0, d0_val);
    m68k_set_reg(M68K_REG_A0, a0_val);
    m68k_set_reg(M68K_REG_A1, a1_val);
    m68k_set_reg(M68K_REG_PC, proc_addr);

    /* Execute until callback returns to sentinel (up to 262144 cycles) */
    for (uint32_t step = 0; step < 2048U; step++) {
        (void)m68k_execute(128);
        if (m68k_get_reg(NULL, M68K_REG_PC) == sentinel) {
            break;
        }
    }

    for (int i = 0; i < 8; i++) {
        m68k_set_reg((m68k_register_t)(M68K_REG_D0 + i), saved_d[i]);
        m68k_set_reg((m68k_register_t)(M68K_REG_A0 + i), saved_a[i]);
    }
    m68k_set_reg(M68K_REG_PC, saved_pc);
    m68k_set_reg(M68K_REG_SR, saved_sr);
}

void time_mgr_call_68k(uint32_t proc_addr, uint32_t d0_val, uint32_t a0_val, uint32_t a1_val) {
    invoke_68k_callback_regs(proc_addr, d0_val, a0_val, a1_val);
}

static void invoke_68k_callback(uint32_t proc_addr, uint32_t a0_val, uint32_t a1_val) {
    invoke_68k_callback_regs(proc_addr, m68k_get_reg(NULL, M68K_REG_D0), a0_val, a1_val);
}

void time_mgr_post_event(uint16_t event_what, uint32_t event_msg) {
    /* Only invoke _PostEvent once ROM trap dispatcher is live */
    uint32_t vec10 = mac_mem_read32(0x0028U);
    if (vec10 < 0x400U) {
        return;
    }
    invoke_68k_callback_regs(MAC_ROM_BASE + 0x0E76A8U, event_msg,
                             (uint32_t)event_what, m68k_get_reg(NULL, M68K_REG_A1));
}

static void invoke_tm_completion(uint32_t tm_task_addr, uint32_t tm_proc) {
    invoke_68k_callback(tm_proc, m68k_get_reg(NULL, M68K_REG_A0), tm_task_addr);
}

#define MAX_TRACKED_VBL_TASKS 16U
static uint32_t g_vbl_tasks[MAX_TRACKED_VBL_TASKS];

void time_mgr_note_vinstall(uint32_t task_addr) {
    if (task_addr < 0x400U || task_addr >= MAC_RAM_SIZE) {
        return;
    }
    kprintf("  [VBL-INST] task=0x%08X qType=0x%04X vblAddr=0x%08X vblCnt=%u\n",
            task_addr, (uint32_t)mac_mem_read16(task_addr + 0x04U),
            mac_mem_read32(task_addr + 0x06U), (uint32_t)mac_mem_read16(task_addr + 0x0AU));
    for (uint32_t i = 0; i < MAX_TRACKED_VBL_TASKS; i++) {
        if (g_vbl_tasks[i] == task_addr) {
            return;
        }
    }
    for (uint32_t i = 0; i < MAX_TRACKED_VBL_TASKS; i++) {
        if (g_vbl_tasks[i] == 0U) {
            g_vbl_tasks[i] = task_addr;
            return;
        }
    }
}

void time_mgr_note_vremove(uint32_t task_addr) {
    for (uint32_t i = 0; i < MAX_TRACKED_VBL_TASKS; i++) {
        if (g_vbl_tasks[i] == task_addr) {
            g_vbl_tasks[i] = 0U;
        }
    }
}

void time_mgr_service_vbl_queue(void) {
    /* Only run when 68040 IPL == 0 (interrupts unmasked) and ROM trap table is active */
    uint32_t sr = m68k_get_reg(NULL, M68K_REG_SR);
    if (((sr >> 8) & 7U) != 0U) {
        return;
    }

    uint32_t visited[32];
    uint32_t visited_cnt = 0;

    /* 1. Walk global VBLQueue (0x0160) and invoke due _VInstall tasks */
    uint32_t cur = mac_mem_read32(0x0162U); /* VBLQueue.qHead */
    uint32_t guard = 0;
    while (cur >= 0x400U && cur < MAC_RAM_SIZE && guard < 32U) {
        guard++;
        if (visited_cnt < 32U) {
            visited[visited_cnt++] = cur;
        }
        uint32_t next     = mac_mem_read32(cur + 0x00U);
        uint16_t qtype    = mac_mem_read16(cur + 0x04U);
        uint32_t vbl_addr = mac_mem_read32(cur + 0x06U);
        uint16_t vbl_cnt  = mac_mem_read16(cur + 0x0AU);

        if (qtype == 1U && vbl_cnt > 0U) {
            vbl_cnt--;
            mac_mem_write16(cur + 0x0AU, vbl_cnt);
            if (vbl_cnt == 0U && vbl_addr != 0U) {
                invoke_68k_callback(vbl_addr, cur, cur);
            }
        }
        cur = next;
    }

    /* 1b. Service Slot-attached _VInstall / _SlotVInstall tasks not in 0x0160 */
    for (uint32_t i = 0; i < MAX_TRACKED_VBL_TASKS; i++) {
        uint32_t task = g_vbl_tasks[i];
        if (task < 0x400U || task >= MAC_RAM_SIZE) {
            continue;
        }
        bool seen = false;
        for (uint32_t j = 0; j < visited_cnt; j++) {
            if (visited[j] == task) {
                seen = true;
                break;
            }
        }
        if (seen) {
            continue;
        }
        uint16_t qtype    = mac_mem_read16(task + 0x04U);
        uint32_t vbl_addr = mac_mem_read32(task + 0x06U);
        uint16_t vbl_cnt  = mac_mem_read16(task + 0x0AU);
        if (qtype == 1U && vbl_cnt > 0U) {
            vbl_cnt--;
            mac_mem_write16(task + 0x0AU, vbl_cnt);
            if (vbl_cnt == 0U && vbl_addr != 0U) {
                invoke_68k_callback(vbl_addr, task, task);
            }
        }
    }

    /* 2. Drain Mac OS Deferred Task Queue (DTQueue @ 0x0D92) */
    uint32_t dt_guard = 0;
    while (dt_guard < 16U) {
        uint32_t head = mac_mem_read32(0x0D94U); /* DTQueue.qHead */
        if (head < 0x400U || head >= MAC_RAM_SIZE) {
            break;
        }
        dt_guard++;
        uint32_t next    = mac_mem_read32(head + 0x00U);
        uint32_t dt_addr = mac_mem_read32(head + 0x08U);
        uint32_t dt_parm = mac_mem_read32(head + 0x0CU);

        /* Unlink head from DTQueue before invoking */
        mac_mem_write32(0x0D94U, next);
        if (next == 0U) {
            mac_mem_write32(0x0D98U, 0U); /* DTQueue.qTail = NULL */
        }
        mac_mem_write32(head + 0x00U, 0U);

        if (dt_addr != 0U) {
            invoke_68k_callback(dt_addr, dt_parm, dt_parm);
        }
    }

    /* 3. Invoke QuickDraw JCrsrTask (0x08EE) when mouse moved (CrsrNew != 0, CrsrBusy == 0)
     *    so the cursor bitmap erases and redraws smoothly at RawMouse on every 60.15 Hz VBL. */
    if (mac_mem_read8(MAC_LM_CRSR_NEW) != 0U &&
        mac_mem_read8(0x08CDU) == 0U &&       /* CrsrBusy == 0 */
        mac_mem_read8(MAC_LM_CRSR_COUPLE) != 0U) {
        uint32_t jcrsr = mac_mem_read32(0x08EEU); /* JCrsrTask */
        if (jcrsr >= 0x400U) {
            invoke_68k_callback(jcrsr, 0U, 0U);
        }
    }
}

void time_mgr_tick_vbl(void) {
    uint64_t now = via_timer_get_cycles();
    for (uint32_t i = 0; i < TIME_MGR_MAX_TASKS; i++) {
        tm_slot_t *slot = &g_tm_slots[i];
        if (!slot->in_use || !slot->active) {
            continue;
        }

        uint64_t delta_cyc  = (now >= slot->start_cycles) ? (now - slot->start_cycles) : 0ULL;
        uint64_t elapsed_us = delta_cyc / CPU_CYCLES_PER_USEC;
        if ((int64_t)elapsed_us >= slot->target_us) {
            slot->active = false;
            g_tm_fired_count++;

            uint16_t qtype = mac_mem_read16(slot->task_addr + 0x04U);
            mac_mem_write16(slot->task_addr + 0x04U, (uint16_t)(qtype & 0x7FFFU));
            mac_mem_write32(slot->task_addr + 0x0AU, 0U);

            uint32_t tm_addr = mac_mem_read32(slot->task_addr + 0x06U);
            if (tm_addr != 0U) {
                invoke_tm_completion(slot->task_addr, tm_addr);
            }
        }
    }
}

uint32_t time_mgr_get_fired_count(void) {
    return g_tm_fired_count;
}
