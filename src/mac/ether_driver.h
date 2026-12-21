#ifndef STAR_TREK_MAC_ETHER_DRIVER_H
#define STAR_TREK_MAC_ETHER_DRIVER_H

#include <stdbool.h>
#include <stdint.h>

/* Unit Table slot for .ENET driver (refNum = -53 => unit 52) */
#define MAC_ETHER_UNIT_NUM 52U
#define MAC_ETHER_REFNUM   ((int16_t)(-1 - (int16_t)MAC_ETHER_UNIT_NUM))

/* Install .ENET DRVR/DCE structures in high PV_AREA and register in Unit Table if RTL8139 is present */
void ether_driver_install(void);

/* Re-bind UTableBase[MAC_ETHER_UNIT_NUM] after StartInit relocates Unit Table */
void ether_driver_ensure_installed(void);

/* Periodic 60.15 Hz VBL tick: drain RTL8139 RX ring and dispatch to .ENET protocol handlers */
void ether_driver_poll(void);

/* .ENET DCE entry points (invoked via EMUL_OP 0x7140..0x7143) */
int16_t ether_driver_open(uint32_t pb_addr, uint32_t dce_addr);
int16_t ether_driver_control(uint32_t pb_addr, uint32_t dce_addr);
int16_t ether_driver_status(uint32_t pb_addr, uint32_t dce_addr);
int16_t ether_driver_close(uint32_t pb_addr, uint32_t dce_addr);

/* Protocol Handler trampoline & ReadPacket/ReadRest EMUL_OP helpers (0x7144..0x7146) */
void ether_driver_handle_read_packet(bool read_rest);
void ether_driver_handle_ph_prep(void);

#endif /* STAR_TREK_MAC_ETHER_DRIVER_H */
