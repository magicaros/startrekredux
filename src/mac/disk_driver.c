#include "mac/disk_driver.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cpu/musashi/m68k.h"
#include "drivers/ahci.h"
#include "drivers/ide.h"
#include "drivers/serial.h"
#include "libc/string.h"
#include "mac/memory.h"
#include "mac/traps.h"
#include "mac/video_driver.h"

#define SECTOR_SIZE 512U

/* High-RAM layout for Block Disk Driver inside MAC_PV_AREA_BASE */
#define PV_DISK_DRVR_HEADER (MAC_PV_AREA_BASE + 0x3500U)
#define PV_DISK_DCE         (MAC_PV_AREA_BASE + 0x3600U)
#define PV_DISK_DCE_HANDLE  (MAC_PV_AREA_BASE + 0x3680U)
#define PV_DISK_DQE         (MAC_PV_AREA_BASE + 0x3700U)

static disk_volume_t g_boot_vol;
static uint8_t      *g_ramdisk_base    = NULL;
static uint64_t      g_ramdisk_sectors = 0;
static uint32_t      g_disk_read_count = 0;

/* Optional secondary FAT32 host-transfer volume */
static bool           g_fat32_found   = false;
static disk_backend_t g_fat32_backend = DISK_BACKEND_NONE;
static uint32_t       g_fat32_drive   = 0;
static uint64_t       g_fat32_lba     = 0;

static inline uint16_t be16_at(const uint8_t *p) {
    uint16_t raw;
    memcpy(&raw, p, sizeof(raw));
    return __builtin_bswap16(raw);
}

static inline uint32_t be32_at(const uint8_t *p) {
    uint32_t raw;
    memcpy(&raw, p, sizeof(raw));
    return __builtin_bswap32(raw);
}

static inline uint16_t le16_at(const uint8_t *p) {
    uint16_t raw;
    memcpy(&raw, p, sizeof(raw));
    return raw;
}

static inline uint32_t le32_at(const uint8_t *p) {
    uint32_t raw;
    memcpy(&raw, p, sizeof(raw));
    return raw;
}

static bool backend_read(disk_backend_t type, uint32_t idx, uint64_t lba, uint32_t count, void *dst) {
    switch (type) {
        case DISK_BACKEND_IDE:
            return ide_read_sectors(idx, lba, count, dst);
        case DISK_BACKEND_AHCI:
            return ahci_read_sectors(idx, lba, count, dst);
        case DISK_BACKEND_RAMDISK:
            if (!g_ramdisk_base || lba + count > g_ramdisk_sectors) {
                return false;
            }
            memcpy(dst, g_ramdisk_base + (size_t)(lba * SECTOR_SIZE), (size_t)(count * SECTOR_SIZE));
            return true;
        default:
            return false;
    }
}

static bool backend_write(disk_backend_t type, uint32_t idx, uint64_t lba, uint32_t count, const void *src) {
    switch (type) {
        case DISK_BACKEND_IDE:
            return ide_write_sectors(idx, lba, count, src);
        case DISK_BACKEND_AHCI:
            return ahci_write_sectors(idx, lba, count, src);
        case DISK_BACKEND_RAMDISK:
            if (!g_ramdisk_base || lba + count > g_ramdisk_sectors) {
                return false;
            }
            memcpy(g_ramdisk_base + (size_t)(lba * SECTOR_SIZE), src, (size_t)(count * SECTOR_SIZE));
            return true;
        default:
            return false;
    }
}

static bool backend_flush(disk_backend_t type, uint32_t idx) {
    switch (type) {
        case DISK_BACKEND_IDE:
            return ide_flush(idx);
        case DISK_BACKEND_AHCI:
            return ahci_flush(idx);
        case DISK_BACKEND_RAMDISK:
            return true;
        default:
            return false;
    }
}

