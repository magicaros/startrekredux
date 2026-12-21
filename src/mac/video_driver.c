#include "mac/video_driver.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cpu/musashi/m68k.h"
#include "drivers/serial.h"
#include "drivers/vesa.h"
#include "mac/memory.h"
#include "mac/nubus_video.h"
#include "mac/traps.h"

/* High-RAM layout for Video Driver structures inside MAC_PV_AREA_BASE */
#define PV_VIDEO_DRVR_HEADER  (MAC_PV_AREA_BASE + 0x3000U)
#define PV_VIDEO_DCE          (MAC_PV_AREA_BASE + 0x3100U)
#define PV_VIDEO_DCE_HANDLE   (MAC_PV_AREA_BASE + 0x3180U)
#define PV_VIDEO_PIXMAP       (MAC_PV_AREA_BASE + 0x3200U)
#define PV_VIDEO_PIXMAP_HDL   (MAC_PV_AREA_BASE + 0x3260U)
#define PV_VIDEO_GDEVICE      (MAC_PV_AREA_BASE + 0x3300U)
#define PV_VIDEO_GDEVICE_HDL  (MAC_PV_AREA_BASE + 0x3380U)

static uint32_t g_vid_width  = 800U;
static uint32_t g_vid_height = 600U;
static uint32_t g_vid_pitch  = 3200U;
static uint8_t  g_vid_bpp    = 32U;
static bool     g_vid_installed = false;
static bool     g_vid_initgraf_called = false;

static inline uint16_t rgb888_to_rgb565(uint32_t rgb) {
    uint16_t r = (uint16_t)((rgb >> 19) & 0x1FU);
    uint16_t g = (uint16_t)((rgb >> 10) & 0x3FU);
    uint16_t b = (uint16_t)((rgb >> 3)  & 0x1FU);
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static void fb68k_put_pixel(uint32_t x, uint32_t y, uint32_t rgb) {
    if (x >= g_vid_width || y >= g_vid_height) {
        return;
    }
    if (g_vid_bpp == 32U) {
        uint32_t addr = MAC_FB_BASE + y * g_vid_pitch + x * 4U;
        m68k_write_memory_32(addr, rgb);
    } else if (g_vid_bpp == 24U) {
        uint32_t addr = MAC_FB_BASE + y * g_vid_pitch + x * 3U;
        m68k_write_memory_8(addr + 0U, rgb & 0xFFU);
        m68k_write_memory_8(addr + 1U, (rgb >> 8) & 0xFFU);
        m68k_write_memory_8(addr + 2U, (rgb >> 16) & 0xFFU);
    } else if (g_vid_bpp == 16U) {
        uint32_t addr = MAC_FB_BASE + y * g_vid_pitch + x * 2U;
        m68k_write_memory_16(addr, rgb888_to_rgb565(rgb));
    }
}

static void fb68k_fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    for (uint32_t row = 0; row < h; row++) {
        for (uint32_t col = 0; col < w; col++) {
            fb68k_put_pixel(x + col, y + row, rgb);
        }
    }
}

void video_driver_draw_desktop_gray(void) {
    /* Classic Macintosh Platinum / 50% gray desktop via 68k framebuffer */
    for (uint32_t y = 0; y < g_vid_height; y++) {
        for (uint32_t x = 0; x < g_vid_width; x++) {
            uint32_t c = ((x ^ y) & 1U) ? 0x00A8A8A8U : 0x00787878U;
            fb68k_put_pixel(x, y, c);
        }
    }
}

