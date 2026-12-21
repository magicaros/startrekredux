#include "mac/traps.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cpu/musashi/m68k.h"
#include "drivers/rtc.h"
#include "drivers/rtl8139.h"
#include "drivers/serial.h"
#include "libc/string.h"
#include "mac/adb_bridge.h"
#include "mac/audio_driver.h"
#include "mac/disk_driver.h"
#include "mac/ether_driver.h"
#include "mac/gestalt.h"
#include "mac/memory.h"
#include "mac/rom_patches.h"
#include "mac/time_mgr.h"
#include "mac/via_timer.h"
#include "mac/video_driver.h"

#define ALINE_RING_SIZE 20U

typedef struct {
    uint32_t pc;
    uint16_t trap_word;
    uint32_t d0;
    uint32_t a0;
} aline_ring_entry_t;

static aline_ring_entry_t g_aline_ring[ALINE_RING_SIZE];
static uint32_t g_aline_ring_pos = 0;

static uint32_t g_aline_count    = 0;
static uint32_t g_emulop_count   = 0;
static uint32_t g_illg_count     = 0;
static uint32_t g_cacheop_count  = 0;
static uint32_t g_last_blink_vbl = 0;
static bool     g_blink_phase    = true;
static bool     g_memdisp_active = false;
static uint32_t g_memdisp_logs   = 0;
static int32_t  g_rtc_offset     = 0;

bool mac_traps_is_post_launch(void) {
    return g_memdisp_active;
}

/* 256-byte Macintosh Extended PRAM (XPRAM) backing store */
static uint8_t  g_xpram[256];
static bool     g_xpram_inited = false;

static void xpram_ensure_init(void) {
    if (g_xpram_inited) {
        return;
    }
    memset(g_xpram, 0, sizeof(g_xpram));
    /* Classic Quadra PRAM defaults: valid signature + 32-bit addressing & 32-bit SysZone */
    g_xpram[0x01] = 0x01U; /* Fast 1-second SCSI spin-up timeout (instead of 20 s) */
    g_xpram[0x08] = 0xA8U; /* PRAM valid signature byte 0 */
    g_xpram[0x09] = 0x42U; /* PRAM valid signature byte 1 */
    g_xpram[0x0C] = 0x4EU; /* Default startup/modem flags */
    g_xpram[0x0D] = 0x75U;
    g_xpram[0x78] = 0x00U; /* Default startup slot/SCSI */
    g_xpram[0x8A] = 0x05U; /* Bit 0 = 32-bit addressing, Bit 2 = 32-bit Memory Manager (SysZone) */
    g_xpram_inited = true;
}

typedef struct {
    uint16_t    word;
    const char *name;
} aline_trap_entry_t;

static const aline_trap_entry_t g_known_traps[] = {
    { 0xA000, "_Open" },
    { 0xA001, "_Close" },
    { 0xA002, "_Read" },
    { 0xA003, "_Write" },
    { 0xA004, "_Control" },
    { 0xA005, "_Status" },
    { 0xA00F, "_MountVol" },
    { 0xA207, "_HGetVInfo" },
    { 0xA01E, "_NewPtr" },
    { 0xA01F, "_DisposePtr" },
    { 0xA022, "_NewHandle" },
    { 0xA023, "_DisposeHandle" },
    { 0xA029, "_HLock" },
    { 0xA02A, "_HUnlock" },
    { 0xA02E, "_BlockMove" },
    { 0xA02F, "_PostEvent" },
    { 0xA03B, "_Delay" },
    { 0xA040, "_ResrvMem" },
    { 0xA051, "_ReadXPRam" },
    { 0xA052, "_WriteXPRam" },
    { 0xA055, "_StripAddress" },
    { 0xA058, "_InsTime" },
    { 0xA059, "_RmvTime" },
    { 0xA05A, "_PrimeTime" },
    { 0xA05D, "_SwapMMUMode" },
    { 0xA05E, "_GetMMUMode" },
    { 0xA064, "_MoveHHi" },
    { 0xA06C, "_InitFS" },
    { 0xA06D, "_InitEvents" },
    { 0xA06E, "_SlotManager" },
    { 0xA07B, "_ADBReInit" },
    { 0xA07C, "_ADBOp" },
    { 0xA085, "_PMgrOp" },
    { 0xA08B, "_CommToolboxDispatch" },
    { 0xA0A4, "_HeapDispatch" },
    { 0xA11D, "_MaxMem" },
    { 0xA11E, "_NewPtrSys" },
    { 0xA122, "_NewHandleSys" },
    { 0xA146, "_GetTrapAddress" },
    { 0xA198, "_HWPriv" },
    { 0xA1AD, "_Gestalt" },
    { 0xA247, "_SetTrapAddress" },
    { 0xA285, "_IdleUpdate" },
    { 0xA346, "_GetOSTrapAddress" },
    { 0xA3AD, "_NewGestalt" },
    { 0xA458, "_InsXTime" },
    { 0xA485, "_IdleState" },
    { 0xA5AD, "_ReplaceGestalt" },
    { 0xA647, "_SetToolBoxTrapAddress" },
    { 0xA685, "_SerialPower" },
    { 0xA746, "_GetToolBoxTrapAddress" },
    { 0xA815, "_SCSIDispatch" },
    { 0xA851, "_SetCursor" },
    { 0xA86E, "_InitGraf" },
    { 0xA86F, "_OpenPort" },
    { 0xA8FE, "_InitFonts" },
    { 0xA912, "_InitWindows" },
    { 0xA930, "_InitMenus" },
    { 0xA97B, "_InitDialogs" },
    { 0xA995, "_InitResources" },
    { 0xA9A0, "_GetResource" },
    { 0xA9A1, "_Get1Resource" },
    { 0xA9C6, "_SysBeep" },
    { 0xA9F2, "_Launch" },
    { 0xA9F4, "_ExitToShell" },
    { 0xA9FF, "_SysError" },
    { 0xAA00, "_OpenCPort" },
    { 0xAAA2, "_SetDepth" },
    { 0xABFF, "_DebugStr" },
    { 0x0000, NULL }
};

