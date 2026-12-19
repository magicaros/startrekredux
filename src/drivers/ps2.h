#ifndef STAR_TREK_DRIVERS_PS2_H
#define STAR_TREK_DRIVERS_PS2_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int16_t dx;
    int16_t dy;
    uint8_t buttons; /* bit 0: left, bit 1: right, bit 2: middle */
} ps2_mouse_event_t;

void ps2_init(void);

bool ps2_kbd_pop(uint8_t *scancode_out);
bool ps2_mouse_pop(ps2_mouse_event_t *evt_out);

uint32_t ps2_get_kbd_irq_count(void);
uint32_t ps2_get_mouse_irq_count(void);

#endif /* STAR_TREK_DRIVERS_PS2_H */
