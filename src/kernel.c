#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot/gdt_idt.h"
#include "boot/multiboot.h"
#include "cpu/musashi/m68k.h"
#include "drivers/pci.h"
#include "drivers/ps2.h"
#include "drivers/rtl8139.h"
#include "drivers/serial.h"
#include "drivers/sound.h"
#include "drivers/vesa.h"
#include "libc/string.h"
#include "mac/adb_bridge.h"
#include "mac/disk_driver.h"
#include "mac/memory.h"
#include "mac/rom_patches.h"
#include "mac/time_mgr.h"
#include "mac/traps.h"
#include "mac/via_timer.h"
#include "mac/video_driver.h"

#define QUADRA_ROM_EXPECTED_SIZE 1048576U     /* 1 MB */
#define VIA_UMA_HOLE_START       0x1E000000ULL /* 480 MB */
#define VIA_UMA_HOLE_END         0x20000000ULL /* 512 MB */

extern uint8_t _kernel_start[];
extern uint8_t _kernel_end[];

static bool range_in_e820_available(const multiboot_info_t *mbi,
                                    uint64_t start,
                                    uint64_t end) {
    if (!mbi || !(mbi->flags & MULTIBOOT_INFO_MEM_MAP) || end <= start) {
        return false;
    }
    uint32_t offset = 0;
    while (offset < mbi->mmap_length) {
        const multiboot_mmap_entry_t *entry =
            (const multiboot_mmap_entry_t *)(uintptr_t)(mbi->mmap_addr + offset);
        if (entry->type == MULTIBOOT_MEMORY_AVAILABLE &&
            start >= entry->addr &&
            end <= (entry->addr + entry->len)) {
            return true;
        }
        offset += entry->size + sizeof(entry->size);
    }
    return false;
}

static const char *mmap_type_name(uint32_t type) {
    switch (type) {
        case MULTIBOOT_MEMORY_AVAILABLE:        return "Available";
        case MULTIBOOT_MEMORY_RESERVED:         return "Reserved";
        case MULTIBOOT_MEMORY_ACPI_RECLAIMABLE: return "ACPI Reclaimable";
        case MULTIBOOT_MEMORY_NVS:              return "ACPI NVS";
        case MULTIBOOT_MEMORY_BADRAM:           return "Bad RAM";
        default:                                return "Unknown";
    }
}

static void print_memory_map(const multiboot_info_t *mbi) {
    kprintf("\n--- Multiboot Memory Map ---\n");
    if (!(mbi->flags & MULTIBOOT_INFO_MEM_MAP)) {
        kprintf("  [WARN] Multiboot memory map not provided by bootloader.\n");
        return;
    }

    uint32_t offset = 0;
    uint32_t index = 0;
    while (offset < mbi->mmap_length) {
        const multiboot_mmap_entry_t *entry =
            (const multiboot_mmap_entry_t *)(uintptr_t)(mbi->mmap_addr + offset);

        kprintf("  [%02u] Base: 0x%016llx  Len: 0x%016llx  Type: %u (%s)\n",
                index,
                entry->addr,
                entry->len,
                entry->type,
                mmap_type_name(entry->type));

        offset += entry->size + sizeof(entry->size);
        index++;
    }
}