const char *mac_aline_trap_name(uint16_t trap_word) {
    for (size_t i = 0; g_known_traps[i].name != NULL; i++) {
        if (g_known_traps[i].word == trap_word) {
            return g_known_traps[i].name;
        }
    }
    return (trap_word & 0x0800U) ? "ToolboxTrap" : "OSTrap";
}

void mac_exception_notify(uint32_t vector) {
    static uint32_t s_exc_logs = 0;
    if (s_exc_logs < 4U) {
        s_exc_logs++;
        kprintf("  [68040-EXC] Vector=%u (0x%02X) PPC=0x%08X PC=0x%08X\n",
                vector, vector * 4U,
                m68k_get_reg(NULL, M68K_REG_PPC),
                m68k_get_reg(NULL, M68K_REG_PC));
        mac_traps_dump_diagnostics("68040 Hardware Exception");
    }
}

void mac_traps_dump_diagnostics(const char *reason) {
    uint32_t pc = m68k_get_reg(NULL, M68K_REG_PC);
    uint32_t ppc = m68k_get_reg(NULL, M68K_REG_PPC);
    uint32_t sr = m68k_get_reg(NULL, M68K_REG_SR);
    uint32_t ipl = (sr >> 8) & 7U;
    char dasm[128];
    dasm[0] = '\0';
    m68k_disassemble(dasm, ppc, M68K_CPU_TYPE_68040);

    kprintf("\n================ 68040 DIAGNOSTIC DUMP ================\n");
    kprintf("  Reason: %s\n", reason ? reason : "Unknown");
    kprintf("  PPC=0x%08X  PC=0x%08X  Inst: %s\n", ppc, pc, dasm);
    kprintf("  SR=0x%04X (S=%u IPL=%u)  VBR=0x%08X  Ticks=0x%08X\n",
            sr & 0xFFFFU, (sr >> 13) & 1U, ipl,
            m68k_get_reg(NULL, M68K_REG_VBR),
            mac_mem_read32(MAC_LM_TICKS));
    kprintf("  D0=0x%08X D1=0x%08X D2=0x%08X D3=0x%08X\n",
            m68k_get_reg(NULL, M68K_REG_D0), m68k_get_reg(NULL, M68K_REG_D1),
            m68k_get_reg(NULL, M68K_REG_D2), m68k_get_reg(NULL, M68K_REG_D3));
    kprintf("  D4=0x%08X D5=0x%08X D6=0x%08X D7=0x%08X\n",
            m68k_get_reg(NULL, M68K_REG_D4), m68k_get_reg(NULL, M68K_REG_D5),
            m68k_get_reg(NULL, M68K_REG_D6), m68k_get_reg(NULL, M68K_REG_D7));
    kprintf("  A0=0x%08X A1=0x%08X A2=0x%08X A3=0x%08X\n",
            m68k_get_reg(NULL, M68K_REG_A0), m68k_get_reg(NULL, M68K_REG_A1),
            m68k_get_reg(NULL, M68K_REG_A2), m68k_get_reg(NULL, M68K_REG_A3));
    kprintf("  A4=0x%08X A5=0x%08X A6=0x%08X A7=0x%08X\n",
            m68k_get_reg(NULL, M68K_REG_A4), m68k_get_reg(NULL, M68K_REG_A5),
            m68k_get_reg(NULL, M68K_REG_A6), m68k_get_reg(NULL, M68K_REG_A7));
    kprintf("  Last %u A-Line Traps (oldest -> newest):\n",
            (g_aline_count < ALINE_RING_SIZE) ? g_aline_count : ALINE_RING_SIZE);

    uint32_t count = (g_aline_count < ALINE_RING_SIZE) ? g_aline_count : ALINE_RING_SIZE;
    uint32_t start = (g_aline_ring_pos + ALINE_RING_SIZE - count) % ALINE_RING_SIZE;
    for (uint32_t i = 0; i < count; i++) {
        const aline_ring_entry_t *e = &g_aline_ring[(start + i) % ALINE_RING_SIZE];
        kprintf("    [%02u] PC=0x%08X  0x%04X (%s)  D0=0x%08X  A0=0x%08X\n",
                i, e->pc, e->trap_word, mac_aline_trap_name(e->trap_word), e->d0, e->a0);
    }
    kprintf("=======================================================\n");
}

