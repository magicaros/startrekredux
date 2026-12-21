#include "mac/rom_patches.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cpu/musashi/m68k.h"
#include "drivers/rtc.h"
#include "drivers/serial.h"
#include "libc/string.h"
#include "mac/adb_bridge.h"
#include "mac/audio_driver.h"
#include "mac/disk_driver.h"
#include "mac/ether_driver.h"
#include "mac/memory.h"
#include "mac/nubus_video.h"
#include "mac/time_mgr.h"
#include "mac/traps.h"
#include "mac/via_timer.h"
#include "mac/video_driver.h"

#define ROM_PAT_WILD 0xFFFFU

static quadra_rom_info_t g_rom_info;
static uint32_t g_boot_globs_addr = MAC_PV_AREA_BASE + 0x1000U;
static uint32_t g_startinit_entry = MAC_ROM_BASE + 0x0000FEU;

static inline uint16_t rom_read_be16(const uint8_t *rom, uint32_t off) {
    uint16_t raw;
    memcpy(&raw, rom + off, sizeof(raw));
    return __builtin_bswap16(raw);
}

static inline uint32_t rom_read_be32(const uint8_t *rom, uint32_t off) {
    uint32_t raw;
    memcpy(&raw, rom + off, sizeof(raw));
    return __builtin_bswap32(raw);
}

static inline void rom_write_be16(uint8_t *rom, uint32_t off, uint16_t val) {
    uint16_t be = __builtin_bswap16(val);
    memcpy(rom + off, &be, sizeof(be));
}

static inline void rom_write_be32(uint8_t *rom, uint32_t off, uint32_t val) {
    uint32_t be = __builtin_bswap32(val);
    memcpy(rom + off, &be, sizeof(be));
}

/*
 * Pattern-based 68k word matcher (Basilisk II / ShapeShifter style).
 * `mask[i] == 0` treats word `i` as a wildcard; `mask[i] == 0xFFFF` requires exact match.
 */
static int32_t rom_find_pattern(const uint8_t *rom,
                                uint32_t rom_size,
                                uint32_t start_off,
                                uint32_t end_off,
                                const uint16_t *pat,
                                const uint16_t *mask,
                                uint32_t word_count) {
    if (end_off > rom_size) {
        end_off = rom_size;
    }
    uint32_t pat_bytes = word_count * 2U;
    if (start_off + pat_bytes > end_off) {
        return -1;
    }

    for (uint32_t off = start_off & ~1U; off + pat_bytes <= end_off; off += 2U) {
        bool match = true;
        for (uint32_t i = 0; i < word_count; i++) {
            uint16_t w = rom_read_be16(rom, off + i * 2U);
            uint16_t m = mask ? mask[i] : 0xFFFFU;
            if ((w & m) != (pat[i] & m)) {
                match = false;
                break;
            }
        }
        if (match) {
            return (int32_t)off;
        }
    }
    return -1;
}

static const char *identify_quadra_rom(uint32_t checksum, uint16_t version, uint16_t subver) {
    switch (checksum) {
        case 0x3DC27823U: return "Quadra 650 / Centris 650 / Quadra 800 (1 MB)";
        case 0xF1A6F343U: return "Quadra 650 / Quadra 610 / Quadra 800 (1 MB, Rev 2)";
        case 0xFF7439EEU: return "Quadra 605 / LC 475 / Performa 475 (1 MB)";
        case 0x06684214U: return "Quadra 630 / LC 580 / Performa 630 (1 MB)";
        case 0x420DBFF3U: return "Quadra 700 / Quadra 900 (1 MB)";
        case 0x3F14585BU: return "Quadra 950 (1 MB)";
        case 0x064DC91DU: return "LC III / Performa 450 (1 MB)";
        default:
            break;
    }
    if (version == 0x067CU) {
        if (subver == 0x17F2U) {
            return "Quadra 68040 32-bit Clean ROM (067C/17F2)";
        }
        return "Macintosh 32-bit Clean 1 MB ROM (067C)";
    }
    return "Unknown 68k Macintosh ROM";
}

