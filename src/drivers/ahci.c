#include "drivers/ahci.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drivers/pci.h"
#include "drivers/serial.h"
#include "libc/string.h"

#define AHCI_SIG_ATA    0x00000101U
#define HBA_PxCMD_ST    0x0001U
#define HBA_PxCMD_FRE   0x0010U
#define HBA_PxCMD_FR    0x4000U
#define HBA_PxCMD_CR    0x8000U

typedef volatile struct {
    uint32_t clb;
    uint32_t clbu;
    uint32_t fb;
    uint32_t fbu;
    uint32_t is;
    uint32_t ie;
    uint32_t cmd;
    uint32_t rsv0;
    uint32_t tfd;
    uint32_t sig;
    uint32_t ssts;
    uint32_t sctl;
    uint32_t serr;
    uint32_t sact;
    uint32_t ci;
    uint32_t sntf;
    uint32_t fbs;
    uint32_t rsv1[11];
    uint32_t vendor[4];
} hba_port_t;

typedef volatile struct {
    uint32_t cap;
    uint32_t ghc;
    uint32_t is;
    uint32_t pi;
    uint32_t vs;
    uint32_t ccc_ctl;
    uint32_t ccc_pts;
    uint32_t em_loc;
    uint32_t em_ctl;
    uint32_t cap2;
    uint32_t bohc;
    uint8_t  rsv[0xA0 - 0x2C];
    uint8_t  vendor[0x100 - 0xA0];
    hba_port_t ports[32];
} hba_mem_t;

typedef struct {
    uint8_t  cfl_a_w_p;
    uint8_t  r_b_c_pmp;
    uint16_t prdtl;
    volatile uint32_t prdbc;
    uint32_t ctba;
    uint32_t ctbau;
    uint32_t rsv1[4];
} __attribute__((packed)) hba_cmd_header_t;

typedef struct {
    uint32_t dba;
    uint32_t dbau;
    uint32_t rsv0;
    uint32_t dbc;
} __attribute__((packed)) hba_prdt_entry_t;

typedef struct {
    uint8_t cfis[64];
    uint8_t acmd[16];
    uint8_t rsv[48];
    hba_prdt_entry_t prdt[1];
} __attribute__((packed)) hba_cmd_tbl_t;

static hba_mem_t        *g_abar = NULL;
static ahci_drive_info_t g_ahci_drives[AHCI_MAX_DRIVES];
static uint32_t          g_ahci_count = 0;

/* Aligned DMA structures per active drive (up to 4) */
static uint8_t g_clb_mem[AHCI_MAX_DRIVES][1024] __attribute__((aligned(1024)));
static uint8_t g_fb_mem[AHCI_MAX_DRIVES][256]   __attribute__((aligned(256)));
static uint8_t g_ctbl_mem[AHCI_MAX_DRIVES][256] __attribute__((aligned(128)));
static uint8_t g_ahci_bounce[16U * 512U]        __attribute__((aligned(4096)));

static void port_stop(hba_port_t *port) {
    port->cmd &= ~HBA_PxCMD_ST;
    port->cmd &= ~HBA_PxCMD_FRE;
    for (uint32_t i = 0; i < 500000U; i++) {
        if ((port->cmd & (HBA_PxCMD_FR | HBA_PxCMD_CR)) == 0U) {
            break;
        }
    }
}

static void port_start(hba_port_t *port) {
    for (uint32_t i = 0; i < 500000U; i++) {
        if ((port->cmd & HBA_PxCMD_CR) == 0U) {
            break;
        }
    }
    port->cmd |= HBA_PxCMD_FRE;
    port->cmd |= HBA_PxCMD_ST;
}