static const char *backend_name(disk_backend_t type) {
    switch (type) {
        case DISK_BACKEND_IDE:     return "ATA/IDE";
        case DISK_BACKEND_AHCI:    return "SATA AHCI";
        case DISK_BACKEND_RAMDISK: return "Multiboot RAMDisk";
        default:                   return "None";
    }
}

/*
 * Probe a drive for:
 *   1) Apple Partition Map (0x4552 "ER" + 0x504D "PM" Apple_HFS partition)
 *   2) Raw HFS (0x4244 "BD") or HFS+ (0x482B "H+") volume at LBA 0
 * Also checks for a secondary FAT32 partition/BPB if not yet found.
 */
static bool probe_drive_for_hfs(disk_backend_t type, uint32_t idx,
                                uint64_t total_sectors, disk_volume_t *out) {
    uint8_t sec0[SECTOR_SIZE];
    if (!backend_read(type, idx, 0, 1, sec0)) {
        return false;
    }

    uint64_t hfs_lba = 0;
    uint16_t sig0 = be16_at(sec0);

    /* Check for Apple Partition Map */
    if (sig0 == 0x4552U) {
        uint8_t pm[SECTOR_SIZE];
        for (uint32_t p = 1U; p <= 16U; p++) {
            if (!backend_read(type, idx, p, 1, pm)) {
                break;
            }
            if (be16_at(pm) != 0x504DU) {
                break;
            }
            if (memcmp(pm + 48U, "Apple_HFS", 9U) == 0) {
                hfs_lba = be32_at(pm + 8U);
                break;
            }
        }
    }

    /* Check for FAT32 MBR partition (types 0x0B / 0x0C) or superfloppy FAT32 BPB */
    if (!g_fat32_found && le16_at(sec0 + 510U) == 0xAA55U) {
        if (memcmp(sec0 + 82U, "FAT32", 5U) == 0) {
            g_fat32_found   = true;
            g_fat32_backend = type;
            g_fat32_drive   = idx;
            g_fat32_lba     = 0;
            kprintf("[DISK] Secondary FAT32 transfer volume detected on %s[%u] @ LBA 0\n",
                    backend_name(type), idx);
        } else {
            for (uint32_t pe = 0; pe < 4U; pe++) {
                uint8_t ptype = sec0[446U + pe * 16U + 4U];
                if (ptype == 0x0BU || ptype == 0x0CU) {
                    uint32_t plba = le32_at(sec0 + 446U + pe * 16U + 8U);
                    if (plba > 0U && plba < total_sectors) {
                        g_fat32_found   = true;
                        g_fat32_backend = type;
                        g_fat32_drive   = idx;
                        g_fat32_lba     = plba;
                        kprintf("[DISK] Secondary FAT32 transfer partition detected on %s[%u] @ LBA %u\n",
                                backend_name(type), idx, plba);
                        break;
                    }
                }
            }
        }
    }

    /* Inspect HFS Master Directory Block at hfs_lba + 2 */
    uint8_t mdb[SECTOR_SIZE];
    if (hfs_lba + 2ULL < total_sectors && backend_read(type, idx, hfs_lba + 2ULL, 1, mdb)) {
        uint16_t mdb_sig = be16_at(mdb);
        if (mdb_sig == 0x4244U || mdb_sig == 0x482BU) {
            memset(out, 0, sizeof(*out));
            out->type          = type;
            out->drive_idx     = idx;
            out->total_sectors = total_sectors;
            out->hfs_start_lba = hfs_lba;
            out->hfs_valid     = true;

            uint8_t nlen = mdb[36];
            if (nlen > 27U) {
                nlen = 27U;
            }
            memcpy(out->vol_name, mdb + 37U, nlen);
            out->vol_name[nlen] = '\0';
            return true;
        }
    }

    return false;
}

