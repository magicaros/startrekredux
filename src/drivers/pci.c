#include "drivers/pci.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drivers/io.h"
#include "drivers/serial.h"

#define PCI_CONFIG_ADDR 0xCF8U
#define PCI_CONFIG_DATA 0xCFCU

static pci_device_t g_pci_devs[PCI_MAX_DEVICES];
static uint32_t     g_pci_count = 0;

static inline uint32_t pci_addr(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    return (1U << 31)
         | ((uint32_t)bus << 16)
         | ((uint32_t)(slot & 0x1FU) << 11)
         | ((uint32_t)(func & 0x07U) << 8)
         | ((uint32_t)offset & 0xFCU);
}

uint32_t pci_config_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    outl(PCI_CONFIG_ADDR, pci_addr(bus, slot, func, offset));
    return inl(PCI_CONFIG_DATA);
}

uint16_t pci_config_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    uint32_t v = pci_config_read32(bus, slot, func, offset);
    return (uint16_t)((v >> ((offset & 2U) * 8U)) & 0xFFFFU);
}

uint8_t pci_config_read8(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    uint32_t v = pci_config_read32(bus, slot, func, offset);
    return (uint8_t)((v >> ((offset & 3U) * 8U)) & 0xFFU);
}

void pci_config_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val) {
    outl(PCI_CONFIG_ADDR, pci_addr(bus, slot, func, offset));
    outl(PCI_CONFIG_DATA, val);
}

void pci_config_write16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint16_t val) {
    uint32_t shift = (offset & 2U) * 8U;
    uint32_t cur = pci_config_read32(bus, slot, func, offset);
    cur = (cur & ~(0xFFFFU << shift)) | ((uint32_t)val << shift);
    pci_config_write32(bus, slot, func, offset, cur);
}

void pci_config_write8(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint8_t val) {
    uint32_t shift = (offset & 3U) * 8U;
    uint32_t cur = pci_config_read32(bus, slot, func, offset);
    cur = (cur & ~(0xFFU << shift)) | ((uint32_t)val << shift);
    pci_config_write32(bus, slot, func, offset, cur);
}

void pci_enable_bus_master(const pci_device_t *dev) {
    if (!dev) {
        return;
    }
    uint16_t cmd = pci_config_read16(dev->bus, dev->slot, dev->func, 0x04U);
    cmd |= 0x0007U; /* I/O Space + Memory Space + Bus Master */
    pci_config_write16(dev->bus, dev->slot, dev->func, 0x04U, cmd);
}

static const char *pci_class_name(uint8_t cls, uint8_t sub) {
    if (cls == 0x01U) {
        if (sub == 0x01U) return "IDE Controller";
        if (sub == 0x06U) return "SATA AHCI";
        return "Mass Storage";
    }
    if (cls == 0x03U) return "Display/VGA";
    if (cls == 0x04U) {
        if (sub == 0x01U) return "AC'97 / Multimedia Audio";
        if (sub == 0x03U) return "HD Audio";
        return "Multimedia";
    }
    if (cls == 0x06U) return "Bridge";
    return "PCI Device";
}

void pci_scan_bus(void) {
    g_pci_count = 0;
    kprintf("\n--- PCI Bus Discovery (0xCF8/0xCFC) ---\n");

    for (uint32_t bus = 0; bus < 4U; bus++) {
        for (uint8_t slot = 0; slot < 32U; slot++) {
            uint16_t vid0 = pci_config_read16((uint8_t)bus, slot, 0, 0x00U);
            if (vid0 == 0xFFFFU || vid0 == 0x0000U) {
                continue;
            }

            uint8_t hdr_type = pci_config_read8((uint8_t)bus, slot, 0, 0x0EU);
            uint8_t max_func = (hdr_type & 0x80U) ? 8U : 1U;

            for (uint8_t func = 0; func < max_func; func++) {
                uint16_t vid = pci_config_read16((uint8_t)bus, slot, func, 0x00U);
                if (vid == 0xFFFFU || vid == 0x0000U) {
                    continue;
                }
                if (g_pci_count >= PCI_MAX_DEVICES) {
                    break;
                }

                pci_device_t *d = &g_pci_devs[g_pci_count++];
                d->bus        = (uint8_t)bus;
                d->slot       = slot;
                d->func       = func;
                d->vendor_id  = vid;
                d->device_id  = pci_config_read16((uint8_t)bus, slot, func, 0x02U);
                uint32_t cc   = pci_config_read32((uint8_t)bus, slot, func, 0x08U);
                d->class_code = (uint8_t)((cc >> 24) & 0xFFU);
                d->subclass   = (uint8_t)((cc >> 16) & 0xFFU);
                d->prog_if    = (uint8_t)((cc >> 8) & 0xFFU);
                d->irq_line   = pci_config_read8((uint8_t)bus, slot, func, 0x3CU);
                for (uint8_t b = 0; b < 6U; b++) {
                    d->bar[b] = pci_config_read32((uint8_t)bus, slot, func,
                                                  (uint8_t)(0x10U + b * 4U));
                }

                kprintf("  [%02u:%02u.%u] %04X:%04X Class %02X.%02X (IF=%02X, IRQ=%u) %s\n",
                        (uint32_t)d->bus, (uint32_t)d->slot, (uint32_t)d->func,
                        (uint32_t)d->vendor_id, (uint32_t)d->device_id,
                        (uint32_t)d->class_code, (uint32_t)d->subclass,
                        (uint32_t)d->prog_if, (uint32_t)d->irq_line,
                        pci_class_name(d->class_code, d->subclass));
            }
        }
    }

    kprintf("  PCI scan complete: %u devices enumerated.\n", g_pci_count);
}

uint32_t pci_get_device_count(void) {
    return g_pci_count;
}

const pci_device_t *pci_get_device(uint32_t idx) {
    return (idx < g_pci_count) ? &g_pci_devs[idx] : NULL;
}

const pci_device_t *pci_find_class(uint8_t class_code, uint8_t subclass, uint32_t start_idx) {
    for (uint32_t i = start_idx; i < g_pci_count; i++) {
        if (g_pci_devs[i].class_code == class_code &&
            g_pci_devs[i].subclass == subclass) {
            return &g_pci_devs[i];
        }
    }
    return NULL;
}

const pci_device_t *pci_find_vendor_device(uint16_t vendor_id, uint16_t device_id, uint32_t start_idx) {
    for (uint32_t i = start_idx; i < g_pci_count; i++) {
        if (g_pci_devs[i].vendor_id == vendor_id &&
            g_pci_devs[i].device_id == device_id) {
            return &g_pci_devs[i];
        }
    }
    return NULL;
}
