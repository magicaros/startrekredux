#ifndef STAR_TREK_MAC_AUDIO_DRIVER_H
#define STAR_TREK_MAC_AUDIO_DRIVER_H

#include <stdbool.h>
#include <stdint.h>

/* Unit Table slot for .Sound driver (refNum = -51 => unit 50) */
#define MAC_SOUND_UNIT_NUM 50U
#define MAC_SOUND_REFNUM   ((int16_t)(-1 - (int16_t)MAC_SOUND_UNIT_NUM))

void audio_driver_install(void);

/* Synthesize & play the classic Quadra harmonic startup chime */
void audio_driver_play_startup_chime(void);

/* Play classic Mac _SysBeep (0xA9C6) alert tone */
void audio_driver_sysbeep(uint16_t duration_ticks);

/* Convert Mac big-endian 16-bit 'twos' or 8-bit unsigned 'raw ' buffers to x86 PCM */
void audio_driver_submit_pcm(uint32_t mac_addr,
                             uint32_t frames,
                             uint32_t rate,
                             bool is_16bit_twos,
                             bool stereo);
void audio_driver_submit_twos_be16(uint32_t mac_addr, uint32_t sample_count, uint32_t rate);
void audio_driver_submit_raw_u8(uint32_t mac_addr, uint32_t sample_count, uint32_t rate);

/* Periodic 60.15 Hz VBL tick: flush ASC FIFO and pump hardware audio DMA ring */
void audio_driver_vbl_tick(void);

/* Apple Sound Chip (ASC @ 0x50F14000) register hooks */
uint8_t audio_asc_read8(uint32_t addr);
void    audio_asc_write8(uint32_t addr, uint8_t val);

/* .Sound DCE entry points (invoked via EMUL_OP 0x7130..0x7133) */
int16_t audio_driver_open(uint32_t pb_addr, uint32_t dce_addr);
int16_t audio_driver_control(uint32_t pb_addr, uint32_t dce_addr);
int16_t audio_driver_status(uint32_t pb_addr, uint32_t dce_addr);
int16_t audio_driver_close(uint32_t pb_addr, uint32_t dce_addr);

/* Sound Manager 3.x 'sdev' Component Manager integration */
void audio_driver_request_sdev_register(void);
void audio_driver_sdev_dispatch(void);

#endif /* STAR_TREK_MAC_AUDIO_DRIVER_H */
