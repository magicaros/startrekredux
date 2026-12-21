#include "mac/memory.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cpu/musashi/m68k.h"
#include "drivers/serial.h"
#include "drivers/vesa.h"
#include "libc/string.h"
#include "mac/audio_driver.h"
#include "mac/nubus_video.h"
#include "mac/via_timer.h"

extern uint8_t _kernel_start[];
extern uint8_t _kernel_end[];

/* Top of usable RAM on 512 MB VIA C3 systems with 32 MB UMA shared video */
#define VIA_UMA_HOLE_START 0x1E000000ULL /* 480 MB */
#define VIA_UMA_HOLE_END   0x20000000ULL /* 512 MB */

static uint8_t *g_mac_ram      = NULL;
static uint32_t g_mac_ram_phys = 0;
static uint8_t *g_mac_rom      = NULL;
static uint32_t g_mac_rom_phys = 0;
static uint32_t g_mac_rom_size = 0;
static bool     g_rom_overlay  = true;

static uint32_t g_io_access_count = 0;
static uint32_t g_fb_write_count  = 0;
static uint32_t g_io_log_limit    = 48;
static uint32_t g_unmapped_logs   = 0;
static uint8_t  g_scc_reg_ptr     = 0;

static inline uint64_t align_up_u64(uint64_t val, uint64_t align) {
    return (val + align - 1ULL) & ~(align - 1ULL);
}

static inline uint16_t read_be16(const uint8_t *ptr) {
    uint16_t raw;
    memcpy(&raw, ptr, sizeof(raw));
    return __builtin_bswap16(raw);
}

static inline uint32_t read_be32(const uint8_t *ptr) {
    uint32_t raw;
    memcpy(&raw, ptr, sizeof(raw));
    return __builtin_bswap32(raw);
}

static inline void write_be16(uint8_t *ptr, uint16_t val) {
    uint16_t be = __builtin_bswap16(val);
    memcpy(ptr, &be, sizeof(be));
}

static inline void write_be32(uint8_t *ptr, uint32_t val) {
    uint32_t be = __builtin_bswap32(val);
    memcpy(ptr, &be, sizeof(be));
}

static const char *io_device_name(uint32_t addr) {
    uint32_t off = addr & 0x000FFFFFU;
    if (off < 0x02000U) {
        return "VIA1";
    } else if (off < 0x04000U) {
        return "VIA2";
    } else if (off >= 0x0C000U && off < 0x0E000U) {
        return "SCC";
    } else if (off >= 0x10000U && off < 0x12000U) {
        return "SCSI";
    } else if (off >= 0x14000U && off < 0x16000U) {
        return "ASC";
    } else if (off >= 0x1E000U && off < 0x20000U) {
        return "SWIM";
    }
    return "IO";
}

static void log_io_access(bool is_write, uint32_t size, uint32_t addr, uint32_t val) {
    g_io_access_count++;
    if (g_io_access_count <= g_io_log_limit) {
        uint32_t pc = m68k_get_reg(NULL, M68K_REG_PPC);
        if (is_write) {
            kprintf("  [IO-W%u] %-4s @ 0x%08X <= 0x%08X (PC=0x%08X)\n",
                    size, io_device_name(addr), addr, val, pc);
        } else {
            kprintf("  [IO-R%u] %-4s @ 0x%08X => 0x%08X (PC=0x%08X)\n",
                    size, io_device_name(addr), addr, val, pc);
        }
    } else if (g_io_access_count == g_io_log_limit + 1U) {
        kprintf("  [IO] Further hardware I/O logs suppressed...\n");
    }
}

typedef struct {
    uint64_t start;
    uint64_t end;
} phys_range_t;

#define MAX_EXCLUDED_RANGES 64U

static void add_excluded_range(phys_range_t *ranges, uint32_t *count,
                               uint64_t start, uint64_t end) {
    if (end <= start || *count >= MAX_EXCLUDED_RANGES) {
        return;
    }
    ranges[*count].start = start;
    ranges[*count].end   = end;
    (*count)++;
}

