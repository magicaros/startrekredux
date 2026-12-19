#include "mac/audio_driver.h"

#include <stdint.h>

#include "drivers/serial.h"
#include "drivers/sound.h"
#include "mac/memory.h"
#include "mac/traps.h"

#define PV_AUDIO_DRVR_HEADER (MAC_PV_AREA_BASE + 0x3800U)
#define PV_AUDIO_DCE         (MAC_PV_AREA_BASE + 0x3900U)
#define PV_AUDIO_DCE_HANDLE  (MAC_PV_AREA_BASE + 0x3980U)

#define AUDIO_PCM_BUF_LEN 11025U /* 0.5 s at 22050 Hz */

static int16_t g_pcm_work[AUDIO_PCM_BUF_LEN];
static uint8_t g_asc_mode   = 0x01U; /* FIFO mode */
static uint8_t g_asc_volume = 0xE0U;

/* 64-entry quarter/full sine table (scaled to [-16384, +16384]) for pure freestanding synthesis */
static const int16_t g_sin64[64] = {
        0,  1606,  3196,  4756,  6270,  7723,  9102, 10394,
    11585, 12665, 13623, 14449, 15137, 15679, 16069, 16305,
    16384, 16305, 16069, 15679, 15137, 14449, 13623, 12665,
    11585, 10394,  9102,  7723,  6270,  4756,  3196,  1606,
        0, -1606, -3196, -4756, -6270, -7723, -9102,-10394,
   -11585,-12665,-13623,-14449,-15137,-15679,-16069,-16305,
   -16384,-16305,-16069,-15679,-15137,-14449,-13623,-12665,
   -11585,-10394, -9102, -7723, -6270, -4756, -3196, -1606
};

void audio_driver_install(void) {
    uint32_t hdr = PV_AUDIO_DRVR_HEADER;
    mac_mem_write16(hdr + 0x00U, 0x4F00U);
    mac_mem_write16(hdr + 0x08U, 0x0030U);
    mac_mem_write16(hdr + 0x0AU, 0x0034U);
    mac_mem_write16(hdr + 0x0CU, 0x0038U);
    mac_mem_write16(hdr + 0x0EU, 0x003CU);
    mac_mem_write16(hdr + 0x10U, 0x0040U);

    static const char drv_name[] = ".Sound";
    mac_mem_write8(hdr + 0x12U, 6U);
    for (uint32_t i = 0; i < 6U; i++) {
        mac_mem_write8(hdr + 0x13U + i, (uint8_t)drv_name[i]);
    }

    mac_mem_write16(hdr + 0x30U, EMUL_OP_AUDIO_OPEN);    mac_mem_write16(hdr + 0x32U, 0x4E75U);
    mac_mem_write16(hdr + 0x34U, 0x7000U);               mac_mem_write16(hdr + 0x36U, 0x4E75U);
    mac_mem_write16(hdr + 0x38U, EMUL_OP_AUDIO_CONTROL); mac_mem_write16(hdr + 0x3AU, 0x4E75U);
    mac_mem_write16(hdr + 0x3CU, EMUL_OP_AUDIO_STATUS);  mac_mem_write16(hdr + 0x3EU, 0x4E75U);
    mac_mem_write16(hdr + 0x40U, EMUL_OP_AUDIO_CLOSE);   mac_mem_write16(hdr + 0x42U, 0x4E75U);

    uint32_t dce = PV_AUDIO_DCE;
    mac_mem_write32(dce + 0x00U, hdr);
    mac_mem_write16(dce + 0x04U, 0x4F20U);
    mac_mem_write16(dce + 0x18U, (uint16_t)MAC_SOUND_REFNUM);
    mac_mem_write32(PV_AUDIO_DCE_HANDLE, dce);

    uint32_t utable = mac_mem_read32(MAC_LM_UTABLE_BASE);
    if (utable != 0U) {
        mac_mem_write32(utable + MAC_SOUND_UNIT_NUM * 4U, PV_AUDIO_DCE_HANDLE);
    }

    kprintf("  [AUDIO] .Sound DCE installed in UnitTable[%u] (refNum=%d, hw=%s)\n",
            MAC_SOUND_UNIT_NUM, (int)MAC_SOUND_REFNUM, sound_get_hw_name());
}