void disk_driver_init_backends(const multiboot_info_t *mbi) {
    memset(&g_boot_vol, 0, sizeof(g_boot_vol));
    g_ramdisk_base    = NULL;
    g_ramdisk_sectors = 0;
    g_fat32_found     = false;

    /* 1. Prefer a Multiboot module disk image (e.g. GRUB4DOS `module /macos81.img`, > 1 MB)
     *    so we never probe or touch the host machine's physical Windows 98 FAT32 hard drive! */
    if (mbi && (mbi->flags & MULTIBOOT_INFO_MODS) && mbi->mods_count > 1U) {
        const multiboot_module_t *mods =
            (const multiboot_module_t *)(uintptr_t)mbi->mods_addr;
        for (uint32_t i = 0; i < mbi->mods_count; i++) {
            const char *cmdline = mods[i].cmdline
                                      ? (const char *)(uintptr_t)mods[i].cmdline
                                      : "";
            if (strstr(cmdline, "quadra.rom") != NULL) {
                continue;
            }
            uint32_t size = mods[i].mod_end - mods[i].mod_start;
            /* Disk images are strictly > 1 MB (quadra.rom is exactly 1 MB) */
            if (size > (1024U * 1024U)) {
                g_ramdisk_base    = (uint8_t *)(uintptr_t)mods[i].mod_start;
                g_ramdisk_sectors = size / SECTOR_SIZE;
                disk_volume_t cand;
                if (probe_drive_for_hfs(DISK_BACKEND_RAMDISK, 0, g_ramdisk_sectors, &cand)) {
                    g_boot_vol = cand;
                } else {
                    g_boot_vol.type          = DISK_BACKEND_RAMDISK;
                    g_boot_vol.drive_idx     = 0;
                    g_boot_vol.total_sectors = g_ramdisk_sectors;
                }
                kprintf("[DISK] Multiboot RAM disk preferred: \"%s\" (%u MB, physical HDD untouched)\n",
                        cmdline, size / (1024U * 1024U));
                return;
            }
        }
    }

    /* 2. Initialize real bare-metal storage controllers (IDE + AHCI) */
    (void)ide_init();
    (void)ahci_init();

    /* 3. Scan physical/virtual IDE drives first for an HFS/APM volume */
    uint32_t ide_cnt = ide_get_drive_count();
    for (uint32_t i = 0; i < ide_cnt; i++) {
        const ide_drive_info_t *d = ide_get_drive(i);
        disk_volume_t cand;
        if (d && probe_drive_for_hfs(DISK_BACKEND_IDE, i, d->total_sectors, &cand)) {
            if (!g_boot_vol.hfs_valid) {
                g_boot_vol = cand;
            }
        }
    }

    /* 4. Scan SATA AHCI drives for an HFS/APM volume */
    uint32_t ahci_cnt = ahci_get_drive_count();
    for (uint32_t i = 0; i < ahci_cnt; i++) {
        const ahci_drive_info_t *d = ahci_get_drive(i);
        disk_volume_t cand;
        if (d && probe_drive_for_hfs(DISK_BACKEND_AHCI, i, d->total_sectors, &cand)) {
            if (!g_boot_vol.hfs_valid) {
                g_boot_vol = cand;
            }
        }
    }

    if (g_boot_vol.hfs_valid) {
        kprintf("[DISK] Primary persistent HFS volume selected: %s[%u] \"%s\" (LBA %u, %u MB)\n",
                backend_name(g_boot_vol.type), g_boot_vol.drive_idx,
                g_boot_vol.vol_name, (uint32_t)g_boot_vol.hfs_start_lba,
                (uint32_t)(g_boot_vol.total_sectors / 2048ULL));
        return;
    }

    /* 5. If an unformatted IDE/AHCI drive is present, expose it as raw media */
    if (ide_cnt > 0U) {
        const ide_drive_info_t *d = ide_get_drive(0);
        g_boot_vol.type          = DISK_BACKEND_IDE;
        g_boot_vol.drive_idx     = 0;
        g_boot_vol.total_sectors = d->total_sectors;
        kprintf("[DISK] Attached raw ATA/IDE drive[0] (no HFS signature yet).\n");
        return;
    }
    if (ahci_cnt > 0U) {
        const ahci_drive_info_t *d = ahci_get_drive(0);
        g_boot_vol.type          = DISK_BACKEND_AHCI;
        g_boot_vol.drive_idx     = 0;
        g_boot_vol.total_sectors = d->total_sectors;
        kprintf("[DISK] Attached raw SATA AHCI drive[0] (no HFS signature yet).\n");
        return;
    }

    kprintf("[DISK] No bootable disk image attached (will show flashing floppy '?').\n");
}

