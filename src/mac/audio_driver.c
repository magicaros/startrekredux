#include "mac/audio_driver.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cpu/musashi/m68k.h"
#include "drivers/serial.h"
#include "drivers/sound.h"
#include "mac/memory.h"
#include "mac/time_mgr.h"
#include "mac/traps.h"

#define FOURCC(a, b, c, d) \
    (((uint32_t)(uint8_t)(a) << 24) | ((uint32_t)(uint8_t)(b) << 16) | \
     ((uint32_t)(uint8_t)(c) << 8)  |  (uint32_t)(uint8_t)(d))

#define PV_AUDIO_DRVR_HEADER  (MAC_PV_AREA_BASE + 0x3800U)
#define PV_AUDIO_DCE          (MAC_PV_AREA_BASE + 0x3900U)
#define PV_AUDIO_DCE_HANDLE   (MAC_PV_AREA_BASE + 0x3980U)

/* Sound Manager 3.x 'sdev' Component shared memory in PV_AREA */
#define PV_AUDIO_SDEV_CD      (MAC_PV_AREA_BASE + 0x3A00U) /* 20 bytes: ComponentDescription */
#define PV_AUDIO_SDEV_NAME    (MAC_PV_AREA_BASE + 0x3A20U) /* 16 bytes: "\x08Built-in" */
#define PV_AUDIO_SDEV_DATA    (MAC_PV_AREA_BASE + 0x3A30U) /* 28 bytes: SoundComponentData */
#define PV_AUDIO_INFO_SCRATCH (MAC_PV_AREA_BASE + 0x3A60U) /* 32 bytes: SoundInfoList temp */
#define PV_AUDIO_SDEV_COMP    (MAC_PV_AREA_BASE + 0x3A80U) /* 4 bytes: registered Component */
#define PV_AUDIO_SDATA_PTR    (MAC_PV_AREA_BASE + 0x3A84U) /* 4 bytes: SoundComponentDataPtr */
#define PV_AUDIO_SDATA_RES    (MAC_PV_AREA_BASE + 0x3A88U) /* 4 bytes: ComponentResult */
#define PV_AUDIO_CB_PB_PTR    (MAC_PV_AREA_BASE + 0x3A8CU) /* 4 bytes: SoundParamBlockPtr */
#define PV_AUDIO_CB_RES       (MAC_PV_AREA_BASE + 0x3A90U) /* 2 bytes: Boolean result */

#define ROM_AUDIO_SDEV_REG    (MAC_ROM_BASE + 0x0CA240U)
#define ROM_AUDIO_SDEV_PULL   (MAC_ROM_BASE + 0x0CA2A0U)
#define ROM_AUDIO_SDEV_CB     (MAC_ROM_BASE + 0x0CA2C0U)

/* Sound Manager 3.x Component selectors */
#define kComponentOpenSelect                    (-1)
#define kComponentCloseSelect                   (-2)
#define kComponentCanDoSelect                   (-3)
#define kComponentVersionSelect                 (-4)
#define kComponentRegisterSelect                (-5)
#define kComponentTargetSelect                  (-6)
#define kSoundComponentInitOutputDeviceSelect   1
#define kSoundComponentSetSourceSelect          2
#define kSoundComponentGetSourceSelect          3
#define kSoundComponentGetSourceDataSelect      4
#define kSoundComponentSetOutputSelect          5
#define kSoundComponentAddSourceSelect          0x0101
#define kSoundComponentRemoveSourceSelect       0x0102
#define kSoundComponentGetInfoSelect            0x0103
#define kSoundComponentSetInfoSelect            0x0104
#define kSoundComponentStartSourceSelect        0x0105
#define kSoundComponentStopSourceSelect         0x0106
#define kSoundComponentPauseSourceSelect        0x0107
#define kSoundComponentPlaySourceBufferSelect   0x0108

#define kBadComponentSelector (-3000)
#define kSiUnknownInfoType    (-231)

static bool     g_sdev_register_pending = false;
static bool     g_sdev_registered       = false;
static bool     g_sdev_active           = false;
static uint32_t g_sdev_source           = 0U;
static uint32_t g_sdev_rate             = 44100U;
static uint16_t g_sdev_bits             = 16U;
static uint16_t g_sdev_channels         = 2U;
static uint32_t g_sdev_volume           = 0x01000100U; /* 100% L/R hardware volume */
static uint32_t g_sdev_beep_volume      = 0x01000100U; /* 100% L/R sysbeep/channel volume */
static uint16_t g_sdev_mute             = 0U;
static uint32_t g_sdev_pb_addr          = 0U;
static uint32_t g_sdev_pb_wait_vbls     = 0U;
static uint32_t g_sdev_pb_more_iters    = 0U;
static uint32_t g_sdev_prev_comp_pb     = 0U;