static bool inspect_multiboot_modules(const multiboot_info_t *mbi,
                                      uint32_t *rom_phys_out,
                                      uint32_t *rom_size_out) {
    kprintf("\n--- Multiboot Modules & Quadra ROM ---\n");
    if (!(mbi->flags & MULTIBOOT_INFO_MODS) || mbi->mods_count == 0) {
        kprintf_always("  [ERROR] No Multiboot modules loaded!\n");
        return false;
    }

    kprintf("  Loaded modules: %u\n", mbi->mods_count);
    const multiboot_module_t *mods =
        (const multiboot_module_t *)(uintptr_t)mbi->mods_addr;

    const multiboot_module_t *rom_mod = NULL;
    for (uint32_t i = 0; i < mbi->mods_count; i++) {
        const char *cmdline = mods[i].cmdline
                                  ? (const char *)(uintptr_t)mods[i].cmdline
                                  : "";
        uint32_t size = mods[i].mod_end - mods[i].mod_start;
        bool in_avail = range_in_e820_available(mbi, mods[i].mod_start, mods[i].mod_end);
        bool hits_uma = ((uint64_t)mods[i].mod_start < VIA_UMA_HOLE_END) &&
                        ((uint64_t)mods[i].mod_end > VIA_UMA_HOLE_START);
        kprintf("  Module[%u]: start=0x%08x end=0x%08x size=%u bytes cmdline=\"%s\" [E820=%s%s]\n",
                i, mods[i].mod_start, mods[i].mod_end, size, cmdline,
                in_avail ? "OK" : "WARN",
                hits_uma ? ", OVERLAPS UMA HOLE!" : "");
        if (hits_uma) {
            kprintf_always("[WARN] Module[%u] overlaps 480-512 MB VIA UMA aperture (0x%08x-0x%08x)!\n",
                           i, mods[i].mod_start, mods[i].mod_end);
        }

        if (!rom_mod && (strstr(cmdline, "quadra.rom") != NULL || i == 0)) {
            rom_mod = &mods[i];
        }
    }

    if (!rom_mod) {
        kprintf_always("  [ERROR] quadra.rom module not found.\n");
        return false;
    }

    uint32_t rom_size = rom_mod->mod_end - rom_mod->mod_start;
    kprintf("  Quadra ROM physical address: 0x%08x (%u bytes, %s)\n",
            rom_mod->mod_start,
            rom_size,
            (rom_size == QUADRA_ROM_EXPECTED_SIZE) ? "OK: exact 1 MB" : "MISMATCH!");

    if (rom_phys_out) {
        *rom_phys_out = rom_mod->mod_start;
    }
    if (rom_size_out) {
        *rom_size_out = rom_size;
    }
    return true;
}

static void run_68040_runtime(void) {
    kprintf("\n--- Musashi 68040 Patched Quadra Boot ---\n");

    mac_traps_reset_stats();
    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68040);
    m68k_pulse_reset();

    kprintf("  Reset SSP: 0x%08X  Reset PC: 0x%08X  Reset SR: 0x%04X\n",
            m68k_get_reg(NULL, M68K_REG_SP),
            m68k_get_reg(NULL, M68K_REG_PC),
            m68k_get_reg(NULL, M68K_REG_SR));

    /* Enable x86 hardware interrupts (PIT 60.15 Hz VBL + PS/2 IRQ1/IRQ12) */
    x86_sti();

#ifndef RELEASE_BUILD
    uint32_t last_report_vbl    = 0;
    uint32_t stall_cycles       = 0;
    uint32_t last_disk_reads    = disk_driver_get_read_count();
    uint32_t last_fb_writes     = mac_memory_get_fb_write_count();
    bool     stall_dumped       = false;