void video_driver_draw_boot_icon(bool happy_mac, bool blink_phase) {
    const uint32_t cx = g_vid_width / 2U;
    const uint32_t cy = g_vid_height / 2U;

    if (happy_mac) {
        /* Classic 32x32 Happy Mac scaled 3x (96x96) */
        const uint32_t s = 3U;
        const uint32_t x0 = cx - 16U * s;
        const uint32_t y0 = cy - 16U * s;

        /* Outer casing */
        fb68k_fill_rect(x0, y0, 32U * s, 32U * s, 0x00000000U);
        fb68k_fill_rect(x0 + s, y0 + s, 30U * s, 30U * s, 0x00EAE6DCU);
        /* Screen bezel */
        fb68k_fill_rect(x0 + 4U * s, y0 + 4U * s, 24U * s, 18U * s, 0x00000000U);
        fb68k_fill_rect(x0 + 5U * s, y0 + 5U * s, 22U * s, 16U * s, 0x00FFFFFFU);
        /* Happy Mac eyes */
        fb68k_fill_rect(x0 + 11U * s, y0 + 9U * s, 2U * s, 3U * s, 0x00000000U);
        fb68k_fill_rect(x0 + 19U * s, y0 + 9U * s, 2U * s, 3U * s, 0x00000000U);
        /* Nose */
        fb68k_fill_rect(x0 + 15U * s, y0 + 11U * s, 2U * s, 3U * s, 0x00000000U);
        /* Smile */
        fb68k_fill_rect(x0 + 11U * s, y0 + 15U * s, 2U * s, s, 0x00000000U);
        fb68k_fill_rect(x0 + 13U * s, y0 + 16U * s, 6U * s, s, 0x00000000U);
        fb68k_fill_rect(x0 + 19U * s, y0 + 15U * s, 2U * s, s, 0x00000000U);
        /* Floppy slot */
        fb68k_fill_rect(x0 + 17U * s, y0 + 25U * s, 9U * s, 2U * s, 0x00000000U);
    } else {
        /* Classic flashing floppy disk with '?' icon scaled 3x (96x96) */
        const uint32_t s = 3U;
        const uint32_t x0 = cx - 16U * s;
        const uint32_t y0 = cy - 16U * s;

        /* Floppy shell */
        fb68k_fill_rect(x0, y0, 32U * s, 32U * s, 0x00000000U);
        fb68k_fill_rect(x0 + s, y0 + s, 30U * s, 30U * s, 0x00FFFFFFU);
        /* Metal shutter at top */
        fb68k_fill_rect(x0 + 6U * s, y0 + s, 18U * s, 10U * s, 0x00C0C0C0U);
        fb68k_fill_rect(x0 + 16U * s, y0 + 3U * s, 4U * s, 6U * s, 0x00000000U);
        /* Label area at bottom */
        fb68k_fill_rect(x0 + 5U * s, y0 + 14U * s, 22U * s, 16U * s, 0x00EEEEEEU);
        if (blink_phase) {
            /* Flashing '?' glyph */
            fb68k_fill_rect(x0 + 13U * s, y0 + 16U * s, 6U * s, 2U * s, 0x00000000U);
            fb68k_fill_rect(x0 + 17U * s, y0 + 18U * s, 2U * s, 3U * s, 0x00000000U);
            fb68k_fill_rect(x0 + 15U * s, y0 + 21U * s, 2U * s, 3U * s, 0x00000000U);
            fb68k_fill_rect(x0 + 15U * s, y0 + 26U * s, 2U * s, 2U * s, 0x00000000U);
        }
    }
}