bool disk_driver_has_media(void) {
    return (g_boot_vol.type != DISK_BACKEND_NONE) && (g_boot_vol.total_sectors > 0ULL);
}

bool disk_driver_is_bootable_hfs(void) {
    return g_boot_vol.hfs_valid;
}

bool disk_driver_has_fat32_transfer(void) {
    return g_fat32_found;
}

disk_backend_t disk_driver_get_backend(void) {
    return g_boot_vol.type;
}

uint64_t disk_driver_get_sector_count(void) {
    return g_boot_vol.total_sectors;
}

uint32_t disk_driver_get_read_count(void) {
    return g_disk_read_count;
}

bool disk_driver_read_sectors(uint64_t lba, uint32_t count, void *dst) {
    if (!disk_driver_has_media() || !dst || count == 0U) {
        return false;
    }
    bool ok = backend_read(g_boot_vol.type, g_boot_vol.drive_idx, lba, count, dst);
    if (ok) {
        g_disk_read_count += count;
    }
    return ok;
}

bool disk_driver_write_sectors(uint64_t lba, uint32_t count, const void *src) {
    if (!disk_driver_has_media() || !src || count == 0U) {
        return false;
    }
    return backend_write(g_boot_vol.type, g_boot_vol.drive_idx, lba, count, src);
}

bool disk_driver_flush(void) {
    if (!disk_driver_has_media()) {
        return false;
    }
    return backend_flush(g_boot_vol.type, g_boot_vol.drive_idx);
}

