#ifndef STAR_TREK_DRIVERS_VIA_AC97_H
#define STAR_TREK_DRIVERS_VIA_AC97_H

#include <stdbool.h>
#include <stdint.h>

/* VIA VT8233 / VT8235 Vinyl AC'97 PCI IDs */
#define VIA_AC97_VENDOR_ID 0x1106U
#define VIA_AC97_DEVICE_ID 0x3059U

/* Probe PCI for 1106:3059, wake AC-Link, init codec mixer, and start SGD DMA ring */
bool via_ac97_init(void);

bool     via_ac97_is_present(void);
uint32_t via_ac97_get_sample_rate(void);

/* Direct AC'97 codec register access (via BAR0 + 0x80) */
uint16_t via_ac97_read_reg(uint8_t reg);
bool     via_ac97_write_reg(uint8_t reg, uint16_t val);

/* Lock-free ring-buffer PCM feeder (16-bit signed LE, mono or interleaved stereo) */
bool via_ac97_write_pcm(const int16_t *samples,
                        uint32_t frames,
                        uint32_t sample_rate,
                        bool stereo);

/* Periodic VBL top-up (60.15 Hz): zeroes played periods to prevent underrun buzz */
void via_ac97_poll(void);

#endif /* STAR_TREK_DRIVERS_VIA_AC97_H */
