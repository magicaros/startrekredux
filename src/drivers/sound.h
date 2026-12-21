#ifndef STAR_TREK_DRIVERS_SOUND_H
#define STAR_TREK_DRIVERS_SOUND_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    SOUND_HW_NONE = 0,
    SOUND_HW_VIA_AC97,
    SOUND_HW_AC97,
    SOUND_HW_SB16
} sound_hw_t;

bool sound_init(void);
sound_hw_t sound_get_hw(void);
const char *sound_get_hw_name(void);
uint32_t sound_get_sample_rate(void);

/* Play signed 16-bit little-endian mono or interleaved stereo PCM */
bool sound_write_pcm(const int16_t *samples, uint32_t frames, uint32_t sample_rate, bool stereo);

/* Convenience wrapper for mono 16-bit PCM */
bool sound_play_pcm16_mono(const int16_t *samples, uint32_t sample_count, uint32_t sample_rate);

/* Periodic VBL top-up (60.15 Hz) */
void sound_poll(void);

uint32_t sound_get_irq_count(void);

#endif /* STAR_TREK_DRIVERS_SOUND_H */
