#ifndef STAR_TREK_MAC_VIDEO_DRIVER_H
#define STAR_TREK_MAC_VIDEO_DRIVER_H

#include <stdbool.h>
#include <stdint.h>

/* Unit table slot for .Display_Video (refNum = -49 => unit 48) */
#define MAC_VIDEO_UNIT_NUM   48U
#define MAC_VIDEO_REFNUM     ((int16_t)(-1 - (int16_t)MAC_VIDEO_UNIT_NUM))

/* Video driver Control/Status csCodes (Inside Macintosh: Designing Cards & Drivers) */
#define CSC_RESET            0U
#define CSC_KILL_IO          1U
#define CSC_SET_MODE         2U
#define CSC_SET_ENTRIES      3U
#define CSC_SET_GAMMA        4U
#define CSC_GRAY_PAGE        5U
#define CSC_SET_GRAY         6U
#define CSC_SET_INTERRUPT    7U
#define CSC_DIRECT_SET_ENTRIES 8U
#define CSC_GET_MODE         2U
#define CSC_GET_ENTRIES      3U
#define CSC_GET_PAGE_CNT     4U
#define CSC_GET_PAGE_BASE    5U
#define CSC_GET_GRAY         6U
#define CSC_GET_INTERRUPT    7U
#define CSC_GET_CUR_MODE     10U
#define CSC_GET_BASE_ADDR    11U
#define CSC_GET_CONNECTION   12U
#define CSC_GET_MODE_TIMING  13U
#define CSC_GET_NEXT_RES     17U
#define CSC_GET_VIDEO_PARAMS 18U

void video_driver_install(void);

/* QuickDraw A-line hooks */
void video_driver_handle_initgraf(void);
void video_driver_handle_openport(void);
int16_t video_driver_set_depth(uint16_t new_depth);

/* Driver DCE entry-point handlers (invoked via EMUL_OP 0x7110..0x7114) */
int16_t video_driver_open(uint32_t pb_addr, uint32_t dce_addr);
int16_t video_driver_control(uint32_t pb_addr, uint32_t dce_addr);
int16_t video_driver_status(uint32_t pb_addr, uint32_t dce_addr);
int16_t video_driver_close(uint32_t pb_addr, uint32_t dce_addr);

/* Boot visual indicators rendered via 68k framebuffer address 0x51000000 */
void video_driver_draw_desktop_gray(void);
void video_driver_draw_boot_icon(bool happy_mac, bool blink_phase);

#endif /* STAR_TREK_MAC_VIDEO_DRIVER_H */