bool rom_patches_apply(void) {
    uint8_t *rom = mac_mem_rom_ptr();
    uint32_t rom_size = mac_mem_rom_size();
    if (!rom || rom_size < 0x10000U) {
        kprintf("[ROM ERROR] Writable ROM buffer not initialized.\n");
        return false;
    }

    memset(&g_rom_info, 0, sizeof(g_rom_info));
    g_rom_info.checksum    = rom_read_be32(rom, 0x00U);
    g_rom_info.reset_entry = rom_read_be32(rom, 0x04U);
    g_rom_info.version     = rom_read_be16(rom, 0x08U);
    g_rom_info.sub_version = rom_read_be16(rom, 0x12U);
    g_rom_info.model_name  = identify_quadra_rom(g_rom_info.checksum,
                                                 g_rom_info.version,
                                                 g_rom_info.sub_version);

    kprintf("\n--- Quadra ROM Inspection & Pattern Patcher ---\n");
    kprintf("  ROM Checksum:  0x%08X\n", g_rom_info.checksum);
    kprintf("  Reset Entry:   0x%08X\n", g_rom_info.reset_entry);
    kprintf("  ROM Version:   0x%04X (Sub-version @ +0x12: 0x%04X)\n",
            g_rom_info.version, g_rom_info.sub_version);
    kprintf("  ROM Variant:   %s\n", g_rom_info.model_name);

    /*
     * 1. Locate post-RAM-test / low-memory global initialization sequence:
     *    move.b D7, CPUFlag.w  (11C7 012F)
     *    swap   D7             (4847)
     *    move.b D7, MMU32Bit.w (11C7 0CB3)
     *    move.l A6, MemTop.w   (21CE 0108)
     *    move.l A5, BufPtr.w   (21CD 010C)
     */
    static const uint16_t pat_memtop[] = {
        0x11C7, 0x012F, 0x4847, 0x11C7, 0x0CB3, 0x21CE, 0x0108
    };
    int32_t off_memtop = rom_find_pattern(rom, rom_size, 0x000080U, 0x004000U,
                                          pat_memtop, NULL, 7U);
    if (off_memtop >= 0) {
        g_rom_info.post_boot_offset = (uint32_t)off_memtop;
        kprintf("  [PATCH] Found MemTop/BufPtr/CPUFlag init @ ROM+0x%06X\n",
                (uint32_t)off_memtop);
    }

    /*
     * 2. Locate _InitGraf (0xA86E) QuickDraw startup sequence:
     *    pea    -4(A5)   (486D FFFC)
     *    _InitGraf       (A86E)
     */
    static const uint16_t pat_initgraf[] = { 0x486D, 0xFFFC, 0xA86E };
    int32_t off_initgraf = rom_find_pattern(rom, rom_size, 0x000100U, 0x010000U,
                                            pat_initgraf, NULL, 3U);
    if (off_initgraf >= 0) {
        g_rom_info.initgraf_offset = (uint32_t)off_initgraf;
        kprintf("  [PATCH] Found QuickDraw _InitGraf startup @ ROM+0x%06X\n",
                (uint32_t)off_initgraf);
    }

    /*
     * 3. Patch 1: ROM Checksum & StartTest1 (SIMM/hardware probe) Bypass
     *    Match StartInit reset/StartTest1 sequence:
     *      reset            (4E70)
     *      lea (6,PC), A6   (4DFA 0006)
     *      jmp (xxxx,PC)    (4EFA xxxx)
     *    Replace the StartTest1 jump with EMUL_OP_PATCH_BOOT (0x7100) + NOPs.
     *    This skips the ROM checksum test (preventing Sad Mac 0F0003), skips
     *    physical SIMM bank probing, disables overlay, and populates 32 MB RAM globals.
     */
    static const uint16_t pat_starttest[] = { 0x4E70, 0x4DFA, 0x0006, 0x4EFA, 0x0000 };
    static const uint16_t msk_starttest[] = { 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x0000 };
    int32_t off_starttest = rom_find_pattern(rom, rom_size, 0x000040U, 0x000400U,
                                             pat_starttest, msk_starttest, 5U);
    if (off_starttest >= 0) {
        /* Keep `reset` (4E70), patch `lea+jmp StartTest1` with EMUL_OP_PATCH_BOOT */
        rom_write_be16(rom, (uint32_t)off_starttest + 2U, EMUL_OP_PATCH_BOOT);
        rom_write_be16(rom, (uint32_t)off_starttest + 4U, 0x4E71U); /* NOP */
        rom_write_be16(rom, (uint32_t)off_starttest + 6U, 0x4E71U); /* NOP */
        rom_write_be16(rom, (uint32_t)off_starttest + 8U, 0x4E71U); /* NOP */
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] ROM Checksum & StartTest1 bypass installed @ ROM+0x%06X\n",
                (uint32_t)off_starttest + 2U);
    } else {
        kprintf("  [WARN]  StartTest1 pattern not found; fallback boot patch skipped.\n");
    }

    /*
     * 3b. Bypass StartInit physical RAM-bank walker & 68040 MMU table builder
     *     immediately preceding `movea.l -20(A4), A6; movea.l A4, A5` (2C6C FFEC 2A4C):
     *     NOP the two `bsr.w` calls (`6100 xxxx 6100 xxxx`) right before it.
     */
    static const uint16_t pat_bootglobs[] = { 0x6100, 0x0000, 0x6100, 0x0000, 0x2C6C, 0xFFEC, 0x2A4C };
    static const uint16_t msk_bootglobs[] = { 0xFFFF, 0x0000, 0xFFFF, 0x0000, 0xFFFF, 0xFFFF, 0xFFFF };
    int32_t off_bg = rom_find_pattern(rom, rom_size, 0x000080U, 0x000400U,
                                      pat_bootglobs, msk_bootglobs, 7U);
    if (off_bg >= 0) {
        rom_write_be16(rom, (uint32_t)off_bg + 0U, 0x4E71U);
        rom_write_be16(rom, (uint32_t)off_bg + 2U, 0x4E71U);
        rom_write_be16(rom, (uint32_t)off_bg + 4U, 0x4E71U);
        rom_write_be16(rom, (uint32_t)off_bg + 6U, 0x4E71U);
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] StartInit RAM-bank & MMU table calls bypassed @ ROM+0x%06X\n",
                (uint32_t)off_bg);
    }

    /*
     * 3c. Bypass ASC Startup Chime multi-second spin-wait loop (`tst.b (A5); dbra D4, -4`)
     *     since Star Trek Redux plays the Quadra startup chime natively via SB16/AC'97.
     */
    static const uint16_t pat_asc_wait[] = { 0x3800, 0x4A15, 0x51CC, 0xFFFC };
    int32_t off_asc = rom_find_pattern(rom, rom_size, 0x004000U, 0x010000U,
                                       pat_asc_wait, NULL, 4U);
    if (off_asc >= 0) {
        rom_write_be16(rom, (uint32_t)off_asc + 4U, 0x4E71U); /* NOP */
        rom_write_be16(rom, (uint32_t)off_asc + 6U, 0x4E71U); /* NOP */
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] ASC startup chime spin-wait bypassed @ ROM+0x%06X\n",
                (uint32_t)off_asc + 4U);
    }

    /*
     * 3d. Bypass ADB transceiver busy-wait loop (`btst #5, $015D(A3); bne.s -8; rts`)
     *     since PS/2 keyboard/mouse bridge handles ADB input paravirtualized.
     */
    static const uint16_t pat_adb_wait[] = { 0x082B, 0x0005, 0x015D, 0x66F8, 0x4E75 };
    int32_t off_adbw = rom_find_pattern(rom, rom_size, 0x008000U, 0x020000U,
                                        pat_adb_wait, NULL, 5U);
    if (off_adbw >= 0) {
        rom_write_be16(rom, (uint32_t)off_adbw + 6U, 0x4E71U); /* NOP out bne.s */
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] ADB transceiver busy-wait bypassed @ ROM+0x%06X\n",
                (uint32_t)off_adbw + 6U);
    }

    /*
     * 3e. Bypass NCR53C96 SCSI bus arbitration timeout loop (`btst #6, $10(A3); dbne D1; dbne D5`)
     *     so StartBoot skips absent SCSI IDs 6..0 in microseconds and boots .EDisk immediately.
     */
    static const uint16_t pat_scsi_wait[] = { 0x082B, 0x0006, 0x0010, 0x56C9, 0xFFF8, 0x56CD, 0xFFF4 };
    int32_t off_scsiw = rom_find_pattern(rom, rom_size, 0x006000U, 0x010000U,
                                         pat_scsi_wait, NULL, 7U);
    if (off_scsiw >= 0) {
        rom_write_be16(rom, (uint32_t)off_scsiw + 6U,  0x4E71U);
        rom_write_be16(rom, (uint32_t)off_scsiw + 8U,  0x4E71U);
        rom_write_be16(rom, (uint32_t)off_scsiw + 10U, 0x4E71U);
        rom_write_be16(rom, (uint32_t)off_scsiw + 12U, 0x4E71U);
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] SCSI arbitration timeout loop bypassed @ ROM+0x%06X\n",
                (uint32_t)off_scsiw + 6U);
    }

    /*
     * 3f. Skip StartBoot's 20-second SCSI spin-up retry wait (`cmp.l Ticks.w, D5; bcs.s +14`)
     *     by converting `bcs.s` (650E) -> `bra.s` (600E) so StartBoot immediately boots .EDisk!
     */
    static const uint16_t pat_scsi_spinup[] = { 0xBAB8, 0x016A, 0x650E, 0x700F, 0xD0B8, 0x016A };
    int32_t off_spin = rom_find_pattern(rom, rom_size, 0x001000U, 0x004000U,
                                        pat_scsi_spinup, NULL, 6U);
    if (off_spin >= 0) {
        rom_write_be16(rom, (uint32_t)off_spin + 4U, 0x600EU); /* bra.s +14 */
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] StartBoot 20s SCSI spin-up retry bypassed @ ROM+0x%06X\n",
                (uint32_t)off_spin + 4U);
    }

    /*
     * 3g. Expand initial StartInit SysZone limitPtr (0x00002000..0x00003800 -> 0x00020000)
     *     so 32-bpp QuickDraw InitGDevice/InitCrsr (3x 1 KB cursor buffers) never hits
     *     dsMemFullErr (SysError 25) before StartBoot expands the system heap.
     */
    static const uint16_t pat_syszone[] = { 0x0000, 0x2000, 0x0000, 0x3800, 0x0040 };
    int32_t off_sz = rom_find_pattern(rom, rom_size, 0x000400U, 0x000800U,
                                      pat_syszone, NULL, 5U);
    if (off_sz >= 0) {
        rom_write_be32(rom, (uint32_t)off_sz + 4U, 0x00080000U); /* 504 KB initial SysZone (below 0x00400E6C) */
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] Initial SysZone expanded to 0x00002000-0x00080000 @ ROM+0x%06X\n",
                (uint32_t)off_sz + 4U);
    }

    /*
     * 3h. Guard ROM jFlushCache ($0700 @ ROM+0x014146):
     *     Mac OS 8.1's HFS+ installer calls `jsr ([$700])` after setting $0377=0xFF
     *     without reloading A1=$0380. Patch `cmpa.l $0380.w, A1; bne.s +$3A`
     *     (B3F8 0380 663A) -> `movea.l $0380.w, A1; nop` (2278 0380 4E71) so
     *     jFlushCache always walks the genuine HFS CacheQueue at $0380.
     */
    static const uint16_t pat_flushcache[] = { 0xB3F8, 0x0380, 0x663A, 0x4A38, 0x0377 };
    int32_t off_fc = rom_find_pattern(rom, rom_size, 0x010000U, 0x020000U,
                                      pat_flushcache, NULL, 5U);
    if (off_fc >= 0) {
        rom_write_be16(rom, (uint32_t)off_fc + 0U, 0x2278U); /* movea.l $0380.w, A1 */
        rom_write_be16(rom, (uint32_t)off_fc + 4U, 0x4E71U); /* nop */
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] ROM jFlushCache A1=$0380 guard installed @ ROM+0x%06X\n",
                (uint32_t)off_fc);
    }

    /*
     * 3i. Guard ROM jGetBlock ($0704 @ ROM+0x014230):
     *     Mac OS 8.1 HFS+ calls `jGetBlock` without A1=$0380 when Disk Cache
     *     hasn't replaced $0704. Redirect `move.b D1, D3; movea.l A1, A3`
     *     (1601 2649) through a tiny 68k helper in ROM padding that loads
     *     A3 = $0380.w (CacheQueue) if A1 is outside the cache queue.
     */
    static const uint16_t pat_getblock[] = { 0x48E6, 0x7F7C, 0x1601, 0x2649, 0x3200, 0x6D00 };
    int32_t off_gb = rom_find_pattern(rom, rom_size, 0x014000U, 0x015000U,
                                      pat_getblock, NULL, 6U);
    if (off_gb >= 0) {
        /* Place 10-byte helper in zero-filled ROM padding near 0x0E7680 */
        const uint32_t helper_off = 0x0E7680U;
        uint32_t patch_off = (uint32_t)off_gb + 4U; /* at `1601 2649` */
        uint32_t ret_addr  = MAC_ROM_BASE + patch_off + 6U; /* after `3200` (6 bytes replaced) */
        rom_write_be16(rom, helper_off + 0U,  0x1601U); /* move.b D1, D3 */
        rom_write_be16(rom, helper_off + 2U,  0x2678U); /* movea.l $0380.w, A3 */
        rom_write_be16(rom, helper_off + 4U,  0x0380U);
        rom_write_be16(rom, helper_off + 6U,  0x3200U); /* move.w D0, D1 */
        rom_write_be16(rom, helper_off + 8U,  0x4EF9U); /* jmp ret_addr.l */
        rom_write_be32(rom, helper_off + 10U, ret_addr);

        rom_write_be16(rom, patch_off + 0U, 0x4EF9U);   /* jmp (MAC_ROM_BASE + helper_off).l */
        rom_write_be32(rom, patch_off + 2U, MAC_ROM_BASE + helper_off);
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] ROM jGetBlock A3=$0380 guard installed @ ROM+0x%06X\n",
                patch_off);
    }

    /* Place read-only 68k helpers in unused Quadra ROM padding (ROM+0x0E76A0..0x0E76B2):
     *   0x0E76A0: _MemoryDispatch fallback (`moveq #-4, D0 (unimpErr); rts`)
     *   0x0E76A8: _PostEvent trampoline (`_PostEvent; rts`)
     *   0x0E76B0: immutable callback return sentinel (`bra.s *`) */
    rom_write_be16(rom, 0x0E76A0U, 0x70FCU); /* moveq #-4, D0 (unimpErr) */
    rom_write_be16(rom, 0x0E76A2U, 0x4E75U); /* rts */
    rom_write_be16(rom, 0x0E76A8U, 0xA02FU); /* _PostEvent */
    rom_write_be16(rom, 0x0E76AAU, 0x4E75U); /* rts */
    rom_write_be16(rom, 0x0E76B0U, 0x60FEU); /* bra.s * */

    /* Place Sound Manager 3.x 'sdev' Component trampolines in unused zero-padding
     * at ROM+0x0CA200..0x0CA29A (1992-byte zero block safely outside DeclROM CRC):
     *   0x0CA200: 'sdev' ComponentRoutineUPP (EMUL_OP_AUDIO_COMP + optional _PtrToHand)
     *   0x0CA240: RegisterComponent trampoline (called once post-_Launch)
     *   0x0CA280: SoundComponentGetSourceData pull trampoline (called on VBL) */
    rom_write_be16(rom, 0x0CA200U, EMUL_OP_AUDIO_COMP);
    rom_write_be16(rom, 0x0CA202U, 0x4A81U); /* tst.l d1 */
    rom_write_be16(rom, 0x0CA204U, 0x670EU); /* beq.s +14 -> 0x0CA214 */
    rom_write_be16(rom, 0x0CA206U, 0x2F09U); /* move.l a1, -(sp) */
    rom_write_be16(rom, 0x0CA208U, 0x2001U); /* move.l d1, d0 */
    rom_write_be16(rom, 0x0CA20AU, 0xA9E3U); /* _PtrToHand */
    rom_write_be16(rom, 0x0CA20CU, 0x225FU); /* move.l (sp)+, a1 */
    rom_write_be16(rom, 0x0CA20EU, 0x2348U); /* move.l a0, 2(a1) */
    rom_write_be16(rom, 0x0CA210U, 0x0002U);
    rom_write_be16(rom, 0x0CA212U, 0x7000U); /* moveq #0, d0 */
    rom_write_be16(rom, 0x0CA214U, 0x205FU); /* move.l (sp)+, a0 */
    rom_write_be16(rom, 0x0CA216U, 0x508FU); /* addq.l #8, sp */
    rom_write_be16(rom, 0x0CA218U, 0x2E80U); /* move.l d0, (sp) */
    rom_write_be16(rom, 0x0CA21AU, 0x4ED0U); /* jmp (a0) */

    rom_write_be16(rom, 0x0CA240U, 0x2F09U); /* move.l a1, -(sp)         ; save cd ptr */
    rom_write_be16(rom, 0x0CA242U, 0xA9E3U); /* _PtrToHand (A0=name, D0=9 -> A0=nameHdl) */
    rom_write_be16(rom, 0x0CA244U, 0x225FU); /* move.l (sp)+, a1         ; restore cd ptr */
    rom_write_be16(rom, 0x0CA246U, 0x598FU); /* subq.l #4, sp            ; Component return slot */
    rom_write_be16(rom, 0x0CA248U, 0x2F09U); /* move.l a1, -(sp)         ; ComponentDescription *cd */
    rom_write_be16(rom, 0x0CA24AU, 0x2F3CU); /* move.l #$408CA200, -(sp) ; ComponentRoutineUPP */
    rom_write_be32(rom, 0x0CA24CU, MAC_ROM_BASE + 0x0CA200U);
    rom_write_be16(rom, 0x0CA250U, 0x3F3CU); /* move.w #1, -(sp)         ; global = 1 */
    rom_write_be16(rom, 0x0CA252U, 0x0001U);
    rom_write_be16(rom, 0x0CA254U, 0x2F08U); /* move.l a0, -(sp)         ; Handle componentName */
    rom_write_be16(rom, 0x0CA256U, 0x42A7U); /* clr.l -(sp)              ; Handle componentInfo = NULL */
    rom_write_be16(rom, 0x0CA258U, 0x42A7U); /* clr.l -(sp)              ; Handle componentIcon = NULL */
    rom_write_be16(rom, 0x0CA25AU, 0x7001U); /* moveq #1, d0             ; RegisterComponent */
    rom_write_be16(rom, 0x0CA25CU, 0xA82AU); /* _ComponentDispatch */
    rom_write_be16(rom, 0x0CA25EU, 0x201FU); /* move.l (sp)+, d0         ; d0 = Component */
    rom_write_be16(rom, 0x0CA260U, 0x23C0U); /* move.l d0, (PV_AUDIO_SDEV_COMP).l */
    rom_write_be32(rom, 0x0CA262U, MAC_PV_AREA_BASE + 0x3A80U);
    rom_write_be16(rom, 0x0CA266U, 0x4E75U); /* rts */

    rom_write_be16(rom, 0x0CA2A0U, 0x598FU); /* subq.l #4, sp (ComponentResult return slot) */
    rom_write_be16(rom, 0x0CA2A2U, 0x2F08U); /* move.l a0, -(sp) (ComponentInstance ti) */
    rom_write_be16(rom, 0x0CA2A4U, 0x2F09U); /* move.l a1, -(sp) (SoundComponentDataPtr *sourceData) */
    rom_write_be16(rom, 0x0CA2A6U, 0x2F3CU); /* move.l #$00040004, -(sp) (paramSize=4, sel=4) */
    rom_write_be32(rom, 0x0CA2A8U, 0x00040004U);
    rom_write_be16(rom, 0x0CA2ACU, 0x7000U); /* moveq #0, d0 (CallComponent) */
    rom_write_be16(rom, 0x0CA2AEU, 0xA82AU); /* _ComponentDispatch */
    rom_write_be16(rom, 0x0CA2B0U, 0x201FU); /* move.l (sp)+, d0 */
    rom_write_be16(rom, 0x0CA2B2U, 0x23C0U); /* move.l d0, (PV_AUDIO_SDATA_RES).l */
    rom_write_be32(rom, 0x0CA2B4U, MAC_PV_AREA_BASE + 0x3A88U);
    rom_write_be16(rom, 0x0CA2B8U, 0x4E75U); /* rts */

    /* 0x0CA2C0: pascal Boolean SoundParamProc(SoundParamBlockPtr *pb) trampoline
     * Input: A0 = &pb (pointer to SoundParamBlockPtr), A1 = proc address */
    rom_write_be16(rom, 0x0CA2C0U, 0x558FU); /* subq.l #2, sp (Boolean return slot) */
    rom_write_be16(rom, 0x0CA2C2U, 0x2F08U); /* move.l a0, -(sp) (SoundParamBlockPtr *pb) */
    rom_write_be16(rom, 0x0CA2C4U, 0x4E91U); /* jsr (a1) */
    rom_write_be16(rom, 0x0CA2C6U, 0x301FU); /* move.w (sp)+, d0 (Boolean result) */
    rom_write_be16(rom, 0x0CA2C8U, 0x33C0U); /* move.w d0, (PV_AUDIO_CB_RES).l */
    rom_write_be32(rom, 0x0CA2CAU, MAC_PV_AREA_BASE + 0x3A90U);
    rom_write_be16(rom, 0x0CA2CEU, 0x4E75U); /* rts */

    /* 0x0CA300..0x0CA31A: .ENET Protocol Handler & ReadPacket/ReadRest trampolines */
    rom_write_be16(rom, 0x0CA300U, EMUL_OP_ETHER_PH_PREP);
    rom_write_be16(rom, 0x0CA302U, 0x4E92U); /* jsr (a2) */
    rom_write_be16(rom, 0x0CA304U, 0x4E75U); /* rts */

    rom_write_be16(rom, 0x0CA310U, 0x6004U); /* bra.s +4 -> 0x0CA316 (ReadPacket entry) */
    rom_write_be16(rom, 0x0CA312U, EMUL_OP_ETHER_READ_REST); /* ReadRest = ReadPacket + 2 */
    rom_write_be16(rom, 0x0CA314U, 0x4E75U); /* rts */
    rom_write_be16(rom, 0x0CA316U, EMUL_OP_ETHER_READ_PKT);  /* ReadPacket body */
    rom_write_be16(rom, 0x0CA318U, 0x4E75U); /* rts */

    /*
     * 3j. Disable built-in Slot 0x09 DAFB/RBV/V8/TIM video sResources inside the
     *     Quadra ROM's internal Declaration ROM (Format Block @ rom_size - 20).
     *     Otherwise Slot Manager initializes a phantom 1152x870x8bpp DAFB MainDevice
     *     alongside our Slot 0x0E 800x600x32bpp VESA card, causing dual-monitor
     *     stride/depth corruption on boot, splash dialog, and Finder menu bar.
     */
    if (rom_size >= 0x20000U) {
        uint32_t fh = rom_size - 20U;
        if (rom_read_be32(rom, fh + 14U) == 0x5A932BC7U) {
            int32_t dir_rel = (int32_t)(rom_read_be32(rom, fh + 0U) & 0x00FFFFFFU);
            if (dir_rel & 0x00800000) {
                dir_rel -= 0x01000000;
            }
            uint32_t dir_off  = (uint32_t)((int32_t)fh + dir_rel);
            uint32_t decl_len = rom_read_be32(rom, fh + 4U);
            if (dir_off < rom_size - 20U && decl_len <= rom_size) {
                uint32_t read_off  = dir_off;
                uint32_t write_off = dir_off;
                uint32_t removed   = 0;
                uint32_t kept      = 0;

                while (read_off + 4U <= rom_size - 20U) {
                    uint32_t entry = rom_read_be32(rom, read_off);
                    uint8_t  sid   = (uint8_t)(entry >> 24);
                    if (sid == 0xFFU) {
                        break;
                    }
                    int32_t rel = (int32_t)(entry & 0x00FFFFFFU);
                    if (rel & 0x00800000) {
                        rel -= 0x01000000;
                    }
                    uint32_t target = (uint32_t)((int32_t)read_off + rel);

                    /* Inspect target sResource list for sRsrcType (id=1) Category == 3 (catDisplay) */
                    bool is_display = false;
                    uint32_t p = target;
                    for (uint32_t k = 0; k < 32U && p + 4U <= rom_size - 20U; k++) {
                        uint32_t sub = rom_read_be32(rom, p);
                        uint8_t  sub_id = (uint8_t)(sub >> 24);
                        if (sub_id == 0xFFU) {
                            break;
                        }
                        if (sub_id == 0x01U) {
                            int32_t srel = (int32_t)(sub & 0x00FFFFFFU);
                            if (srel & 0x00800000) {
                                srel -= 0x01000000;
                            }
                            uint32_t t_off = (uint32_t)((int32_t)p + srel);
                            if (t_off + 2U <= rom_size) {
                                uint16_t cat = rom_read_be16(rom, t_off);
                                if (cat == 0x0003U || cat == 0x0004U) {
                                    /* Strip catDisplay (built-in DAFB) and catNetwork (built-in Sonic) */
                                    is_display = true;
                                }
                            }
                            break;
                        }
                        p += 4U;
                    }

                    if (is_display) {
                        removed++;
                    } else {
                        int32_t new_rel = (int32_t)target - (int32_t)write_off;
                        uint32_t new_entry = ((uint32_t)sid << 24) | ((uint32_t)new_rel & 0x00FFFFFFU);
                        rom_write_be32(rom, write_off, new_entry);
                        write_off += 4U;
                        kept++;
                    }
                    read_off += 4U;
                }

                /* Terminate compacted sResource directory and recompute Apple NuBus CRC */
                rom_write_be32(rom, write_off, 0xFF000000U);
                uint32_t decl_start = rom_size - decl_len;
                uint32_t crc = 0;
                for (uint32_t i = decl_start; i < rom_size; i++) {
                    crc = (crc << 1) | (crc >> 31);
                    if (i < fh + 8U || i >= fh + 12U) {
                        crc += (uint32_t)rom[i];
                    }
                }
                rom_write_be32(rom, fh + 8U, crc);
                g_rom_info.patches_applied++;
                kprintf("  [PATCH] Internal DeclROM: stripped %u built-in display sResources (kept %u, new CRC=0x%08X)\n",
                        removed, kept, crc);
            }
        }
    }

    /*
     * 4. Patch 2: 68040 MMU Setup Bypass
     *    Match all `movec D0, TC` (4E7B 0003) instructions in ROM and NOP them out
     *    so the 68040 PMMU is never enabled with unmapped physical page tables.
     */
    static const uint16_t pat_movec_tc[] = { 0x4E7B, 0x0003 };
    uint32_t search_pos = 0;
    uint32_t mmu_count = 0;
    while (search_pos < rom_size) {
        int32_t hit = rom_find_pattern(rom, rom_size, search_pos, rom_size,
                                       pat_movec_tc, NULL, 2U);
        if (hit < 0) {
            break;
        }
        rom_write_be16(rom, (uint32_t)hit, 0x4E71U);      /* NOP */
        rom_write_be16(rom, (uint32_t)hit + 2U, 0x4E71U); /* NOP */
        mmu_count++;
        search_pos = (uint32_t)hit + 4U;
    }
    g_rom_info.mmu_ops_nopped = mmu_count;
    if (mmu_count > 0) {
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] 68040 MMU setup bypass: NOPped %u `movec D0, TC` instructions.\n",
                mmu_count);
    }

    /*
     * 5. Patch 3: Hardware Probe Bypasses
     *    a) NuBus / Slot Manager early hardware probe (0xA06E in boot init)
     *    b) Egret / Cuda / ADB transceiver re-init (0xA07B)
     *    c) SWIM floppy controller (.Sony) probe
     *    d) SCSI NCR53C96 bus reset (0xA815)
     *    We locate these signatures in ROM and log them; A-line traps 0xA05D,
     *    0xA06E, 0xA07B, 0xA815 are also intercepted cleanly in traps.c so
     *    neither ROM boot nor System 8.1 extensions can hang on absent silicon.
     */
    static const uint16_t pat_swapmmu[] = { 0x7000, 0xA05D };
    int32_t off_swapmmu = rom_find_pattern(rom, rom_size, 0x000080U, 0x002000U,
                                           pat_swapmmu, NULL, 2U);
    if (off_swapmmu >= 0) {
        /* Replace `moveq #0,D0; _SwapMMUMode` with `moveq #1,D0; NOP` (already 32-bit) */
        rom_write_be16(rom, (uint32_t)off_swapmmu, 0x7001U);
        rom_write_be16(rom, (uint32_t)off_swapmmu + 2U, 0x4E71U);
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] Early _SwapMMUMode bypassed (forced 32-bit) @ ROM+0x%06X\n",
                (uint32_t)off_swapmmu);
    }

    static const uint16_t pat_sony[] = { 0x052E, 0x536F, 0x6E79 }; /* "\x05.Sony" */
    int32_t off_sony = rom_find_pattern(rom, rom_size, 0x000000U, rom_size,
                                        pat_sony, NULL, 3U);
    if (off_sony >= 0) {
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] Located ROM .Sony floppy driver table @ ROM+0x%06X (SWIM bypassed)\n",
                (uint32_t)off_sony);
    }

    /*
     * 5b. Patch the Quadra ROM's built-in `.EDisk` DRVR resource so native StartInit
     *     & StartBoot invoke our paravirtualized IDE/AHCI/RAMDisk EMUL_OP handlers!
     *     Match DRVR header flags (0x4F00) + `\x06.EDisk` at +0x12.
     */
    static const uint16_t pat_edisk[] = { 0x062E, 0x4544, 0x6973, 0x6B00 }; /* "\x06.EDisk\0" */
    uint32_t ed_search = 0x010000U;
    while (ed_search < rom_size) {
        int32_t hit = rom_find_pattern(rom, rom_size, ed_search, rom_size,
                                       pat_edisk, NULL, 4U);
        if (hit < 0) {
            break;
        }
        uint32_t hdr = (uint32_t)hit - 0x12U;
        if (hdr >= 0x10000U && rom_read_be16(rom, hdr) == 0x4F00U) {
            /* Place non-overlapping paravirtualized entry trampolines at +0x80..+0x120 */
            const uint16_t off_open    = 0x0080U;
            const uint16_t off_prime   = 0x00A0U;
            const uint16_t off_control = 0x00C0U;
            const uint16_t off_status  = 0x00E0U;
            const uint16_t off_close   = 0x0100U;

            rom_write_be16(rom, hdr + 0x08U, off_open);
            rom_write_be16(rom, hdr + 0x0AU, off_prime);
            rom_write_be16(rom, hdr + 0x0CU, off_control);
            rom_write_be16(rom, hdr + 0x0EU, off_status);
            rom_write_be16(rom, hdr + 0x10U, off_close);

            /*
             * Patch each .EDisk driver entry point with EMUL_OP_DISK_* + proper completion:
             *   Open/Close: EMUL_OP; RTS
             *   Prime/Control/Status: EMUL_OP; btst #9, 6(A0) (noQueueBit); bne.s RTS;
             *                         movea.l $08FC.w, A2 (JIODone); jmp (A2); RTS
             */
            rom_write_be16(rom, hdr + off_open + 0U, EMUL_OP_DISK_OPEN);
            rom_write_be16(rom, hdr + off_open + 2U, 0x4E75U);

            const uint16_t io_entries[3] = { off_prime, off_control, off_status };
            const uint16_t io_ops[3]     = { EMUL_OP_DISK_PRIME, EMUL_OP_DISK_CONTROL, EMUL_OP_DISK_STATUS };
            for (uint32_t k = 0; k < 3U; k++) {
                uint32_t ep = hdr + io_entries[k];
                rom_write_be16(rom, ep + 0U,  io_ops[k]);
                rom_write_be16(rom, ep + 2U,  0x0828U); /* btst #9, 6(A0) */
                rom_write_be16(rom, ep + 4U,  0x0009U);
                rom_write_be16(rom, ep + 6U,  0x0006U);
                rom_write_be16(rom, ep + 8U,  0x6606U); /* bne.s +6 (to RTS) */
                rom_write_be16(rom, ep + 10U, 0x2478U); /* movea.l $08FC.w, A2 */
                rom_write_be16(rom, ep + 12U, 0x08FCU);
                rom_write_be16(rom, ep + 14U, 0x4ED2U); /* jmp (A2) */
                rom_write_be16(rom, ep + 16U, 0x4E75U); /* rts */
            }

            rom_write_be16(rom, hdr + off_close + 0U, EMUL_OP_DISK_CLOSE);
            rom_write_be16(rom, hdr + off_close + 2U, 0x4E75U);

            g_rom_info.patches_applied++;
            kprintf("  [PATCH] Patched ROM .EDisk DRVR @ ROM+0x%06X -> paravirt EMUL_OP_DISK_* (with JIODone)\n",
                    hdr);
            break;
        }
        ed_search = (uint32_t)hit + 2U;
    }

    static const uint16_t pat_slotmgr[] = { 0xA06E };
    int32_t off_slotmgr = rom_find_pattern(rom, rom_size, 0x000100U, 0x004000U,
                                           pat_slotmgr, NULL, 1U);
    if (off_slotmgr >= 0) {
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] Located NuBus/SlotMgr probe @ ROM+0x%06X (paravirt hooked)\n",
                (uint32_t)off_slotmgr);
    }

    static const uint16_t pat_scsi[] = { 0xA815 };
    int32_t off_scsi = rom_find_pattern(rom, rom_size, 0x000100U, 0x010000U,
                                        pat_scsi, NULL, 1U);
    if (off_scsi >= 0) {
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] Located SCSI dispatch probe @ ROM+0x%06X (NCR53C96 bypassed)\n",
                (uint32_t)off_scsi);
    }

    static const uint16_t pat_adb[] = { 0xA07B };
    int32_t off_adb = rom_find_pattern(rom, rom_size, 0x000000U, rom_size,
                                       pat_adb, NULL, 1U);
    if (off_adb >= 0) {
        g_rom_info.patches_applied++;
        kprintf("  [PATCH] Located ADB/Egret init @ ROM+0x%06X (PS/2 bridge hooked)\n",
                (uint32_t)off_adb);
    }

    kprintf("  ROM patching complete: %u patch groups active.\n",
            g_rom_info.patches_applied);
    return true;
}