void video_driver_install(void) {
    const vesa_fb_t *fb = vesa_get_fb();
    if (fb->initialized) {
        g_vid_width  = fb->width;
        g_vid_height = fb->height;
        g_vid_pitch  = fb->pitch;
        g_vid_bpp    = fb->bpp;
    }

    /* 1. Populate Mac Low-Memory Screen Globals using actual VESA pitch */
    uint16_t screen_row = (uint16_t)(g_vid_pitch & 0x3FFFU);
    uint16_t cmp_size   = (g_vid_bpp == 16U) ? 5U : 8U;
    mac_mem_write32(MAC_LM_SCRN_BASE,   MAC_FB_BASE);
    mac_mem_write16(MAC_LM_SCREEN_ROW,  screen_row);

    /*
     * 2. Populate QuickDraw PixMap (50 bytes, big-endian):
     *    +0x00 baseAddr   (4) = 0x51000000
     *    +0x04 rowBytes   (2) = 0x8000 | pitch
     *    +0x06 bounds     (8) = {top=0, left=0, bottom=height, right=width}
     *    +0x1E pixelType  (2) = 16 (RGBDirect)
     *    +0x20 pixelSize  (2) = bpp (16, 24, or 32)
     *    +0x22 cmpCount   (2) = 3
     *    +0x24 cmpSize    (2) = 5 (16-bpp) or 8 (24/32-bpp)
     */
    uint32_t pm = PV_VIDEO_PIXMAP;
    mac_mem_write32(pm + 0x00U, MAC_FB_BASE);
    mac_mem_write16(pm + 0x04U, (uint16_t)(0x8000U | screen_row));
    mac_mem_write16(pm + 0x06U, 0U);
    mac_mem_write16(pm + 0x08U, 0U);
    mac_mem_write16(pm + 0x0AU, (uint16_t)g_vid_height);
    mac_mem_write16(pm + 0x0CU, (uint16_t)g_vid_width);
    mac_mem_write16(pm + 0x0EU, 0U);
    mac_mem_write16(pm + 0x10U, 0U);
    mac_mem_write32(pm + 0x12U, 0U);
    mac_mem_write32(pm + 0x16U, 0x00480000U);
    mac_mem_write32(pm + 0x1AU, 0x00480000U);
    mac_mem_write16(pm + 0x1EU, 16U); /* RGBDirect */
    mac_mem_write16(pm + 0x20U, (uint16_t)g_vid_bpp);
    mac_mem_write16(pm + 0x22U, 3U);  /* R, G, B */
    mac_mem_write16(pm + 0x24U, cmp_size);
    mac_mem_write32(pm + 0x26U, 0U);
    mac_mem_write32(pm + 0x2AU, 0U);
    mac_mem_write32(pm + 0x2EU, 0U);

    /* PixMapHandle master pointer */
    mac_mem_write32(PV_VIDEO_PIXMAP_HDL, pm);

    /*
     * 3. Populate GDevice record (62 bytes, big-endian):
     *    +0x00 gdRefNum   (2) = MAC_VIDEO_REFNUM (-49)
     *    +0x02 gdID       (2) = 0
     *    +0x04 gdType     (2) = 2 (directType)
     *    +0x06 gdITable   (4) = 0
     *    +0x0A gdResPref  (2) = 4
     *    +0x0C gdSearchProc (4) = 0
     *    +0x10 gdCompProc (4) = 0
     *    +0x14 gdFlags    (2) = 0xB801 (mainScreen | screenDevice | screenActive | gdDevType)
     *    +0x16 gdPMap     (4) = PV_VIDEO_PIXMAP_HDL
     *    +0x1A gdRefCon   (4) = 0
     *    +0x1E gdNextGD   (4) = 0
     *    +0x22 gdRect     (8) = {0, 0, height, width}
     *    +0x2A gdMode     (4) = 0x80 (first video mode)
     */
    uint32_t gd = PV_VIDEO_GDEVICE;
    mac_mem_write16(gd + 0x00U, (uint16_t)MAC_VIDEO_REFNUM);
    mac_mem_write16(gd + 0x02U, 0U);
    mac_mem_write16(gd + 0x04U, 2U); /* directType */
    mac_mem_write32(gd + 0x06U, 0U);
    mac_mem_write16(gd + 0x0AU, 4U);
    mac_mem_write16(gd + 0x14U, 0xB801U);
    mac_mem_write32(gd + 0x16U, PV_VIDEO_PIXMAP_HDL);
    mac_mem_write32(gd + 0x1EU, 0U);
    mac_mem_write16(gd + 0x22U, 0U);
    mac_mem_write16(gd + 0x24U, 0U);
    mac_mem_write16(gd + 0x26U, (uint16_t)g_vid_height);
    mac_mem_write16(gd + 0x28U, (uint16_t)g_vid_width);
    mac_mem_write32(gd + 0x2AU, 0x80U);

    mac_mem_write32(PV_VIDEO_GDEVICE_HDL, gd);

    /* Point QuickDraw low-mem GDevice handles to our GDHandle */
    mac_mem_write32(MAC_LM_MAIN_DEVICE, PV_VIDEO_GDEVICE_HDL);
    mac_mem_write32(MAC_LM_DEVICE_LIST, PV_VIDEO_GDEVICE_HDL);
    mac_mem_write32(MAC_LM_THE_GDEVICE, PV_VIDEO_GDEVICE_HDL);

    /*
     * 4. Build paravirtualized `.Display_Video` DRVR header + EMUL_OP stubs:
     *    +0x00 drvrFlags  = 0x4F00 (dCtlEnable | dStatEnable | dRAMBased | dNeedLock)
     *    +0x02 drvrDelay  = 0
     *    +0x04 drvrEMask  = 0
     *    +0x06 drvrMenu   = 0
     *    +0x08 drvrOpen   = 0x30
     *    +0x0A drvrPrime  = 0x34
     *    +0x0C drvrControl= 0x38
     *    +0x0E drvrStatus = 0x3C
     *    +0x10 drvrClose  = 0x40
     *    +0x12 drvrName   = "\x0E.Display_Video"
     */
    uint32_t hdr = PV_VIDEO_DRVR_HEADER;
    mac_mem_write16(hdr + 0x00U, 0x4F00U);
    mac_mem_write16(hdr + 0x02U, 0U);
    mac_mem_write16(hdr + 0x04U, 0U);
    mac_mem_write16(hdr + 0x06U, 0U);
    mac_mem_write16(hdr + 0x08U, 0x0030U);
    mac_mem_write16(hdr + 0x0AU, 0x0034U);
    mac_mem_write16(hdr + 0x0CU, 0x0038U);
    mac_mem_write16(hdr + 0x0EU, 0x003CU);
    mac_mem_write16(hdr + 0x10U, 0x0040U);

    static const char drv_name[] = ".Display_Video";
    mac_mem_write8(hdr + 0x12U, 14U);
    for (uint32_t i = 0; i < 14U; i++) {
        mac_mem_write8(hdr + 0x13U + i, (uint8_t)drv_name[i]);
    }

    /* Driver entry trampolines: EMUL_OP + RTS (0x4E75) */
    mac_mem_write16(hdr + 0x30U, EMUL_OP_VIDEO_OPEN);    mac_mem_write16(hdr + 0x32U, 0x4E75U);
    mac_mem_write16(hdr + 0x34U, 0x7000U);               mac_mem_write16(hdr + 0x36U, 0x4E75U);
    mac_mem_write16(hdr + 0x38U, EMUL_OP_VIDEO_CONTROL); mac_mem_write16(hdr + 0x3AU, 0x4E75U);
    mac_mem_write16(hdr + 0x3CU, EMUL_OP_VIDEO_STATUS);  mac_mem_write16(hdr + 0x3EU, 0x4E75U);
    mac_mem_write16(hdr + 0x40U, EMUL_OP_VIDEO_CLOSE);   mac_mem_write16(hdr + 0x42U, 0x4E75U);

    /*
     * 5. Install AuxDCE in Unit Table[MAC_VIDEO_UNIT_NUM]:
     *    +0x00 dCtlDriver  = PV_VIDEO_DRVR_HEADER
     *    +0x04 dCtlFlags   = 0x4F20 (dOpened | dCtlEnable | dStatEnable | dNeedLock)
     *    +0x18 dCtlRefNum  = MAC_VIDEO_REFNUM (-49)
     *    +0x28 dCtlSlot    = 0x09 (NuBus slot 9)
     *    +0x29 dCtlSlotId  = 0x80
     *    +0x2A dCtlDevBase = MAC_FB_BASE (0x51000000)
     */
    uint32_t dce = PV_VIDEO_DCE;
    mac_mem_write32(dce + 0x00U, hdr);
    mac_mem_write16(dce + 0x04U, 0x4F20U);
    mac_mem_write16(dce + 0x18U, (uint16_t)MAC_VIDEO_REFNUM);
    mac_mem_write8(dce + 0x28U,  0x09U);
    mac_mem_write8(dce + 0x29U,  0x80U);
    mac_mem_write32(dce + 0x2AU, MAC_FB_BASE);

    mac_mem_write32(PV_VIDEO_DCE_HANDLE, dce);

    uint32_t utable = mac_mem_read32(MAC_LM_UTABLE_BASE);
    if (utable != 0U) {
        mac_mem_write32(utable + MAC_VIDEO_UNIT_NUM * 4U, PV_VIDEO_DCE_HANDLE);
    }

    g_vid_installed = true;
    kprintf("  [VIDEO] .Display_Video DCE installed in UnitTable[%u] (refNum=%d)\n",
            MAC_VIDEO_UNIT_NUM, (int)MAC_VIDEO_REFNUM);
    kprintf("  [VIDEO] QuickDraw GDHandle=0x%08X PixMap=0x%08X (%ux%ux%u, pitch=%u, rowBytes=0x%04X, ScrnBase=0x%08X)\n",
            PV_VIDEO_GDEVICE_HDL, PV_VIDEO_PIXMAP,
            g_vid_width, g_vid_height, (uint32_t)g_vid_bpp, g_vid_pitch,
            (uint32_t)(0x8000U | screen_row),
            MAC_FB_BASE);
}