static uint32_t find_safe_e820_block(const multiboot_info_t *mbi,
                                     const phys_range_t *excluded,
                                     uint32_t excluded_count,
                                     uint64_t total_needed,
                                     uint64_t upper_limit) {
    uint32_t offset = 0;
    while (offset < mbi->mmap_length) {
        const multiboot_mmap_entry_t *entry =
            (const multiboot_mmap_entry_t *)(uintptr_t)(mbi->mmap_addr + offset);

        if (entry->type == MULTIBOOT_MEMORY_AVAILABLE &&
            entry->len >= total_needed &&
            entry->addr < upper_limit) {
            uint64_t reg_start = entry->addr;
            uint64_t reg_end   = entry->addr + entry->len;
            if (reg_end < reg_start || reg_end > upper_limit) {
                reg_end = upper_limit;
            }
            if (reg_start < 0x00100000ULL) {
                reg_start = 0x00100000ULL;
            }

            uint64_t cand = align_up_u64(reg_start, 0x10000ULL);
            while (cand < reg_end && (reg_end - cand) >= total_needed) {
                uint64_t cand_end = cand + total_needed;
                bool bumped = false;

                for (uint32_t i = 0; i < excluded_count; i++) {
                    if (cand < excluded[i].end && cand_end > excluded[i].start) {
                        uint64_t next = align_up_u64(excluded[i].end, 0x10000ULL);
                        if (next <= cand) {
                            /* Overflow guard */
                            cand = reg_end;
                        } else {
                            cand = next;
                        }
                        bumped = true;
                        break;
                    }
                }

                if (!bumped) {
                    return (uint32_t)cand;
                }
            }
        }

        offset += entry->size + sizeof(entry->size);
    }

    return 0U;
}

