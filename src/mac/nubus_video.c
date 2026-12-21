#include "mac/nubus_video.h"

#include <stdint.h>

#include "drivers/rtl8139.h"
#include "drivers/serial.h"
#include "drivers/vesa.h"
#include "libc/string.h"
#include "mac/traps.h"

static uint8_t  g_decl_rom[NUBUS_DECL_ROM_SIZE];
static uint32_t g_decl_crc = 0;

static inline void rom_w8(uint32_t off, uint8_t v) {
    if (off < NUBUS_DECL_ROM_SIZE) {
        g_decl_rom[off] = v;
    }
}

static inline void rom_w16(uint32_t off, uint16_t v) {
    if (off + 2U <= NUBUS_DECL_ROM_SIZE) {
        g_decl_rom[off + 0U] = (uint8_t)(v >> 8);
        g_decl_rom[off + 1U] = (uint8_t)(v & 0xFFU);
    }
}

static inline void rom_w32(uint32_t off, uint32_t v) {
    if (off + 4U <= NUBUS_DECL_ROM_SIZE) {
        g_decl_rom[off + 0U] = (uint8_t)(v >> 24);
        g_decl_rom[off + 1U] = (uint8_t)((v >> 16) & 0xFFU);
        g_decl_rom[off + 2U] = (uint8_t)((v >> 8) & 0xFFU);
        g_decl_rom[off + 3U] = (uint8_t)(v & 0xFFU);
    }
}

/* Emit an sResource entry with a 24-bit relative offset from `entry_off` to `target_off` */
static void emit_sref(uint32_t entry_off, uint8_t id, uint32_t target_off) {
    int32_t rel = (int32_t)target_off - (int32_t)entry_off;
    uint32_t val = ((uint32_t)id << 24) | ((uint32_t)rel & 0x00FFFFFFU);
    rom_w32(entry_off, val);
}

/* Emit an sResource entry with an immediate 24-bit value */
static void emit_simm(uint32_t entry_off, uint8_t id, uint32_t imm24) {
    rom_w32(entry_off, ((uint32_t)id << 24) | (imm24 & 0x00FFFFFFU));
}

static void emit_cstr(uint32_t off, const char *s) {
    size_t len = strlen(s);
    for (size_t i = 0; i <= len; i++) {
        rom_w8(off + (uint32_t)i, (uint8_t)s[i]);
    }
}

/*
 * Compute Apple NuBus Declaration ROM 32-bit CRC:
 * Rotate left by 1 bit and add each byte from start of ROM to end,
 * treating the 4 fhCRC bytes (NUBUS_DECL_ROM_SIZE - 12 .. - 9) as 0x00.
 */
static uint32_t compute_nubus_crc(void) {
    const uint32_t crc_off = NUBUS_DECL_ROM_SIZE - 12U;
    uint32_t crc = 0;
    for (uint32_t i = 0; i < NUBUS_DECL_ROM_SIZE; i++) {
        crc = (crc << 1) | (crc >> 31);
        if (i < crc_off || i >= crc_off + 4U) {
            crc += (uint32_t)g_decl_rom[i];
        }
    }
    return crc;
}