void video_driver_handle_initgraf(void) {
    if (!g_vid_installed) {
        video_driver_install();
    }
    /* Pop `globalPtr` (4 bytes) passed on 68k stack to _InitGraf(globalPtr) */
    uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
    uint32_t global_ptr = mac_mem_read32(sp);
    m68k_set_reg(M68K_REG_SP, sp + 4U);

    if (global_ptr >= 0x100U && global_ptr < MAC_RAM_SIZE) {
        /* Populate GrafGlobals screenBits.baseAddr / rowBytes / bounds */
        mac_mem_write32(global_ptr - 122U, MAC_FB_BASE);
        mac_mem_write16(global_ptr - 118U, (uint16_t)(g_vid_pitch & 0x3FFFU));
        mac_mem_write16(global_ptr - 116U, 0U);
        mac_mem_write16(global_ptr - 114U, 0U);
        mac_mem_write16(global_ptr - 112U, (uint16_t)g_vid_height);
        mac_mem_write16(global_ptr - 110U, (uint16_t)g_vid_width);
    }

    g_vid_initgraf_called = true;
    video_driver_draw_desktop_gray();
    kprintf("  [VIDEO] _InitGraf(globalPtr=0x%08X) -> QuickDraw bound to VESA LFB @ 0x%08X\n",
            global_ptr, MAC_FB_BASE);
}