void audio_driver_play_startup_chime(void) {
    if (sound_get_hw() == SOUND_HW_NONE) {
        return;
    }

    /* Classic Macintosh Quadra F# major / rich harmonic startup chord (22050 Hz, 0.5 s) */
    const uint32_t rate = 22050U;
    const uint32_t freqs[4] = { 185U, 277U, 370U, 554U }; /* F#3, C#4, F#4, C#5 */
    uint32_t phase[4] = { 0, 0, 0, 0 };
    uint32_t step[4];
    for (uint32_t c = 0; c < 4U; c++) {
        step[c] = (freqs[c] * 64U * 256U) / rate;
    }

    for (uint32_t i = 0; i < AUDIO_PCM_BUF_LEN; i++) {
        int32_t mix = 0;
        for (uint32_t c = 0; c < 4U; c++) {
            uint32_t idx = (phase[c] >> 8) & 63U;
            mix += g_sin64[idx];
            phase[c] += step[c];
        }
        /* Smooth exponential-like decay envelope */
        uint32_t env = (AUDIO_PCM_BUF_LEN - i) * 256U / AUDIO_PCM_BUF_LEN;
        int32_t sample = (mix / 5) * (int32_t)env / 256;
        g_pcm_work[i] = (int16_t)sample;
    }

    if (sound_play_pcm16_mono(g_pcm_work, AUDIO_PCM_BUF_LEN, rate)) {
        kprintf("  [AUDIO] Playing Macintosh Quadra startup chime via %s (22050 Hz, 16-bit PCM).\n",
                sound_get_hw_name());
    }
}

void audio_driver_sysbeep(uint16_t duration_ticks) {
    if (sound_get_hw() == SOUND_HW_NONE) {
        return;
    }
    const uint32_t rate = 22050U;
    uint32_t samples = (duration_ticks > 0U) ? (uint32_t)duration_ticks * 367U : 4410U;
    if (samples > AUDIO_PCM_BUF_LEN) {
        samples = AUDIO_PCM_BUF_LEN;
    }
    uint32_t phase = 0;
    uint32_t step  = (880U * 64U * 256U) / rate; /* 880 Hz classic alert beep */
    for (uint32_t i = 0; i < samples; i++) {
        uint32_t env = (samples - i) * 256U / samples;
        g_pcm_work[i] = (int16_t)((int32_t)g_sin64[(phase >> 8) & 63U] * (int32_t)env / 512);
        phase += step;
    }
    (void)sound_play_pcm16_mono(g_pcm_work, samples, rate);
}

void audio_driver_submit_twos_be16(uint32_t mac_addr, uint32_t sample_count, uint32_t rate) {
    if (sound_get_hw() == SOUND_HW_NONE || sample_count == 0U) {
        return;
    }
    if (sample_count > AUDIO_PCM_BUF_LEN) {
        sample_count = AUDIO_PCM_BUF_LEN;
    }
    /* Convert Mac big-endian 16-bit signed ('twos') -> host little-endian int16_t */
    for (uint32_t i = 0; i < sample_count; i++) {
        g_pcm_work[i] = (int16_t)mac_mem_read16(mac_addr + i * 2U);
    }
    (void)sound_play_pcm16_mono(g_pcm_work, sample_count, rate);
}

void audio_driver_submit_raw_u8(uint32_t mac_addr, uint32_t sample_count, uint32_t rate) {
    if (sound_get_hw() == SOUND_HW_NONE || sample_count == 0U) {
        return;
    }
    if (sample_count > AUDIO_PCM_BUF_LEN) {
        sample_count = AUDIO_PCM_BUF_LEN;
    }
    /* Convert Mac 8-bit unsigned ('raw ', 0x80 = silence) -> signed 16-bit PCM */
    for (uint32_t i = 0; i < sample_count; i++) {
        int32_t s = ((int32_t)mac_mem_read8(mac_addr + i) - 128) << 8;
        g_pcm_work[i] = (int16_t)s;
    }
    (void)sound_play_pcm16_mono(g_pcm_work, sample_count, rate);
}

uint8_t audio_asc_read8(uint32_t addr) {
    uint32_t reg = addr & 0x0FFFU;
    switch (reg) {
        case 0x800U: return 0x00U;       /* ASC version */
        case 0x801U: return g_asc_mode;  /* ASC mode */
        case 0x804U: return 0x03U;       /* FIFO status: half-empty ready */
        case 0x806U: return g_asc_volume;
        default:     return 0x00U;
    }
}

void audio_asc_write8(uint32_t addr, uint8_t val) {
    uint32_t reg = addr & 0x0FFFU;
    switch (reg) {
        case 0x801U: g_asc_mode   = val; break;
        case 0x806U: g_asc_volume = val; break;
        default:     break;
    }
}

int16_t audio_driver_open(uint32_t pb_addr, uint32_t dce_addr) {
    (void)pb_addr;
    (void)dce_addr;
    return 0;
}

int16_t audio_driver_control(uint32_t pb_addr, uint32_t dce_addr) {
    (void)pb_addr;
    (void)dce_addr;
    return 0;
}

int16_t audio_driver_status(uint32_t pb_addr, uint32_t dce_addr) {
    (void)pb_addr;
    (void)dce_addr;
    return 0;
}

int16_t audio_driver_close(uint32_t pb_addr, uint32_t dce_addr) {
    (void)pb_addr;
    (void)dce_addr;
    return 0;
}