static bool ahci_exec_cmd(uint32_t drive_idx, uint8_t ata_cmd, uint64_t lba,
                          uint16_t sec_count, void *buf, uint32_t byte_len, bool is_write) {
    if (!g_abar || drive_idx >= g_ahci_count) {
        return false;
    }
    hba_port_t *port = &g_abar->ports[g_ahci_drives[drive_idx].port];
    port->is = 0xFFFFFFFFU;

    for (uint32_t i = 0; i < 1000000U; i++) {
        if ((port->tfd & 0x88U) == 0U) {
            break;
        }
    }

    hba_cmd_header_t *hdr = (hba_cmd_header_t *)(void *)g_clb_mem[drive_idx];
    memset(hdr, 0, sizeof(*hdr));
    hdr->cfl_a_w_p = (uint8_t)(5U | (is_write ? (1U << 6) : 0U)); /* 5 dwords FIS */
    hdr->prdtl     = (byte_len > 0U) ? 1U : 0U;
    hdr->ctba      = (uint32_t)(uintptr_t)g_ctbl_mem[drive_idx];
    hdr->ctbau     = 0U;

    hba_cmd_tbl_t *tbl = (hba_cmd_tbl_t *)(void *)g_ctbl_mem[drive_idx];
    memset(tbl, 0, sizeof(*tbl));

    if (byte_len > 0U && buf != NULL) {
        tbl->prdt[0].dba  = (uint32_t)(uintptr_t)buf;
        tbl->prdt[0].dbau = 0U;
        tbl->prdt[0].dbc  = (byte_len - 1U) | (1U << 31);
    }

    /* FIS_TYPE_REG_H2D (0x27) */
    tbl->cfis[0]  = 0x27U;
    tbl->cfis[1]  = 0x80U; /* Command */
    tbl->cfis[2]  = ata_cmd;
    tbl->cfis[4]  = (uint8_t)(lba & 0xFFU);
    tbl->cfis[5]  = (uint8_t)((lba >> 8) & 0xFFU);
    tbl->cfis[6]  = (uint8_t)((lba >> 16) & 0xFFU);
    tbl->cfis[7]  = (ata_cmd == 0xECU) ? 0x00U : 0x40U; /* LBA mode */
    tbl->cfis[8]  = (uint8_t)((lba >> 24) & 0xFFU);
    tbl->cfis[9]  = (uint8_t)((lba >> 32) & 0xFFU);
    tbl->cfis[10] = (uint8_t)((lba >> 40) & 0xFFU);
    tbl->cfis[12] = (uint8_t)(sec_count & 0xFFU);
    tbl->cfis[13] = (uint8_t)((sec_count >> 8) & 0xFFU);

    port->ci = 1U;
    for (uint32_t i = 0; i < 2000000U; i++) {
        if ((port->ci & 1U) == 0U) {
            return (port->is & (1U << 30)) == 0U; /* No Task File Error */
        }
        if ((port->is & (1U << 30)) != 0U) {
            return false;
        }
    }
    return false;
}

