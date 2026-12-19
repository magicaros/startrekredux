#ifndef STAR_TREK_MULTIBOOT_H
#define STAR_TREK_MULTIBOOT_H

#include <stdint.h>

#define MULTIBOOT_BOOTLOADER_MAGIC 0x2BADB002U

#define MULTIBOOT_INFO_MEMORY           (1U << 0)
#define MULTIBOOT_INFO_BOOTDEV          (1U << 1)
#define MULTIBOOT_INFO_CMDLINE          (1U << 2)
#define MULTIBOOT_INFO_MODS             (1U << 3)
#define MULTIBOOT_INFO_MEM_MAP          (1U << 6)
#define MULTIBOOT_INFO_VBE_INFO         (1U << 11)
#define MULTIBOOT_INFO_FRAMEBUFFER_INFO (1U << 12)

#define MULTIBOOT_MEMORY_AVAILABLE        1U
#define MULTIBOOT_MEMORY_RESERVED         2U
#define MULTIBOOT_MEMORY_ACPI_RECLAIMABLE 3U
#define MULTIBOOT_MEMORY_NVS              4U
#define MULTIBOOT_MEMORY_BADRAM           5U

#define MULTIBOOT_FRAMEBUFFER_TYPE_INDEXED  0U
#define MULTIBOOT_FRAMEBUFFER_TYPE_RGB      1U
#define MULTIBOOT_FRAMEBUFFER_TYPE_EGA_TEXT 2U

typedef struct __attribute__((packed)) {
    uint32_t mod_start;
    uint32_t mod_end;
    uint32_t cmdline;
    uint32_t reserved;
} multiboot_module_t;

typedef struct __attribute__((packed)) {
    uint32_t size;
    uint64_t addr;
    uint64_t len;
    uint32_t type;
} multiboot_mmap_entry_t;

typedef struct __attribute__((packed)) {
    uint32_t flags;

    uint32_t mem_lower;
    uint32_t mem_upper;

    uint32_t boot_device;
    uint32_t cmdline;

    uint32_t mods_count;
    uint32_t mods_addr;

    uint32_t syms[4];

    uint32_t mmap_length;
    uint32_t mmap_addr;

    uint32_t drives_length;
    uint32_t drives_addr;

    uint32_t config_table;
    uint32_t boot_loader_name;
    uint32_t apm_table;

    uint32_t vbe_control_info;
    uint32_t vbe_mode_info;
    uint16_t vbe_mode;
    uint16_t vbe_interface_seg;
    uint16_t vbe_interface_off;
    uint16_t vbe_interface_len;

    uint64_t framebuffer_addr;
    uint32_t framebuffer_pitch;
    uint32_t framebuffer_width;
    uint32_t framebuffer_height;
    uint8_t  framebuffer_bpp;
    uint8_t  framebuffer_type;
    uint8_t  color_info[6];
} multiboot_info_t;

#endif /* STAR_TREK_MULTIBOOT_H */