#endif

    for (;;) {
        /* Execute a generous 68040 cycle slice for full-speed Quadra 650 execution */
        int ran = m68k_execute(32768);
        uint32_t ran_u = (uint32_t)(ran > 0 ? ran : 32768);
        via_timer_add_cycles(ran_u);

#ifndef RELEASE_BUILD
        stall_cycles += ran_u;
        /* Reset stall watchdog whenever disk I/O or framebuffer drawing occurs */
        uint32_t cur_reads = disk_driver_get_read_count();
        uint32_t cur_fb    = mac_memory_get_fb_write_count();
        if (cur_reads != last_disk_reads || cur_fb != last_fb_writes) {
            last_disk_reads = cur_reads;
            last_fb_writes  = cur_fb;
            stall_cycles    = 0;
            stall_dumped    = false;
        } else if (!stall_dumped && stall_cycles >= 500000U) {
            stall_dumped = true;
            mac_traps_dump_diagnostics("Watchdog: >500k cycles without disk read or screen draw");
        }
#endif

        /* Deliver pending 60.15 Hz VBL ticks to Mac Ticks (0x016A) & Level-1 IRQ */
        if (via_timer_service_pending_vbl()) {
#ifndef RELEASE_BUILD
            uint32_t vbl = via_timer_get_vbl_count();
            if (vbl == 61U) {
                mac_traps_dump_diagnostics("1.0s snapshot after native ROM SlotMgr & .EDisk Open");
            }
            if (vbl == 1U || (vbl - last_report_vbl) >= 60U) {
                last_report_vbl = vbl;
                if (vbl == 61U || vbl == 361U || vbl == 1261U) {
                    uint32_t gdh = mac_mem_read32(0x0CC8U);
                    uint32_t gd  = (gdh >= 0x400U && gdh < MAC_RAM_SIZE) ? mac_mem_read32(gdh) : 0U;
                    uint32_t pmh = (gd >= 0x400U && gd < MAC_RAM_SIZE) ? mac_mem_read32(gd + 0x16U) : 0U;
                    uint32_t pm  = (pmh >= 0x400U && pmh < MAC_RAM_SIZE) ? mac_mem_read32(pmh) : 0U;
                    kprintf("  [VID-STATE] VBL=%u ScrnBase=0x%08X ScreenRow=%u GD=0x%08X(type=%u,mode=0x%X) PM=0x%08X(base=0x%08X,rowB=0x%04X,pType=%u,pSize=%u)\n",
                            vbl, mac_mem_read32(0x0824U), (uint32_t)mac_mem_read16(0x0106U),
                            gd, gd ? (uint32_t)mac_mem_read16(gd + 4U) : 0U,
                            gd ? mac_mem_read32(gd + 0x2AU) : 0U,
                            pm, pm ? mac_mem_read32(pm + 0U) : 0U,
                            pm ? (uint32_t)mac_mem_read16(pm + 4U) : 0U,
                            pm ? (uint32_t)mac_mem_read16(pm + 0x1EU) : 0U,
                            pm ? (uint32_t)mac_mem_read16(pm + 0x20U) : 0U);
                    uint32_t sysz  = mac_mem_read32(0x02A6U);
                    uint32_t sbkl  = (sysz > 0U && sysz < MAC_RAM_SIZE) ? mac_mem_read32(sysz) : 0U;
                    uint32_t appz  = mac_mem_read32(0x02AAU);
                    uint32_t abkl  = (appz > 0U && appz < MAC_RAM_SIZE) ? mac_mem_read32(appz) : 0U;
                    uint32_t thez  = mac_mem_read32(0x0118U);
                    uint32_t bglobs = mac_mem_read32(MAC_LM_BOOT_GLOBS);
                    kprintf("  [MEM-STATE] VBL=%u MemTop=0x%08X PhysTop=0x%08X BufPtr=0x%08X HeapEnd=0x%08X TheZone=0x%08X ApplLimit=0x%08X\n",
                            vbl,
                            mac_mem_read32(MAC_LM_MEM_TOP),
                            mac_mem_read32(MAC_LM_PHYS_MEM_TOP),
                            mac_mem_read32(MAC_LM_BUF_PTR),
                            mac_mem_read32(0x0114U),
                            thez,
                            mac_mem_read32(0x0130U));
                    kprintf("  [MEM-ZONES] VBL=%u SysZone=0x%08X(bkLim=0x%08X) ApplZone=0x%08X(bkLim=0x%08X) BootGlobs=0x%08X\n",
                            vbl, sysz, sbkl, appz, abkl, bglobs);
                }
                kprintf("  [HEARTBEAT] VBL=%u Ticks=0x%08X PC=0x%08X A-Line=%u EmulOp=%u CacheOp=%u TM=%u DiskR=%u FBW=%u\n",
                        vbl,
                        mac_mem_read32(MAC_LM_TICKS),
                        m68k_get_reg(NULL, M68K_REG_PC),
                        mac_traps_get_aline_count(),
                        mac_traps_get_emulop_count(),
                        mac_traps_get_cacheop_count(),
                        time_mgr_get_fired_count(),
                        disk_driver_get_read_count(),
                        mac_memory_get_fb_write_count());
            }
#endif
        }

        /* Drain PS/2 input queues even between VBL ticks */
        adb_bridge_poll();
    }
}

