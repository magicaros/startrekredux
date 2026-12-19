#include "drivers/ide.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drivers/io.h"
#include "drivers/pci.h"
#include "drivers/serial.h"
#include "libc/string.h"

#define IDE_PRIMARY_IO     0x1F0U
#define IDE_PRIMARY_CTRL   0x3F6U
#define IDE_SECONDARY_IO   0x170U
#define IDE_SECONDARY_CTRL 0x376U

#define IDE_REG_DATA(b)     ((uint16_t)((b) + 0U))
#define IDE_REG_ERROR(b)    ((uint16_t)((b) + 1U))
#define IDE_REG_SECCOUNT(b) ((uint16_t)((b) + 2U))
#define IDE_REG_LBA0(b)     ((uint16_t)((b) + 3U))
#define IDE_REG_LBA1(b)     ((uint16_t)((b) + 4U))
#define IDE_REG_LBA2(b)     ((uint16_t)((b) + 5U))
#define IDE_REG_HDDEVSEL(b) ((uint16_t)((b) + 6U))
#define IDE_REG_COMMAND(b)  ((uint16_t)((b) + 7U))
#define IDE_REG_STATUS(b)   ((uint16_t)((b) + 7U))

#define IDE_SR_BSY          0x80U
#define IDE_SR_DRDY         0x40U
#define IDE_SR_DF           0x20U
#define IDE_SR_DRQ          0x08U
#define IDE_SR_ERR          0x01U

#define IDE_CMD_READ_PIO        0x20U
#define IDE_CMD_READ_PIO_EXT    0x24U
#define IDE_CMD_READ_DMA        0xC8U
#define IDE_CMD_READ_DMA_EXT    0x25U
#define IDE_CMD_WRITE_PIO       0x30U
#define IDE_CMD_WRITE_PIO_EXT   0x34U
#define IDE_CMD_WRITE_DMA       0xCAU
#define IDE_CMD_WRITE_DMA_EXT   0x35U
#define IDE_CMD_CACHE_FLUSH     0xE7U
#define IDE_CMD_CACHE_FLUSH_EXT 0xEAU
#define IDE_CMD_IDENTIFY        0xECU

/* Bus-Master IDE registers (relative to channel bmide_base) */
#define BMIDE_CMD    0x00U
#define BMIDE_STATUS 0x02U
#define BMIDE_PRDT   0x04U

typedef struct {
    uint32_t phys_addr;
    uint16_t byte_count;
    uint16_t flags; /* bit 15 = EOT */
} __attribute__((packed)) bmide_prdt_entry_t;

static ide_drive_info_t g_drives[IDE_MAX_DRIVES];
static uint32_t         g_drive_count = 0;

static void ide_400ns_delay(uint16_t ctrl) {
    (void)inb(ctrl);
    (void)inb(ctrl);
    (void)inb(ctrl);
    (void)inb(ctrl);
}

static bool ide_wait_not_busy(uint16_t io, uint16_t ctrl) {
    ide_400ns_delay(ctrl);
    for (uint32_t i = 0; i < 1000000U; i++) {
        uint8_t st = inb(IDE_REG_STATUS(io));
        if ((st & IDE_SR_BSY) == 0U) {
            return true;
        }
    }
    return false;
}

static bool ide_wait_drq(uint16_t io, uint16_t ctrl) {
    ide_400ns_delay(ctrl);
    for (uint32_t i = 0; i < 1000000U; i++) {
        uint8_t st = inb(IDE_REG_STATUS(io));
        if ((st & IDE_SR_BSY) != 0U) {
            continue;
        }
        if ((st & (IDE_SR_ERR | IDE_SR_DF)) != 0U) {
            return false;
        }
        if ((st & IDE_SR_DRQ) != 0U) {
            return true;
        }
    }
    return false;
}