const quadra_rom_info_t *rom_patches_get_info(void) {
    return &g_rom_info;
}

void rom_patches_install_memory_globals(void) {
    const uint32_t mem_top      = MAC_RAM_SIZE;           /* 32 MB: 0x02000000 */
    const uint32_t buf_ptr      = MAC_PV_AREA_BASE;       /* 0x01F80000 */
    const uint32_t boot_globs   = MAC_PV_AREA_BASE + 0x1000U;

    /* Populate classic Mac low-memory globals (big-endian) */
    mac_mem_write32(MAC_LM_MEM_TOP,      mem_top);
    mac_mem_write32(MAC_LM_BUF_PTR,      buf_ptr);
    mac_mem_write32(MAC_LM_PHYS_MEM_TOP, mem_top);
    mac_mem_write32(MAC_LM_ROM_BASE,     MAC_ROM_BASE);
    mac_mem_write32(MAC_LM_RAM_BASE,     MAC_RAM_BASE);
    mac_mem_write32(MAC_LM_BOOT_GLOBS,   boot_globs);
    mac_mem_write8(MAC_LM_CPU_FLAG,      0x04U); /* 68040 */
    mac_mem_write8(0x0CB0U,              0x01U); /* MMUFlags */
    mac_mem_write8(0x0CB2U,              0x01U); /* MMU32Bit = 1 (pure 32-bit Memory Manager) */
    mac_mem_write8(MAC_LM_MMU_32BIT,     0x01U);
    mac_mem_write8(0x1EFCU,              0x05U); /* PRAM 0x8A cached copy: 32-bit addressing + 32-bit SysZone */

    /*
     * Populate BootGlobs structure (Quadra 32-bit ROM format):
     *   -0x0C: RAM bank table [start=0x00000000, size=0x02000000, terminator=0xFFFFFFFF]
     *   +0x00: sgRamSize (32 MB)
     */
    mac_mem_write32(boot_globs - 16U, 0x00000000U);
    mac_mem_write32(boot_globs - 12U, mem_top);
    mac_mem_write32(boot_globs - 8U,  0xFFFFFFFFU);
    mac_mem_write32(boot_globs - 4U,  0x00000000U);
    mac_mem_write32(boot_globs + 0U,  mem_top);
    mac_mem_write32(boot_globs + 4U,  MAC_ROM_BASE);

    /* Initialize Unit Table at MAC_PV_AREA_BASE + 0x2000 (64 entries * 4 bytes) */
    const uint32_t utable_addr = MAC_PV_AREA_BASE + 0x2000U;
    mac_mem_write32(MAC_LM_UTABLE_BASE, utable_addr);
    mac_mem_write16(MAC_LM_UNIT_NTRY,   64U);

    kprintf("  [PATCH-BOOT] Low-mem globals injected: MemTop=0x%08X BufPtr=0x%08X PhysMemTop=0x%08X\n",
            mac_mem_read32(MAC_LM_MEM_TOP),
            mac_mem_read32(MAC_LM_BUF_PTR),
            mac_mem_read32(MAC_LM_PHYS_MEM_TOP));
}