#define AUDIO_PCM_BUF_LEN 11025U /* 0.5 s at 22050 Hz */
#define AUDIO_ASC_RATE    22255U /* Classic Mac ASC rate: 22254.545 Hz */
#define AUDIO_ASC_FIFO_SZ 512U

static int16_t g_pcm_work[AUDIO_PCM_BUF_LEN * 2U]; /* Enough for stereo frames */
static uint8_t g_asc_mode    = 0x01U; /* FIFO mode */
static uint8_t g_asc_ctrl    = 0x02U; /* Stereo enabled */
static uint8_t g_asc_volume  = 0xE0U;

/* ASC Channel A & B 8-bit unsigned FIFO accumulators */
static uint8_t  g_asc_fifo_a[AUDIO_ASC_FIFO_SZ];
static uint8_t  g_asc_fifo_b[AUDIO_ASC_FIFO_SZ];
static uint32_t g_asc_cnt_a = 0U;
static uint32_t g_asc_cnt_b = 0U;
static int16_t  g_asc_stereo_out[AUDIO_ASC_FIFO_SZ * 2U];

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

static void audio_asc_flush_fifo(void) {
    if (sound_get_hw() == SOUND_HW_NONE) {
        g_asc_cnt_a = 0U;
        g_asc_cnt_b = 0U;
        return;
    }

    uint32_t frames = (g_asc_cnt_a >= g_asc_cnt_b) ? g_asc_cnt_a : g_asc_cnt_b;
    if (frames == 0U) {
        return;
    }
    if (frames > AUDIO_ASC_FIFO_SZ) {
        frames = AUDIO_ASC_FIFO_SZ;
    }

    bool has_b = (g_asc_cnt_b > 0U);
    for (uint32_t i = 0; i < frames; i++) {
        uint8_t sa = (i < g_asc_cnt_a) ? g_asc_fifo_a[i] : 0x80U;
        uint8_t sb = has_b ? ((i < g_asc_cnt_b) ? g_asc_fifo_b[i] : 0x80U) : sa;
        g_asc_stereo_out[i * 2U]      = (int16_t)(((int32_t)sa - 128) << 8);
        g_asc_stereo_out[i * 2U + 1U] = (int16_t)(((int32_t)sb - 128) << 8);
    }

    g_asc_cnt_a = 0U;
    g_asc_cnt_b = 0U;

    (void)sound_write_pcm(g_asc_stereo_out, frames, AUDIO_ASC_RATE, true);
}

void audio_driver_submit_pcm(uint32_t mac_addr,
                             uint32_t frames,
                             uint32_t rate,
                             bool is_16bit_twos,
                             bool stereo) {
    if (sound_get_hw() == SOUND_HW_NONE || frames == 0U) {
        return;
    }
    if (rate == 0U) {
        rate = AUDIO_ASC_RATE;
    }
    if (frames > AUDIO_PCM_BUF_LEN) {
        frames = AUDIO_PCM_BUF_LEN;
    }

    /* Apply Mac OS software volume (8.8 fixed point, clamped to [0, 256]) */
    uint32_t vol_l = (g_sdev_volume >> 16) & 0xFFFFU;
    uint32_t vol_r = g_sdev_volume & 0xFFFFU;
    if (vol_l > 256U) vol_l = 256U;
    if (vol_r > 256U) vol_r = 256U;
    uint32_t vol_m = (vol_l + vol_r) >> 1;

    uint32_t samples = stereo ? (frames * 2U) : frames;
    if (is_16bit_twos) {
        /* Convert Mac big-endian 16-bit signed ('twos') -> host little-endian int16_t */
        for (uint32_t i = 0; i < samples; i++) {
            int32_t s = (int16_t)mac_mem_read16(mac_addr + i * 2U);
            uint32_t v = stereo ? ((i & 1U) ? vol_r : vol_l) : vol_m;
            g_pcm_work[i] = (int16_t)((s * (int32_t)v) >> 8);
        }
    } else {
        /* Convert Mac 8-bit unsigned ('raw ', 0x80 = silence) -> signed 16-bit LE PCM */
        for (uint32_t i = 0; i < samples; i++) {
            int32_t s = ((int32_t)mac_mem_read8(mac_addr + i) - 128) << 8;
            uint32_t v = stereo ? ((i & 1U) ? vol_r : vol_l) : vol_m;
            g_pcm_work[i] = (int16_t)((s * (int32_t)v) >> 8);
        }
    }

    (void)sound_write_pcm(g_pcm_work, frames, rate, stereo);
}

