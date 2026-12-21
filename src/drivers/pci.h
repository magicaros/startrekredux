#ifndef STAR_TREK_DRIVERS_PCI_H
#define STAR_TREK_DRIVERS_PCI_H

#include <stdbool.h>
#include <stdint.h>

#define PCI_MAX_DEVICES 64U

typedef struct {
    uint8_t  bus;
    uint8_t  slot;
    uint8_t  func;
    uint16_t vendor_id;
    uint16_t device_id;
    uint8_t  class_code;
    uint8_t  subclass;
    uint8_t  prog_if;
    uint8_t  irq_line;
    uint32_t bar[6];
} pci_device_t;

uint32_t pci_config_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
uint16_t pci_config_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
uint8_t  pci_config_read8(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void     pci_config_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val);
void     pci_config_write16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint16_t val);
void     pci_config_write8(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint8_t val);

void pci_enable_bus_master(const pci_device_t *dev);

void pci_scan_bus(void);
uint32_t pci_get_device_count(void);
const pci_device_t *pci_get_device(uint32_t idx);
const pci_device_t *pci_find_class(uint8_t class_code, uint8_t subclass, uint32_t start_idx);
const pci_device_t *pci_find_vendor_device(uint16_t vendor_id, uint16_t device_id, uint32_t start_idx);

#endif /* STAR_TREK_DRIVERS_PCI_H */