static int handle_emul_op(uint16_t op) {
    g_emulop_count++;

    uint32_t a0 = m68k_get_reg(NULL, M68K_REG_A0);
    uint32_t a1 = m68k_get_reg(NULL, M68K_REG_A1);

    switch (op) {
        case EMUL_OP_PATCH_BOOT:
            rom_patches_handle_boot_emulop();
            return 1;

        case EMUL_OP_INSTALL_MEM:
            rom_patches_install_memory_globals();
            return 1;

        case EMUL_OP_VBL_IRQ:
            via_timer_handle_vbl_isr();
            return 1;

        case EMUL_OP_IDLE_POLL: {
            adb_bridge_poll();
            uint32_t vbl = via_timer_get_vbl_count();
            if (!disk_driver_is_bootable_hfs() && (vbl - g_last_blink_vbl) >= 30U) {
                g_last_blink_vbl = vbl;
                g_blink_phase = !g_blink_phase;
                video_driver_draw_boot_icon(false, g_blink_phase);
            }
            return 1;
        }

        case EMUL_OP_VIDEO_OPEN:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)video_driver_open(a0, a1));
            return 1;

        case EMUL_OP_VIDEO_CONTROL:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)video_driver_control(a0, a1));
            return 1;

        case EMUL_OP_VIDEO_STATUS:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)video_driver_status(a0, a1));
            return 1;

        case EMUL_OP_VIDEO_CLOSE:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)video_driver_close(a0, a1));
            return 1;

        case EMUL_OP_DISK_BOOT:
            disk_driver_attempt_boot();
            return 1;

        case EMUL_OP_DISK_OPEN:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)disk_driver_open(a0, a1));
            return 1;

        case EMUL_OP_DISK_PRIME:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)disk_driver_prime(a0, a1));
            return 1;

        case EMUL_OP_DISK_CONTROL:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)disk_driver_control(a0, a1));
            return 1;

        case EMUL_OP_DISK_STATUS:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)disk_driver_status(a0, a1));
            return 1;

        case EMUL_OP_DISK_CLOSE:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)disk_driver_close(a0, a1));
            return 1;

        case EMUL_OP_AUDIO_OPEN:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)audio_driver_open(a0, a1));
            return 1;

        case EMUL_OP_AUDIO_CONTROL:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)audio_driver_control(a0, a1));
            return 1;

        case EMUL_OP_AUDIO_STATUS:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)audio_driver_status(a0, a1));
            return 1;

        case EMUL_OP_AUDIO_CLOSE:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)audio_driver_close(a0, a1));
            return 1;

        case EMUL_OP_AUDIO_COMP:
            audio_driver_sdev_dispatch();
            return 1;

        case EMUL_OP_ETHER_OPEN:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)ether_driver_open(a0, a1));
            return 1;

        case EMUL_OP_ETHER_CONTROL:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)ether_driver_control(a0, a1));
            return 1;

        case EMUL_OP_ETHER_STATUS:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)ether_driver_status(a0, a1));
            return 1;

        case EMUL_OP_ETHER_CLOSE:
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)ether_driver_close(a0, a1));
            return 1;

        case EMUL_OP_ETHER_READ_PKT:
            ether_driver_handle_read_packet(false);
            return 1;

        case EMUL_OP_ETHER_READ_REST:
            ether_driver_handle_read_packet(true);
            return 1;

        case EMUL_OP_ETHER_PH_PREP:
            ether_driver_handle_ph_prep();
            return 1;

        default:
            kprintf("  [EMUL_OP] Unhandled 0x%04X @ PC=0x%08X\n",
                    op, m68k_get_reg(NULL, M68K_REG_PPC));
            return 1;
    }
}