void audio_driver_submit_twos_be16(uint32_t mac_addr, uint32_t sample_count, uint32_t rate) {
    audio_driver_submit_pcm(mac_addr, sample_count, rate, true, false);
}

void audio_driver_submit_raw_u8(uint32_t mac_addr, uint32_t sample_count, uint32_t rate) {
    audio_driver_submit_pcm(mac_addr, sample_count, rate, false, false);
}

void audio_driver_request_sdev_register(void) {
    if (!g_sdev_registered) {
        g_sdev_register_pending = true;
    }
}

static void audio_sdev_try_register(void) {
    if (!g_sdev_register_pending || g_sdev_registered) {
        return;
    }
    /* Ensure Component Manager (_ComponentDispatch 0xA82A -> toolbox table $0E00 + $2A*4 = $0EA8)
     * is live AND we are past early ROM boot (VBL >= 300) so SysZone handles persist cleanly. */
    uint32_t unimp = mac_mem_read32(0x107CU);
    uint32_t cdisp = mac_mem_read32(0x0EA8U);
    if (cdisp < 0x400U || (unimp >= 0x400U && cdisp == unimp)) {
        return;
    }

    uint32_t hw_rate = sound_get_sample_rate();
    g_sdev_rate = (hw_rate >= 44100U) ? 44100U : 22050U;

    /* ComponentDescription: type='sdev', subType='clas', manufacturer='appl'
     * Registered post-_Launch so System startup is untouched and Sound Manager 3.x
     * (0x000D111C) immediately resolves ('sdev','clas','appl') as Built-in output! */
    mac_mem_write32(PV_AUDIO_SDEV_CD + 0x00U, FOURCC('s','d','e','v'));
    mac_mem_write32(PV_AUDIO_SDEV_CD + 0x04U, FOURCC('c','l','a','s'));
    mac_mem_write32(PV_AUDIO_SDEV_CD + 0x08U, FOURCC('a','p','p','l'));
    mac_mem_write32(PV_AUDIO_SDEV_CD + 0x0CU, 0x00000C0FU);
    mac_mem_write32(PV_AUDIO_SDEV_CD + 0x10U, 0U);

    static const char sdev_name[] = "\x08" "Built-in";
    for (uint32_t i = 0; i < 9U; i++) {
        mac_mem_write8(PV_AUDIO_SDEV_NAME + i, (uint8_t)sdev_name[i]);
    }
    /* Populate a simple 32x32 1-bit speaker ICON at MAC_PV_AREA_BASE + 0x3B00 (128 bytes) */
    for (uint32_t i = 0; i < 128U; i++) {
        mac_mem_write8(MAC_PV_AREA_BASE + 0x3B00U + i, (i >= 32U && i < 96U) ? 0x3CU : 0x00U);
    }
    mac_mem_write32(PV_AUDIO_SDEV_COMP, 0U);

    time_mgr_call_68k(ROM_AUDIO_SDEV_REG, 9U, PV_AUDIO_SDEV_NAME, PV_AUDIO_SDEV_CD);

    uint32_t comp_id = mac_mem_read32(PV_AUDIO_SDEV_COMP);
    if (comp_id != 0U) {
        g_sdev_registered       = true;
        g_sdev_register_pending = false;
        kprintf_always("  [AUDIO-SDEV] Registered 'sdev' Built-in Sound Output Component (id=0x%08X, %u Hz, 16-bit stereo)\n",
                       comp_id, g_sdev_rate);
    }
}

static void audio_sdev_pull_mixer(void) {
    if (!g_sdev_active || g_sdev_source == 0U) {
        return;
    }
    /* Pull up to 2 Sound Manager buffers per VBL (~23 ms > 16.6 ms VBL period) */
    for (uint32_t iter = 0; iter < 2U && g_sdev_active; iter++) {
        mac_mem_write32(PV_AUDIO_SDATA_PTR, 0U);
        mac_mem_write32(PV_AUDIO_SDATA_RES, 0U);

        time_mgr_call_68k(ROM_AUDIO_SDEV_PULL, 0U, g_sdev_source, PV_AUDIO_SDATA_PTR);

        int32_t res = (int32_t)mac_mem_read32(PV_AUDIO_SDATA_RES);
        uint32_t sdata = mac_mem_read32(PV_AUDIO_SDATA_PTR);
        if (res != 0 || sdata < 0x400U || sdata + 28U >= MAC_RAM_SIZE) {
            g_sdev_active = false;
            break;
        }

        uint32_t format   = mac_mem_read32(sdata + 0x04U);
        uint16_t channels = mac_mem_read16(sdata + 0x08U);
        uint16_t bits     = mac_mem_read16(sdata + 0x0AU);
        uint32_t rate_fx  = mac_mem_read32(sdata + 0x0CU);
        uint32_t frames   = mac_mem_read32(sdata + 0x10U);
        uint32_t buf_addr = mac_mem_read32(sdata + 0x14U);

        if (frames == 0U || buf_addr < 0x400U || buf_addr >= MAC_RAM_SIZE) {
            g_sdev_active = false;
            break;
        }

        uint32_t rate_hz = rate_fx >> 16;
        if (rate_hz == 0U) {
            rate_hz = g_sdev_rate;
        }
        bool is_16bit = (format == FOURCC('t','w','o','s') || bits == 16U);
        bool is_stereo = (channels >= 2U);

        if (!g_sdev_mute) {
            audio_driver_submit_pcm(buf_addr, frames, rate_hz, is_16bit, is_stereo);
        }
    }
}

