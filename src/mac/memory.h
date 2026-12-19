#ifndef STAR_TREK_MAC_MEMORY_H
#define STAR_TREK_MAC_MEMORY_H

#include <stdbool.h>
#include <stdint.h>

#include "boot/multiboot.h"

#define MAC_RAM_BASE        0x00000000U
#define MAC_RAM_SIZE        (64U * 1024U * 1024U) /* 64 MB */

#define MAC_ROM_BASE        0x40800000U
#define MAC_ROM_SIZE        (1U * 1024U * 1024U)  /* 1 MB */

#define MAC_IO_BASE         0x50000000U
#define MAC_IO_END          0x50FFFFFFU

#define MAC_FB_BASE         0x51000000U
#define MAC_FB_MAX_SIZE     (8U * 1024U * 1024U)  /* Up to 8 MB VESA LFB */

/* Mac Low-Memory Globals (classic 68k Macintosh architecture) */
#define MAC_LM_SCREEN_ROW   0x0106U  /* uint16_t: rowBytes of main screen */
#define MAC_LM_MEM_TOP      0x0108U  /* uint32_t: top of RAM (32 MB) */
#define MAC_LM_BUF_PTR      0x010CU  /* uint32_t: top of application/system memory */
#define MAC_LM_UTABLE_BASE  0x011CU  /* uint32_t: pointer to Unit Table */
#define MAC_LM_CPU_FLAG     0x012FU  /* uint8_t:  4 = 68040 */
#define MAC_LM_EVENT_QUEUE  0x014AU  /* QHdr:     Event Manager queue */
#define MAC_LM_TICKS        0x016AU  /* uint32_t: 60.15 Hz tick counter */
#define MAC_LM_MB_STATE     0x0172U  /* uint8_t:  mouse button state (0x80=up, 0x00=down) */
#define MAC_LM_KEY_MAP      0x0174U  /* uint8_t[16]: 128-bit keyboard state bitmap */
#define MAC_LM_UNIT_NTRY    0x01D2U  /* uint16_t: number of entries in Unit Table */
#define MAC_LM_TIME         0x020CU  /* uint32_t: seconds since 1904-01-01 */
#define MAC_LM_ROM_BASE     0x02AEU  /* uint32_t: ROM base address (0x40800000) */
#define MAC_LM_RAM_BASE     0x02B2U  /* uint32_t: RAM base address */
#define MAC_LM_DRV_Q_HDR    0x0308U  /* QHdr:     Drive Queue header */
#define MAC_LM_SCRN_BASE    0x0824U  /* uint32_t: base address of main screen */
#define MAC_LM_MTEMP        0x0828U  /* Point:    raw mouse location (Y16, X16) */
#define MAC_LM_RAW_MOUSE    0x082CU  /* Point:    un-jerked mouse location */
#define MAC_LM_MOUSE        0x0830U  /* Point:    processed mouse location */
#define MAC_LM_MAIN_DEVICE  0x08A4U  /* GDHandle: main GDevice handle */
#define MAC_LM_DEVICE_LIST  0x08A8U  /* GDHandle: head of GDevice list */
#define MAC_LM_CRSR_NEW     0x08CEU  /* uint8_t:  cursor changed flag */
#define MAC_LM_CRSR_COUPLE  0x08CFU  /* uint8_t:  cursor coupled to mouse flag */
#define MAC_LM_MMU_32BIT    0x0CB3U  /* uint8_t:  1 = 32-bit addressing active */
#define MAC_LM_THE_GDEVICE  0x0CC8U  /* GDHandle: current active GDevice */
#define MAC_LM_BOOT_GLOBS   0x0DDCU  /* uint32_t: BootGlobs pointer */
#define MAC_LM_PHYS_MEM_TOP 0x1EF8U  /* uint32_t: physical RAM top (32 MB) */

/* Reserved high-RAM area for paravirtualized driver stubs, DCEs, GDevice, BootGlobs */
#define MAC_PV_AREA_BASE    0x03F80000U /* 512 KB below 64 MB top */

bool     mac_memory_init(const multiboot_info_t *mbi,
                         uint32_t rom_phys_addr,
                         uint32_t rom_size);

bool     mac_memory_overlay_enabled(void);
void     mac_memory_set_overlay(bool enabled);
uint32_t mac_memory_get_ram_phys(void);
uint32_t mac_memory_get_rom_phys(void);
uint32_t mac_memory_get_io_access_count(void);
uint32_t mac_memory_get_fb_write_count(void);

uint8_t *mac_mem_ram_ptr(void);
uint8_t *mac_mem_rom_ptr(void);
uint32_t mac_mem_rom_size(void);

/* Host-side big-endian Mac RAM accessors */
uint8_t  mac_mem_read8(uint32_t addr);
uint16_t mac_mem_read16(uint32_t addr);
uint32_t mac_mem_read32(uint32_t addr);
void     mac_mem_write8(uint32_t addr, uint8_t val);
void     mac_mem_write16(uint32_t addr, uint16_t val);
void     mac_mem_write32(uint32_t addr, uint32_t val);

#endif /* STAR_TREK_MAC_MEMORY_H */
