#ifndef STAR_TREK_MAC_TRAPS_H
#define STAR_TREK_MAC_TRAPS_H

#include <stdint.h>

/*
 * Basilisk II / ShapeShifter style paravirtualized EMUL_OP opcodes (0x71xx).
 * 680x0 leaves 0x7100..0x71FF unassigned (illegal instruction), so Musashi
 * routes them directly to mac_illg_instr_callback().
 */
#define EMUL_OP_PATCH_BOOT      0x7100U
#define EMUL_OP_INSTALL_MEM     0x7101U
#define EMUL_OP_VBL_IRQ         0x7102U
#define EMUL_OP_IDLE_POLL       0x7103U

#define EMUL_OP_VIDEO_OPEN      0x7110U
#define EMUL_OP_VIDEO_CONTROL   0x7112U
#define EMUL_OP_VIDEO_STATUS    0x7113U
#define EMUL_OP_VIDEO_CLOSE     0x7114U

#define EMUL_OP_DISK_BOOT       0x7120U
#define EMUL_OP_DISK_OPEN       0x7121U
#define EMUL_OP_DISK_PRIME      0x7122U
#define EMUL_OP_DISK_CONTROL    0x7123U
#define EMUL_OP_DISK_STATUS     0x7124U
#define EMUL_OP_DISK_CLOSE      0x7125U

#define EMUL_OP_AUDIO_OPEN      0x7130U
#define EMUL_OP_AUDIO_CONTROL   0x7131U
#define EMUL_OP_AUDIO_STATUS    0x7132U
#define EMUL_OP_AUDIO_CLOSE     0x7133U
#define EMUL_OP_AUDIO_COMP      0x7134U

#define EMUL_OP_ETHER_OPEN      0x7140U
#define EMUL_OP_ETHER_CONTROL   0x7141U
#define EMUL_OP_ETHER_STATUS    0x7142U
#define EMUL_OP_ETHER_CLOSE     0x7143U
#define EMUL_OP_ETHER_READ_PKT  0x7144U
#define EMUL_OP_ETHER_READ_REST 0x7145U
#define EMUL_OP_ETHER_PH_PREP   0x7146U

const char *mac_aline_trap_name(uint16_t trap_word);

int  mac_illg_instr_callback(int opcode);
int  mac_int_ack_callback(int int_level);
void mac_reset_instr_callback(void);

uint32_t mac_traps_get_aline_count(void);
uint32_t mac_traps_get_emulop_count(void);
uint32_t mac_traps_get_illg_count(void);
uint32_t mac_traps_get_cacheop_count(void);
void     mac_traps_reset_stats(void);
bool     mac_traps_is_post_launch(void);

/* Dump last 20 A-line traps, disassembled PC, SR/IPL, and D0-D7/A0-A7 over COM1 */
void     mac_traps_dump_diagnostics(const char *reason);

#endif /* STAR_TREK_MAC_TRAPS_H */