static void audio_sdev_finish_pb(uint32_t pb) {
    if (pb < 0x400U || pb + 0x40U >= MAC_RAM_SIZE) {
        return;
    }
    uint32_t comp_rtn = mac_mem_read32(pb + 0x34U);
    mac_mem_write16(pb + 0x3CU, 0U);
    if (comp_rtn >= 0x400U && comp_rtn < MAC_RAM_SIZE) {
        mac_mem_write32(PV_AUDIO_CB_PB_PTR, pb);
        time_mgr_call_68k(ROM_AUDIO_SDEV_CB, 0U, PV_AUDIO_CB_PB_PTR, comp_rtn);
    }
}

static void audio_sdev_submit_pb(uint32_t pb, bool is_continuation) {
    if (pb < 0x400U || pb + 0x40U >= MAC_RAM_SIZE) {
        return;
    }
    if (!is_continuation) {
        /* If a previous SoundParamBlock was still pending completion, queue it so
         * synchronous SndPlay callers never hang waiting for its completionRtn. */
        if (g_sdev_pb_addr != 0U && g_sdev_pb_addr != pb) {
            g_sdev_prev_comp_pb = g_sdev_pb_addr;
        }
        g_sdev_pb_more_iters = 0U;
    }

    uint32_t format   = mac_mem_read32(pb + 0x08U);
    uint16_t channels = mac_mem_read16(pb + 0x0CU);
    uint16_t bits     = mac_mem_read16(pb + 0x0EU);
    uint32_t rate_fx  = mac_mem_read32(pb + 0x10U);
    uint32_t frames   = mac_mem_read32(pb + 0x14U);
    uint32_t buf_addr = mac_mem_read32(pb + 0x18U);
    uint16_t pb_vl    = mac_mem_read16(pb + 0x24U);
    uint16_t pb_vr    = mac_mem_read16(pb + 0x26U);
    uint32_t rate_hz  = rate_fx >> 16;
    if (rate_hz == 0U) {
        rate_hz = g_sdev_rate;
    }
    bool is_16bit  = (format == FOURCC('t','w','o','s') || bits == 16U);
    bool is_stereo = (channels >= 2U);

    if (frames > 0U && buf_addr >= 0x400U && buf_addr < MAC_RAM_SIZE && !g_sdev_mute) {
        /* Combine hardware volume (g_sdev_volume) with per-PB alert/channel volume */
        uint32_t saved_vol = g_sdev_volume;
        uint32_t hl = (saved_vol >> 16) & 0xFFFFU;
        uint32_t hr = saved_vol & 0xFFFFU;
        if (hl > 256U) hl = 256U;
        if (hr > 256U) hr = 256U;
        uint32_t pl = (pb_vl > 0U && pb_vl <= 256U) ? (uint32_t)pb_vl : 256U;
        uint32_t pr = (pb_vr > 0U && pb_vr <= 256U) ? (uint32_t)pb_vr : 256U;
        uint32_t cl = (hl * pl) >> 8;
        uint32_t cr = (hr * pr) >> 8;
        g_sdev_volume = (cl << 16) | cr;
        audio_driver_submit_pcm(buf_addr, frames, rate_hz, is_16bit, is_stereo);
        g_sdev_volume = saved_vol;
    }

    /* Schedule completion/moreRtn after estimated playback duration */
    uint32_t vbls = (frames > 0U && rate_hz > 0U)
                        ? (uint32_t)(((uint64_t)frames * 60ULL + (uint64_t)(rate_hz / 2U)) / (uint64_t)rate_hz)
                        : 1U;
    if (vbls < 1U) {
        vbls = 1U;
    }
    if (vbls > 60U) {
        vbls = 60U;
    }
    g_sdev_pb_addr      = pb;
    g_sdev_pb_wait_vbls = vbls;
}

