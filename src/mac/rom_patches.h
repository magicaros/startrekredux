#ifndef STAR_TREK_MAC_ROM_PATCHES_H
#define STAR_TREK_MAC_ROM_PATCHES_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t checksum;
    uint32_t reset_entry;
    uint16_t version;
    uint16_t sub_version;
    const char *model_name;
    uint32_t patches_applied;
    uint32_t mmu_ops_nopped;
    uint32_t post_boot_offset;
    uint32_t initgraf_offset;
} quadra_rom_info_t;

/* Inspect Quadra ROM header and apply pattern-based hardware/boot patches in RAM */
bool rom_patches_apply(void);

const quadra_rom_info_t *rom_patches_get_info(void);

/* Called when 68040 executes EMUL_OP_PATCH_BOOT (0x7100) */
void rom_patches_handle_boot_emulop(void);

/* Called when 68040 executes EMUL_OP_INSTALL_MEM (0x7101) */
void rom_patches_install_memory_globals(void);

#endif /* STAR_TREK_MAC_ROM_PATCHES_H */
