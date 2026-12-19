#ifndef STAR_TREK_DRIVERS_IDE_H
#define STAR_TREK_DRIVERS_IDE_H

#include <stdbool.h>
#include <stdint.h>

#define IDE_MAX_DRIVES 4U

typedef struct {
    bool     present;
    uint8_t  channel;       /* 0 = Primary (0x1F0/0x3F6), 1 = Secondary (0x170/0x376) */
    uint8_t  drive;         /* 0 = Master, 1 = Slave */
    uint16_t io_base;
    uint16_t ctrl_base;
    uint16_t bmide_base;    /* PCI Bus-Master DMA I/O base (0 if PIO only) */
    bool     lba48;
    bool     dma_capable;
    uint64_t total_sectors;
    char     model[41];
} ide_drive_info_t;

bool ide_init(void);
uint32_t ide_get_drive_count(void);
const ide_drive_info_t *ide_get_drive(uint32_t index);

bool ide_read_sectors(uint32_t drive_idx, uint64_t lba, uint32_t count, void *buf);
bool ide_write_sectors(uint32_t drive_idx, uint64_t lba, uint32_t count, const void *buf);
bool ide_flush(uint32_t drive_idx);

#endif /* STAR_TREK_DRIVERS_IDE_H */
