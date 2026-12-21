#ifndef STAR_TREK_MAC_NUBUS_VIDEO_H
#define STAR_TREK_MAC_NUBUS_VIDEO_H

#include <stdint.h>

/* Slot 0x0E NuBus Address Space (Standard 32-bit Quadra NuBus) */
#define NUBUS_SLOT_BASE      0xF0000000U
#define NUBUS_SLOT_END       0xFEFFFFFFU

#define NUBUS_VIDEO_SLOT     0x0EU
#define NUBUS_VIDEO_FB_BASE  0xFE000000U
#define NUBUS_VIDEO_FB_END   0xFE7FFFFFU /* 8 MB framebuffer alias */

#define NUBUS_DECL_ROM_SIZE  0x00000800U /* Compact 2 KB Declaration ROM (Video + Ethernet) */
#define NUBUS_DECL_ROM_BASE  0xFEFFF800U /* 0xFEFFF800 .. 0xFEFFFFFF */
#define NUBUS_DECL_ROM_END   0xFEFFFFFFU

/* Build the 1 KB Slot 0x0E NuBus Declaration ROM with valid sResources & CRC */
void nubus_video_init(void);

/* Read helpers for Slot 0x0E Declaration ROM (offset 0x0000 .. 0x03FF) */
uint8_t  nubus_decl_rom_read8(uint32_t offset);
uint16_t nubus_decl_rom_read16(uint32_t offset);
uint32_t nubus_decl_rom_read32(uint32_t offset);

uint32_t nubus_video_get_crc(void);

#endif /* STAR_TREK_MAC_NUBUS_VIDEO_H */