void kmain(uint32_t magic, uint32_t mboot_addr) {
    serial_init();
    gdt_idt_init();

    kprintf_always("=====================================================\n");
    kprintf_always("  Project Star Trek Redux - Bare-Metal x86 Runtime\n");
#ifdef RELEASE_BUILD
    kprintf_always("  Mode: RELEASE (quiet/fast real-silicon runtime)\n");
#else
    kprintf_always("  Mode: DEBUG (verbose COM1 diagnostics)\n");
#endif
    kprintf_always("=====================================================\n");
    kprintf("Kernel physical range: %p - %p\n",
            (void *)_kernel_start, (void *)_kernel_end);

    if (magic != MULTIBOOT_BOOTLOADER_MAGIC) {
        kprintf_always("[ERROR] Invalid Multiboot magic: 0x%08x (expected 0x%08x)\n",
                       magic, MULTIBOOT_BOOTLOADER_MAGIC);
        return;
    }

    const multiboot_info_t *mbi = (const multiboot_info_t *)(uintptr_t)mboot_addr;
    kprintf("Multiboot magic OK: 0x%08x, info struct @ 0x%08x, flags=0x%08x\n",
            magic, mboot_addr, mbi->flags);

    /* 1. Initialize 60.15 Hz PIT/VIA VBL timer, PS/2, PCI, and Sound */
    via_timer_init();
    ps2_init();
    pci_scan_bus();
    (void)sound_init();
    (void)rtl8139_init();

    print_memory_map(mbi);

    /* 2. Initialize VESA Linear Framebuffer */
    kprintf("\n--- VESA Linear Framebuffer ---\n");
    if (mbi->flags & MULTIBOOT_INFO_FRAMEBUFFER_INFO) {
        kprintf("  Address: 0x%016llx\n", mbi->framebuffer_addr);
        kprintf("  Mode:    %ux%ux%u bpp (pitch=%u bytes, type=%u)\n",
                mbi->framebuffer_width,
                mbi->framebuffer_height,
                (uint32_t)mbi->framebuffer_bpp,
                mbi->framebuffer_pitch,
                (uint32_t)mbi->framebuffer_type);

        if (mbi->framebuffer_type == MULTIBOOT_FRAMEBUFFER_TYPE_RGB &&
            vesa_init(mbi->framebuffer_addr,
                      mbi->framebuffer_width,
                      mbi->framebuffer_height,
                      mbi->framebuffer_pitch,
                      mbi->framebuffer_bpp)) {
            kprintf("  VESA driver initialized successfully.\n");
        } else {
            kprintf_always("  [WARN] Unsupported framebuffer type/bpp for VESA driver.\n");
        }
    } else {
        kprintf_always("  [WARN] Multiboot framebuffer info not provided.\n");
    }

    /* 3. Inspect Multiboot modules (quadra.rom + optional macos81.img) */
    uint32_t rom_phys = 0;
    uint32_t rom_size = 0;
    bool rom_ok = inspect_multiboot_modules(mbi, &rom_phys, &rom_size);

    /* 4. Probe block storage backends (prefers Multiboot RAM disk over ATA/IDE) */
    disk_driver_init_backends(mbi);

    /* 5. Allocate 64 MB Mac RAM + 1 MB writable Quadra ROM, patch ROM, and boot 68040 */
    if (rom_ok && mac_memory_init(mbi, rom_phys, rom_size) && rom_patches_apply()) {
        run_68040_runtime();
    } else {
        kprintf_always("[ERROR] Skipping 68040 boot due to ROM/memory/patch failure.\n");
    }

    kprintf_always("\n[BOOT COMPLETE] Halting CPU.\n");
}