static void audio_sdev_service_pb(void) {
    if (g_sdev_prev_comp_pb != 0U) {
        uint32_t old_pb = g_sdev_prev_comp_pb;
        g_sdev_prev_comp_pb = 0U;
        audio_sdev_finish_pb(old_pb);
    }

    if (g_sdev_pb_addr == 0U) {
        return;
    }
    if (g_sdev_pb_wait_vbls > 0U) {
        g_sdev_pb_wait_vbls--;
        if (g_sdev_pb_wait_vbls > 0U) {
            return;
        }
    }

    uint32_t pb = g_sdev_pb_addr;
    g_sdev_pb_addr = 0U;

    uint32_t more_rtn = mac_mem_read32(pb + 0x30U);

    /* If moreRtn is present, ask Sound Manager for another chunk (68k Pascal Boolean is HIGH byte!) */
    if (more_rtn >= 0x400U && more_rtn < MAC_RAM_SIZE && g_sdev_pb_more_iters < 24U) {
        g_sdev_pb_more_iters++;
        mac_mem_write32(PV_AUDIO_CB_PB_PTR, pb);
        mac_mem_write16(PV_AUDIO_CB_RES, 0U);
        time_mgr_call_68k(ROM_AUDIO_SDEV_CB, 0U, PV_AUDIO_CB_PB_PTR, more_rtn);
        uint16_t has_more = mac_mem_read16(PV_AUDIO_CB_RES);
        uint32_t next_pb  = mac_mem_read32(PV_AUDIO_CB_PB_PTR);
        /* 68k Pascal Boolean return value lives in the HIGH byte (0x01xx = true, 0x00xx = false) */
        if ((has_more & 0xFF00U) != 0U && next_pb >= 0x400U && next_pb + 0x40U < MAC_RAM_SIZE) {
            uint32_t frames = mac_mem_read32(next_pb + 0x14U);
            if (frames > 0U) {
                audio_sdev_submit_pb(next_pb, true);
                return;
            }
        }
    }

    /* Playback complete: clear result and invoke completionRtn(&pb) so synchronous SndPlay returns! */
    g_sdev_active = false;
    audio_sdev_finish_pb(pb);
}

