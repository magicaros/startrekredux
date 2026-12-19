#ifndef STAR_TREK_MAC_GESTALT_H
#define STAR_TREK_MAC_GESTALT_H

#include <stdint.h>

/* Classic Mac OS _Gestalt (0xA1AD) handler: D0 = selector, returns OSErr in D0 and response in A0 */
int16_t gestalt_dispatch(uint32_t selector, uint32_t *response_out);

/* Power Manager (_PMgrOp 0xA085 / _IdleUpdate 0xA285 / _IdleState 0xA485) stub */
int16_t pmgr_dispatch(uint16_t trap_word, uint32_t a0_param);

#endif /* STAR_TREK_MAC_GESTALT_H */