static bool ide_probe_drive(uint8_t channel, uint8_t drive,
                            uint16_t io, uint16_t ctrl, uint16_t bmide,
                            ide_drive_info_t *info) {
    memset(info, 0, sizeof(*info));

    /* Disable interrupts (nIEN=1) for cycle-accurate polling mode */
    outb(ctrl, 0x02U);

    /* Select drive FIRST, then wait 400 ns (4 alt-status reads) */
    outb(IDE_REG_HDDEVSEL(io), (uint8_t)(0xA0U | ((drive & 1U) << 4)));
    ide_400ns_delay(ctrl);

    uint8_t pre_st = inb(IDE_REG_STATUS(io));
    if (pre_st == 0xFFU) {
        return false; /* Floating bus: no controller/drive on this channel */
    }

    if (!ide_wait_not_busy(io, ctrl)) {
        return false;
    }

    outb(IDE_REG_SECCOUNT(io), 0);
    outb(IDE_REG_LBA0(io), 0);
    outb(IDE_REG_LBA1(io), 0);
    outb(IDE_REG_LBA2(io), 0);
    outb(IDE_REG_COMMAND(io), IDE_CMD_IDENTIFY);
    ide_400ns_delay(ctrl);

    uint8_t status = inb(IDE_REG_STATUS(io));
    if (status == 0U || status == 0xFFU) {
        return false;
    }

    if (!ide_wait_not_busy(io, ctrl)) {
        return false;
    }

    /* Check for ATAPI/SATA packet device signatures (CD-ROM) */
    uint8_t lba1 = inb(IDE_REG_LBA1(io));
    uint8_t lba2 = inb(IDE_REG_LBA2(io));
    if ((lba1 == 0x14U && lba2 == 0xEBU) || (lba1 == 0x69U && lba2 == 0x96U)) {
        kprintf("[IDE] Ch%u Drv%u: ATAPI device skipped (sig=%02X/%02X)\n",
                (uint32_t)channel, (uint32_t)drive, (uint32_t)lba1, (uint32_t)lba2);
        return false;
    }

    if (!ide_wait_drq(io, ctrl)) {
        kprintf("[IDE] Ch%u Drv%u: IDENTIFY no DRQ (st=0x%02X err=0x%02X sig=%02X/%02X)\n",
                (uint32_t)channel, (uint32_t)drive,
                (uint32_t)inb(IDE_REG_STATUS(io)),
                (uint32_t)inb(IDE_REG_ERROR(io)),
                (uint32_t)lba1, (uint32_t)lba2);
        return false;
    }

    uint16_t ident[256];
    insw(IDE_REG_DATA(io), ident, 256U);

    bool lba48 = (ident[83] & (1U << 10)) != 0U;
    uint64_t sectors = (uint64_t)ident[60] | ((uint64_t)ident[61] << 16);
    if (lba48) {
        uint64_t s48 = (uint64_t)ident[100]
                     | ((uint64_t)ident[101] << 16)
                     | ((uint64_t)ident[102] << 32)
                     | ((uint64_t)ident[103] << 48);
        if (s48 > sectors) {
            sectors = s48;
        }
    }
    if (sectors == 0ULL) {
        /* Fallback for legacy CHS-only ATA drives */
        sectors = (uint64_t)ident[1] * (uint64_t)ident[3] * (uint64_t)ident[6];
    }
    if (sectors == 0ULL) {
        return false;
    }

    for (uint32_t i = 0; i < 20U; i++) {
        uint16_t w = ident[27U + i];
        info->model[i * 2U]      = (char)(w >> 8);
        info->model[i * 2U + 1U] = (char)(w & 0xFFU);
    }
    info->model[40] = '\0';
    for (int i = 39; i >= 0 && info->model[i] == ' '; i--) {
        info->model[i] = '\0';
    }

    bool dma_cap = (bmide != 0U) && ((ident[49] & (1U << 8)) != 0U);

    info->present       = true;
    info->channel       = channel;
    info->drive         = drive;
    info->io_base       = io;
    info->ctrl_base     = ctrl;
    info->bmide_base    = bmide;
    info->lba48         = lba48;
    info->dma_capable   = dma_cap;
    info->total_sectors = sectors;
    return true;
}

