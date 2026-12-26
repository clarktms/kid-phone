#include "audio_engine.h"

#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"
#include "app_task.h"
#include "config_store.h"
#include "g711.h"
#include "modes.h"
#include "prompts.h"
#include "resampler.h"
#include "ringer.h"
#include "ringtone.h"
#include "rtp.h"
#include "secret.h"
#include "usb_audio.h"

static const char *TAG = "audio";

#define TEL_RATE        8000
#define MAX_RATE        48000
#define MAX_BLOCK       (MAX_RATE / 1000 * APP_BLOCK_MS)      /* frames per block at 48 kHz */
#define TEL_BLOCK       (TEL_RATE / 1000 * APP_BLOCK_MS)      /* 80 */
#define MIC_RING_CAP    (MAX_BLOCK * (APP_MIC_MAX_BLOCKS + 2))
#define RAW_BUF_BYTES   (MAX_BLOCK * 2 * 4 * 2)               /* two blocks, stereo, 32-bit */

/* ---------------------------------------------------------------------------
 * Mic jitter ring (mono int16 at the mic rate). Only the audio task touches it.
 * ------------------------------------------------------------------------- */
/* Touched only by the audio task, so they live in PSRAM (EXT_RAM_BSS_ATTR
 * needs CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY). USB DMA buffers stay
 * in the UAC driver. */
static EXT_RAM_BSS_ATTR int16_t s_mic_ring[MIC_RING_CAP];
static size_t s_mr_head, s_mr_count;

static void mic_ring_clear(void)
{
    s_mr_head = 0;
    s_mr_count = 0;
}

/* Returns the number of samples dropped (oldest first) to make room. */
static size_t mic_ring_push(const int16_t *x, size_t n, size_t cap)
{
    size_t dropped = 0;
    for (size_t i = 0; i < n; i++) {
        size_t tail = (s_mr_head + s_mr_count) % MIC_RING_CAP;
        s_mic_ring[tail] = x[i];
        if (s_mr_count < cap) {
            s_mr_count++;
        } else {
            s_mr_head = (s_mr_head + 1) % MIC_RING_CAP;
            dropped++;
        }
    }
    return dropped;
}

static size_t mic_ring_pop(int16_t *x, size_t n)
{
    if (n > s_mr_count) {
        n = s_mr_count;
    }
    for (size_t i = 0; i < n; i++) {
        x[i] = s_mic_ring[s_mr_head];
        s_mr_head = (s_mr_head + 1) % MIC_RING_CAP;
    }
    s_mr_count -= n;
    return n;
}

/* ---------------------------------------------------------------------------
 * Sample format conversion (USB little-endian PCM <-> mono int16)
 * ------------------------------------------------------------------------- */

static inline int32_t read_sample(const uint8_t *p, uint8_t subframe)
{
    switch (subframe) {
    case 2: return (int16_t)(p[0] | (p[1] << 8));
    case 3: return (int16_t)(p[1] | (p[2] << 8));          /* top 16 of 24 */
    case 4: return (int16_t)(p[2] | (p[3] << 8));          /* top 16 of 32 */
    default: return 0;
    }
}

static inline void write_sample(uint8_t *p, uint8_t subframe, int16_t v)
{
    switch (subframe) {
    case 2: p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; break;
    case 3: p[0] = 0; p[1] = v & 0xff; p[2] = (v >> 8) & 0xff; break;
    case 4: p[0] = 0; p[1] = 0; p[2] = v & 0xff; p[3] = (v >> 8) & 0xff; break;
    default: break;
    }
}

/* Interleaved device frames -> mono (channels averaged). */
static void unpack_mono(const uint8_t *raw, size_t frames, const ua_stream_t *s, int16_t *out)
{
    const size_t fsz = (size_t)s->channels * s->subframe;
    for (size_t i = 0; i < frames; i++) {
        const uint8_t *f = raw + i * fsz;
        int32_t acc = 0;
        for (int c = 0; c < s->channels; c++) {
            acc += read_sample(f + c * s->subframe, s->subframe);
        }
        out[i] = (int16_t)(acc / s->channels);
    }
}

/* Mono -> interleaved device frames (duplicated to every channel). */
static void pack_mono(const int16_t *in, size_t frames, const ua_stream_t *s, uint8_t *raw)
{
    const size_t fsz = (size_t)s->channels * s->subframe;
    for (size_t i = 0; i < frames; i++) {
        uint8_t *f = raw + i * fsz;
        for (int c = 0; c < s->channels; c++) {
            write_sample(f + c * s->subframe, s->subframe, in[i]);
        }
    }
}

/* ---------------------------------------------------------------------------
 * Engine state
 * ------------------------------------------------------------------------- */

typedef struct {
    /* stream snapshot for this generation */
    uint32_t gen;
    ua_stream_t mic, spk;
    bool have_mic, have_spk;

    /* telephone path */
    bool tel_ok;           /* both rates are integer multiples of 8 kHz */
    resampler_t dec;       /* mic rate -> 8 kHz */
    resampler_t itp;       /* 8 kHz -> spk rate */

    /* prompt path */
    bool prompt_ok;        /* spk rate is an integer multiple of PROMPT_RATE */
    resampler_t pitp;      /* PROMPT_RATE -> spk rate */
    prompt_id_t pr_id;     /* playing now, PROMPT_NONE if nothing */
    uint32_t pr_req;       /* request number of pr_id (prompt_poll) */
    const uint8_t *pr_clip;
    size_t pr_n, pr_pos;   /* clip length and read position, in samples */
    bool pr_restart;       /* clear the interpolator before the next block */

    /* dial tone oscillators */
    float ph1, ph2;
    uint32_t ring_pos;   /* samples into the ringback cadence */
    bool fade_in;          /* ramp up the first block of a new tone mode */

    bool primed;           /* loopback has enough mic data buffered */
    app_mode_t last_mode;

    /* stats, reset every period */
    uint32_t frames_in, frames_out, underruns, overruns, tx_fail, clips, limited;
    int peak;
    int64_t sum_sq;
    uint32_t n_sq;
    int64_t next_stats_us;
} engine_t;

static engine_t E;