bool mac_memory_init(const multiboot_info_t *mbi,
                     uint32_t rom_phys_addr,
                     uint32_t rom_size) {
    if (!mbi || !(mbi->flags & MULTIBOOT_INFO_MEM_MAP)) {
        kprintf_always("[MEM ERROR] Multiboot memory map unavailable.\n");
        return false;
    }

    if (rom_phys_addr == 0 || rom_size == 0 || rom_size > MAC_ROM_SIZE) {
        kprintf_always("[MEM ERROR] Invalid Quadra ROM address/size (0x%08X, %u bytes).\n",
                       rom_phys_addr, rom_size);
        return false;
    }

    /* Build exclusion list: low memory, kernel, MBI/tables, modules, VESA LFB,
     * all non-type-1 E820 entries, and the VIA 32 MB UMA hole (0x1E000000-0x20000000). */
    phys_range_t excluded[MAX_EXCLUDED_RANGES];
    uint32_t excluded_count = 0;

    add_excluded_range(excluded, &excluded_count, 0x00000000ULL, 0x00100000ULL);
    add_excluded_range(excluded, &excluded_count,
                       (uint64_t)(uintptr_t)_kernel_start,
                       (uint64_t)(uintptr_t)_kernel_end);
    add_excluded_range(excluded, &excluded_count,
                       (uint64_t)(uintptr_t)mbi,
                       (uint64_t)(uintptr_t)mbi + sizeof(*mbi));
    add_excluded_range(excluded, &excluded_count,
                       (uint64_t)mbi->mmap_addr,
                       (uint64_t)mbi->mmap_addr + (uint64_t)mbi->mmap_length);
    add_excluded_range(excluded, &excluded_count,
                       (uint64_t)rom_phys_addr,
                       (uint64_t)rom_phys_addr + (uint64_t)rom_size);

    if ((mbi->flags & MULTIBOOT_INFO_MODS) && mbi->mods_count > 0U) {
        add_excluded_range(excluded, &excluded_count,
                           (uint64_t)mbi->mods_addr,
                           (uint64_t)mbi->mods_addr +
                               (uint64_t)mbi->mods_count * sizeof(multiboot_module_t));
        const multiboot_module_t *mods =
            (const multiboot_module_t *)(uintptr_t)mbi->mods_addr;
        for (uint32_t i = 0; i < mbi->mods_count; i++) {
            add_excluded_range(excluded, &excluded_count,
                               (uint64_t)mods[i].mod_start,
                               (uint64_t)mods[i].mod_end);
        }
    }

    const vesa_fb_t *fb = vesa_get_fb();
    if (fb->initialized) {
        uint64_t fb_base = (uint64_t)(uintptr_t)fb->addr;
        uint64_t fb_size = (uint64_t)fb->pitch * (uint64_t)fb->height;
        add_excluded_range(excluded, &excluded_count, fb_base, fb_base + fb_size);
    }

    /* Exclude all non-available (type != 1) E820 entries to defend against overlapping maps */
    uint32_t offset = 0;
    while (offset < mbi->mmap_length) {
        const multiboot_mmap_entry_t *entry =
            (const multiboot_mmap_entry_t *)(uintptr_t)(mbi->mmap_addr + offset);
        if (entry->type != MULTIBOOT_MEMORY_AVAILABLE && entry->len > 0ULL &&
            entry->addr < 0x100000000ULL) {
            uint64_t end = entry->addr + entry->len;
            if (end < entry->addr || end > 0x100000000ULL) {
                end = 0x100000000ULL;
            }
            add_excluded_range(excluded, &excluded_count, entry->addr, end);
        }
        offset += entry->size + sizeof(entry->size);
    }

    /* Always guard the 480-512 MB VIA UMA stolen video aperture (0x1E000000-0x1FFFFFFF) */
    add_excluded_range(excluded, &excluded_count, VIA_UMA_HOLE_START, VIA_UMA_HOLE_END);

    /* Need 64 MB Mac RAM + 1 MB writable Quadra ROM copy = 65 MB */
    const uint32_t total_needed = MAC_RAM_SIZE + MAC_ROM_SIZE;

    /* Pass 1: Strictly below 480 MB (0x1E000000) for 512 MB / 32 MB UMA VIA C3 safety */
    uint32_t base_phys = find_safe_e820_block(mbi, excluded, excluded_count,
                                              (uint64_t)total_needed, VIA_UMA_HOLE_START);
    /* Pass 2: Fallback above 512 MB only on >512 MB systems if <480 MB is full */
    if (base_phys == 0U) {
        base_phys = find_safe_e820_block(mbi, excluded, excluded_count,
                                         (uint64_t)total_needed, 0x100000000ULL);
    }

    if (base_phys == 0U) {
        kprintf_always("[MEM ERROR] Could not allocate %u MB contiguous type-1 RAM (UMA-safe).\n",
                       (total_needed / (1024U * 1024U)));
        return false;
    }

    g_mac_ram_phys    = base_phys;
    g_mac_ram         = (uint8_t *)(uintptr_t)g_mac_ram_phys;
    g_mac_rom_phys    = base_phys + MAC_RAM_SIZE;
    g_mac_rom         = (uint8_t *)(uintptr_t)g_mac_rom_phys;
    g_mac_rom_size    = rom_size;
    g_rom_overlay     = true;
    g_io_access_count = 0;
    g_unmapped_logs   = 0;

    kprintf("\n--- 68040 Physical Memory Map ---\n");
    kprintf("  Mac RAM (%u MB):  68k 0x%08X-0x%08X -> Host 0x%08X-0x%08X%s\n",
            MAC_RAM_SIZE / (1024U * 1024U),
            MAC_RAM_BASE, MAC_RAM_BASE + MAC_RAM_SIZE - 1U,
            g_mac_ram_phys, g_mac_ram_phys + MAC_RAM_SIZE - 1U,
            ((uint64_t)g_mac_ram_phys + total_needed <= VIA_UMA_HOLE_START)
                ? " [below 480 MB UMA hole]" : "");
    kprintf("  Quadra ROM (1 MB): 68k 0x%08X-0x%08X -> Host 0x%08X-0x%08X (writable copy)\n",
            MAC_ROM_BASE, MAC_ROM_BASE + g_mac_rom_size - 1U,
            g_mac_rom_phys, g_mac_rom_phys + g_mac_rom_size - 1U);
    kprintf("  Reset Overlay:    ACTIVE (0x00000000-0x000FFFFF -> Quadra ROM)\n");
    kprintf("  Hardware I/O:     68k 0x%08X-0x%08X (VIA1/VIA2/stubs)\n",
            MAC_IO_BASE, MAC_IO_END);

    if (fb->initialized) {
        uint32_t fb_bytes = fb->pitch * fb->height;
        kprintf("  VESA Framebuffer: 68k 0x%08X-0x%08X -> Host %p (%ux%ux%u)\n",
                MAC_FB_BASE, MAC_FB_BASE + fb_bytes - 1U,
                (const void *)fb->addr, fb->width, fb->height, (uint32_t)fb->bpp);
    }

    kprintf("  Zero-initializing %u MB Mac RAM & copying Quadra ROM...",
            MAC_RAM_SIZE / (1024U * 1024U));
    memset(g_mac_ram, 0, MAC_RAM_SIZE);
    memcpy(g_mac_rom, (const void *)(uintptr_t)rom_phys_addr, g_mac_rom_size);
    kprintf(" done.\n");

    return true;
}