bool ahci_init(void) {
    memset(g_ahci_drives, 0, sizeof(g_ahci_drives));
    g_ahci_count = 0;
    g_abar       = NULL;

    const pci_device_t *dev = pci_find_class(0x01U, 0x06U, 0);
    if (!dev) {
        kprintf("[AHCI] No SATA AHCI controller detected on PCI bus.\n");
        return false;
    }

    pci_enable_bus_master(dev);
    uint32_t abar_phys = dev->bar[5] & 0xFFFFFFF0U;
    if (abar_phys == 0U) {
        kprintf("[AHCI] Controller %04X:%04X has invalid ABAR.\n",
                (uint32_t)dev->vendor_id, (uint32_t)dev->device_id);
        return false;
    }

    g_abar = (hba_mem_t *)(uintptr_t)abar_phys;
    g_abar->ghc |= (1U << 31); /* Enable AHCI mode */

    kprintf("[AHCI] SATA AHCI controller %04X:%04X @ ABAR=0x%08X (PI=0x%08X)\n",
            (uint32_t)dev->vendor_id, (uint32_t)dev->device_id,
            abar_phys, g_abar->pi);

    uint32_t pi = g_abar->pi;
    for (uint8_t p = 0; p < 32U && g_ahci_count < AHCI_MAX_DRIVES; p++) {
        if ((pi & (1U << p)) == 0U) {
            continue;
        }
        hba_port_t *port = &g_abar->ports[p];
        uint32_t ssts = port->ssts;
        if ((ssts & 0x0FU) != 3U || ((ssts >> 8) & 0x0FU) != 1U) {
            continue;
        }
        if (port->sig != AHCI_SIG_ATA) {
            continue;
        }

        uint32_t idx = g_ahci_count;
        port_stop(port);
        memset(g_clb_mem[idx], 0, sizeof(g_clb_mem[idx]));
        memset(g_fb_mem[idx], 0, sizeof(g_fb_mem[idx]));
        port->clb  = (uint32_t)(uintptr_t)g_clb_mem[idx];
        port->clbu = 0U;
        port->fb   = (uint32_t)(uintptr_t)g_fb_mem[idx];
        port->fbu  = 0U;
        port->serr = 0xFFFFFFFFU;
        port->is   = 0xFFFFFFFFU;
        port_start(port);

        g_ahci_drives[idx].present = true;
        g_ahci_drives[idx].port    = p;
        g_ahci_count++;

        uint16_t ident[256];
        memset(ident, 0, sizeof(ident));
        if (ahci_exec_cmd(idx, 0xECU, 0, 0, ident, 512U, false)) {
            uint64_t sectors = (uint64_t)ident[100]
                             | ((uint64_t)ident[101] << 16)
                             | ((uint64_t)ident[102] << 32)
                             | ((uint64_t)ident[103] << 48);
            if (sectors == 0ULL) {
                sectors = (uint64_t)ident[60] | ((uint64_t)ident[61] << 16);
            }
            g_ahci_drives[idx].total_sectors = sectors;
            for (uint32_t i = 0; i < 20U; i++) {
                uint16_t w = ident[27U + i];
                g_ahci_drives[idx].model[i * 2U]      = (char)(w >> 8);
                g_ahci_drives[idx].model[i * 2U + 1U] = (char)(w & 0xFFU);
            }
            g_ahci_drives[idx].model[40] = '\0';
            kprintf("[AHCI] Drive[%u] Port %u: \"%s\" (%u MB)\n",
                    idx, (uint32_t)p, g_ahci_drives[idx].model,
                    (uint32_t)(sectors / 2048ULL));
        } else {
            g_ahci_count--;
            g_ahci_drives[idx].present = false;
        }
    }

    return g_ahci_count > 0U;
}

uint32_t ahci_get_drive_count(void) {
    return g_ahci_count;
}

const ahci_drive_info_t *ahci_get_drive(uint32_t index) {
    return (index < g_ahci_count) ? &g_ahci_drives[index] : NULL;
}

bool ahci_read_sectors(uint32_t drive_idx, uint64_t lba, uint32_t count, void *buf) {
    if (drive_idx >= g_ahci_count || !buf || count == 0U) {
        return false;
    }
    uint8_t *dst = (uint8_t *)buf;
    uint64_t cur = lba;
    uint32_t rem = count;
    while (rem > 0U) {
        uint32_t chunk = (rem > 16U) ? 16U : rem;
        if (!ahci_exec_cmd(drive_idx, 0x25U, cur, (uint16_t)chunk,
                           g_ahci_bounce, chunk * 512U, false)) {
            return false;
        }
        memcpy(dst, g_ahci_bounce, chunk * 512U);
        cur += chunk;
        rem -= chunk;
        dst += chunk * 512U;
    }
    return true;
}

bool ahci_write_sectors(uint32_t drive_idx, uint64_t lba, uint32_t count, const void *buf) {
    if (drive_idx >= g_ahci_count || !buf || count == 0U) {
        return false;
    }
    const uint8_t *src = (const uint8_t *)buf;
    uint64_t cur = lba;
    uint32_t rem = count;
    while (rem > 0U) {
        uint32_t chunk = (rem > 16U) ? 16U : rem;
        memcpy(g_ahci_bounce, src, chunk * 512U);
        if (!ahci_exec_cmd(drive_idx, 0x35U, cur, (uint16_t)chunk,
                           g_ahci_bounce, chunk * 512U, true)) {
            return false;
        }
        cur += chunk;
        rem -= chunk;
        src += chunk * 512U;
    }
    return true;
}

bool ahci_flush(uint32_t drive_idx) {
    return ahci_exec_cmd(drive_idx, 0xEAU, 0, 0, NULL, 0, false);
}