/*
 * Install minimal 68040 exception vectors in low RAM (0x00000000..0x000003FF)
 * so VBL Level-1 interrupts and A-line traps execute cleanly without triple-faulting.
 */
static void install_68k_exception_vectors(void) {
    /* Place a tiny RTE stub at MAC_PV_AREA_BASE + 0x0100 */
    const uint32_t rte_stub = MAC_PV_AREA_BASE + 0x0100U;
    mac_mem_write16(rte_stub, 0x4E73U); /* RTE */

    /* Place Level-1 VBL interrupt handler stub at MAC_PV_AREA_BASE + 0x0110:
     *   EMUL_OP_VBL_IRQ (0x7102)
     *   RTE             (0x4E73)
     */
    const uint32_t vbl_stub = MAC_PV_AREA_BASE + 0x0110U;
    mac_mem_write16(vbl_stub + 0U, EMUL_OP_VBL_IRQ);
    mac_mem_write16(vbl_stub + 2U, 0x4E73U); /* RTE */

    /* Place A-Line fallback stub at MAC_PV_AREA_BASE + 0x0120:
     *   addq.l #2, 2(A7)  (54AF 0002) - skip unhandled A-line word on exception frame
     *   rte               (4E73)
     */
    const uint32_t aline_stub = MAC_PV_AREA_BASE + 0x0120U;
    mac_mem_write16(aline_stub + 0U, 0x54AFU);
    mac_mem_write16(aline_stub + 2U, 0x0002U);
    mac_mem_write16(aline_stub + 4U, 0x4E73U);

    /* Default all 64 core vectors to RTE stub */
    for (uint32_t v = 2; v < 64; v++) {
        mac_mem_write32(v * 4U, rte_stub);
    }
    mac_mem_write32(10U * 4U, aline_stub); /* Vector 10: Line 1010 (A-line) */
    mac_mem_write32(25U * 4U, vbl_stub);   /* Vector 25: Level-1 Autovector (VIA1 VBL) */

    m68k_set_reg(M68K_REG_VBR, 0x00000000U);
}