void video_driver_handle_openport(void) {
    /* Pop `port` pointer (4 bytes) passed on 68k stack to _OpenPort(port) */
    uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
    uint32_t port_ptr = mac_mem_read32(sp);
    m68k_set_reg(M68K_REG_SP, sp + 4U);

    if (port_ptr >= 0x100U && port_ptr + 0x6CU < MAC_RAM_SIZE) {
        /* Initialize GrafPort portBits + portRect to VESA LFB */
        mac_mem_write16(port_ptr + 0x00U, 0U);
        mac_mem_write32(port_ptr + 0x02U, MAC_FB_BASE);
        mac_mem_write16(port_ptr + 0x06U, (uint16_t)(g_vid_pitch & 0x3FFFU));
        mac_mem_write16(port_ptr + 0x08U, 0U);
        mac_mem_write16(port_ptr + 0x0AU, 0U);
        mac_mem_write16(port_ptr + 0x0CU, (uint16_t)g_vid_height);
        mac_mem_write16(port_ptr + 0x0EU, (uint16_t)g_vid_width);
        mac_mem_write16(port_ptr + 0x10U, 0U);
        mac_mem_write16(port_ptr + 0x12U, 0U);
        mac_mem_write16(port_ptr + 0x14U, (uint16_t)g_vid_height);
        mac_mem_write16(port_ptr + 0x16U, (uint16_t)g_vid_width);
    }

    kprintf("  [VIDEO] _OpenPort(port=0x%08X) initialized (%ux%ux%u)\n",
            port_ptr, g_vid_width, g_vid_height, (uint32_t)g_vid_bpp);
}