bool mac_memory_overlay_enabled(void) {
    return g_rom_overlay;
}

void mac_memory_set_overlay(bool enabled) {
    if (g_rom_overlay != enabled) {
        g_rom_overlay = enabled;
        kprintf("  [MEM] ROM reset overlay %s.\n", enabled ? "ENABLED" : "DISABLED");
    }
}

uint32_t mac_memory_get_ram_phys(void) {
    return g_mac_ram_phys;
}

uint32_t mac_memory_get_rom_phys(void) {
    return g_mac_rom_phys;
}

uint32_t mac_memory_get_io_access_count(void) {
    return g_io_access_count;
}

uint32_t mac_memory_get_fb_write_count(void) {
    return g_fb_write_count;
}

uint8_t *mac_mem_ram_ptr(void) {
    return g_mac_ram;
}

uint8_t *mac_mem_rom_ptr(void) {
    return g_mac_rom;
}

uint32_t mac_mem_rom_size(void) {
    return g_mac_rom_size;
}

/* Host-side big-endian Mac RAM accessors (always access Mac RAM directly) */
uint8_t mac_mem_read8(uint32_t addr) {
    if (g_mac_ram && addr < MAC_RAM_SIZE) {
        return g_mac_ram[addr];
    }
    return 0;
}

uint16_t mac_mem_read16(uint32_t addr) {
    if (g_mac_ram && addr + 2U <= MAC_RAM_SIZE) {
        return read_be16(g_mac_ram + addr);
    }
    return 0;
}

uint32_t mac_mem_read32(uint32_t addr) {
    if (g_mac_ram && addr + 4U <= MAC_RAM_SIZE) {
        return read_be32(g_mac_ram + addr);
    }
    return 0;
}

void mac_mem_write8(uint32_t addr, uint8_t val) {
    if (g_mac_ram && addr < MAC_RAM_SIZE) {
        g_mac_ram[addr] = val;
    }
}

void mac_mem_write16(uint32_t addr, uint16_t val) {
    if (g_mac_ram && addr + 2U <= MAC_RAM_SIZE) {
        write_be16(g_mac_ram + addr, val);
    }
}

void mac_mem_write32(uint32_t addr, uint32_t val) {
    if (g_mac_ram && addr + 4U <= MAC_RAM_SIZE) {
        write_be32(g_mac_ram + addr, val);
    }
}

static const uint8_t *resolve_read_ptr(uint32_t addr, uint32_t size) {
    if (g_rom_overlay && addr < g_mac_rom_size && (addr + size) <= g_mac_rom_size) {
        return g_mac_rom + addr;
    }
    if (addr < MAC_RAM_SIZE && (addr + size) <= MAC_RAM_SIZE) {
        return g_mac_ram + addr;
    }
    if (addr >= MAC_ROM_BASE && addr < (MAC_ROM_BASE + g_mac_rom_size)) {
        uint32_t off = addr - MAC_ROM_BASE;
        if (off + size <= g_mac_rom_size) {
            return g_mac_rom + off;
        }
    }
    return NULL;
}

static uint8_t *resolve_write_ptr(uint32_t addr, uint32_t size) {
    if (addr < MAC_RAM_SIZE && (addr + size) <= MAC_RAM_SIZE) {
        if (g_rom_overlay && addr < g_mac_rom_size) {
            return NULL;
        }
        return g_mac_ram + addr;
    }
    return NULL;
}

/* ========================================================================
 * VESA Linear Framebuffer 68k Bus Helpers (0x51000000)
 *
 * Mac 32-bit DirectColor pixel: big-endian 0x00RRGGBB (bytes: 00, R, G, B).
 * x86 VESA 32bpp pixel:         little-endian 0x00RRGGBB (bytes: B, G, R, 00).
 * Thus a 32-bit host write of `value` directly aligns R, G, B channels, while
 * 8-bit/16-bit accesses XOR the intra-word offset to remain coherent.
 * ======================================================================== */

