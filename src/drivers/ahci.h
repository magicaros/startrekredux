#ifndef STAR_TREK_DRIVERS_AHCI_H
#define STAR_TREK_DRIVERS_AHCI_H

#include <stdbool.h>
#include <stdint.h>

#define AHCI_MAX_DRIVES 4U

typedef struct {
    bool     present;
    uint8_t  port;
    uint64_t total_sectors;
    char     model[41];
} ahci_drive_info_t;

bool ahci_init(void);
uint32_t ahci_get_drive_count(void);
const ahci_drive_info_t *ahci_get_drive(uint32_t index);

bool ahci_read_sectors(uint32_t drive_idx, uint64_t lba, uint32_t count, void *buf);
bool ahci_write_sectors(uint32_t drive_idx, uint64_t lba, uint32_t count, const void *buf);
bool ahci_flush(uint32_t drive_idx);

#endif /* STAR_TREK_DRIVERS_AHCI_H */