static int handle_aline_trap(uint16_t op) {
    g_aline_count++;
    uint32_t pc = m68k_get_reg(NULL, M68K_REG_PPC);
    uint32_t d0 = m68k_get_reg(NULL, M68K_REG_D0);
    uint32_t a0 = m68k_get_reg(NULL, M68K_REG_A0);

    /* Record in 20-entry diagnostic ring buffer */
    g_aline_ring[g_aline_ring_pos].pc        = pc;
    g_aline_ring[g_aline_ring_pos].trap_word = op;
    g_aline_ring[g_aline_ring_pos].d0        = d0;
    g_aline_ring[g_aline_ring_pos].a0        = a0;
    g_aline_ring_pos = (g_aline_ring_pos + 1U) % ALINE_RING_SIZE;

    /* Ensure Quadra hardware base pointers are valid (never 0xFFFFFFFF!) after cold/warm StartInit.
     * Leaving VIA ($01D4) = 0xFFFFFFFF causes `VIA + $1200` to overwrite $11FF (_GetFName trap!),
     * crashing Finder in MixedMode CallUniversalProc with an odd PC. */
    if (mac_mem_read32(0x01D4U) == 0xFFFFFFFFU) {
        mac_mem_write32(0x01D4U, 0x50F00000U); /* VIA1 */
        mac_mem_write32(0x01D8U, 0x50F0C000U); /* SCCRd */
        mac_mem_write32(0x01DCU, 0x50F0C000U); /* SCCWr */
        mac_mem_write32(0x01E0U, 0x50F16000U); /* IWM/SWIM */
        mac_mem_write32(0x0C00U, 0x50F10000U); /* SCSIBase */
        mac_mem_write32(0x0CC0U, 0x50F14000U); /* ASCBase */
        kprintf("  [PATCH-LM] Fixed VIA1/SCC/IWM/SCSI/ASC base pointers ($01D4..$0CC0 -> 0x50Fxxxxx)\n");
    }
    if (mac_mem_read32(0x0CECU) == 0xFFFFFFFFU) {
        mac_mem_write32(0x0CECU, 0x50F02000U);
        kprintf("  [PATCH-LM] Fixed VIA2 base pointer @ 0x0CEC -> 0x50F02000\n");
    }

    /* Observe _VInstall (0xA033), _SlotVInstall (0xA06F), _VRemove (0xA034), _SlotVRemove (0xA070)
     * pass-through so Slot 0x0E VBL tasks are also serviced at 60.15 Hz */
    if (op == 0xA033U || op == 0xA06FU) {
        time_mgr_note_vinstall(a0);
    } else if (op == 0xA034U || op == 0xA070U) {
        time_mgr_note_vremove(a0);
    }

    if (g_aline_count <= 32U) {
        kprintf("  [A-LINE #%u] 0x%04X (%s) @ PC=0x%08X  D0=0x%08X  A0=0x%08X  Vec10=0x%08X\n",
                g_aline_count, op, mac_aline_trap_name(op), pc, d0, a0,
                mac_mem_read32(0x0028U));
    } else if (op == 0xA9C9U) {
        static uint32_t se_logs = 0;
        if (se_logs < 2U) {
            se_logs++;
            uint32_t sp = m68k_get_reg(NULL, M68K_REG_A7);
            kprintf("  [SYSERR-A9C9] id=%d @ PC=0x%08X A7=0x%08X\n",
                    (int)(int16_t)(d0 & 0xFFFFU), pc, sp);
            kprintf("  [SYSERR-STK]");
            for (uint32_t i = 0; i < 8U; i++) {
                kprintf(" %08X", mac_mem_read32(sp + i * 4U));
            }
            kprintf("\n");
            uint32_t a6 = m68k_get_reg(NULL, M68K_REG_A6);
            uint32_t caller1 = (a6 >= 0x400U && a6 + 8U < MAC_RAM_SIZE) ? mac_mem_read32(a6 + 4U) : 0U;
            uint32_t a6_prev = (a6 >= 0x400U && a6 + 8U < MAC_RAM_SIZE) ? mac_mem_read32(a6) : 0U;
            uint32_t caller2 = (a6_prev >= 0x400U && a6_prev + 8U < MAC_RAM_SIZE) ? mac_mem_read32(a6_prev + 4U) : 0U;
            kprintf("  [SYSERR-CALLERS] A6=0x%08X ret1=0x%08X prevA6=0x%08X ret2=0x%08X\n",
                    a6, caller1, a6_prev, caller2);
            if (caller1 >= 0x40U && caller1 < MAC_RAM_SIZE) {
                uint32_t dpc = (caller1 - 0x38U) & ~1U;
                kprintf("  [SYSERR-DISASM caller1=0x%08X]:\n", caller1);
                for (uint32_t i = 0; i < 24U; i++) {
                    char buf[96];
                    buf[0] = '\0';
                    uint32_t step = (uint32_t)m68k_disassemble(buf, dpc, M68K_CPU_TYPE_68040);
                    kprintf("    %s 0x%08X: %s\n", (dpc == caller1) ? "=>" : "  ", dpc, buf);
                    dpc += (step >= 2U) ? step : 2U;
                }
            }
        }
    } else if (op == 0xA9F4U) {
        static uint32_t ets_logs = 0;
        if (ets_logs < 3U) {
            ets_logs++;
            mac_traps_dump_diagnostics("_ExitToShell (0xA9F4) called!");
        }
    } else if (op == 0xA00F || op == 0xA995 || op == 0xA9A0 || op == 0xA9F2) {
        /* Log major Mac OS 8.1 startup milestones (_MountVol, _InitResources, _GetResource, _Launch) */
        if (op == 0xA9A0) {
            uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
            uint32_t rtype = mac_mem_read32(sp + 2U);
            uint16_t rid   = mac_mem_read16(sp + 0U);
            if (rtype == 0x626F6F74U) { /* 'boot' */
                kprintf("  [OS81 MILESTONE] _GetResource('boot', %u) @ PC=0x%08X\n",
                        (uint32_t)rid, pc);
            }
        } else {
            kprintf("  [OS81 MILESTONE] 0x%04X (%s) @ PC=0x%08X\n",
                    op, mac_aline_trap_name(op), pc);
            if (op == 0xA9F2U) {
                /* After System startup finishes, point _MemoryDispatch ($0570) to our read-only
                 * ROM helper (`moveq #0, D0; rts` @ 0x408E76A0) if still _Unimplemented so
                 * Finder 8.1 CFM-68K glue (About This Computer / shutdown recovery) never hits _SysError(12). */
                uint32_t unimp = mac_mem_read32(0x107CU);
                uint32_t memd  = mac_mem_read32(0x0570U);
                const uint32_t stub = MAC_ROM_BASE + 0x0E76A0U;
                if (unimp >= 0x400U && memd == unimp) {
                    mac_mem_write32(0x0570U, stub);
                    g_memdisp_active = true;
                    kprintf("  [PATCH-LM] Installed post-System _MemoryDispatch (0xA05C) stub @ 0x%08X\n",
                            stub);
                }
                /* Clear bogus .EDisk RAM-disk size (+0x22) and restore 64 MB ram/lram (+0x08/+0x0C)
                 * in *(ExpandMem+0x5C) plus any cached copies in SysZone so About This Computer
                 * displays the real Mac OS memory footprint (~7-9 MB) instead of 3.3 GB. */
                uint32_t em = mac_mem_read32(0x02B6U);
                if (em >= 0x400U && em + 0x60U < MAC_RAM_SIZE) {
                    uint32_t gtab = mac_mem_read32(em + 0x5CU);
                    if (gtab >= 0x400U && gtab + 0x28U < MAC_RAM_SIZE) {
                        uint32_t old_ram   = mac_mem_read32(gtab + 0x08U);
                        uint32_t old_lram  = mac_mem_read32(gtab + 0x0CU);
                        uint32_t old_edisk = mac_mem_read32(gtab + 0x22U);
                        uint32_t fixed_cnt = 0;
                        if (old_lram != MAC_RAM_SIZE && old_edisk != 0U) {
                            uint32_t sysz = mac_mem_read32(0x02A6U);
                            uint32_t end  = (sysz >= 0x400U && sysz < MAC_RAM_SIZE)
                                                ? mac_mem_read32(sysz)
                                                : 0x00400000U;
                            if (end < 0x00400000U) {
                                end = 0x00400000U;
                            }
                            if (end > MAC_RAM_SIZE - 4U) {
                                end = MAC_RAM_SIZE - 4U;
                            }
                            for (uint32_t a = 0x00002000U; a < end; a += 2U) {
                                uint32_t v = mac_mem_read32(a);
                                if (v == old_lram) {
                                    mac_mem_write32(a, MAC_RAM_SIZE);
                                    fixed_cnt++;
                                } else if (v == old_edisk) {
                                    mac_mem_write32(a, 0U);
                                    fixed_cnt++;
                                }
                            }
                        }
                        mac_mem_write32(gtab + 0x08U, MAC_RAM_SIZE);
                        mac_mem_write32(gtab + 0x0CU, MAC_RAM_SIZE);
                        mac_mem_write32(gtab + 0x22U, 0U);
                        kprintf("  [PATCH-LM] Fixed .EDisk/lram @ 0x%08X (ram=0x%08X lram=0x%08X->0x%08X edisk=0x%08X->0, %u cached copies patched)\n",
                                gtab, old_ram, old_lram, MAC_RAM_SIZE, old_edisk, fixed_cnt);
                    }
                }
                /* Refresh Time ($020C) from live CMOS RTC so Finder sees the real date/time */
                mac_mem_write32(MAC_LM_TIME, (uint32_t)((int32_t)rtc_get_mac_time() + g_rtc_offset));
                /* Register our Sound Manager 3.x 'sdev' Built-in Sound Output Component */
                audio_driver_request_sdev_register();
                /* Ensure .ENET DCE is bound in the post-StartInit Unit Table if RTL8139 is present */
                ether_driver_ensure_installed();
            }
        }
    } else if (op == 0xA8A1U) {
        /* Diagnostic: catch _FrameRect when qd.thePort is NULL or grafProcs looks corrupt */
        static uint32_t s_framerect_bad = 0;
        uint32_t a5 = m68k_get_reg(NULL, M68K_REG_A5);
        uint32_t qd_ptr = (a5 < MAC_RAM_SIZE) ? mac_mem_read32(a5) : 0U;
        uint32_t the_port = (qd_ptr < MAC_RAM_SIZE) ? mac_mem_read32(qd_ptr) : 0U;
        uint32_t gprocs = (the_port < MAC_RAM_SIZE) ? mac_mem_read32(the_port + 0x68U) : 0U;
        if ((the_port == 0U || gprocs == 0x40809B40U) && s_framerect_bad < 4U) {
            s_framerect_bad++;
            kprintf("  [FRAMERECT-BUG] PC=0x%08X A5=0x%08X *(A5)=0x%08X thePort=0x%08X grafProcs=0x%08X\n",
                    pc, a5, qd_ptr, the_port, gprocs);
            mac_traps_dump_diagnostics("_FrameRect with NULL/corrupt thePort");
        }
    } else if (op == 0xA9FF) {
        mac_traps_dump_diagnostics("_SysError (0xA9FF) invoked");
    } else if (op == 0xA885 && pc == 0x40802940U) {
        /* Log System Error / DSAT alert dialog text drawn on screen */
        uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
        uint16_t count = mac_mem_read16(sp + 0U);
        uint16_t first = mac_mem_read16(sp + 2U);
        uint32_t buf   = mac_mem_read32(sp + 4U);
        char msg[96];
        uint32_t n = (count < 95U) ? count : 95U;
        for (uint32_t i = 0; i < n; i++) {
            uint8_t c = mac_mem_read8(buf + first + i);
            msg[i] = (c >= 0x20U && c < 0x7FU) ? (char)c : ' ';
        }
        msg[n] = '\0';
        kprintf("  [DSAT-TEXT] \"%s\"\n", msg);
        uint32_t sysz = mac_mem_read32(0x02A6U);
        uint32_t bklim = (sysz > 0U && sysz < MAC_RAM_SIZE) ? mac_mem_read32(sysz) : 0U;
        kprintf("  [MEM-ZONES] MemTop=0x%08X BufPtr=0x%08X PhysTop=0x%08X SysZone=0x%08X(bkLim=0x%08X) ApplZone=0x%08X ApplLimit=0x%08X\n",
                mac_mem_read32(0x0108U), mac_mem_read32(0x010CU),
                mac_mem_read32(0x1EF8U), sysz, bklim,
                mac_mem_read32(0x02AAU), mac_mem_read32(0x0130U));
    }

    /*
     * Selective paravirtualized overrides only:
     * Let all other 0xAxxx traps dispatch natively through 68k Vector 10 (0x0028)
     * into the genuine Quadra 650 ROM Trap Dispatcher!
     */
    switch (op) {
        case 0xA000:
        case 0xA200:
        case 0xA400:
        case 0xA600: { /* _Open (all flag variants): log & decline absent LocalTalk/ENET drivers */
            uint32_t name_ptr = (a0 >= 0x400U && a0 + 22U < MAC_RAM_SIZE)
                                    ? mac_mem_read32(a0 + 18U)
                                    : 0U;
            if (name_ptr >= 0x400U && name_ptr + 32U < MAC_RAM_SIZE) {
                uint8_t len = mac_mem_read8(name_ptr);
                if (len >= 2U && len <= 31U && mac_mem_read8(name_ptr + 1U) == '.') {
                    char drv[32];
                    for (uint8_t i = 0; i < len; i++) {
                        drv[i] = (char)mac_mem_read8(name_ptr + 1U + i);
                    }
                    drv[len] = '\0';
                    if (strcmp(drv, ".ENET") == 0 && rtl8139_is_present()) {
                        ether_driver_ensure_installed();
                        return 0; /* Allow native _Open to open our paravirt .ENET DCE */
                    }
                    if (!rtl8139_is_present() && (
                        strcmp(drv, ".MPP") == 0 ||
                        strcmp(drv, ".XPP") == 0 ||
                        strcmp(drv, ".ATP") == 0 ||
                        strcmp(drv, ".LTalk") == 0 ||
                        strcmp(drv, ".ENET") == 0 ||
                        strcmp(drv, ".Infra") == 0 ||
                        strcmp(drv, ".AppleTalk") == 0)) {
                        kprintf("  [NET] Declining _Open(0x%04X, \"%s\") -> portNotCf (-98)\n",
                                (uint32_t)op, drv);
                        mac_mem_write16(a0 + 16U, (uint16_t)(int16_t)-98);
                        m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)-98);
                        return 1;
                    }
                    if (rtl8139_is_present() && (
                        strcmp(drv, ".LTalk") == 0 ||
                        strcmp(drv, ".Infra") == 0)) {
                        kprintf("  [NET] Declining _Open(0x%04X, \"%s\") -> portNotCf (-98)\n",
                                (uint32_t)op, drv);
                        mac_mem_write16(a0 + 16U, (uint16_t)(int16_t)-98);
                        m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)-98);
                        return 1;
                    }
                }
            }
            return 0;
        }

        case 0xA039: { /* _ReadDateTime: A0 = &secs (uint32_t), also updates Time ($020C) */
            uint32_t now = (uint32_t)((int32_t)rtc_get_mac_time() + g_rtc_offset);
            mac_mem_write32(MAC_LM_TIME, now);
            if (a0 >= 0x100U && a0 + 4U <= MAC_RAM_SIZE) {
                mac_mem_write32(a0, now);
            }
            m68k_set_reg(M68K_REG_D0, 0U); /* noErr */
            return 1;
        }

        case 0xA03A: { /* _SetDateTime: D0 = new Mac epoch seconds */
            uint32_t raw = rtc_get_mac_time();
            g_rtc_offset = (int32_t)(d0 - raw);
            mac_mem_write32(MAC_LM_TIME, d0);
            m68k_set_reg(M68K_REG_D0, 0U); /* noErr */
            return 1;
        }

        case 0xA051: { /* _ReadXPRam: D0 = (count << 16) | offset, A0 = dst */
            xpram_ensure_init();
            uint32_t count  = (d0 >> 16) & 0xFFFFU;
            uint32_t offset = d0 & 0xFFFFU;
            for (uint32_t i = 0; i < count; i++) {
                mac_mem_write8(a0 + i, g_xpram[(offset + i) & 0xFFU]);
            }
            m68k_set_reg(M68K_REG_D0, 0U);
            return 1;
        }

        case 0xA052: { /* _WriteXPRam: D0 = (count << 16) | offset, A0 = src */
            xpram_ensure_init();
            uint32_t count  = (d0 >> 16) & 0xFFFFU;
            uint32_t offset = d0 & 0xFFFFU;
            for (uint32_t i = 0; i < count; i++) {
                g_xpram[(offset + i) & 0xFFU] = mac_mem_read8(a0 + i);
            }
            /* Always preserve 32-bit addressing & 32-bit Memory Manager flags */
            g_xpram[0x8A] |= 0x05U;
            m68k_set_reg(M68K_REG_D0, 0U);
            return 1;
        }

        case 0xA055: /* _StripAddress: pure 32-bit mode -> preserve 32-bit ROM/IO/NuBus; strip 24-bit tag if ever set */
            if ((d0 & 0x80000000U) && (d0 < 0xF0000000U)) {
                m68k_set_reg(M68K_REG_D0, d0 & 0x00FFFFFFU);
            }
            return 1;

        case 0xA058: /* _InsTime */
            time_mgr_ins_time(a0, false);
            m68k_set_reg(M68K_REG_D0, 0U);
            return 1;

        case 0xA458: /* _InsXTime */
            time_mgr_ins_time(a0, true);
            m68k_set_reg(M68K_REG_D0, 0U);
            return 1;

        case 0xA059: /* _RmvTime */
            time_mgr_rmv_time(a0);
            m68k_set_reg(M68K_REG_D0, 0U);
            return 1;

        case 0xA05A: /* _PrimeTime */
            time_mgr_prime_time(a0, (int32_t)d0);
            m68k_set_reg(M68K_REG_D0, 0U);
            return 1;

        case 0xA05D: /* _SwapMMUMode: always 32-bit clean (note: 0xA05E is _NMInstall, NOT _GetMMUMode!) */
            mac_mem_write8(0x0CB0U, 1U); /* MMUFlags */
            mac_mem_write8(0x0CB2U, 1U); /* MMU32Bit (do NOT touch 0x0CB3 BoxFlag!) */
            m68k_set_reg(M68K_REG_D0, 1U);
            return 1;

        case 0xA07B: /* _ADBReInit: paravirtualized PS/2 bridge is already active */
            m68k_set_reg(M68K_REG_D0, 0U);
            return 1;

        case 0xA07C: { /* _ADBOp: D0 = cmd, A0 = ADBOpBlock { buffer, compProc, dataPtr } */
            uint32_t buf       = mac_mem_read32(a0 + 0U);
            uint32_t comp_proc = mac_mem_read32(a0 + 4U);
            uint32_t data_ptr  = mac_mem_read32(a0 + 8U);
            if (buf != 0U && buf < MAC_RAM_SIZE) {
                /* Report 0-byte reply so completion routine marks operation complete */
                mac_mem_write8(buf, 0U);
            }
            if (comp_proc != 0U) {
                /* Tiny register-preserving 68k trampoline in PV area to invoke compProc(A0=buf, A2=dataPtr, D0=cmd) */
                const uint32_t tramp = MAC_PV_AREA_BASE + 0x0140U;
                mac_mem_write16(tramp + 0U,  0x4E91U); /* jsr (A1) */
                mac_mem_write16(tramp + 2U,  0x4CDFU); /* movem.l (SP)+, D1-D7/A0-A6 */
                mac_mem_write16(tramp + 4U,  0x7FFEU);
                mac_mem_write16(tramp + 6U,  0x7000U); /* moveq #0, D0 (noErr) */
                mac_mem_write16(tramp + 8U,  0x4E75U); /* rts */

                uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
                /* Push return PC (instruction after _ADBOp) */
                sp -= 4U;
                mac_mem_write32(sp, m68k_get_reg(NULL, M68K_REG_PC));
                /* Push caller's D1-D7/A0-A6 matching `movem.l (SP)+, D1-D7/A0-A6` (0x7FFE: D1..D7, A0..A6) */
                static const m68k_register_t save_regs[14] = {
                    M68K_REG_A6, M68K_REG_A5, M68K_REG_A4, M68K_REG_A3,
                    M68K_REG_A2, M68K_REG_A1, M68K_REG_A0,
                    M68K_REG_D7, M68K_REG_D6, M68K_REG_D5, M68K_REG_D4,
                    M68K_REG_D3, M68K_REG_D2, M68K_REG_D1
                };
                for (uint32_t i = 0; i < 14U; i++) {
                    sp -= 4U;
                    mac_mem_write32(sp, m68k_get_reg(NULL, save_regs[i]));
                }
                m68k_set_reg(M68K_REG_SP, sp);
                m68k_set_reg(M68K_REG_A0, buf);
                m68k_set_reg(M68K_REG_A1, comp_proc);
                m68k_set_reg(M68K_REG_A2, data_ptr);
                m68k_set_reg(M68K_REG_D0, d0 & 0xFFU);
                m68k_set_reg(M68K_REG_PC, tramp);
            } else {
                m68k_set_reg(M68K_REG_D0, 0U);
            }
            return 1;
        }

        case 0xA085: /* _PMgrOp */
        case 0xA285: /* _IdleUpdate */
        case 0xA485: /* _IdleState */
        case 0xA685: /* _SerialPower */
            m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)pmgr_dispatch(op, a0));
            return 1;

        case 0xA098:
        case 0xA198: { /* _HWPriv: cache/MMU/power control (flat emulated RAM -> clean noErr) */
            uint16_t sel = (uint16_t)(d0 & 0xFFFFU);
            if (sel == 0U || sel == 2U) {
                /* SwapInstructionCache / SwapDataCache: return previous state (1 = enabled) in A0 */
                m68k_set_reg(M68K_REG_A0, 1U);
            }
            g_cacheop_count++;
            m68k_set_reg(M68K_REG_D0, 0U); /* noErr */
            return 1;
        }

        case 0xA05C: { /* _MemoryDispatch: return noErr for Hold/Lock, unimpErr (-4) for VM queries */
            if (!g_memdisp_active) {
                return 0;
            }
            uint16_t sel = (uint16_t)(d0 & 0xFFFFU);
            if (g_memdisp_logs < 32U || sel > 4U) {
                g_memdisp_logs++;
                kprintf("  [MEMDISP] sel=0x%04X A0=0x%08X A1=0x%08X PC=0x%08X\n",
                        (uint32_t)sel, a0, m68k_get_reg(NULL, M68K_REG_A1), pc);
            }
            if (sel <= 4U || sel == 10U) {
                m68k_set_reg(M68K_REG_D0, 0U); /* HoldMemory/UnholdMemory/LockMemory/UnlockMemory -> noErr */
            } else {
                m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)(-4)); /* unimpErr */
            }
            return 1;
        }

        case 0xA1AD: { /* _Gestalt: override VM/PMgr/RAM selectors, delegate others to ROM */
            uint32_t resp = 0;
            if (d0 == 0x766D2020U || d0 == 0x706D6772U) { /* 'vm  ' or 'pmgr' */
                int16_t err = gestalt_dispatch(d0, &resp);
                m68k_set_reg(M68K_REG_A0, resp);
                m68k_set_reg(M68K_REG_D0, (uint32_t)(int32_t)err);
                return 1;
            }
            if (d0 == 0x6C72616DU || d0 == 0x72616D20U) { /* 'lram' or 'ram ' */
                /* Always report true 64 MB RAM even before post-StartInit .EDisk cleanup */
                m68k_set_reg(M68K_REG_A0, MAC_RAM_SIZE);
                m68k_set_reg(M68K_REG_D0, 0U);
                return 1;
            }
            return 0;
        }

        default:
            /* Dispatch natively via 68k Exception 10 (0x00000028) into Quadra ROM */
            return 0;
    }
}