static inline bool fb_in_range(uint32_t addr, uint32_t size, uint32_t *off_out) {
    const vesa_fb_t *fb = vesa_get_fb();
    if (!fb->initialized) {
        return false;
    }
    uint32_t fb_bytes = fb->pitch * fb->height;
    /* Primary 68k framebuffer mapping @ 0x51000000 */
    if (addr >= MAC_FB_BASE && addr < (MAC_FB_BASE + MAC_FB_MAX_SIZE)) {
        uint32_t off = addr - MAC_FB_BASE;
        if (off < fb_bytes && (off + size) <= fb_bytes) {
            *off_out = off;
            return true;
        }
    }
    /* Slot 0x0E NuBus framebuffer alias @ 0xFE000000 */
    if (addr >= NUBUS_VIDEO_FB_BASE && addr <= NUBUS_VIDEO_FB_END) {
        uint32_t off = addr - NUBUS_VIDEO_FB_BASE;
        if (off < fb_bytes && (off + size) <= fb_bytes) {
            *off_out = off;
            return true;
        }
    }
    return false;
}

/* ========================================================================
 * Musashi 68k Bus Callbacks
 * ======================================================================== */

unsigned int m68k_read_memory_8(unsigned int address) {
    uint32_t addr = (uint32_t)address;
    const uint8_t *p = resolve_read_ptr(addr, 1U);
    if (p) {
        return (unsigned int)(*p);
    }

    uint32_t fb_off = 0;
    if (fb_in_range(addr, 1U, &fb_off)) {
        const vesa_fb_t *fb = vesa_get_fb();
        uint32_t idx = (fb->bpp == 32U) ? (fb_off ^ 3U) : fb_off;
        return (unsigned int)fb->addr[idx];
    }

    if (addr >= NUBUS_DECL_ROM_BASE && addr <= NUBUS_DECL_ROM_END) {
        return (unsigned int)nubus_decl_rom_read8(addr - NUBUS_DECL_ROM_BASE);
    }
    if (addr >= NUBUS_SLOT_BASE && addr <= NUBUS_SLOT_END) {
        return 0xFFU;
    }

    if (addr >= MAC_IO_BASE && addr <= MAC_IO_END) {
        uint32_t off = addr & 0x000FFFFFU;
        uint32_t val = 0;
        if (off < 0x04000U) {
            val = via_timer_read8(addr);
        } else if (off >= 0x0C000U && off < 0x0E000U) {
            /* Zilog 8530 SCC read: RR0=0x5C (EOM|SyncHunt|DCD|TxEmpty), RR1=0x01 (AllSent) */
            if ((off & 0x0004U) == 0U) {
                uint8_t reg = g_scc_reg_ptr;
                g_scc_reg_ptr = 0U;
                if (reg == 0U) {
                    val = 0x5CU;
                } else if (reg == 1U) {
                    val = 0x01U;
                } else {
                    val = 0x00U;
                }
            } else {
                val = 0x00U;
            }
        } else if (off >= 0x14000U && off < 0x16000U) {
            val = audio_asc_read8(addr);
        }
        log_io_access(false, 8, addr, val);
        return val;
    }

    if (g_unmapped_logs < 32U) {
        g_unmapped_logs++;
        kprintf("  [MEM-R8] Unmapped read @ 0x%08X (PC=0x%08X)\n",
                addr, m68k_get_reg(NULL, M68K_REG_PPC));
    }
    return 0;
}