static uint32_t g_vid_ctl_logs = 0;

int16_t video_driver_open(uint32_t pb_addr, uint32_t dce_addr) {
    if (pb_addr != 0U) {
        mac_mem_write16(pb_addr + 16U, 0U);
    }
    if (dce_addr != 0U) {
        mac_mem_write32(dce_addr + 0x2AU, NUBUS_VIDEO_FB_BASE); /* dCtlDevBase */
    }
    kprintf("  [VIDEO] Native ROM called .Display_Video_Apple_VESA Open (DCE=0x%08X) -> noErr\n",
            dce_addr);
    return 0;
}

int16_t video_driver_control(uint32_t pb_addr, uint32_t dce_addr) {
    (void)dce_addr;
    uint16_t cs_code  = mac_mem_read16(pb_addr + 26U);
    uint32_t cs_param = mac_mem_read32(pb_addr + 28U);
    if (g_vid_ctl_logs < 16U) {
        g_vid_ctl_logs++;
        kprintf("  [VIDEO] Control csCode=%u csParam=0x%08X\n", (uint32_t)cs_code, cs_param);
    }

    switch (cs_code) {
        case CSC_RESET:
        case CSC_SET_MODE:
            if (cs_param != 0U) {
                uint16_t req_mode = mac_mem_read16(cs_param + 0U);
                if (cs_code == CSC_SET_MODE && req_mode != 0U && req_mode != 0x80U) {
                    /* Lock to native VESA bit depth (Mode 0x80): reject 1/2/4/8-bpp switches */
                    mac_mem_write16(pb_addr + 16U, (uint16_t)-17); /* controlErr */
                    return -17;
                }
                mac_mem_write16(cs_param + 0U, 0x80U);               /* csMode (short @ +0) */
                mac_mem_write32(cs_param + 2U, 0U);                  /* csData (long  @ +2) */
                mac_mem_write16(cs_param + 6U, 0U);                  /* csPage (short @ +6) */
                mac_mem_write32(cs_param + 8U, NUBUS_VIDEO_FB_BASE); /* csBaseAddr (Ptr @ +8) */
            }
            break;
        case CSC_GRAY_PAGE:
            video_driver_draw_desktop_gray();
            break;
        case CSC_SET_ENTRIES:
        case CSC_DIRECT_SET_ENTRIES:
        case CSC_SET_GAMMA:
        case CSC_SET_GRAY:
        case CSC_SET_INTERRUPT:
        default:
            break;
    }
    mac_mem_write16(pb_addr + 16U, 0U); /* ioResult = noErr */
    return 0;
}

int16_t video_driver_set_depth(uint16_t new_depth) {
    /* Report success for active VESA depth (16/24/32-bit direct color) */
    (void)new_depth;
    mac_mem_write32(MAC_LM_MAIN_DEVICE, PV_VIDEO_GDEVICE_HDL);
    mac_mem_write32(MAC_LM_THE_GDEVICE, PV_VIDEO_GDEVICE_HDL);
    return 0;
}

