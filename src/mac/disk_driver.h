#ifndef STAR_TREK_MAC_DISK_DRIVER_H
#define STAR_TREK_MAC_DISK_DRIVER_H

#include <stdbool.h>
#include <stdint.h>

#include "boot/multiboot.h"

/* Unit Table slot for .EDisk / paravirtualized block disk (refNum = -50 => unit 49) */
#define MAC_DISK_UNIT_NUM   49U
#define MAC_DISK_REFNUM     ((int16_t)(-1 - (int16_t)MAC_DISK_UNIT_NUM))

/* Classic Mac Disk Driver Control/Status csCodes */
#define DISK_CS_VERIFY             5U
#define DISK_CS_FORMAT             6U
#define DISK_CS_RETURN_FORMAT_LIST 6U
#define DISK_CS_EJECT              7U
#define DISK_CS_DRIVE_STATUS       8U
#define DISK_CS_ACC_RUN            65U

typedef enum {
    DISK_BACKEND_NONE = 0,
    DISK_BACKEND_IDE,
    DISK_BACKEND_AHCI,
    DISK_BACKEND_RAMDISK
} disk_backend_t;

typedef struct {
    disk_backend_t type;
    uint32_t       drive_idx;
    uint64_t       total_sectors;
    uint64_t       hfs_start_lba;
    bool           hfs_valid;
    char           vol_name[32];
} disk_volume_t;

void disk_driver_init_backends(const multiboot_info_t *mbi);
void disk_driver_install(void);

bool disk_driver_has_media(void);
bool disk_driver_is_bootable_hfs(void);
bool disk_driver_has_fat32_transfer(void);
disk_backend_t disk_driver_get_backend(void);
uint64_t disk_driver_get_sector_count(void);
uint32_t disk_driver_get_read_count(void);

/* Unified storage backend abstraction (512-byte sectors) */
bool disk_driver_read_sectors(uint64_t lba, uint32_t count, void *dst);
bool disk_driver_write_sectors(uint64_t lba, uint32_t count, const void *src);
bool disk_driver_flush(void);

/* Paravirtualized Mac OS Driver DCE entry points (invoked via EMUL_OP 0x7121..0x7125) */
int16_t disk_driver_open(uint32_t pb_addr, uint32_t dce_addr);
int16_t disk_driver_prime(uint32_t pb_addr, uint32_t dce_addr);
int16_t disk_driver_control(uint32_t pb_addr, uint32_t dce_addr);
int16_t disk_driver_status(uint32_t pb_addr, uint32_t dce_addr);
int16_t disk_driver_close(uint32_t pb_addr, uint32_t dce_addr);

/* Boot probe invoked via EMUL_OP_DISK_BOOT (0x7120) */
void disk_driver_attempt_boot(void);

#endif /* STAR_TREK_MAC_DISK_DRIVER_H */