void disk_driver_install(void) {
    uint32_t hdr = PV_DISK_DRVR_HEADER;
    mac_mem_write16(hdr + 0x00U, 0x4F00U);
    mac_mem_write16(hdr + 0x02U, 0U);
    mac_mem_write16(hdr + 0x04U, 0U);
    mac_mem_write16(hdr + 0x06U, 0U);
    mac_mem_write16(hdr + 0x08U, 0x0030U);
    mac_mem_write16(hdr + 0x0AU, 0x0034U);
    mac_mem_write16(hdr + 0x0CU, 0x0038U);
    mac_mem_write16(hdr + 0x0EU, 0x003CU);
    mac_mem_write16(hdr + 0x10U, 0x0040U);

    static const char drv_name[] = ".EDisk";
    mac_mem_write8(hdr + 0x12U, 6U);
    for (uint32_t i = 0; i < 6U; i++) {
        mac_mem_write8(hdr + 0x13U + i, (uint8_t)drv_name[i]);
    }

    mac_mem_write16(hdr + 0x30U, EMUL_OP_DISK_OPEN);    mac_mem_write16(hdr + 0x32U, 0x4E75U);
    mac_mem_write16(hdr + 0x34U, EMUL_OP_DISK_PRIME);   mac_mem_write16(hdr + 0x36U, 0x4E75U);
    mac_mem_write16(hdr + 0x38U, EMUL_OP_DISK_CONTROL); mac_mem_write16(hdr + 0x3AU, 0x4E75U);
    mac_mem_write16(hdr + 0x3CU, EMUL_OP_DISK_STATUS);  mac_mem_write16(hdr + 0x3EU, 0x4E75U);
    mac_mem_write16(hdr + 0x40U, EMUL_OP_DISK_CLOSE);   mac_mem_write16(hdr + 0x42U, 0x4E75U);

    uint32_t dce = PV_DISK_DCE;
    mac_mem_write32(dce + 0x00U, hdr);
    mac_mem_write16(dce + 0x04U, 0x4F20U);
    mac_mem_write16(dce + 0x18U, (uint16_t)MAC_DISK_REFNUM);
    mac_mem_write32(PV_DISK_DCE_HANDLE, dce);

    uint32_t utable = mac_mem_read32(MAC_LM_UTABLE_BASE);
    if (utable != 0U) {
        mac_mem_write32(utable + MAC_DISK_UNIT_NUM * 4U, PV_DISK_DCE_HANDLE);
    }

    if (disk_driver_has_media()) {
        uint32_t dqe = PV_DISK_DQE;
        uint32_t secs32 = (g_boot_vol.total_sectors > 0xFFFFFFFFULL)
                              ? 0xFFFFFFFFU
                              : (uint32_t)g_boot_vol.total_sectors;

        mac_mem_write8(dqe - 4U, 0x08U);
        mac_mem_write8(dqe - 3U, 0x01U);
        mac_mem_write8(dqe - 2U, 0x01U);
        mac_mem_write8(dqe - 1U, 0x00U);

        mac_mem_write32(dqe + 0x00U, 0U);
        mac_mem_write16(dqe + 0x04U, 1U);
        mac_mem_write16(dqe + 0x06U, 8U);
        mac_mem_write16(dqe + 0x08U, (uint16_t)MAC_DISK_REFNUM);
        mac_mem_write16(dqe + 0x0AU, 0U);
        mac_mem_write16(dqe + 0x0CU, (uint16_t)(secs32 & 0xFFFFU));
        mac_mem_write16(dqe + 0x0EU, (uint16_t)(secs32 >> 16));

        mac_mem_write16(MAC_LM_DRV_Q_HDR + 0U, 0U);
        mac_mem_write32(MAC_LM_DRV_Q_HDR + 2U, dqe);
        mac_mem_write32(MAC_LM_DRV_Q_HDR + 6U, dqe);
    }

    kprintf("  [DISK] .EDisk DCE installed in UnitTable[%u] (backend=%s, media=%s)\n",
            MAC_DISK_UNIT_NUM, backend_name(g_boot_vol.type),
            disk_driver_has_media() ? "READY" : "EMPTY");
}

int16_t disk_driver_open(uint32_t pb_addr, uint32_t dce_addr) {
    (void)pb_addr;
    uint32_t ret_pc = mac_mem_read32(m68k_get_reg(NULL, M68K_REG_SP));
    int16_t refnum = (dce_addr != 0U) ? (int16_t)mac_mem_read16(dce_addr + 0x18U) : MAC_DISK_REFNUM;
    kprintf("  [DISK] Native ROM called .EDisk Open (DCE=0x%08X, refNum=%d, retPC=0x%08X, media=%s)\n",
            dce_addr, (int)refnum, ret_pc, disk_driver_has_media() ? "READY" : "EMPTY");

    /* Register Drive #8 in Drive Queue (DrvQHdr @ 0x0308) with the ROM's assigned refNum */
    if (disk_driver_has_media()) {
        uint32_t dqe = PV_DISK_DQE;
        uint32_t secs32 = (g_boot_vol.total_sectors > 0xFFFFFFFFULL)
                              ? 0xFFFFFFFFU
                              : (uint32_t)g_boot_vol.total_sectors;
        mac_mem_write8(dqe - 4U, 0x08U);
        mac_mem_write8(dqe - 3U, 0x01U);
        mac_mem_write8(dqe - 2U, 0x01U);
        mac_mem_write8(dqe - 1U, 0x00U);
        mac_mem_write32(dqe + 0x00U, mac_mem_read32(MAC_LM_DRV_Q_HDR + 2U));
        mac_mem_write16(dqe + 0x04U, 1U);
        mac_mem_write16(dqe + 0x06U, 8U);
        mac_mem_write16(dqe + 0x08U, (uint16_t)refnum);
        mac_mem_write16(dqe + 0x0AU, 0U);
        mac_mem_write16(dqe + 0x0CU, (uint16_t)(secs32 & 0xFFFFU));
        mac_mem_write16(dqe + 0x0EU, (uint16_t)(secs32 >> 16));
        mac_mem_write32(MAC_LM_DRV_Q_HDR + 2U, dqe);
        if (mac_mem_read32(MAC_LM_DRV_Q_HDR + 6U) == 0U) {
            mac_mem_write32(MAC_LM_DRV_Q_HDR + 6U, dqe);
        }
    }
    return 0;
}