bool ide_init(void) {
    memset(g_drives, 0, sizeof(g_drives));
    g_drive_count = 0;

    /* Check PCI bus for Bus-Master IDE controller (Class 0x01, Subclass 0x01) */
    uint16_t bm_pri = 0;
    uint16_t bm_sec = 0;
    const pci_device_t *pci_ide = pci_find_class(0x01U, 0x01U, 0);
    if (pci_ide && (pci_ide->bar[4] & 1U) != 0U) {
        pci_enable_bus_master(pci_ide);
        bm_pri = (uint16_t)(pci_ide->bar[4] & 0xFFFCU);
        bm_sec = (uint16_t)(bm_pri + 8U);
        kprintf("[IDE] PCI Bus-Master IDE detected (%04X:%04X) BMIDE=0x%04X/0x%04X\n",
                (uint32_t)pci_ide->vendor_id, (uint32_t)pci_ide->device_id,
                (uint32_t)bm_pri, (uint32_t)bm_sec);
    }

    const uint16_t io_ports[2]   = { IDE_PRIMARY_IO,   IDE_SECONDARY_IO };
    const uint16_t ctrl_ports[2] = { IDE_PRIMARY_CTRL, IDE_SECONDARY_CTRL };
    const uint16_t bm_ports[2]   = { bm_pri,           bm_sec };

    for (uint8_t ch = 0; ch < 2U; ch++) {
        outb(ctrl_ports[ch], 0x02U); /* Disable channel IRQ (nIEN) for polling/DMA */
        for (uint8_t drv = 0; drv < 2U; drv++) {
            ide_drive_info_t info;
            if (ide_probe_drive(ch, drv, io_ports[ch], ctrl_ports[ch], bm_ports[ch], &info)) {
                g_drives[g_drive_count++] = info;
                kprintf("[IDE] Drive[%u] %s %s: \"%s\" (%u MB, %s, %s)\n",
                        g_drive_count - 1U,
                        ch == 0 ? "Primary" : "Secondary",
                        drv == 0 ? "Master" : "Slave",
                        info.model,
                        (uint32_t)(info.total_sectors / 2048ULL),
                        info.lba48 ? "LBA48" : "LBA28",
                        info.dma_capable ? "DMA+PIO" : "PIO");
            }
        }
    }

    if (g_drive_count == 0U) {
        kprintf("[IDE] No ATA hard disks detected on primary/secondary channels.\n");
    }
    return g_drive_count > 0U;
}

uint32_t ide_get_drive_count(void) {
    return g_drive_count;
}

const ide_drive_info_t *ide_get_drive(uint32_t index) {
    return (index < g_drive_count) ? &g_drives[index] : NULL;
}

static void ide_issue_lba_cmd(const ide_drive_info_t *d, uint64_t lba,
                              uint16_t count, uint8_t cmd, bool use_lba48) {
    uint16_t io = d->io_base;
    /* Ensure polling mode (nIEN=1) before selecting drive */
    outb(d->ctrl_base, 0x02U);

    if (use_lba48) {
        outb(IDE_REG_HDDEVSEL(io), (uint8_t)(0x40U | ((d->drive & 1U) << 4)));
        ide_400ns_delay(d->ctrl_base);
        (void)ide_wait_not_busy(io, d->ctrl_base);
        outb(IDE_REG_SECCOUNT(io), (uint8_t)((count >> 8) & 0xFFU));
        outb(IDE_REG_LBA0(io), (uint8_t)((lba >> 24) & 0xFFU));
        outb(IDE_REG_LBA1(io), (uint8_t)((lba >> 32) & 0xFFU));
        outb(IDE_REG_LBA2(io), (uint8_t)((lba >> 40) & 0xFFU));
        outb(IDE_REG_SECCOUNT(io), (uint8_t)(count & 0xFFU));
        outb(IDE_REG_LBA0(io), (uint8_t)(lba & 0xFFU));
        outb(IDE_REG_LBA1(io), (uint8_t)((lba >> 8) & 0xFFU));
        outb(IDE_REG_LBA2(io), (uint8_t)((lba >> 16) & 0xFFU));
    } else {
        outb(IDE_REG_HDDEVSEL(io),
             (uint8_t)(0xE0U | ((d->drive & 1U) << 4) | ((lba >> 24) & 0x0FU)));
        ide_400ns_delay(d->ctrl_base);
        (void)ide_wait_not_busy(io, d->ctrl_base);
        outb(IDE_REG_SECCOUNT(io), (uint8_t)(count & 0xFFU));
        outb(IDE_REG_LBA0(io), (uint8_t)(lba & 0xFFU));
        outb(IDE_REG_LBA1(io), (uint8_t)((lba >> 8) & 0xFFU));
        outb(IDE_REG_LBA2(io), (uint8_t)((lba >> 16) & 0xFFU));
    }
    outb(IDE_REG_COMMAND(io), cmd);
}