int16_t video_driver_status(uint32_t pb_addr, uint32_t dce_addr) {
    (void)dce_addr;
    uint16_t cs_code  = mac_mem_read16(pb_addr + 26U);
    uint32_t cs_param = mac_mem_read32(pb_addr + 28U);
    if (g_vid_ctl_logs < 16U) {
        g_vid_ctl_logs++;
        kprintf("  [VIDEO] Status csCode=%u csParam=0x%08X\n", (uint32_t)cs_code, cs_param);
    }

    switch (cs_code) {
        case CSC_GET_MODE:
            if (cs_param != 0U) {
                mac_mem_write16(cs_param + 0U, 0x80U);
                mac_mem_write32(cs_param + 2U, 0U);
                mac_mem_write16(cs_param + 6U, 0U);
                mac_mem_write32(cs_param + 8U, NUBUS_VIDEO_FB_BASE);
            }
            break;
        case CSC_GET_PAGE_CNT:
            if (cs_param != 0U) {
                mac_mem_write16(cs_param + 6U, 1U);
            }
            break;
        case CSC_GET_PAGE_BASE:
        case CSC_GET_BASE_ADDR:
            if (cs_param != 0U) {
                mac_mem_write32(cs_param + 8U, NUBUS_VIDEO_FB_BASE);
            }
            break;
        case CSC_GET_CUR_MODE: /* csCode=10: VDSwitchInfoRec (csMode @+0, csData @+2, csPage @+6, csBaseAddr @+8) */
            if (cs_param != 0U) {
                mac_mem_write16(cs_param + 0U, 0x80U);               /* csMode (depth mode 0x80) */
                mac_mem_write32(cs_param + 2U, 0x80U);               /* csData (display mode ID) */
                mac_mem_write16(cs_param + 6U, 0U);                  /* csPage = 0 */
                mac_mem_write32(cs_param + 8U, NUBUS_VIDEO_FB_BASE); /* csBaseAddr = 0xFE000000 */
                mac_mem_write32(cs_param + 12U, 0U);                 /* csReserved */
            }
            break;
        case CSC_GET_NEXT_RES: /* csCode=17 (cscGetNextResolution): VDResolutionInfoRec */
            if (cs_param != 0U) {
                uint32_t prev_id = mac_mem_read32(cs_param + 0U);
                if (prev_id == 0xFFFFFFFEU || prev_id == 0U) {
                    /* kDisplayModeIDFindFirstResolution (0xFFFFFFFE) / kDisplayModeIDCurrent (0) */
                    mac_mem_write32(cs_param + 4U,  0x80U);            /* csDisplayModeID */
                    mac_mem_write32(cs_param + 8U,  g_vid_width);      /* csHorizontalPixels (800) */
                    mac_mem_write32(cs_param + 12U, g_vid_height);     /* csVerticalLines (600) */
                    mac_mem_write32(cs_param + 16U, 60U << 16);        /* csRefreshRate (60 Hz) */
                    mac_mem_write16(cs_param + 20U, 0x80U);            /* csMaxDepthMode (32-bpp) */
                    mac_mem_write32(cs_param + 22U, 0U);               /* csResolutionFlags */
                    mac_mem_write32(cs_param + 26U, 0U);               /* csReserved */
                } else {
                    /* kDisplayModeIDNoMoreResolutions (0xFFFFFFFD): terminate cleanly */
                    mac_mem_write32(cs_param + 4U,  0xFFFFFFFDU);
                    mac_mem_write32(cs_param + 8U,  0U);
                    mac_mem_write32(cs_param + 12U, 0U);
                    mac_mem_write32(cs_param + 16U, 0U);
                    mac_mem_write16(cs_param + 20U, 0U);
                    mac_mem_write32(cs_param + 22U, 0U);
                    mac_mem_write32(cs_param + 26U, 0U);
                }
            }
            break;
        case CSC_GET_CONNECTION: /* csCode=12: VDDisplayConnectInfoRec */
            if (cs_param != 0U) {
                mac_mem_write16(cs_param + 0U, 6U);          /* csDisplayType = kMultiModeCRT2Connect */
                mac_mem_write8(cs_param + 2U,  0U);          /* csConnectTaggedType */
                mac_mem_write8(cs_param + 3U,  0U);          /* csConnectTaggedData */
                mac_mem_write32(cs_param + 4U, 0x00000003U); /* csConnectFlags: valid | safe */
                mac_mem_write32(cs_param + 8U, 0U);          /* csDisplayComponent */
            }
            break;
        case CSC_GET_MODE_TIMING: /* csCode=13: VDTimingInfoRec */
            if (cs_param != 0U) {
                mac_mem_write32(cs_param + 4U,  0U);          /* csTimingReserved */
                mac_mem_write32(cs_param + 8U,  0x6465636CU); /* csTimingFormat = 'decl' */
                mac_mem_write32(cs_param + 12U, 0U);          /* csTimingData */
                mac_mem_write32(cs_param + 16U, 0x00000003U); /* csTimingFlags: valid | safe */
            }
            break;
        case CSC_GET_VIDEO_PARAMS: /* csCode=18: VDVideoParametersInfoRec (csVPBlockPtr @ +6) */
            if (cs_param != 0U) {
                uint32_t vp = mac_mem_read32(cs_param + 6U);
                if (vp >= 0x400U && vp + 50U < MAC_RAM_SIZE) {
                    uint16_t cmp_size = (g_vid_bpp == 16U) ? 5U : 8U;
                    mac_mem_write32(vp + 0x00U, 0U);
                    mac_mem_write16(vp + 0x04U, (uint16_t)(g_vid_pitch & 0x3FFFU));
                    mac_mem_write16(vp + 0x06U, 0U);
                    mac_mem_write16(vp + 0x08U, 0U);
                    mac_mem_write16(vp + 0x0AU, (uint16_t)g_vid_height);
                    mac_mem_write16(vp + 0x0CU, (uint16_t)g_vid_width);
                    mac_mem_write16(vp + 0x0EU, 0U);
                    mac_mem_write16(vp + 0x10U, 0U);
                    mac_mem_write32(vp + 0x12U, 0U);
                    mac_mem_write32(vp + 0x16U, 0x00480000U);
                    mac_mem_write32(vp + 0x1AU, 0x00480000U);
                    mac_mem_write16(vp + 0x1EU, 16U); /* RGBDirect */
                    mac_mem_write16(vp + 0x20U, g_vid_bpp);
                    mac_mem_write16(vp + 0x22U, 3U);
                    mac_mem_write16(vp + 0x24U, cmp_size);
                    mac_mem_write32(vp + 0x26U, 0U);
                }
                mac_mem_write32(cs_param + 10U, 1U); /* csPageCount = 1 */
                mac_mem_write32(cs_param + 14U, 2U); /* csDeviceType = directType */
            }
            break;
        case CSC_GET_GRAY:
            if (cs_param != 0U) {
                mac_mem_write8(cs_param + 0U, 0U); /* Color mode */
            }
            break;
        case CSC_GET_INTERRUPT:
            if (cs_param != 0U) {
                mac_mem_write8(cs_param + 0U, 0U); /* VBL interrupts enabled */
            }
            break;
        case CSC_GET_ENTRIES:
            break;
        default:
            mac_mem_write16(pb_addr + 16U, (uint16_t)-18); /* statusErr */
            return -18;
    }
    mac_mem_write16(pb_addr + 16U, 0U); /* ioResult = noErr */
    return 0;
}

int16_t video_driver_close(uint32_t pb_addr, uint32_t dce_addr) {
    (void)dce_addr;
    if (pb_addr != 0U) {
        mac_mem_write16(pb_addr + 16U, 0U);
    }
    return 0;
}