static EXT_RAM_BSS_ATTR uint8_t s_raw_in[RAW_BUF_BYTES];
static size_t s_raw_carry;                 /* bytes of a partial frame left in s_raw_in */
static esp_err_t s_mic_read_err;           /* last uac read result, for the 1 s call log */
static EXT_RAM_BSS_ATTR uint8_t s_raw_out[MAX_BLOCK * 2 * 4];
static EXT_RAM_BSS_ATTR int16_t s_mono_in[RAW_BUF_BYTES / 2];
static EXT_RAM_BSS_ATTR int16_t s_blk_mic[MAX_BLOCK];
static EXT_RAM_BSS_ATTR int16_t s_blk_out[MAX_BLOCK];
static EXT_RAM_BSS_ATTR int16_t s_blk_tel[TEL_BLOCK];
static EXT_RAM_BSS_ATTR uint8_t s_blk_ulaw[TEL_BLOCK];
static EXT_RAM_BSS_ATTR int16_t s_blk_prompt[MAX_BLOCK];

/* 4th-order Butterworth high-pass at 300 Hz, 8 kHz. Two cascaded biquads
 * (Q = 1/(2 sin((2k+1)π/8))), direct form 1 transposed, passband gain 1.
 * 100 Hz is about -38 dB, 300 Hz is -3 dB, 1 kHz is unity. */
static const float HP_B[2][3] = {
    {0.905308604f, -1.81061721f, 0.905308604f},
    {0.811223924f, -1.62244785f, 0.811223924f},
};
static const float HP_A[2][2] = {
    {-1.78525305f, 0.835981369f},
    {-1.59971964f, 0.645175993f},
};
/* High-shelf, 2 kHz, +6 dB, slope 1. Across 2.5–3.4 kHz this is +5.0 to
 * +6.0 dB. A 2.7 kHz peaking filter (Q 0.8, +6 dB) is only +1.8 dB at
 * 3.4 kHz, so the shelf is the flatter of the two. 700 Hz is +0.04 dB. */
static const float PR_B[3] = {1.41253754f, -0.284718931f, 0.252511173f};
static const float PR_A[2] = {0.201565567f, 0.178764221f};
static int32_t mic_gain_q10(uint8_t db);

static float s_hp_z[2][2];
static float s_pr_z[2];
/* Feedforward peak envelope. Attack 1 ms, release 100 ms, at 8 kHz. */
static float s_lim_env;
static const float LIM_ATT = 0.117503097f;
static const float LIM_REL = 0.001249219f;
static const float LIM_KNEE_LIN = 18426.8f; /* -5 dBFS: below this, gain is 1 */
static const float LIM_SOFT = 27570.0f;     /* -1.5 dBFS tanh safety */

static float df1t(float x, const float b0, const float b1, const float b2, const float a1, const float a2, float z[2])
{
    const float y = b0 * x + z[0];
    z[0] = b1 * x - a1 * y + z[1];
    z[1] = b2 * x - a2 * y;
    return y;
}

/* Infinite-ratio soft knee, 4 dB wide, centered on -3 dBFS. Unity at and
 * below -5 dBFS, output held at -3 dBFS once the level is above -1 dBFS. */
static float limiter_gain(float env)
{
    if (env <= LIM_KNEE_LIN) {
        return 1.0f;
    }
    const float level_db = 20.0f * log10f(env * (1.0f / 32768.0f));
    const float over = level_db - (-3.0f);
    if (over > 2.0f) {
        return 23170.4f / env; /* -3 dBFS */
    }
    const float x = over + 2.0f;
    const float out_db = level_db - (x * x) * (1.0f / 8.0f);
    return (32768.0f * powf(10.0f, out_db * 0.05f)) / env;
}

/* Linear below -1.5 dBFS. Above that, bend toward full scale so the 1 ms
 * attack cannot hard-clip. Quiet speech never reaches it. */
static float soft_ceiling(float y)
{
    const float ax = fabsf(y);
    if (ax <= LIM_SOFT) {
        return y;
    }
    const float room = 32767.0f - LIM_SOFT;
    const float shaped = LIM_SOFT + room * tanhf((ax - LIM_SOFT) / room);
    return copysignf(shaped, y);
}

static void mic_tx_reset(void)
{
    s_hp_z[0][0] = s_hp_z[0][1] = s_hp_z[1][0] = s_hp_z[1][1] = 0.0f;
    s_pr_z[0] = s_pr_z[1] = 0.0f;
    s_lim_env = 0.0f;
}

/* High-pass, then the presence shelf. encode also applies the fixed boost
 * and the limiter, which is the sample mu-law will see. The shelf and the
 * high-pass are not on the test tone. */
static void apply_mic_tx(int16_t *s, size_t n, bool encode)
{
    const float boost = encode ? (float)mic_gain_q10(config_mic_boost_db()) * (1.0f / 1024.0f) : 1.0f;
    for (size_t i = 0; i < n; i++) {
        float x = (float)s[i];
        for (int k = 0; k < 2; k++) {
            x = df1t(x, HP_B[k][0], HP_B[k][1], HP_B[k][2], HP_A[k][0], HP_A[k][1], s_hp_z[k]);
        }
        x = df1t(x, PR_B[0], PR_B[1], PR_B[2], PR_A[0], PR_A[1], s_pr_z);
        if (encode) {
            x *= boost;
            const float ax = fabsf(x);
            s_lim_env += (ax > s_lim_env ? LIM_ATT : LIM_REL) * (ax - s_lim_env);
            const float g = limiter_gain(s_lim_env);
            const float y = soft_ceiling(x * g);
            if (g < 0.999f || y != x * g) {
                E.limited++;
            }
            x = y;
        }
        if (x > 32767.0f) {
            x = 32767.0f;
        } else if (x < -32768.0f) {
            x = -32768.0f;
        }
        s[i] = (int16_t)lrintf(x);
    }
}

static void reset_paths(void)
{
    mic_ring_clear();
    s_raw_carry = 0;
    E.primed = false;
    mic_tx_reset();
    if (E.tel_ok) {
        resampler_reset(&E.dec);
        resampler_reset(&E.itp);
    }
}