unsigned int m68k_read_memory_16(unsigned int address) {
    uint32_t addr = (uint32_t)address;
    const uint8_t *p = resolve_read_ptr(addr, 2U);
    if (p) {
        return (unsigned int)read_be16(p);
    }

    uint32_t fb_off = 0;
    if (fb_in_range(addr, 2U, &fb_off)) {
        const vesa_fb_t *fb = vesa_get_fb();
        uint32_t idx = (fb->bpp == 32U) ? (fb_off ^ 2U) : fb_off;
        uint16_t raw;
        memcpy(&raw, fb->addr + idx, sizeof(raw));
        return (unsigned int)raw;
    }

    if (addr >= NUBUS_DECL_ROM_BASE && addr <= NUBUS_DECL_ROM_END) {
        return (unsigned int)nubus_decl_rom_read16(addr - NUBUS_DECL_ROM_BASE);
    }
    if (addr >= NUBUS_SLOT_BASE && addr <= NUBUS_SLOT_END) {
        return 0xFFFFU;
    }

    if (addr >= MAC_IO_BASE && addr <= MAC_IO_END) {
        uint32_t off = addr & 0x000FFFFFU;
        uint32_t val = 0;
        if (off < 0x04000U) {
            val = ((uint32_t)via_timer_read8(addr) << 8) | via_timer_read8(addr + 1U);
        }
        log_io_access(false, 16, addr, val);
        return val;
    }

    if (g_unmapped_logs < 32U) {
        g_unmapped_logs++;
        kprintf("  [MEM-R16] Unmapped read @ 0x%08X (PC=0x%08X)\n",
                addr, m68k_get_reg(NULL, M68K_REG_PPC));
    }
    return 0;
}

unsigned int m68k_read_memory_32(unsigned int address) {
    uint32_t addr = (uint32_t)address;
    const uint8_t *p = resolve_read_ptr(addr, 4U);
    if (p) {
        return (unsigned int)read_be32(p);
    }

    uint32_t fb_off = 0;
    if (fb_in_range(addr, 4U, &fb_off)) {
        const vesa_fb_t *fb = vesa_get_fb();
        uint32_t raw;
        memcpy(&raw, fb->addr + fb_off, sizeof(raw));
        return (unsigned int)raw;
    }

    if (addr >= NUBUS_DECL_ROM_BASE && addr <= NUBUS_DECL_ROM_END) {
        return (unsigned int)nubus_decl_rom_read32(addr - NUBUS_DECL_ROM_BASE);
    }
    if (addr >= NUBUS_SLOT_BASE && addr <= NUBUS_SLOT_END) {
        return 0xFFFFFFFFU;
    }

    if (addr >= MAC_IO_BASE && addr <= MAC_IO_END) {
        uint32_t val = 0;
        log_io_access(false, 32, addr, val);
        return val;
    }

    if (g_unmapped_logs < 32U) {
        g_unmapped_logs++;
        kprintf("  [MEM-R32] Unmapped read @ 0x%08X (PC=0x%08X)\n",
                addr, m68k_get_reg(NULL, M68K_REG_PPC));
    }
    return 0;
}

void m68k_write_memory_8(unsigned int address, unsigned int value) {
    uint32_t addr = (uint32_t)address;
    uint8_t *p = resolve_write_ptr(addr, 1U);
    if (p) {
        *p = (uint8_t)(value & 0xFFU);
        return;
    }

    uint32_t fb_off = 0;
    if (fb_in_range(addr, 1U, &fb_off)) {
        const vesa_fb_t *fb = vesa_get_fb();
        uint32_t idx = (fb->bpp == 32U) ? (fb_off ^ 3U) : fb_off;
        fb->addr[idx] = (uint8_t)(value & 0xFFU);
        g_fb_write_count++;
        return;
    }

    if (addr >= MAC_IO_BASE && addr <= MAC_IO_END) {
        uint8_t v8 = (uint8_t)(value & 0xFFU);
        log_io_access(true, 8, addr, v8);
        uint32_t off = addr & 0x000FFFFFU;
        if (off < 0x04000U) {
            via_timer_write8(addr, v8);
        } else if (off >= 0x0C000U && off < 0x0E000U) {
            /* Zilog 8530 SCC control write: latch register index when ptr==0, else clear */
            if ((off & 0x0004U) == 0U) {
                if (g_scc_reg_ptr == 0U) {
                    g_scc_reg_ptr = v8 & 0x0FU;
                } else {
                    g_scc_reg_ptr = 0U;
                }
            }
        } else if (off >= 0x14000U && off < 0x16000U) {
            audio_asc_write8(addr, v8);
        }
        if (g_rom_overlay && off == 0x01E00U && ((v8 & 0x10U) == 0U)) {
            mac_memory_set_overlay(false);
        }
        return;
    }

    if (g_unmapped_logs < 32U) {
        g_unmapped_logs++;
        kprintf("  [MEM-W8] Unmapped/ROM write @ 0x%08X <= 0x%02X (PC=0x%08X)\n",
                addr, value & 0xFFU, m68k_get_reg(NULL, M68K_REG_PPC));
    }
}