void rom_patches_handle_boot_emulop(void) {
    kprintf("  [EMUL_OP] 0x7100 PATCH_BOOT: bypassing ROM checksum/SIMM probe -> genuine Quadra StartInit...\n");

    /* 1. Disable ROM reset overlay so 0x00000000..0x01FFFFFF is pure 32 MB Mac RAM */
    mac_memory_set_overlay(false);

    /* 2. Install baseline 68k exception vectors & inject 32 MB RAM / BootGlobs */
    install_68k_exception_vectors();
    rom_patches_install_memory_globals();

    /* Populate BootGlobs fields read at StartInit (0x4080010E & 0x408005B0):
     *   -0x19(A4) = sg32BitFlags (bit 0 = 1 -> 32-bit mode, do NOT cap BufPtr at 8 MB!)
     *   -0x14(A4) = sgRamSize / MemTop (64 MB)
     *   -0x0C(A4) = sgTopOff (0)
     */
    mac_mem_write8(g_boot_globs_addr - 0x19U,  0x01U);
    mac_mem_write32(g_boot_globs_addr - 0x14U, MAC_RAM_SIZE);
    mac_mem_write32(g_boot_globs_addr - 0x0CU, 0U);

    /* 3. Seed Mac Time (0x020C) from CMOS RTC (1904 epoch) */
    uint32_t mac_time = rtc_init_mac_time();
    mac_mem_write32(MAC_LM_TIME, mac_time);

    /* 4. Initialize Slot 0x09 NuBus Declaration ROM & paravirtualized drivers */
    time_mgr_init();
    nubus_video_init();
    video_driver_install();
    disk_driver_install();
    audio_driver_install();
    ether_driver_install();
    adb_bridge_install();
    audio_driver_play_startup_chime();

    /* 5. Set Quadra 650 StartInit entry registers (genuine ROM ProductInfo @ 0x408038BC)
     *    SP must be high (~63 MB) so SysZone (starting at 0x2800) can grow freely!
     */
    m68k_set_reg(M68K_REG_SP, MAC_RAM_SIZE - 0x00100000U);
    m68k_set_reg(M68K_REG_A6, MAC_RAM_SIZE);
    m68k_set_reg(M68K_REG_A5, g_boot_globs_addr);
    m68k_set_reg(M68K_REG_A4, g_boot_globs_addr);
    m68k_set_reg(M68K_REG_A1, MAC_ROM_BASE + 0x0038BCU); /* Quadra ProductInfo */
    m68k_set_reg(M68K_REG_D0, 0x00000000U);              /* UnivROMFlags */
    m68k_set_reg(M68K_REG_D1, 0x00000000U);              /* UnivInfoPtr */
    m68k_set_reg(M68K_REG_D2, 0xDC000000U);              /* HWCfgFlags in upper word */
    m68k_set_reg(M68K_REG_D7, 0x00010004U);              /* MMU32Bit=1, CPUFlag=4 (68040) */

    /* 6. Jump directly into genuine Quadra 650 ROM StartInit (0x408000FE) */
    kprintf("  [EMUL_OP] Entering genuine Quadra 650 ROM StartInit @ PC=0x%08X\n",
            g_startinit_entry);
    m68k_set_reg(M68K_REG_PC, g_startinit_entry);
}