int16_t disk_driver_prime(uint32_t pb_addr, uint32_t dce_addr) {
    if (!disk_driver_has_media()) {
        return -65;
    }

    uint16_t trap_word = mac_mem_read16(pb_addr + 6U);
    uint32_t io_buffer = mac_mem_read32(pb_addr + 32U);
    uint32_t req_count = mac_mem_read32(pb_addr + 36U);
    uint16_t pos_mode  = mac_mem_read16(pb_addr + 44U);
    uint32_t pos_off   = mac_mem_read32(pb_addr + 46U);
    uint32_t dctl_pos  = mac_mem_read32(dce_addr + 16U);
    bool is_write = ((trap_word & 0x00FFU) == 0x03U);

    if (io_buffer + req_count > MAC_RAM_SIZE) {
        return -50;
    }

    /* Device Manager maintains dCtlPosition (dce+16) in bytes for standard _Read/_Write.
     * Note: ioPosMode bit 6 (0x0040) is rdVerify, NOT 64-bit wide positioning! */
    uint64_t byte_pos = (uint64_t)dctl_pos;
    uint64_t lba = byte_pos / SECTOR_SIZE;
    uint32_t byte_off = (uint32_t)(byte_pos % SECTOR_SIZE);
    uint32_t num_sectors = (byte_off + req_count + SECTOR_SIZE - 1U) / SECTOR_SIZE;
    if (is_write && (byte_off != 0U || lba < 2ULL)) {
        kprintf("  [DISK-WARN] Write posMode=0x%04X posOff=0x%08X dCtlPos=0x%08X -> LBA=%u off=%u req=%u\n",
                (uint32_t)pos_mode, pos_off, dctl_pos, (uint32_t)lba, byte_off, req_count);
        if (lba < 2ULL && byte_off != 0U) {
            /* Guard boot blocks against stray unaligned writes */
            mac_mem_write16(pb_addr + 16U, 0U);
            mac_mem_write32(pb_addr + 40U, req_count);
            return 0;
        }
    }
    if (g_disk_read_count < 16U) {
        kprintf("  [DISK] Native ROM .EDisk Prime: %s LBA=%u count=%u req=%u -> ioBuf=0x%08X\n",
                is_write ? "WRITE" : "READ",
                (uint32_t)lba, num_sectors, req_count, io_buffer);
    }
    if (req_count == 0U || num_sectors == 0U) {
        mac_mem_write16(pb_addr + 16U, 0U);
        mac_mem_write32(pb_addr + 40U, 0U);
        return 0;
    }

    uint8_t *mac_ram = mac_mem_ram_ptr();
    bool ok = true;
    uint8_t bounce[SECTOR_SIZE];

    if (byte_off == 0U && (req_count % SECTOR_SIZE) == 0U) {
        /* Fast path: sector-aligned transfer */
        if (is_write) {
            ok = disk_driver_write_sectors(lba, num_sectors, mac_ram + io_buffer);
            if (ok) {
                (void)disk_driver_flush();
            }
        } else {
            ok = disk_driver_read_sectors(lba, num_sectors, mac_ram + io_buffer);
        }
    } else {
        /* Safe unaligned / partial-sector path using 512-byte bounce buffer */
        uint32_t remaining = req_count;
        uint32_t dst_off   = 0U;
        uint64_t cur_lba   = lba;
        uint32_t cur_boff  = byte_off;

        while (remaining > 0U && ok) {
            uint32_t chunk = SECTOR_SIZE - cur_boff;
            if (chunk > remaining) {
                chunk = remaining;
            }
            if (is_write) {
                if (cur_boff != 0U || chunk < SECTOR_SIZE) {
                    ok = disk_driver_read_sectors(cur_lba, 1U, bounce);
                }
                if (ok) {
                    memcpy(bounce + cur_boff, mac_ram + io_buffer + dst_off, chunk);
                    ok = disk_driver_write_sectors(cur_lba, 1U, bounce);
                }
            } else {
                ok = disk_driver_read_sectors(cur_lba, 1U, bounce);
                if (ok) {
                    memcpy(mac_ram + io_buffer + dst_off, bounce + cur_boff, chunk);
                }
            }
            dst_off   += chunk;
            remaining -= chunk;
            cur_lba   += 1ULL;
            cur_boff   = 0U;
        }
        if (ok && is_write) {
            (void)disk_driver_flush();
        }
    }

    if (!ok) {
        mac_mem_write32(pb_addr + 40U, 0U);
        return is_write ? -20 : -19;
    }

    mac_mem_write16(pb_addr + 16U, 0U); /* ioResult = noErr */
    mac_mem_write32(pb_addr + 40U, req_count);
    mac_mem_write32(dce_addr + 16U, (uint32_t)(byte_pos + req_count));
    return 0;
}