/* Called with the usb lock held when the generation changed. */
static void reconfigure(const ua_state_t *st)
{
    resampler_deinit(&E.dec);
    resampler_deinit(&E.itp);
    resampler_deinit(&E.pitp);
    E.gen = st->generation;
    E.mic = st->mic;
    E.spk = st->spk;
    E.have_mic = st->mic.active;
    E.have_spk = st->spk.active;
    E.tel_ok = false;

    if (E.have_mic && E.have_spk && E.mic.rate % TEL_RATE == 0 && E.spk.rate % TEL_RATE == 0) {
        int rd = E.mic.rate / TEL_RATE;
        int ri = E.spk.rate / TEL_RATE;
        E.tel_ok = resampler_decim_init(&E.dec, rd, (float)E.mic.rate, APP_TEL_CUTOFF_HZ) &&
                   resampler_interp_init(&E.itp, ri, (float)E.spk.rate, APP_TEL_CUTOFF_HZ);
        if (!E.tel_ok) {
            ESP_LOGE(TAG, "resampler init failed (out of memory?)");
        }
    }
    E.prompt_ok = E.have_spk && E.spk.rate % PROMPT_RATE == 0 &&
                  resampler_interp_init(&E.pitp, E.spk.rate / PROMPT_RATE, (float)E.spk.rate, APP_PROMPT_CUTOFF_HZ);
    if (E.have_spk && !E.prompt_ok) {
        ESP_LOGW(TAG, "earpiece rate %" PRIu32 " Hz: spoken prompts unavailable (tones only)", E.spk.rate);
    }
    E.pr_restart = true;
    reset_paths();

    if (E.have_mic || E.have_spk) {
        float dc = 0.0f;
        if (E.tel_ok && E.dec.coef) {
            for (int i = 0; i < E.dec.taps; i++) {
                dc += E.dec.coef[i];
            }
        }
        ESP_LOGI(TAG, "engine: mic %s, earpiece %s, telephone path %s (%d-tap polyphase at %.0f Hz, DC gain %.3f; call mic high-pass 300 Hz, presence +6 dB), wideband %s",
                 E.have_mic ? "yes" : "NO", E.have_spk ? "yes" : "NO",
                 E.tel_ok ? "ready" : "unavailable", E.tel_ok ? E.dec.taps : 0, (double)APP_TEL_CUTOFF_HZ, (double)dc,
                 (E.have_mic && E.have_spk && E.mic.rate == E.spk.rate) ? "direct copy"
                 : (E.tel_ok ? "rates differ, falls back to 8 kHz path" : "unavailable"));
    }
}

/* Loopback, a call, and a secret recording use the mic. Idle reads it and
 * drops it, so the USB IN pipe stays empty without filling the jitter ring
 * (that fill is what counted an overrun on every 10 ms pass). */
static bool mode_keeps_mic(app_mode_t mode)
{
    return mode == MODE_A_WIDEBAND_LOOPBACK || mode == MODE_B_TELEPHONE_LOOPBACK || mode == MODE_CALL ||
           mode == MODE_SECRET;
}

/* Five seconds of the mic, in PSRAM, for the setup page. The audio task
 * writes only while CAP_REC. The HTTP task reads only while CAP_READY and
 * holds s_cap_readers so a new recording waits. */
#define CAP_SEC 5
enum { CAP_IDLE = 0, CAP_REC = 1, CAP_READY = 2 };

static int16_t *s_cap_raw;
static int16_t *s_cap_8k;
static size_t s_cap_raw_max;
static size_t s_cap_8k_max;
static size_t s_cap_raw_n;
static size_t s_cap_8k_n;
static uint32_t s_cap_rate;
static bool s_cap_want_8k;
static _Atomic int s_cap_state;
static _Atomic int s_cap_readers;
static float s_tone_ph;

static void cap_maybe_done(void)
{
    if (atomic_load(&s_cap_state) != CAP_REC) {
        return;
    }
    const bool raw_done = s_cap_raw_n >= s_cap_raw_max;
    const bool k8_done = !s_cap_want_8k || s_cap_8k_n >= s_cap_8k_max;
    if (raw_done && k8_done) {
        atomic_store(&s_cap_state, CAP_READY);
        ESP_LOGI(TAG, "mic capture ready: %" PRIu32 " samples at %" PRIu32 " Hz, %" PRIu32 " at 8 kHz",
                 (uint32_t)s_cap_raw_n, s_cap_rate, (uint32_t)s_cap_8k_n);
    }
}

static void cap_push(int16_t *dst, size_t *n, size_t max, const int16_t *src, size_t count)
{
    if (!dst || atomic_load(&s_cap_state) != CAP_REC || *n >= max) {
        cap_maybe_done();
        return;
    }
    size_t room = max - *n;
    if (count > room) {
        count = room;
    }
    memcpy(dst + *n, src, count * sizeof(int16_t));
    *n += count;
    cap_maybe_done();
}