static bool ide_pio_transfer(const ide_drive_info_t *d, uint64_t lba,
                             uint8_t count, void *buf, bool is_write) {
    if (!ide_wait_not_busy(d->io_base, d->ctrl_base)) {
        return false;
    }

    bool use48 = d->lba48 && (lba > 0x0FFFFFFFULL);
    uint8_t cmd = is_write ? (use48 ? IDE_CMD_WRITE_PIO_EXT : IDE_CMD_WRITE_PIO)
                           : (use48 ? IDE_CMD_READ_PIO_EXT  : IDE_CMD_READ_PIO);
    ide_issue_lba_cmd(d, lba, count, cmd, use48);

    uint8_t *ptr = (uint8_t *)buf;
    for (uint8_t s = 0; s < count; s++) {
        if (!ide_wait_drq(d->io_base, d->ctrl_base)) {
            return false;
        }
        if (is_write) {
            outsw(IDE_REG_DATA(d->io_base), ptr, 256U);
        } else {
            insw(IDE_REG_DATA(d->io_base), ptr, 256U);
        }
        ptr += 512U;
    }

    /* Wait for final BSY clear and check ERR/DF */
    if (!ide_wait_not_busy(d->io_base, d->ctrl_base)) {
        return false;
    }
    uint8_t final_st = inb(IDE_REG_STATUS(d->io_base));
    return (final_st & (IDE_SR_ERR | IDE_SR_DF)) == 0U;
}

bool ide_read_sectors(uint32_t drive_idx, uint64_t lba, uint32_t count, void *buf) {
    if (drive_idx >= g_drive_count || !buf || count == 0U) {
        return false;
    }
    const ide_drive_info_t *d = &g_drives[drive_idx];
    if (lba + count > d->total_sectors) {
        return false;
    }

    uint8_t *dst = (uint8_t *)buf;
    uint64_t cur = lba;
    uint32_t rem = count;
    while (rem > 0U) {
        uint8_t chunk = (rem > 16U) ? 16U : (uint8_t)rem;
        if (!ide_pio_transfer(d, cur, chunk, dst, false)) {
            return false;
        }
        cur += chunk;
        rem -= chunk;
        dst += (uint32_t)chunk * 512U;
    }
    return true;
}

bool ide_write_sectors(uint32_t drive_idx, uint64_t lba, uint32_t count, const void *buf) {
    if (drive_idx >= g_drive_count || !buf || count == 0U) {
        return false;
    }
    const ide_drive_info_t *d = &g_drives[drive_idx];
    if (lba + count > d->total_sectors) {
        return false;
    }

    const uint8_t *src = (const uint8_t *)buf;
    uint64_t cur = lba;
    uint32_t rem = count;
    while (rem > 0U) {
        uint8_t chunk = (rem > 16U) ? 16U : (uint8_t)rem;
        if (!ide_pio_transfer(d, cur, chunk, (void *)(uintptr_t)src, true)) {
            return false;
        }
        cur += chunk;
        rem -= chunk;
        src += (uint32_t)chunk * 512U;
    }
    return true;
}

bool ide_flush(uint32_t drive_idx) {
    if (drive_idx >= g_drive_count) {
        return false;
    }
    const ide_drive_info_t *d = &g_drives[drive_idx];
    outb(d->ctrl_base, 0x02U);
    outb(IDE_REG_HDDEVSEL(d->io_base), (uint8_t)(0xE0U | ((d->drive & 1U) << 4)));
    ide_400ns_delay(d->ctrl_base);
    if (!ide_wait_not_busy(d->io_base, d->ctrl_base)) {
        return false;
    }
    outb(IDE_REG_COMMAND(d->io_base),
         d->lba48 ? IDE_CMD_CACHE_FLUSH_EXT : IDE_CMD_CACHE_FLUSH);
    return ide_wait_not_busy(d->io_base, d->ctrl_base);
}