int16_t disk_driver_control(uint32_t pb_addr, uint32_t dce_addr) {
    (void)dce_addr;
    uint16_t cs_code = mac_mem_read16(pb_addr + 26U);
    int16_t err = 0;

    switch (cs_code) {
        case 1U:  /* KillIO */
        case DISK_CS_VERIFY:
        case DISK_CS_FORMAT:
        case DISK_CS_ACC_RUN:
            err = 0;
            break;
        case 21U: /* GetDriveIcon */
        case 22U: /* GetMediaIcon */
            mac_mem_write32(pb_addr + 28U, 0U);
            err = -17; /* Let Finder use default hard disk icon */
            break;
        case 23U: /* DriveInfo */
            /* Fixed internal SCSI/ATA drive: 0x00000401 */
            mac_mem_write32(pb_addr + 28U, 0x00000401U);
            err = 0;
            break;
        case DISK_CS_EJECT:
            err = -65;
            break;
        default:
            err = -17;
            break;
    }
    mac_mem_write16(pb_addr + 16U, (uint16_t)err);
    return err;
}

int16_t disk_driver_status(uint32_t pb_addr, uint32_t dce_addr) {
    (void)dce_addr;
    uint16_t cs_code = mac_mem_read16(pb_addr + 26U);

    if (cs_code == 0x4544U && mac_traps_is_post_launch()) { /* 'ED': post-Launch .EDisk RAM-disk size query */
        for (uint32_t off = 28U; off < 50U; off += 2U) {
            mac_mem_write16(pb_addr + off, 0U);
        }
        mac_mem_write16(pb_addr + 16U, 0U);
        return 0;
    }

    if (cs_code == DISK_CS_DRIVE_STATUS) {
        uint32_t st = pb_addr + 28U;
        mac_mem_write16(st + 0U, 0U);
        mac_mem_write8(st + 2U,  0U);
        mac_mem_write8(st + 3U,  disk_driver_has_media() ? 1U : 0U);
        mac_mem_write8(st + 4U,  1U);
        mac_mem_write8(st + 5U,  0U);
        mac_mem_write32(st + 6U, 0U);
        mac_mem_write16(st + 10U, 1U);
        mac_mem_write16(st + 12U, 8U);
        mac_mem_write16(st + 14U, (uint16_t)mac_mem_read16(dce_addr + 0x18U));
        mac_mem_write16(st + 16U, 0U);
        mac_mem_write16(pb_addr + 16U, 0U);
        return 0;
    }

    if (cs_code == DISK_CS_RETURN_FORMAT_LIST) {
        uint32_t list_ptr = mac_mem_read32(pb_addr + 30U);
        if (list_ptr != 0U) {
            uint32_t secs32 = (g_boot_vol.total_sectors > 0xFFFFFFFFULL)
                                  ? 0xFFFFFFFFU
                                  : (uint32_t)g_boot_vol.total_sectors;
            mac_mem_write32(list_ptr + 0U, secs32);
            mac_mem_write32(list_ptr + 4U, 0x40000000U);
            mac_mem_write16(pb_addr + 28U, 1U);
        }
        mac_mem_write16(pb_addr + 16U, 0U);
        return 0;
    }

    mac_mem_write16(pb_addr + 16U, (uint16_t)(-18));
    return -18;
}