void audio_driver_sdev_dispatch(void) {
    uint32_t sp      = m68k_get_reg(NULL, M68K_REG_SP);
    uint32_t params  = mac_mem_read32(sp + 8U);
    int16_t  what    = (int16_t)mac_mem_read16(params + 2U);
    int32_t  result  = 0;

    /* Default: no _PtrToHand helper needed */
    m68k_set_reg(M68K_REG_D1, 0U);

    switch (what) {
        case kComponentOpenSelect:
        case kComponentCloseSelect:
        case kComponentRegisterSelect:
        case kComponentTargetSelect:
            if (what == kComponentCloseSelect) {
                g_sdev_active = false;
            }
            result = 0;
            break;

        case kComponentCanDoSelect: {
            int16_t sel = (int16_t)mac_mem_read16(params + 4U);
            switch (sel) {
                case kComponentOpenSelect:
                case kComponentCloseSelect:
                case kComponentCanDoSelect:
                case kComponentVersionSelect:
                case kSoundComponentInitOutputDeviceSelect:
                case kSoundComponentSetSourceSelect:
                case kSoundComponentGetSourceSelect:
                case kSoundComponentGetSourceDataSelect:
                case kSoundComponentSetOutputSelect:
                case kSoundComponentAddSourceSelect:
                case kSoundComponentRemoveSourceSelect:
                case kSoundComponentGetInfoSelect:
                case kSoundComponentSetInfoSelect:
                case kSoundComponentStartSourceSelect:
                case kSoundComponentStopSourceSelect:
                case kSoundComponentPauseSourceSelect:
                case kSoundComponentPlaySourceBufferSelect:
                    result = 1;
                    break;
                default:
                    result = 0;
                    break;
            }
            break;
        }

        case kComponentVersionSelect:
            result = 0x00010000;
            break;

        case kSoundComponentInitOutputDeviceSelect:
        case kSoundComponentRemoveSourceSelect:
        case kSoundComponentGetSourceDataSelect:
            result = 0;
            break;

        case kSoundComponentAddSourceSelect: {
            uint32_t src_id_ptr = mac_mem_read32(params + 4U);
            if (src_id_ptr >= 0x400U && src_id_ptr + 4U < MAC_RAM_SIZE) {
                mac_mem_write32(src_id_ptr, 1U);
            }
            result = 0;
            break;
        }

        case kSoundComponentSetSourceSelect:
            g_sdev_source = mac_mem_read32(params + 4U);
            result = 0;
            break;

        case kSoundComponentGetSourceSelect: {
            uint32_t src_ptr = mac_mem_read32(params + 4U);
            if (src_ptr >= 0x400U && src_ptr + 4U < MAC_RAM_SIZE) {
                mac_mem_write32(src_ptr, g_sdev_source);
            }
            result = 0;
            break;
        }

        case kSoundComponentSetOutputSelect: {
            uint32_t actual_ptr = mac_mem_read32(params + 4U);
            uint32_t req_ptr    = mac_mem_read32(params + 8U);
            if (req_ptr >= 0x400U && req_ptr + 28U < MAC_RAM_SIZE) {
                uint16_t ch = mac_mem_read16(req_ptr + 0x08U);
                uint16_t sz = mac_mem_read16(req_ptr + 0x0AU);
                uint32_t rt = mac_mem_read32(req_ptr + 0x0CU) >> 16;
                if (ch == 1U || ch == 2U) {
                    g_sdev_channels = ch;
                }
                if (sz == 8U || sz == 16U) {
                    g_sdev_bits = sz;
                }
                if (rt == 22050U || rt == 44100U || rt == 48000U) {
                    g_sdev_rate = rt;
                }
            }
            mac_mem_write32(PV_AUDIO_SDEV_DATA + 0x00U, 0U);
            mac_mem_write32(PV_AUDIO_SDEV_DATA + 0x04U,
                            (g_sdev_bits == 16U) ? FOURCC('t','w','o','s') : FOURCC('r','a','w',' '));
            mac_mem_write16(PV_AUDIO_SDEV_DATA + 0x08U, g_sdev_channels);
            mac_mem_write16(PV_AUDIO_SDEV_DATA + 0x0AU, g_sdev_bits);
            mac_mem_write32(PV_AUDIO_SDEV_DATA + 0x0CU, g_sdev_rate << 16);
            mac_mem_write32(PV_AUDIO_SDEV_DATA + 0x10U, 0U);
            mac_mem_write32(PV_AUDIO_SDEV_DATA + 0x14U, 0U);
            mac_mem_write32(PV_AUDIO_SDEV_DATA + 0x18U, 0U);
            if (actual_ptr >= 0x400U && actual_ptr + 4U < MAC_RAM_SIZE) {
                mac_mem_write32(actual_ptr, PV_AUDIO_SDEV_DATA);
            }
            result = 0;
            break;
        }

        case kSoundComponentGetInfoSelect: {
            uint32_t info_ptr = mac_mem_read32(params + 4U);
            uint32_t sel      = mac_mem_read32(params + 8U);
            if (info_ptr < 0x400U || info_ptr + 6U >= MAC_RAM_SIZE) {
                result = kSiUnknownInfoType;
                break;
            }
            switch (sel) {
                case FOURCC('s','r','a','t'): /* siSampleRate */
                    mac_mem_write32(info_ptr, g_sdev_rate << 16);
                    result = 0;
                    break;
                case FOURCC('s','s','i','z'): /* siSampleSize */
                    mac_mem_write16(info_ptr, g_sdev_bits);
                    result = 0;
                    break;
                case FOURCC('c','h','a','n'): /* siNumberChannels */
                    mac_mem_write16(info_ptr, g_sdev_channels);
                    result = 0;
                    break;
                case FOURCC('h','v','o','l'): /* siHardwareVolume */
                case FOURCC('s','v','o','l'): /* siSpeakerVolume (Main Volume slider) */
                    mac_mem_write32(info_ptr, g_sdev_volume);
                    result = 0;
                    break;
                case FOURCC('v','o','l','u'): /* siVolume (Channel / Alert volume) */
                    mac_mem_write32(info_ptr, g_sdev_beep_volume);
                    result = 0;
                    break;
                case FOURCC('h','m','u','t'): /* siHardwareMute */
                case FOURCC('s','m','u','t'): /* siSpeakerMute (Mute checkbox) */
                    mac_mem_write16(info_ptr, g_sdev_mute);
                    result = 0;
                    break;
                case FOURCC('h','s','t','p'): /* siHardwareVolumeSteps */
                    mac_mem_write16(info_ptr, 256U);
                    result = 0;
                    break;
                case FOURCC('s','b','s','t'): /* siHardwareBusy */
                    mac_mem_write16(info_ptr, g_sdev_active ? 1U : 0U);
                    result = 0;
                    break;
                case FOURCC('o','p','t','s'): /* siOptionsDialog */
                    mac_mem_write16(info_ptr, 0U);
                    result = 0;
                    break;
                case FOURCC('s','r','a','v'): /* siSampleRateAvailable */
                    mac_mem_write16(info_ptr, 2U);
                    mac_mem_write32(PV_AUDIO_INFO_SCRATCH + 0U, 44100U << 16);
                    mac_mem_write32(PV_AUDIO_INFO_SCRATCH + 4U, 22050U << 16);
                    m68k_set_reg(M68K_REG_A0, PV_AUDIO_INFO_SCRATCH);
                    m68k_set_reg(M68K_REG_A1, info_ptr);
                    m68k_set_reg(M68K_REG_D1, 8U);
                    result = 0;
                    break;
                case FOURCC('s','s','a','v'): /* siSampleSizeAvailable */
                    mac_mem_write16(info_ptr, 2U);
                    mac_mem_write16(PV_AUDIO_INFO_SCRATCH + 0U, 16U);
                    mac_mem_write16(PV_AUDIO_INFO_SCRATCH + 2U, 8U);
                    m68k_set_reg(M68K_REG_A0, PV_AUDIO_INFO_SCRATCH);
                    m68k_set_reg(M68K_REG_A1, info_ptr);
                    m68k_set_reg(M68K_REG_D1, 4U);
                    result = 0;
                    break;
                case FOURCC('c','h','a','v'): /* siChannelAvailable */
                    mac_mem_write16(info_ptr, 2U);
                    mac_mem_write16(PV_AUDIO_INFO_SCRATCH + 0U, 2U);
                    mac_mem_write16(PV_AUDIO_INFO_SCRATCH + 2U, 1U);
                    m68k_set_reg(M68K_REG_A0, PV_AUDIO_INFO_SCRATCH);
                    m68k_set_reg(M68K_REG_A1, info_ptr);
                    m68k_set_reg(M68K_REG_D1, 4U);
                    result = 0;
                    break;
                case FOURCC('c','o','m','p'): /* siCompressionAvailable */
                    mac_mem_write16(info_ptr, 2U);
                    mac_mem_write32(PV_AUDIO_INFO_SCRATCH + 0U, FOURCC('N','O','N','E'));
                    mac_mem_write32(PV_AUDIO_INFO_SCRATCH + 4U, FOURCC('t','w','o','s'));
                    m68k_set_reg(M68K_REG_A0, PV_AUDIO_INFO_SCRATCH);
                    m68k_set_reg(M68K_REG_A1, info_ptr);
                    m68k_set_reg(M68K_REG_D1, 8U);
                    result = 0;
                    break;
                default:
                    result = kSiUnknownInfoType;
                    break;
            }
            break;
        }

        case kSoundComponentSetInfoSelect: {
            uint32_t info_val = mac_mem_read32(params + 4U);
            uint32_t sel      = mac_mem_read32(params + 8U);
            switch (sel) {
                case FOURCC('h','v','o','l'): /* siHardwareVolume */
                case FOURCC('s','v','o','l'): /* siSpeakerVolume (Main Volume slider) */
                    g_sdev_volume = info_val;
                    result = 0;
                    break;
                case FOURCC('v','o','l','u'): /* siVolume (Channel / Alert volume) */
                    g_sdev_beep_volume = info_val;
                    result = 0;
                    break;
                case FOURCC('h','m','u','t'): /* siHardwareMute */
                case FOURCC('s','m','u','t'): /* siSpeakerMute (Mute checkbox) */
                    g_sdev_mute = (info_val != 0U) ? 1U : 0U;
                    result = 0;
                    break;
                case FOURCC('s','r','a','t'): { /* siSampleRate */
                    uint32_t hz = info_val >> 16;
                    if (hz == 22050U || hz == 44100U || hz == 48000U) {
                        g_sdev_rate = hz;
                    }
                    result = 0;
                    break;
                }
                case FOURCC('s','s','i','z'):
                    if ((info_val & 0xFFFFU) == 8U || (info_val & 0xFFFFU) == 16U) {
                        g_sdev_bits = (uint16_t)(info_val & 0xFFFFU);
                    }
                    result = 0;
                    break;
                case FOURCC('c','h','a','n'):
                    if ((info_val & 0xFFFFU) == 1U || (info_val & 0xFFFFU) == 2U) {
                        g_sdev_channels = (uint16_t)(info_val & 0xFFFFU);
                    }
                    result = 0;
                    break;
                default:
                    result = kSiUnknownInfoType;
                    break;
            }
            break;
        }

        case kSoundComponentStartSourceSelect:
            g_sdev_active = true;
            kprintf("  [SDEV-START] source=0x%08X\n", g_sdev_source);
            result = 0;
            break;

        case kSoundComponentPlaySourceBufferSelect: {
            uint32_t pb      = mac_mem_read32(params + 8U);
            uint32_t actions = mac_mem_read32(params + 4U);
            g_sdev_active = true;
            if (pb >= 0x400U && pb + 0x40U < MAC_RAM_SIZE) {
                uint32_t fmt = mac_mem_read32(pb + 0x08U);
                kprintf("  [SDEV-PLAY] pb=0x%08X act=0x%08X fmt='%c%c%c%c' ch=%u bits=%u rate=%u frames=%u buf=0x%08X more=0x%08X comp=0x%08X\n",
                        pb, actions,
                        (char)((fmt >> 24) & 0xFFU), (char)((fmt >> 16) & 0xFFU),
                        (char)((fmt >> 8) & 0xFFU),  (char)(fmt & 0xFFU),
                        (uint32_t)mac_mem_read16(pb + 0x0CU),
                        (uint32_t)mac_mem_read16(pb + 0x0EU),
                        mac_mem_read32(pb + 0x10U) >> 16,
                        mac_mem_read32(pb + 0x14U),
                        mac_mem_read32(pb + 0x18U),
                        mac_mem_read32(pb + 0x30U),
                        mac_mem_read32(pb + 0x34U));
                audio_sdev_submit_pb(pb, false);
            }
            result = 0;
            break;
        }

        case kSoundComponentStopSourceSelect:
        case kSoundComponentPauseSourceSelect:
            g_sdev_active = false;
            if (g_sdev_pb_addr != 0U) {
                g_sdev_prev_comp_pb = g_sdev_pb_addr;
                g_sdev_pb_addr      = 0U;
            }
            result = 0;
            break;

        default:
            result = kBadComponentSelector;
            break;
    }

#ifndef RELEASE_BUILD
    {
        static uint32_t s_comp_logs = 0U;
        if (s_comp_logs < 48U) {
            s_comp_logs++;
            uint32_t sel4 = (what == kSoundComponentGetInfoSelect || what == kSoundComponentSetInfoSelect)
                                ? mac_mem_read32(params + 8U)
                                : 0U;
            kprintf("  [SDEV-CALL #%u] what=%d (0x%04X) sel='%c%c%c%c' -> res=%d\n",
                    s_comp_logs, (int)what, (uint32_t)(uint16_t)what,
                    (sel4 >= 0x20202020U) ? (char)((sel4 >> 24) & 0xFFU) : '.',
                    (sel4 >= 0x20202020U) ? (char)((sel4 >> 16) & 0xFFU) : '.',
                    (sel4 >= 0x20202020U) ? (char)((sel4 >> 8) & 0xFFU)  : '.',
                    (sel4 >= 0x20202020U) ? (char)(sel4 & 0xFFU)         : '.',
                    (int)result);
        }
    }
#endif

    m68k_set_reg(M68K_REG_D0, (uint32_t)result);
}