static bool cap_alloc(uint32_t rate)
{
    const size_t raw_max = (size_t)rate * CAP_SEC;
    const size_t k8_max = (size_t)TEL_RATE * CAP_SEC;
    if (s_cap_raw && s_cap_8k && s_cap_raw_max == raw_max && s_cap_8k_max == k8_max) {
        return true;
    }
    int16_t *raw = heap_caps_malloc(raw_max * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int16_t *k8 = heap_caps_malloc(k8_max * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!raw || !k8) {
        heap_caps_free(raw);
        heap_caps_free(k8);
        ESP_LOGE(TAG, "mic capture: PSRAM alloc failed");
        return false;
    }
    heap_caps_free(s_cap_raw);
    heap_caps_free(s_cap_8k);
    s_cap_raw = raw;
    s_cap_8k = k8;
    s_cap_raw_max = raw_max;
    s_cap_8k_max = k8_max;
    return true;
}

bool audio_mic_capture_begin(void)
{
    if (atomic_load(&s_cap_readers) != 0) {
        return false;
    }
    const uint32_t rate = (E.have_mic && E.mic.rate) ? E.mic.rate : 48000;
    if (!cap_alloc(rate)) {
        return false;
    }
    const app_mode_t mode = app_mode_get();
    s_cap_rate = rate;
    s_cap_raw_n = 0;
    s_cap_8k_n = 0;
    /* 8 kHz is the call (or loopback) signal, or a decimation of the idle
     * mic. Wideband loopback and secret recording have no 8 kHz path. */
    s_cap_want_8k = E.tel_ok && (mode == MODE_CALL || mode == MODE_B_TELEPHONE_LOOPBACK || !mode_keeps_mic(mode));
    atomic_store(&s_cap_state, CAP_REC);
    ESP_LOGI(TAG, "mic capture: 5 s, raw %" PRIu32 " Hz, 8 kHz %s", rate, s_cap_want_8k ? "on" : "off");
    return true;
}

bool audio_mic_wav_acquire(bool raw, const int16_t **pcm, size_t *n, uint32_t *rate)
{
    if (atomic_load(&s_cap_state) != CAP_READY) {
        return false;
    }
    atomic_fetch_add(&s_cap_readers, 1);
    if (atomic_load(&s_cap_state) != CAP_READY) {
        atomic_fetch_sub(&s_cap_readers, 1);
        return false;
    }
    if (raw) {
        *pcm = s_cap_raw;
        *n = s_cap_raw_n;
        *rate = s_cap_rate;
    } else {
        *pcm = s_cap_8k;
        *n = s_cap_8k_n;
        *rate = TEL_RATE;
    }
    if (*pcm == NULL || *n == 0) {
        atomic_fetch_sub(&s_cap_readers, 1);
        return false;
    }
    return true;
}

void audio_mic_wav_release(void)
{
    atomic_fetch_sub(&s_cap_readers, 1);
}

static void cap_on_raw(const int16_t *s, size_t n)
{
    if (atomic_load(&s_cap_state) != CAP_REC) {
        return;
    }
    cap_push(s_cap_raw, &s_cap_raw_n, s_cap_raw_max, s, n);
    /* Dial tone and the other idle modes do not run the call decimator,
     * so the 8 kHz file is built here. A call decimates in call_path. */
    if (!s_cap_want_8k || mode_keeps_mic(app_mode_get()) || !E.tel_ok) {
        return;
    }
    const int ratio = E.dec.ratio > 0 ? E.dec.ratio : 1;
    int16_t tel[256];
    size_t off = 0;
    while (off < n && atomic_load(&s_cap_state) == CAP_REC) {
        size_t chunk = n - off;
        const size_t max_in = (size_t)256 * (size_t)ratio;
        if (chunk > max_in) {
            chunk = max_in;
        }
        const size_t n8 = resampler_decim_process(&E.dec, s + off, chunk, tel);
        apply_mic_tx(tel, n8, false);
        cap_push(s_cap_8k, &s_cap_8k_n, s_cap_8k_max, tel, n8);
        off += chunk;
    }
}

static void cap_on_8k(const int16_t *s, size_t n)
{
    if (!s_cap_want_8k || !mode_keeps_mic(app_mode_get())) {
        return;
    }
    cap_push(s_cap_8k, &s_cap_8k_n, s_cap_8k_max, s, n);
}

/* 1 kHz at about -12 dBFS, phase kept across 10 ms blocks. */
static void fill_test_tone(int16_t *s, size_t n)
{
    const float twopi = 6.28318530718f;
    const float step = twopi * 1000.0f / (float)TEL_RATE;
    const float amp = 8231.0f;
    for (size_t i = 0; i < n; i++) {
        s[i] = (int16_t)lrintf(amp * sinf(s_tone_ph));
        s_tone_ph += step;
        if (s_tone_ph >= twopi) {
            s_tone_ph -= twopi;
        }
    }
}

/* Pull everything the driver has for the mic. keep stores it in the jitter ring. */
static void drain_mic(bool keep)
{
    const size_t fsz = (size_t)E.mic.channels * E.mic.subframe;
    const size_t cap = (size_t)E.mic.rate / 1000 * APP_BLOCK_MS * APP_MIC_MAX_BLOCKS;
    if (!keep && s_mr_count) {
        mic_ring_clear();
    }
    for (int pass = 0; pass < 4; pass++) {
        uint32_t got = 0;
        size_t want = (sizeof(s_raw_in) - s_raw_carry) / fsz * fsz;
        esp_err_t err = uac_host_device_read(E.mic.handle, s_raw_in + s_raw_carry, want, &got, 0);
        if (err != ESP_OK || got == 0) {
            s_mic_read_err = err != ESP_OK ? err : ESP_ERR_TIMEOUT;
            return;
        }
        s_mic_read_err = ESP_OK;
        size_t total = s_raw_carry + got;
        size_t frames = total / fsz;
        unpack_mono(s_raw_in, frames, &E.mic, s_mono_in);
        s_raw_carry = total - frames * fsz;
        if (s_raw_carry) {
            memmove(s_raw_in, s_raw_in + frames * fsz, s_raw_carry);
        }
        for (size_t i = 0; i < frames; i++) {
            int a = abs(s_mono_in[i]);
            if (a > E.peak) {
                E.peak = a;
            }
            E.sum_sq += (int64_t)s_mono_in[i] * (int64_t)s_mono_in[i];
            E.n_sq++;
        }
        E.frames_in += frames;
        cap_on_raw(s_mono_in, frames);
        if (keep) {
            /* A USB dump of old samples would otherwise sit in the ring and
             * go out late. Keep only the newest cap samples of this read. */
            const int16_t *src = s_mono_in;
            size_t n = frames;
            if (n > cap) {
                src += n - cap;
                n = cap;
                E.overruns++;
            }
            size_t dropped = mic_ring_push(src, n, cap);
            if (dropped) {
                E.overruns++;
            }
        }
        if (got < want) {
            return; /* driver ring is empty now */
        }
    }
}

/*
 * Take n mic samples for loopback. Waits for APP_MIC_PRIME_BLOCKS of data
 * after any starvation so a short gap does not turn into constant stutter.
 * Returns false (and zero-fills) when not enough data.
 */
static bool take_mic(int16_t *dst, size_t n)
{
    const size_t prime = (size_t)E.mic.rate / 1000 * APP_BLOCK_MS * APP_MIC_PRIME_BLOCKS;
    if (!E.primed) {
        if (s_mr_count < prime) {
            memset(dst, 0, n * sizeof(int16_t));
            return false;
        }
        E.primed = true;
    }
    size_t got = mic_ring_pop(dst, n);
    if (got < n) {
        memset(dst + got, 0, (n - got) * sizeof(int16_t));
        E.underruns++;
        E.primed = false;
        return false;
    }
    return true;
}

/* mic block -> 8 kHz -> (optional mu-law round trip) -> spk rate.
 * Unity gain. The 0.9.8 per-sample AGC is gone: it pumped 13 dB in a
 * second and held the soft knee at full scale. */
static void telephone_path(const int16_t *mic, size_t mic_n, int16_t *out, bool use_ulaw)
{
    size_t n8 = resampler_decim_process(&E.dec, mic, mic_n, s_blk_tel);
    E.clips += resampler_take_clips(&E.dec);
    cap_on_8k(s_blk_tel, n8);
    if (use_ulaw) {
        g711_ulaw_encode_buf(s_blk_tel, s_blk_ulaw, n8);
        g711_ulaw_decode_buf(s_blk_ulaw, s_blk_tel, n8);
    }
    resampler_interp_process(&E.itp, s_blk_tel, n8, out);
}

/* Fixed boost, Q10. 0 dB is 1024. +9 dB is the default when nothing is saved. */
static int32_t mic_gain_q10(uint8_t db)
{
    switch (db) {
    case 0:
        return 1024;
    case 3:
        return 1446;
    case 9:
        return 2886;
    case 12:
        return 4077;
    default:
        return 2886;
    }
}

/*
 * Call: the mode B pipeline split in two halves around the network.
 *   mic -> decimate to 8 kHz -> 300 Hz high-pass -> presence shelf
 *       -> fixed boost -> soft limiter -> mu-law -> RTP
 *   jitter buffer -> mu-law decode -> interpolate to the earpiece rate
 * The jitter buffer returns silence until early media or the answer arrives.
 * The boost is a constant. The test tone replaces the mic: no high-pass,
 * no presence shelf, no boost, no limiter.
 */
/* Speakerphone echo duck. Far-end RMS at or above about -28 dBFS ducks the
 * mic by 20 dB on the next block. After the far end drops, the duck holds
 * and then releases across 180 ms. Handset mode leaves the mic alone. */
static int32_t s_duck_q15 = 32768;
static int s_duck_hold;

static void duck_observe(const int16_t *s, size_t n)
{
    int64_t ss = 0;
    for (size_t i = 0; i < n; i++) {
        ss += (int32_t)s[i] * (int32_t)s[i];
    }
    const int64_t hot = (int64_t)1305 * 1305 * (int64_t)n;
    if (ss >= hot) {
        s_duck_q15 = 3277; /* 0.1, about -20 dB */
        s_duck_hold = 18;  /* 180 ms at 10 ms blocks */
        return;
    }
    if (s_duck_hold > 0) {
        s_duck_hold--;
        if (s_duck_hold < 4 && s_duck_q15 < 32768) {
            s_duck_q15 += (32768 - 3277) / 4;
            if (s_duck_q15 > 32768) {
                s_duck_q15 = 32768;
            }
        }
        return;
    }
    s_duck_q15 = 32768;
}

static void duck_apply(int16_t *s, size_t n)
{
    if (s_duck_q15 >= 32768) {
        return;
    }
    for (size_t i = 0; i < n; i++) {
        s[i] = (int16_t)(((int32_t)s[i] * s_duck_q15) >> 15);
    }
}

static void call_path(const int16_t *mic, size_t mic_n, int16_t *out)
{
    size_t n8 = resampler_decim_process(&E.dec, mic, mic_n, s_blk_tel);
    E.clips += resampler_take_clips(&E.dec);
    /* Same encode and RTP path, with the mic replaced by a steady tone.
     * The 8 kHz capture below records whatever is about to be encoded. */
    /* The test tone stays at -12 dBFS so a clean-or-not check is not also
     * a level check. The boost is only the microphone. The filter, boost,
     * and limiter are unchanged; speakerphone ducking is a later multiply. */
    const bool tone = config_mic_test_tone();
    if (tone) {
        fill_test_tone(s_blk_tel, n8);
    } else {
        apply_mic_tx(s_blk_tel, n8, true);
    }
    const bool speaker = speaker_on();
    if (!speaker) {
        s_duck_q15 = 32768;
        s_duck_hold = 0;
    } else if (!tone) {
        duck_apply(s_blk_tel, n8);
    }
    cap_on_8k(s_blk_tel, n8);
    g711_ulaw_encode_buf(s_blk_tel, s_blk_ulaw, n8);
    rtp_audio_tx_push(s_blk_ulaw, n8);

    rtp_audio_rx_pull(s_blk_ulaw, TEL_BLOCK);
    g711_ulaw_decode_buf(s_blk_ulaw, s_blk_tel, TEL_BLOCK);
    if (speaker) {
        duck_observe(s_blk_tel, TEL_BLOCK);
        speaker_rx_push(s_blk_tel, TEL_BLOCK);
    }
    const size_t nout = resampler_interp_process(&E.itp, s_blk_tel, TEL_BLOCK, out);
    if (speaker && nout) {
        memset(out, 0, nout * sizeof(int16_t));
    }
}

static void dial_tone(int16_t *out, size_t n, uint32_t rate)
{
    const float two_pi = 6.28318530718f;
    const float d1 = two_pi * 350.0f / rate;
    const float d2 = two_pi * 440.0f / rate;
    const float a = APP_DIALTONE_AMPL * 32767.0f;
    for (size_t i = 0; i < n; i++) {
        out[i] = (int16_t)(a * (sinf(E.ph1) + sinf(E.ph2)));
        E.ph1 += d1;
        E.ph2 += d2;
        if (E.ph1 > two_pi) {
            E.ph1 -= two_pi;
        }
        if (E.ph2 > two_pi) {
            E.ph2 -= two_pi;
        }
    }
}

/*
 * Two-tone cadence: f1 + f2 (f2 = 0 for a single tone) for on_ms, silence for
 * off_ms. E.ring_pos counts samples into the cadence; produce_block() resets it
 * on every mode change so each tone starts at the top of its "on" phase.
 */
static void cadence_tone(int16_t *out, size_t n, uint32_t rate, float f1, float f2, float ampl,
                         uint32_t on_ms, uint32_t off_ms)
{
    const uint32_t on = rate * on_ms / 1000;
    const uint32_t period = rate * (on_ms + off_ms) / 1000;
    const float two_pi = 6.28318530718f;
    const float d1 = two_pi * f1 / rate;
    const float d2 = two_pi * f2 / rate;
    const float a = ampl * 32767.0f;
    /* Each "on" burst ramps up and down over APP_TONE_RAMP_MS: a tone that
     * starts or stops at full amplitude clicks. */
    uint32_t r = rate * APP_TONE_RAMP_MS / 1000;
    if (r * 2 > on) {
        r = on / 2;
    }
    for (size_t i = 0; i < n; i++) {
        float v = sinf(E.ph1) + (f2 > 0.0f ? sinf(E.ph2) : 0.0f);
        float g = 0.0f;
        if (E.ring_pos < on) {
            g = 1.0f;
            if (r && E.ring_pos < r) {
                g = (float)E.ring_pos / r;
            } else if (r && E.ring_pos >= on - r) {
                g = (float)(on - E.ring_pos) / r;
            }
        }
        out[i] = (int16_t)(a * g * v);
        E.ph1 += d1;
        E.ph2 += d2;
        if (E.ph1 > two_pi) {
            E.ph1 -= two_pi;
        }
        if (E.ph2 > two_pi) {
            E.ph2 -= two_pi;
        }
        if (++E.ring_pos >= period) {
            E.ring_pos = 0;
        }
    }
}

/*
 * Emergency tone: four rising notes, a rest, the four again, one note slot
 * of APP_EMERGENCY_NOTE_MS each (APP_EMERGENCY_TONE_MS in all), then silence
 * until the mode changes. Every note ramps up and down like the cadence
 * tones. E.ring_pos counts samples from the start (reset on the mode change).
 */
static void emergency_tone(int16_t *out, size_t n, uint32_t rate)
{
    static const float k_notes[] = {523.25f, 659.25f, 783.99f, 1046.5f, 0.0f,
                                    523.25f, 659.25f, 783.99f, 1046.5f};
    const uint32_t slot = rate * APP_EMERGENCY_NOTE_MS / 1000;
    const uint32_t r = rate * APP_TONE_RAMP_MS / 1000;
    const float two_pi = 6.28318530718f;
    const float a = APP_EMERGENCY_AMPL * 32767.0f;
    for (size_t i = 0; i < n; i++) {
        const uint32_t k = E.ring_pos / slot;
        const uint32_t p = E.ring_pos % slot;
        const float f = k < sizeof(k_notes) / sizeof(k_notes[0]) ? k_notes[k] : 0.0f;
        float g = 0.0f;
        if (f > 0.0f) {
            g = p < r ? (float)p / r : p >= slot - r ? (float)(slot - p) / r : 1.0f;
            E.ph1 += two_pi * f / rate;
            if (E.ph1 > two_pi) {
                E.ph1 -= two_pi;
            }
        }
        out[i] = (int16_t)(a * g * sinf(E.ph1));
        if (E.ring_pos < UINT32_MAX) {
            E.ring_pos++;
        }
    }
}

/* Next block of the playing prompt. Past the end of the clip one more block
 * of silence flushes the interpolator, then the prompt is reported done. */
static void prompt_block(int16_t *out, size_t out_n)
{
    if (E.pr_id == PROMPT_NONE || !E.prompt_ok) {
        memset(out, 0, out_n * sizeof(int16_t));
        return;
    }
    if (E.pr_restart) {
        resampler_reset(&E.pitp);
        E.pr_restart = false;
    }
    const size_t in_n = out_n / (size_t)E.pitp.ratio;
    for (size_t i = 0; i < in_n; i++) {
        const size_t k = E.pr_pos + i;
        s_blk_prompt[i] = k < E.pr_n ? (int16_t)(E.pr_clip[2 * k] | (E.pr_clip[2 * k + 1] << 8)) : 0;
    }
    E.pr_pos += in_n;
    resampler_interp_process(&E.pitp, s_blk_prompt, in_n, out);
    if (E.pr_pos >= E.pr_n + in_n) {
        prompt_done(E.pr_req);
        E.pr_id = PROMPT_NONE;
    }
}

/* Drop the current prompt without playing the rest (call started, no
 * earpiece, rate the prompt path cannot do). */
static void prompt_stop(const char *why)
{
    if (E.pr_id != PROMPT_NONE) {
        ESP_LOGI(TAG, "prompt %s dropped (%s)", prompt_name(E.pr_id), why);
        E.pr_id = PROMPT_NONE;
    }
    prompt_done(E.pr_req);
}

/* Modes that are a generated tone (they get ramps at start and stop). */
static bool is_tone_mode(app_mode_t m)
{
    return m == MODE_C_DIAL_TONE || m == MODE_RINGBACK || m == MODE_SETUP_NEEDED || m == MODE_BUSY ||
           m == MODE_NO_WIFI || m == MODE_BEEP || m == MODE_EMERGENCY || m == MODE_MANUAL_DIAL;
}

/* Secret message recording: everything the mic ring holds goes to the
 * recorder (secret.c decimates it to 16 kHz); the earpiece stays silent. */
static void secret_block(int16_t *out, size_t out_n)
{
    if (E.have_mic) {
        size_t n;
        while ((n = mic_ring_pop(s_blk_mic, MAX_BLOCK)) > 0) {
            secret_audio_feed(s_blk_mic, n, E.mic.rate);
        }
    }
    memset(out, 0, out_n * sizeof(int16_t));
}

/* Linear ramp over the first len samples of b (clamped to n): up from 0 to
 * full, or down from full to 0 with everything after the ramp zeroed. */
static void ramp_block(int16_t *b, size_t n, size_t len, bool up)
{
    if (len > n) {
        len = n;
    }
    for (size_t i = 0; i < len; i++) {
        float g = (float)i / (float)len;
        b[i] = (int16_t)(b[i] * (up ? g : 1.0f - g));
    }
    if (!up) {
        memset(b + len, 0, (n - len) * sizeof(int16_t));
    }
}

static void render_block(app_mode_t mode, size_t out_n)
{
    const size_t mic_n = E.have_mic ? (size_t)E.mic.rate / 1000 * APP_BLOCK_MS : 0;

    switch (mode) {
    case MODE_A_WIDEBAND_LOOPBACK:
        if (!E.have_mic) {
            memset(s_blk_out, 0, out_n * sizeof(int16_t));
        } else if (E.mic.rate == E.spk.rate) {
            take_mic(s_blk_out, out_n);
        } else if (E.tel_ok) {
            take_mic(s_blk_mic, mic_n);
            telephone_path(s_blk_mic, mic_n, s_blk_out, false);
        } else {
            memset(s_blk_out, 0, out_n * sizeof(int16_t));
        }
        break;
    case MODE_B_TELEPHONE_LOOPBACK:
        if (E.tel_ok) {
            take_mic(s_blk_mic, mic_n);
            telephone_path(s_blk_mic, mic_n, s_blk_out, true);
        } else {
            memset(s_blk_out, 0, out_n * sizeof(int16_t));
        }
        break;
    case MODE_C_DIAL_TONE:
        dial_tone(s_blk_out, out_n, E.spk.rate);
        break;
    case MODE_MANUAL_DIAL: /* stutter dial tone: distinct from the ready tone */
        cadence_tone(s_blk_out, out_n, E.spk.rate, 350.0f, 440.0f, APP_DIALTONE_AMPL, APP_MANUAL_DIAL_ON_MS,
                     APP_MANUAL_DIAL_OFF_MS);
        break;
    case MODE_RINGBACK: /* US ringback: 440 + 480 Hz, 2 s on, 4 s off */
        cadence_tone(s_blk_out, out_n, E.spk.rate, 440.0f, 480.0f, APP_RINGBACK_AMPL,
                     APP_RINGBACK_ON_MS, APP_RINGBACK_OFF_MS);
        break;
    case MODE_SETUP_NEEDED: /* US reorder (fast busy): 480 + 620 Hz, 250/250 ms */
        cadence_tone(s_blk_out, out_n, E.spk.rate, 480.0f, 620.0f, APP_STATUS_TONE_AMPL,
                     APP_REORDER_ON_MS, APP_REORDER_OFF_MS);
        break;
    case MODE_BUSY: /* US busy: 480 + 620 Hz, 500/500 ms */
        cadence_tone(s_blk_out, out_n, E.spk.rate, 480.0f, 620.0f, APP_STATUS_TONE_AMPL,
                     APP_BUSY_ON_MS, APP_BUSY_OFF_MS);
        break;
    case MODE_NO_WIFI: /* slow single beep */
        cadence_tone(s_blk_out, out_n, E.spk.rate, APP_NOWIFI_BEEP_HZ, 0.0f, APP_STATUS_TONE_AMPL,
                     APP_NOWIFI_ON_MS, APP_NOWIFI_OFF_MS);
        break;
    case MODE_PROMPT:
        prompt_block(s_blk_out, out_n);
        break;
    case MODE_BEEP: /* one short beep, then silence until the mode changes */
        cadence_tone(s_blk_out, out_n, E.spk.rate, APP_SECRET_BEEP_HZ, 0.0f, APP_SECRET_BEEP_AMPL,
                     APP_SECRET_BEEP_MS, 60000);
        break;
    case MODE_SECRET:
        secret_block(s_blk_out, out_n);
        break;
    case MODE_EMERGENCY:
        emergency_tone(s_blk_out, out_n, E.spk.rate);
        break;
    case MODE_CALL:
        if (E.tel_ok) {
            take_mic(s_blk_mic, mic_n);
            call_path(s_blk_mic, mic_n, s_blk_out);
        } else {
            memset(s_blk_out, 0, out_n * sizeof(int16_t));
        }
        break;
    case MODE_D_SILENCE:
    default:
        memset(s_blk_out, 0, out_n * sizeof(int16_t));
        break;
    }
}

/*
 * One block of the effective mode into s_blk_out. Silence is exact zeros (no
 * DC, no noise). Switching away from a tone mode first plays one more block
 * of that tone ramping down to zero (the new mode starts a block, 10 ms,
 * later); a new tone starts at phase 0 and ramps up. So going between
 * silence, prompts (which carry their own 5 ms fades, gen_prompts.py) and
 * the busy tone never jumps in level.
 */
static void produce_block(app_mode_t mode, size_t out_n)
{
    static app_mode_t prev = MODE_D_SILENCE;
    const size_t ramp_n = (size_t)E.spk.rate * APP_TONE_RAMP_MS / 1000;
    if (mode != prev) {
        const app_mode_t old = prev;
        prev = mode;
        if (is_tone_mode(old)) {
            render_block(old, out_n); /* continues the old tone's phase and cadence */
            ramp_block(s_blk_out, out_n, ramp_n, false);
        }
        E.ring_pos = 0;
        E.ph1 = E.ph2 = 0.0f;
        E.fade_in = true;
        if (is_tone_mode(old)) {
            return;
        }
    }
    render_block(mode, out_n);
    if (E.fade_in) {
        if (is_tone_mode(mode)) {
            ramp_block(s_blk_out, out_n, ramp_n, true);
        }
        E.fade_in = false;
    }
}

/* 16 kHz mono from Preview / Test ringer / a real ring, repeated up to the
 * earpiece rate (3 copies of each sample at 48 kHz) and added to both
 * channels by pack_mono. Off, or an empty feed, leaves the block alone. */
static uint32_t s_mon_phase = 65536;
static int16_t s_mon_hold;

static void mix_earpiece(int16_t *out, size_t n, uint32_t rate)
{
    if (!ringer_earpiece() || rate == 0) {
        s_mon_phase = 65536;
        s_mon_hold = 0;
        return;
    }
    const uint32_t step = ((uint32_t)RING_RATE << 16) / rate;
    if (step == 0) {
        return;
    }
    for (size_t i = 0; i < n; i++) {
        while (s_mon_phase >= 65536) {
            int16_t s = 0;
            s_mon_phase -= 65536;
            if (!ringer_monitor_pop(&s)) {
                s_mon_hold = 0;
                s_mon_phase = 65536;
                break;
            }
            s_mon_hold = s;
        }
        if (s_mon_hold) {
            int32_t v = (int32_t)out[i] + s_mon_hold;
            if (v > 32767) {
                v = 32767;
            } else if (v < -32768) {
                v = -32768;
            }
            out[i] = (int16_t)v;
        }
        s_mon_phase += step;
    }
}

static void print_stats(app_mode_t mode, int window_ms)
{
    char mic[40] = "none";
    char spk[40] = "none";
    if (E.have_mic) {
        snprintf(mic, sizeof(mic), "%" PRIu32 "Hz/%uch/%ub", E.mic.rate, E.mic.channels, E.mic.bits);
    }
    if (E.have_spk) {
        snprintf(spk, sizeof(spk), "%" PRIu32 "Hz/%uch/%ub", E.spk.rate, E.spk.channels, E.spk.bits);
    }
    float dbfs = E.peak > 0 ? 20.0f * log10f(E.peak / 32768.0f) : -99.0f;
    float rms = 0.0f;
    if (E.n_sq > 0 && E.sum_sq > 0) {
        rms = sqrtf((float)(E.sum_sq / (int64_t)E.n_sq));
    }
    float rms_db = rms > 0.0f ? 20.0f * log10f(rms / 32768.0f) : -99.0f;
    const unsigned int_free = (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const unsigned int_largest = (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    /* During a call this is once a second, so a dead mic shows up as
     * "in 0" and the read error (timeout = the driver ring is empty).
     * peak/rms are the USB samples. gain is the fixed boost. limited is
     * how many samples the soft limiter pulled down. */
    ESP_LOGI(TAG, "stats %dms: mode %s | mic %s earpiece %s | in %" PRIu32 " out %" PRIu32
             " frames | underruns %" PRIu32 " overruns %" PRIu32 " txfail %" PRIu32
             " | mic peak %d (%.1f dBFS) rms %.1f dBFS clips %" PRIu32
             " | gain %.1f dB limited %" PRIu32 "%s%s%s | jitter buf %u | internal free %u largest %u",
             window_ms, app_mode_label(mode), mic, spk, E.frames_in, E.frames_out,
             E.underruns, E.overruns, E.tx_fail, E.peak, dbfs, rms_db, E.clips,
             (double)config_mic_boost_db(), E.limited,
             config_mic_test_tone() ? " test-tone" : "",
             E.frames_in == 0 && E.have_mic ? " read " : "",
             E.frames_in == 0 && E.have_mic ? esp_err_to_name(s_mic_read_err) : "",
             (unsigned)s_mr_count, int_free, int_largest);
    E.frames_in = E.frames_out = E.underruns = E.overruns = E.tx_fail = E.clips = E.limited = 0;
    E.peak = 0;
    E.sum_sq = 0;
    E.n_sq = 0;
}

static void audio_task(void *arg)
{
    (void)arg;
    E.gen = UINT32_MAX;
    E.last_mode = app_mode_get();
    E.next_stats_us = esp_timer_get_time() + APP_STATS_PERIOD_MS * 1000LL;

    while (1) {
        /* New prompt request first: prompt_play() makes the prompt active
         * as it posts the request, so the mode read below already sees it. */
        prompt_id_t np = prompt_poll(&E.pr_req);
        if (np != PROMPT_NONE) {
            E.pr_id = np;
            E.pr_clip = prompt_clip(np, &E.pr_n);
            E.pr_pos = 0;
            E.pr_restart = true;
        }
        app_mode_t mode = app_mode_get();
        bool wrote = false;

        if (usb_audio_lock(pdMS_TO_TICKS(100))) {
            const ua_state_t *st = usb_audio_state();
            if (st->generation != E.gen) {
                reconfigure(st);
            }
            if (mode != E.last_mode) {
                ESP_LOGI(TAG, "audio mode %s -> %s", app_mode_label(E.last_mode), app_mode_label(mode));
                reset_paths();
                /* The USB driver may be holding audio from before the call.
                 * Drop it so the first RTP packets are not a backlog. */
                if (mode == MODE_CALL && E.have_mic) {
                    drain_mic(false);
                    ESP_LOGI(TAG, "mic ring flushed at call start");
                    if (!audio_mic_capture_begin()) {
                        ESP_LOGW(TAG, "mic capture not started");
                    }
                }
                E.last_mode = mode;
                const int period = mode == MODE_CALL ? 1000 : APP_STATS_PERIOD_MS;
                E.next_stats_us = esp_timer_get_time() + (int64_t)period * 1000;
            }

            if (prompt_active() && mode != MODE_PROMPT) {
                prompt_stop(mode == MODE_EMERGENCY ? "emergency tone" : "call");
            } else if (prompt_active() && (!E.have_spk || !E.prompt_ok)) {
                prompt_stop(E.have_spk ? "earpiece rate" : "no earpiece");
            }

            if (E.have_mic) {
                drain_mic(mode_keeps_mic(mode));
            }
            if (E.have_spk) {
                const size_t out_n = (size_t)E.spk.rate / 1000 * APP_BLOCK_MS;
                produce_block(mode, out_n);
                mix_earpiece(s_blk_out, out_n, E.spk.rate);
                pack_mono(s_blk_out, out_n, &E.spk, s_raw_out);
                const size_t bytes = out_n * E.spk.channels * E.spk.subframe;
                /* Blocks until the driver ring has room: this is the pacing. */
                esp_err_t err = uac_host_device_write(E.spk.handle, s_raw_out, bytes,
                                                      pdMS_TO_TICKS(APP_BLOCK_MS * 5));
                if (err == ESP_OK) {
                    E.frames_out += out_n;
                    wrote = true;
                } else {
                    E.tx_fail++;
                }
            } else if (E.have_mic) {
                /* Mic only: keep the jitter ring from growing without bound. */
                mic_ring_clear();
            }
            usb_audio_unlock();
        }

        /* Finishes a secret recording's stop (and notices a lost mic). */
        secret_audio_tick(E.have_mic);

        if (!wrote) {
            /* No earpiece (or write failed): pace with a sleep instead. */
            vTaskDelay(pdMS_TO_TICKS(APP_BLOCK_MS));
        }

        int64_t now = esp_timer_get_time();
        const int stats_ms = mode == MODE_CALL ? 1000 : APP_STATS_PERIOD_MS;
        if (now >= E.next_stats_us) {
            E.next_stats_us = now + (int64_t)stats_ms * 1000;
            if (E.have_mic || E.have_spk) {
                const uint32_t mic_frames = E.frames_in;
                print_stats(mode, stats_ms);
                if (mode == MODE_CALL && E.have_mic) {
                    if (mic_frames > 0) {
                        usb_audio_mic_heard();
                    } else {
                        usb_audio_mic_kick();
                    }
                }
            } else {
                ESP_LOGI(TAG, "stats 5s: mode %s | no handset connected | internal free %u largest %u",
                         app_mode_label(mode), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                         (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
            }
        }
    }
}

void audio_engine_start(void)
{
    /* Core 1: away from the USB host and UAC driver tasks on core 0.
     * The stack is PSRAM. This task does not call NVS or the flash. */
    if (app_task_create(audio_task, "audio", 6144, NULL, 6, NULL, 1, APP_TASK_PSRAM) != pdPASS) {
        ESP_LOGE(TAG, "audio task failed (out of PSRAM)");
    }
}
