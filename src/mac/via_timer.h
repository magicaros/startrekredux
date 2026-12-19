#ifndef STAR_TREK_MAC_VIA_TIMER_H
#define STAR_TREK_MAC_VIA_TIMER_H

#include <stdbool.h>
#include <stdint.h>

void     via_timer_init(void);
void     via_timer_add_cycles(uint32_t cycles);
uint64_t via_timer_get_cycles(void);

/* Called from main loop to deliver pending 60.15 Hz VBL ticks to the 68040 */
bool via_timer_service_pending_vbl(void);

/* Called when 68040 Level-1 VBL ISR executes EMUL_OP_VBL_IRQ */
void via_timer_handle_vbl_isr(void);

/* VIA1 (0x50F00000) / VIA2 (0x50F02000) register emulation */
uint8_t via_timer_read8(uint32_t addr);
void    via_timer_write8(uint32_t addr, uint8_t val);

uint32_t via_timer_get_vbl_count(void);

#endif /* STAR_TREK_MAC_VIA_TIMER_H */