void audio_driver_vbl_tick(void) {
    if (g_sdev_register_pending && !g_sdev_registered) {
        audio_sdev_try_register();
    }
    if (g_sdev_pb_addr != 0U || g_sdev_prev_comp_pb != 0U) {
        audio_sdev_service_pb();
    } else if (g_sdev_active) {
        audio_sdev_pull_mixer();
    }
    if (g_asc_cnt_a > 0U || g_asc_cnt_b > 0U) {
        audio_asc_flush_fifo();
    }
    sound_poll();
}

uint8_t audio_asc_read8(uint32_t addr) {
    uint32_t reg = addr & 0x0FFFU;
    switch (reg) {
        case 0x800U: return 0x00U;       /* ASC version */
        case 0x801U: return g_asc_mode;  /* ASC mode */
        case 0x802U: return g_asc_ctrl;  /* ASC control */
        case 0x804U: return 0x05U;       /* FIFO status: Ch A & Ch B half-empty ready */
        case 0x806U: return g_asc_volume;
        default:     return 0x00U;
    }
}

void audio_asc_write8(uint32_t addr, uint8_t val) {
    uint32_t reg = addr & 0x0FFFU;
    if (reg < 0x400U) {
        /* Channel A 8-bit unsigned FIFO */
        if (g_asc_cnt_a < AUDIO_ASC_FIFO_SZ) {
            g_asc_fifo_a[g_asc_cnt_a++] = val;
        }
        if (g_asc_cnt_a >= AUDIO_ASC_FIFO_SZ) {
            audio_asc_flush_fifo();
        }
        return;
    }
    if (reg < 0x800U) {
        /* Channel B 8-bit unsigned FIFO */
        if (g_asc_cnt_b < AUDIO_ASC_FIFO_SZ) {
            g_asc_fifo_b[g_asc_cnt_b++] = val;
        }
        if (g_asc_cnt_b >= AUDIO_ASC_FIFO_SZ) {
            audio_asc_flush_fifo();
        }
        return;
    }
    switch (reg) {
        case 0x801U: g_asc_mode = val; break;
        case 0x802U: g_asc_ctrl = val; break;
        case 0x803U:
            if (val & 0x80U) {
                g_asc_cnt_a = 0U;
                g_asc_cnt_b = 0U;
            }
            break;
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