int mac_illg_instr_callback(int opcode) {
    uint16_t op = (uint16_t)(opcode & 0xFFFF);

    /* Paravirtualized EMUL_OP (0x71xx) */
    if ((op & 0xFF00U) == 0x7100U) {
        return handle_emul_op(op);
    }

    /* Mac Toolbox / OS A-Line Trap (0xAxxx) */
    if ((op & 0xF000U) == 0xA000U) {
        return handle_aline_trap(op);
    }

    /* 68040 Cache Flush / Invalidate (CINVL/CINVP/CINVA/CPUSHL/CPUSHP/CPUSHA = 0xF4xx)
     * and 68040 MMU PFLUSH/PTEST (0xF5xx): cleanly NOP on flat 32-bit emulated RAM */
    if ((op & 0xFE00U) == 0xF400U) {
        g_cacheop_count++;
        return 1;
    }

    g_illg_count++;
    if (g_illg_count <= 2U) {
        mac_traps_dump_diagnostics("Illegal / Unhandled 68040 Instruction");
        uint32_t sp = m68k_get_reg(NULL, M68K_REG_A7);
        uint32_t a6 = m68k_get_reg(NULL, M68K_REG_A6);
        uint32_t a0 = m68k_get_reg(NULL, M68K_REG_A0);
        kprintf("  Stack @ A7=0x%08X:", sp);
        for (uint32_t i = 0; i < 8U; i++) {
            kprintf(" %08X", mac_mem_read32(sp + i * 4U));
        }
        kprintf("\n  Frame @ A6=0x%08X: link=0x%08X ret=0x%08X\n",
                a6, mac_mem_read32(a6), mac_mem_read32(a6 + 4U));
        if (a0 >= 0x10U && a0 + 0x20U < MAC_RAM_SIZE) {
            kprintf("  Bytes @ A0-16..A0+31:");
            for (uint32_t i = 0; i < 48U; i++) {
                kprintf(" %02X", (uint32_t)mac_mem_read8(a0 - 16U + i));
            }
            kprintf("\n");
        }
        uint32_t ret = mac_mem_read32(a6 + 4U);
        if ((ret >= 0x40U && ret < MAC_RAM_SIZE) ||
            (ret >= MAC_ROM_BASE + 0x40U && ret < MAC_ROM_BASE + MAC_ROM_SIZE)) {
            uint32_t dpc = (ret - 0x40U) & ~1U;
            kprintf("  Disassembly around A6-caller=0x%08X:\n", ret);
            for (uint32_t i = 0; i < 32U; i++) {
                char buf[96];
                buf[0] = '\0';
                uint32_t step = (uint32_t)m68k_disassemble(buf, dpc, M68K_CPU_TYPE_68040);
                kprintf("    %s 0x%08X: %s\n", (dpc == ret) ? "=>" : "  ", dpc, buf);
                dpc += (step >= 2U) ? step : 2U;
            }
        }
        /* Also dump A6 args +8..+24 and A6 locals -32..-4 */
        kprintf("  A6 args(+8..+24):");
        for (uint32_t i = 2U; i < 8U; i++) {
            kprintf(" %08X", mac_mem_read32(a6 + i * 4U));
        }
        kprintf("\n  A6 locals(-24..-4):");
        for (int32_t o = -24; o < 0; o += 4) {
            kprintf(" %08X", mac_mem_read32((uint32_t)((int32_t)a6 + o)));
        }
        kprintf("\n");
    }
    return 0;
}

int mac_int_ack_callback(int int_level) {
    (void)int_level;
    /* Deassert IRQ line on acknowledge so each 60.15 Hz VBL fires once */
    m68k_set_irq(0);
    return M68K_INT_ACK_AUTOVECTOR;
}

void mac_reset_instr_callback(void) {
    uint32_t pc = m68k_get_reg(NULL, M68K_REG_PPC);
    kprintf("  [CPU] RESET instruction executed @ PC=0x%08X\n", pc);
}

uint32_t mac_traps_get_aline_count(void) {
    return g_aline_count;
}

uint32_t mac_traps_get_emulop_count(void) {
    return g_emulop_count;
}

uint32_t mac_traps_get_illg_count(void) {
    return g_illg_count;
}

uint32_t mac_traps_get_cacheop_count(void) {
    return g_cacheop_count;
}

void mac_traps_reset_stats(void) {
    g_aline_count    = 0;
    g_aline_ring_pos = 0;
    g_emulop_count   = 0;
    g_illg_count     = 0;
    g_cacheop_count  = 0;
    g_last_blink_vbl = 0;
    g_blink_phase    = true;
}