void m68k_write_memory_16(unsigned int address, unsigned int value) {
    uint32_t addr = (uint32_t)address;
    uint8_t *p = resolve_write_ptr(addr, 2U);
    if (p) {
        write_be16(p, (uint16_t)(value & 0xFFFFU));
        return;
    }

    uint32_t fb_off = 0;
    if (fb_in_range(addr, 2U, &fb_off)) {
        const vesa_fb_t *fb = vesa_get_fb();
        uint32_t idx = (fb->bpp == 32U) ? (fb_off ^ 2U) : fb_off;
        uint16_t v16 = (uint16_t)(value & 0xFFFFU);
        memcpy(fb->addr + idx, &v16, sizeof(v16));
        g_fb_write_count++;
        return;
    }

    if (addr >= MAC_IO_BASE && addr <= MAC_IO_END) {
        log_io_access(true, 16, addr, value & 0xFFFFU);
        uint32_t off = addr & 0x000FFFFFU;
        if (off < 0x04000U) {
            via_timer_write8(addr, (uint8_t)((value >> 8) & 0xFFU));
        } else if (off >= 0x14000U && off < 0x16000U) {
            audio_asc_write8(addr, (uint8_t)((value >> 8) & 0xFFU));
            audio_asc_write8(addr + 1U, (uint8_t)(value & 0xFFU));
        }
        if (g_rom_overlay && off == 0x01E00U && ((value & 0x10U) == 0U)) {
            mac_memory_set_overlay(false);
        }
        return;
    }

    if (g_unmapped_logs < 32U) {
        g_unmapped_logs++;
        kprintf("  [MEM-W16] Unmapped/ROM write @ 0x%08X <= 0x%04X (PC=0x%08X)\n",
                addr, value & 0xFFFFU, m68k_get_reg(NULL, M68K_REG_PPC));
    }
}

void m68k_write_memory_32(unsigned int address, unsigned int value) {
    uint32_t addr = (uint32_t)address;
    uint8_t *p = resolve_write_ptr(addr, 4U);
    if (p) {
        write_be32(p, (uint32_t)value);
        return;
    }

    uint32_t fb_off = 0;
    if (fb_in_range(addr, 4U, &fb_off)) {
        const vesa_fb_t *fb = vesa_get_fb();
        uint32_t v32 = (uint32_t)value;
        memcpy(fb->addr + fb_off, &v32, sizeof(v32));
        g_fb_write_count++;
        return;
    }

    if (addr >= MAC_IO_BASE && addr <= MAC_IO_END) {
        log_io_access(true, 32, addr, (uint32_t)value);
        uint32_t off = addr & 0x000FFFFFU;
        if (off >= 0x14000U && off < 0x16000U) {
            audio_asc_write8(addr,      (uint8_t)((value >> 24) & 0xFFU));
            audio_asc_write8(addr + 1U, (uint8_t)((value >> 16) & 0xFFU));
            audio_asc_write8(addr + 2U, (uint8_t)((value >> 8)  & 0xFFU));
            audio_asc_write8(addr + 3U, (uint8_t)(value         & 0xFFU));
        }
        if (g_rom_overlay && off == 0x01E00U && ((value & 0x10U) == 0U)) {
            mac_memory_set_overlay(false);
        }
        return;
    }

    if (g_unmapped_logs < 32U) {
        g_unmapped_logs++;
        kprintf("  [MEM-W32] Unmapped/ROM write @ 0x%08X <= 0x%08X (PC=0x%08X)\n",
                addr, (uint32_t)value, m68k_get_reg(NULL, M68K_REG_PPC));
    }
}

/* Disassembler memory readers (side-effect free, no I/O logging) */
unsigned int m68k_read_disassembler_8(unsigned int address) {
    const uint8_t *p = resolve_read_ptr((uint32_t)address, 1U);
    return p ? (unsigned int)(*p) : 0U;
}

unsigned int m68k_read_disassembler_16(unsigned int address) {
    const uint8_t *p = resolve_read_ptr((uint32_t)address, 2U);
    return p ? (unsigned int)read_be16(p) : 0U;
}

unsigned int m68k_read_disassembler_32(unsigned int address) {
    const uint8_t *p = resolve_read_ptr((uint32_t)address, 4U);
    return p ? (unsigned int)read_be32(p) : 0U;
}