void nubus_video_init(void) {
    memset(g_decl_rom, 0, sizeof(g_decl_rom));

    const vesa_fb_t *fb = vesa_get_fb();
    uint32_t width  = fb->initialized ? fb->width  : 800U;
    uint32_t height = fb->initialized ? fb->height : 600U;
    uint32_t pitch  = fb->initialized ? fb->pitch  : 3200U;
    uint8_t  bpp    = fb->initialized ? fb->bpp    : 32U;
    uint32_t fb_len = pitch * height;
    uint16_t cmp_sz = (bpp == 16U) ? 5U : 8U;

    /* Fixed internal offsets within our 64 KB Declaration ROM */
    const uint32_t OFF_DIR          = 0x0000U;
    const uint32_t OFF_BOARD_RSRC   = 0x0020U;
    const uint32_t OFF_BOARD_TYPE   = 0x0040U;
    const uint32_t OFF_BOARD_NAME   = 0x0050U;

    const uint32_t OFF_VIDEO_RSRC   = 0x0100U;
    const uint32_t OFF_VIDEO_TYPE   = 0x0140U;
    const uint32_t OFF_VIDEO_NAME   = 0x0150U;
    const uint32_t OFF_MINOR_BASE   = 0x0180U;
    const uint32_t OFF_MINOR_LEN    = 0x0184U;

    const uint32_t OFF_DRVR_DIR     = 0x0200U;
    const uint32_t OFF_DRVR_BLOCK   = 0x0220U;

    const uint32_t OFF_MODE80_LIST  = 0x0300U;
    const uint32_t OFF_MODE80_VPB   = 0x0320U;

    const uint32_t OFF_ETHER_RSRC      = 0x0400U;
    const uint32_t OFF_ETHER_TYPE      = 0x0430U;
    const uint32_t OFF_ETHER_NAME      = 0x0440U;
    const uint32_t OFF_ETHER_DRVR_DIR  = 0x0460U;
    const uint32_t OFF_ETHER_DRVR_BLK  = 0x0480U;

    const bool has_eth = rtl8139_is_present();

    /* 1. Root sResource Directory @ 0x0000 */
    emit_sref(OFF_DIR + 0x00U, 0x01U, OFF_BOARD_RSRC); /* Board sResource */
    emit_sref(OFF_DIR + 0x04U, 0x80U, OFF_VIDEO_RSRC); /* Video sResource */
    if (has_eth) {
        emit_sref(OFF_DIR + 0x08U, 0x81U, OFF_ETHER_RSRC); /* Ethernet sResource */
        rom_w32(OFF_DIR + 0x0CU, 0xFF000000U);             /* sEndOfList */
    } else {
        rom_w32(OFF_DIR + 0x08U, 0xFF000000U);             /* sEndOfList */
    }

    /* 2. Board sResource (ID 0x01) */
    emit_sref(OFF_BOARD_RSRC + 0x00U, 0x01U, OFF_BOARD_TYPE); /* sRsrcType */
    emit_sref(OFF_BOARD_RSRC + 0x04U, 0x02U, OFF_BOARD_NAME); /* sRsrcName */
    emit_simm(OFF_BOARD_RSRC + 0x08U, 0x20U, 0x0001U);        /* BoardId = 1 */
    rom_w32(OFF_BOARD_RSRC + 0x0CU, 0xFF000000U);

    rom_w16(OFF_BOARD_TYPE + 0x00U, 0x0001U); /* catBoard */
    rom_w16(OFF_BOARD_TYPE + 0x02U, 0x0000U); /* typeBoard */
    rom_w16(OFF_BOARD_TYPE + 0x04U, 0x0000U); /* drSw */
    rom_w16(OFF_BOARD_TYPE + 0x06U, 0x0000U); /* drHw */
    emit_cstr(OFF_BOARD_NAME, "StarTrek VESA Video");

    /* 3. Video sResource (ID 0x80) */
    emit_sref(OFF_VIDEO_RSRC + 0x00U, 0x01U, OFF_VIDEO_TYPE); /* sRsrcType */
    emit_sref(OFF_VIDEO_RSRC + 0x04U, 0x02U, OFF_VIDEO_NAME); /* sRsrcName */
    emit_sref(OFF_VIDEO_RSRC + 0x08U, 0x04U, OFF_DRVR_DIR);   /* sRsrcDrvrDir */
    emit_simm(OFF_VIDEO_RSRC + 0x0CU, 0x07U, 0x000006U);      /* sRsrcFlags: fOpenAtStart | f32BitMode */
    emit_simm(OFF_VIDEO_RSRC + 0x10U, 0x08U, 0x000001U);      /* sRsrcHWDevId = 1 */
    emit_sref(OFF_VIDEO_RSRC + 0x14U, 0x0AU, OFF_MINOR_BASE); /* MinorBaseOS */
    emit_sref(OFF_VIDEO_RSRC + 0x18U, 0x0BU, OFF_MINOR_LEN);  /* MinorLength */
    emit_sref(OFF_VIDEO_RSRC + 0x1CU, 0x80U, OFF_MODE80_LIST);/* Mode 0x80 */
    rom_w32(OFF_VIDEO_RSRC + 0x20U, 0xFF000000U);

    rom_w16(OFF_VIDEO_TYPE + 0x00U, 0x0003U); /* catDisplay */
    rom_w16(OFF_VIDEO_TYPE + 0x02U, 0x0001U); /* typeVideo */
    rom_w16(OFF_VIDEO_TYPE + 0x04U, 0x0001U); /* drSwApple */
    rom_w16(OFF_VIDEO_TYPE + 0x06U, 0x1000U); /* drHw = custom VESA (do not substitute Apple Toby driver!) */
    emit_cstr(OFF_VIDEO_NAME, "Display_Video_Apple_VESA");

    rom_w32(OFF_MINOR_BASE, 0x00000000U); /* Base 0xF9000000 */
    rom_w32(OFF_MINOR_LEN,  fb_len);

    /* 4. Driver Directory (sMacOS68020 = 0x02) -> Mac 68k Video DRVR */
    emit_sref(OFF_DRVR_DIR + 0x00U, 0x02U, OFF_DRVR_BLOCK);
    rom_w32(OFF_DRVR_DIR + 0x04U, 0xFF000000U);

    /* sBlock header: [uint32_t physical_size] followed by DRVR header */
    const uint32_t drvr_len = 0xB0U;
    rom_w32(OFF_DRVR_BLOCK, drvr_len + 4U);
    uint32_t d = OFF_DRVR_BLOCK + 4U;

    /* drvrFlags: dReadEnable | dWriteEnable | dCtlEnable | dStatEnable | dNeedLock */
    rom_w16(d + 0x00U, 0x4F00U);
    rom_w16(d + 0x02U, 0x0000U); /* drvrDelay */
    rom_w16(d + 0x04U, 0x0000U); /* drvrEMask */
    rom_w16(d + 0x06U, 0x0000U); /* drvrMenu */
    rom_w16(d + 0x08U, 0x0034U); /* drvrOpen */
    rom_w16(d + 0x0AU, 0x0040U); /* drvrPrime */
    rom_w16(d + 0x0CU, 0x0060U); /* drvrControl */
    rom_w16(d + 0x0EU, 0x0080U); /* drvrStatus */
    rom_w16(d + 0x10U, 0x00A0U); /* drvrClose */

    static const char drv_pascal[] = ".Display_Video_Apple_VESA";
    rom_w8(d + 0x12U, 25U);
    for (uint32_t i = 0; i < 25U; i++) {
        rom_w8(d + 0x13U + i, (uint8_t)drv_pascal[i]);
    }

    /* Open: EMUL_OP_VIDEO_OPEN; RTS */
    rom_w16(d + 0x34U, EMUL_OP_VIDEO_OPEN);
    rom_w16(d + 0x36U, 0x4E75U);

    /* Prime / Control / Status: EMUL_OP; btst #9, 6(A0); bne.s RTS; movea.l JIODone.w, A2; jmp (A2); RTS */
    const uint16_t vid_offs[3] = { 0x0040U, 0x0060U, 0x0080U };
    const uint16_t vid_ops[3]  = { 0x7000U, EMUL_OP_VIDEO_CONTROL, EMUL_OP_VIDEO_STATUS };
    for (uint32_t k = 0; k < 3U; k++) {
        uint32_t ep = d + vid_offs[k];
        rom_w16(ep + 0U,  vid_ops[k]);
        rom_w16(ep + 2U,  0x0828U); /* btst #9, 6(A0) (noQueueBit) */
        rom_w16(ep + 4U,  0x0009U);
        rom_w16(ep + 6U,  0x0006U);
        rom_w16(ep + 8U,  0x6606U); /* bne.s +6 (to RTS) */
        rom_w16(ep + 10U, 0x2478U); /* movea.l $08FC.w, A2 (JIODone) */
        rom_w16(ep + 12U, 0x08FCU);
        rom_w16(ep + 14U, 0x4ED2U); /* jmp (A2) */
        rom_w16(ep + 16U, 0x4E75U); /* rts */
    }

    /* Close: EMUL_OP_VIDEO_CLOSE; RTS */
    rom_w16(d + 0xA0U, EMUL_OP_VIDEO_CLOSE);
    rom_w16(d + 0xA2U, 0x4E75U);

    /* 5. Video Mode 0x80 Parameter List */
    emit_sref(OFF_MODE80_LIST + 0x00U, 0x01U, OFF_MODE80_VPB); /* mVidParams */
    emit_simm(OFF_MODE80_LIST + 0x04U, 0x03U, 0x000001U);      /* mPageCnt = 1 */
    emit_simm(OFF_MODE80_LIST + 0x08U, 0x04U, 0x000002U);      /* mDevType = directType */
    rom_w32(OFF_MODE80_LIST + 0x0CU, 0xFF000000U);

    /* VPBlock sBlock: [uint32_t size = 54] + 50-byte VPBlock */
    rom_w32(OFF_MODE80_VPB, 54U);
    uint32_t vp = OFF_MODE80_VPB + 4U;
    rom_w32(vp + 0x00U, 0x00000000U);                           /* vpBaseOffset */
    rom_w16(vp + 0x04U, (uint16_t)(pitch & 0x3FFFU));           /* vpRowBytes (no bit 15 in VPBlock) */
    rom_w16(vp + 0x06U, 0U);                                    /* top */
    rom_w16(vp + 0x08U, 0U);                                    /* left */
    rom_w16(vp + 0x0AU, (uint16_t)height);                      /* bottom */
    rom_w16(vp + 0x0CU, (uint16_t)width);                       /* right */
    rom_w16(vp + 0x0EU, 0U);                                    /* vpVersion */
    rom_w16(vp + 0x10U, 0U);                                    /* vpPackType */
    rom_w32(vp + 0x12U, 0U);                                    /* vpPackSize */
    rom_w32(vp + 0x16U, 0x00480000U);                           /* vpHRes = 72 dpi */
    rom_w32(vp + 0x1AU, 0x00480000U);                           /* vpVRes = 72 dpi */
    rom_w16(vp + 0x1EU, 16U);                                   /* vpPixelType = RGBDirect */
    rom_w16(vp + 0x20U, (uint16_t)bpp);                         /* vpPixelSize */
    rom_w16(vp + 0x22U, 3U);                                    /* vpCmpCount */
    rom_w16(vp + 0x24U, cmp_sz);                                /* vpCmpSize */
    rom_w32(vp + 0x26U, 0U);                                    /* vpPlaneBytes */

    /* 5b. Ethernet sResource (ID 0x81: catNetwork / typeEtherNet / drSwApple) when RTL8139 is present */
    if (has_eth) {
        emit_sref(OFF_ETHER_RSRC + 0x00U, 0x01U, OFF_ETHER_TYPE);     /* sRsrcType */
        emit_sref(OFF_ETHER_RSRC + 0x04U, 0x02U, OFF_ETHER_NAME);     /* sRsrcName */
        emit_sref(OFF_ETHER_RSRC + 0x08U, 0x04U, OFF_ETHER_DRVR_DIR); /* sRsrcDrvrDir */
        emit_simm(OFF_ETHER_RSRC + 0x0CU, 0x07U, 0x000006U);          /* sRsrcFlags: fOpenAtStart | f32BitMode */
        emit_simm(OFF_ETHER_RSRC + 0x10U, 0x08U, 0x000002U);          /* sRsrcHWDevId = 2 */
        rom_w32(OFF_ETHER_RSRC + 0x14U, 0xFF000000U);

        rom_w16(OFF_ETHER_TYPE + 0x00U, 0x0004U); /* catNetwork */
        rom_w16(OFF_ETHER_TYPE + 0x02U, 0x0001U); /* typeEtherNet */
        rom_w16(OFF_ETHER_TYPE + 0x04U, 0x0001U); /* drSwApple */
        rom_w16(OFF_ETHER_TYPE + 0x06U, 0x1001U); /* drHw = custom RTL8139 paravirt */
        emit_cstr(OFF_ETHER_NAME, "EtherNet");

        /* Driver Directory (sMacOS68020 = 0x02) -> .ENET DRVR */
        emit_sref(OFF_ETHER_DRVR_DIR + 0x00U, 0x02U, OFF_ETHER_DRVR_BLK);
        rom_w32(OFF_ETHER_DRVR_DIR + 0x04U, 0xFF000000U);

        const uint32_t edrv_len = 0x90U;
        rom_w32(OFF_ETHER_DRVR_BLK, edrv_len + 4U);
        uint32_t ed = OFF_ETHER_DRVR_BLK + 4U;

        rom_w16(ed + 0x00U, 0x4F00U); /* drvrFlags */
        rom_w16(ed + 0x02U, 0x0000U); /* drvrDelay */
        rom_w16(ed + 0x04U, 0x0000U); /* drvrEMask */
        rom_w16(ed + 0x06U, 0x0000U); /* drvrMenu */
        rom_w16(ed + 0x08U, 0x0030U); /* drvrOpen */
        rom_w16(ed + 0x0AU, 0x0038U); /* drvrPrime */
        rom_w16(ed + 0x0CU, 0x0040U); /* drvrControl */
        rom_w16(ed + 0x0EU, 0x0060U); /* drvrStatus */
        rom_w16(ed + 0x10U, 0x0080U); /* drvrClose */

        static const char edrv_name[] = ".ENET";
        rom_w8(ed + 0x12U, 5U);
        for (uint32_t i = 0; i < 5U; i++) {
            rom_w8(ed + 0x13U + i, (uint8_t)edrv_name[i]);
        }

        /* Open (+0x30): EMUL_OP_ETHER_OPEN; rts */
        rom_w16(ed + 0x30U, EMUL_OP_ETHER_OPEN);
        rom_w16(ed + 0x32U, 0x4E75U);

        /* Prime (+0x38): moveq #0, d0; rts */
        rom_w16(ed + 0x38U, 0x7000U);
        rom_w16(ed + 0x3AU, 0x4E75U);

        /* Control (+0x40): EMUL_OP_ETHER_CONTROL; btst #9, 6(A0); bne.s rts;
         *                  tst.w d0; bgt.s rts; movea.l $08FC.w, A2; jmp (A2); rts */
        rom_w16(ed + 0x40U, EMUL_OP_ETHER_CONTROL);
        rom_w16(ed + 0x42U, 0x0828U);
        rom_w16(ed + 0x44U, 0x0009U);
        rom_w16(ed + 0x46U, 0x0006U);
        rom_w16(ed + 0x48U, 0x660AU);
        rom_w16(ed + 0x4AU, 0x4A40U);
        rom_w16(ed + 0x4CU, 0x6E06U);
        rom_w16(ed + 0x4EU, 0x2478U);
        rom_w16(ed + 0x50U, 0x08FCU);
        rom_w16(ed + 0x52U, 0x4ED2U);
        rom_w16(ed + 0x54U, 0x4E75U);

        /* Status (+0x60): EMUL_OP_ETHER_STATUS; btst #9, 6(A0); bne.s rts;
         *                 movea.l $08FC.w, A2; jmp (A2); rts */
        rom_w16(ed + 0x60U, EMUL_OP_ETHER_STATUS);
        rom_w16(ed + 0x62U, 0x0828U);
        rom_w16(ed + 0x64U, 0x0009U);
        rom_w16(ed + 0x66U, 0x0006U);
        rom_w16(ed + 0x68U, 0x6606U);
        rom_w16(ed + 0x6AU, 0x2478U);
        rom_w16(ed + 0x6CU, 0x08FCU);
        rom_w16(ed + 0x6EU, 0x4ED2U);
        rom_w16(ed + 0x70U, 0x4E75U);

        /* Close (+0x80): EMUL_OP_ETHER_CLOSE; rts */
        rom_w16(ed + 0x80U, EMUL_OP_ETHER_CLOSE);
        rom_w16(ed + 0x82U, 0x4E75U);
    }

    /* 6. NuBus Format Block (last 20 bytes: 0x07EC .. 0x07FF -> 0xFEFFFFEC .. 0xFEFFFFFF)
     *    fhDirOffset uses a 24-bit signed offset in the LOW 3 bytes with HIGH BYTE = 0x00!
     */
    const uint32_t fh = NUBUS_DECL_ROM_SIZE - 20U;
    int32_t dir_rel = (int32_t)OFF_DIR - (int32_t)fh;
    rom_w32(fh + 0x00U, (uint32_t)dir_rel & 0x00FFFFFFU); /* fhDirOffset: 0x00FFFC14 */
    rom_w32(fh + 0x04U, NUBUS_DECL_ROM_SIZE);             /* fhLength = 1024 bytes (0x0400) */
    rom_w32(fh + 0x08U, 0x00000000U);                     /* fhCRC placeholder */
    rom_w8(fh + 0x0CU,  0x01U);                           /* fhROMRev = 1 */
    rom_w8(fh + 0x0DU,  0x01U);                           /* fhFormat = Apple Format */
    rom_w32(fh + 0x0EU, 0x5A932BC7U);                     /* fhTstPat */
    rom_w8(fh + 0x12U,  0x00U);                           /* fhReserved */
    rom_w8(fh + 0x13U,  0x0FU);                           /* fhByteLanes = all 4 lanes (0x0F) */

    /* Compute & stamp exact 32-bit Apple NuBus CRC into fhCRC (0xFEFFFFF4) */
    g_decl_crc = compute_nubus_crc();
    rom_w32(fh + 0x08U, g_decl_crc);

    kprintf("[NUBUS] Slot 0x%02X Declaration ROM built @ 0x%08X-0x%08X (len=%u, dirOff=0x%08X, CRC=0x%08X, %ux%ux%u, FB=0x%08X, eth=%s)\n",
            NUBUS_VIDEO_SLOT, NUBUS_DECL_ROM_BASE, NUBUS_DECL_ROM_END,
            NUBUS_DECL_ROM_SIZE, (uint32_t)dir_rel & 0x00FFFFFFU,
            g_decl_crc, width, height, (uint32_t)bpp, NUBUS_VIDEO_FB_BASE,
            has_eth ? "catNetwork/.ENET" : "none");
}

uint8_t nubus_decl_rom_read8(uint32_t offset) {
    return (offset < NUBUS_DECL_ROM_SIZE) ? g_decl_rom[offset] : 0xFFU;
}

uint16_t nubus_decl_rom_read16(uint32_t offset) {
    if (offset + 2U <= NUBUS_DECL_ROM_SIZE) {
        return (uint16_t)(((uint16_t)g_decl_rom[offset] << 8) | g_decl_rom[offset + 1U]);
    }
    return 0xFFFFU;
}

uint32_t nubus_decl_rom_read32(uint32_t offset) {
    if (offset + 4U <= NUBUS_DECL_ROM_SIZE) {
        return ((uint32_t)g_decl_rom[offset + 0U] << 24)
             | ((uint32_t)g_decl_rom[offset + 1U] << 16)
             | ((uint32_t)g_decl_rom[offset + 2U] << 8)
             |  (uint32_t)g_decl_rom[offset + 3U];
    }
    return 0xFFFFFFFFU;
}

uint32_t nubus_video_get_crc(void) {
    return g_decl_crc;
}
