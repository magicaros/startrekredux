#ifndef STAR_TREK_DRIVERS_SOUND_H
#define STAR_TREK_DRIVERS_SOUND_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    SOUND_HW_NONE = 0,
    SOUND_HW_SB16,
    SOUND_HW_AC97
} sound_hw_t;

bool sound_init(void);
sound_hw_t sound_get_hw(void);
const char *sound_get_hw_name(void);

/* Play signed 16-bit little-endian mono PCM buffer at sample_rate Hz (22050 or 44100) */
bool sound_play_pcm16_mono(const int16_t *samples, uint32_t sample_count, uint32_t sample_rate);

uint32_t sound_get_irq_count(void);

#endif /* STAR_TREK_DRIVERS_SOUND_H */