int16_t disk_driver_close(uint32_t pb_addr, uint32_t dce_addr) {
    (void)pb_addr;
    (void)dce_addr;
    (void)disk_driver_flush();
    return 0;
}

void disk_driver_attempt_boot(void) {
    if (!disk_driver_has_media()) {
        kprintf("  [BOOT] No HFS disk image attached -> displaying flashing floppy '?' icon.\n");
        video_driver_draw_boot_icon(false, true);
        return;
    }

    if (g_boot_vol.hfs_valid) {
        uint8_t bootblks[SECTOR_SIZE * 2U];
        uint16_t bb_sig = 0;
        bool bb_ok = disk_driver_read_sectors(g_boot_vol.hfs_start_lba, 2, bootblks);
        if (bb_ok) {
            bb_sig = be16_at(bootblks);
        }
        kprintf("  [BOOT] Persistent %s HFS volume \"%s\" ready (LBA %u, BootBlock=0x%04X)\n",
                backend_name(g_boot_vol.type), g_boot_vol.vol_name,
                (uint32_t)g_boot_vol.hfs_start_lba, bb_sig);
        kprintf("  [BOOT] Displaying Happy Mac icon!\n");
        video_driver_draw_boot_icon(true, true);

        if (bb_ok && bb_sig == 0x4C4BU) {
            /* Load 1024-byte HFS Boot Blocks ('LK') into Mac RAM @ 0x00010000 */
            const uint32_t bb_addr = 0x00010000U;
            memcpy(mac_mem_ram_ptr() + bb_addr, bootblks, sizeof(bootblks));
            uint32_t bb_entry = be32_at(bootblks + 2U);
            uint16_t bb_ver   = be16_at(bootblks + 6U);
            kprintf("  [BOOT] Loaded HFS 'LK' boot blocks @ 0x%08X (entry=0x%08X, ver=0x%04X)\n",
                    bb_addr, bb_entry, (uint32_t)bb_ver);

            /* Push current next PC onto 68k stack so RTS returns to idle loop, then enter boot blocks */
            uint32_t ret_pc = m68k_get_reg(NULL, M68K_REG_PC);
            uint32_t sp     = m68k_get_reg(NULL, M68K_REG_SP) - 4U;
            mac_mem_write32(sp, ret_pc);
            m68k_set_reg(M68K_REG_SP, sp);
            m68k_set_reg(M68K_REG_A3, bb_addr);
            m68k_set_reg(M68K_REG_A4, bb_addr);
            m68k_set_reg(M68K_REG_PC, bb_addr + 2U);
            kprintf("  [BOOT] Entering Mac OS 8.1 HFS boot blocks @ PC=0x%08X...\n", bb_addr + 2U);
        }
        return;
    }

    kprintf("  [BOOT] Disk present (%s) but no valid HFS volume signature -> flashing floppy '?'.\n",
            backend_name(g_boot_vol.type));
    video_driver_draw_boot_icon(false, true);
}
