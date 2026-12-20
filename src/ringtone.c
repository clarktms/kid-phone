#include "ringtone.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* Telephone cadences and short original phrases. The phrases were written
 * for this phone. They are not transcribed from a song, a show, or a
 * handset vendor. */

static const char *const k_names[RING_TONE_COUNT] = {
    "Classic double ring",
    "UK double ring",
    "Soft beeps",
    "Marimba",
    "Bouncy",
    "Sunny",
    "Zigzag",
};

typedef struct {
    uint16_t hz;
    uint16_t ms;
} note_t;

typedef struct {
    const note_t *notes;
    int count;
    uint16_t decay_q16; /* env = env * decay / 65536 each sample; 65535 is flat */
    uint8_t mallet;
} score_t;

/* Two-note beeps. Not a melody, and not the well-known handset tune. */
static const note_t k_beeps[] = {
    {1047, 80}, {0, 70}, {784, 80}, {0, 70}, {1047, 80}, {0, 520},
};
/* Original marimba phrase: a climb, a fall, a short answer. */
static const note_t k_marimba[] = {
    {587, 200}, {698, 200}, {880, 320}, {784, 200}, {659, 200}, {523, 400}, {0, 280},
    {587, 200}, {659, 200}, {784, 420}, {0, 500},
};
/* Short hops, original. */
static const note_t k_bounce[] = {
    {784, 90}, {0, 50}, {784, 90}, {0, 50}, {988, 90}, {0, 50}, {1175, 220}, {0, 280},
    {784, 90}, {0, 50}, {784, 90}, {0, 50}, {988, 90}, {0, 50}, {1175, 220}, {0, 420},
};
/* A broken chord that is not a nursery song. */
static const note_t k_sunny[] = {
    {523, 170}, {659, 170}, {784, 170}, {1047, 300}, {880, 170}, {784, 340}, {0, 450},
};
/* Back and forth, then up and down. */
static const note_t k_zigzag[] = {
    {659, 110}, {784, 110}, {659, 110}, {1047, 160}, {880, 110}, {698, 110}, {587, 200}, {0, 220},
    {698, 110}, {880, 110}, {1047, 160}, {880, 110}, {698, 200}, {0, 480},
};

static int16_t s_sine[256];
static int s_sine_ready;

static void ensure_sine(void)
{
    if (s_sine_ready) {
        return;
    }
    for (int i = 0; i < 256; i++) {
        s_sine[i] = (int16_t)(sinf((6.28318530718f * (float)i) / 256.f) * 32767.f);
    }
    s_sine_ready = 1;
}

static int16_t sine_at(uint32_t phase)
{
    return s_sine[phase >> 24];
}

static int16_t clamp16(int32_t v)
{
    if (v > 32767) {
        return 32767;
    }
    if (v < -32767) {
        return -32767;
    }
    return (int16_t)v;
}

int ring_builtin_count(void)
{
    return RING_TONE_COUNT;
}

const char *ring_tone_name(int id)
{
    if (id >= 0 && id < RING_TONE_COUNT) {
        return k_names[id];
    }
    if (ring_tone_is_custom(id)) {
        return "Your sound";
    }
    return k_names[RING_TONE_CLASSIC];
}

bool ring_tone_is_custom(int id)
{
    return id >= RING_TONE_CUSTOM && id < RING_TONE_CUSTOM + RING_CUSTOM_SLOTS;
}

bool ring_tone_valid(int id)
{
    return (id >= 0 && id < RING_TONE_COUNT) || ring_tone_is_custom(id);
}

int ring_custom_index(int id)
{
    return ring_tone_is_custom(id) ? id - RING_TONE_CUSTOM : -1;
}

int ring_custom_id(int index)
{
    if (index < 0 || index >= RING_CUSTOM_SLOTS) {
        return -1;
    }
    return RING_TONE_CUSTOM + index;
}

int ring_resolve(int contact_tone, int global_tone)
{
    if (contact_tone != RING_TONE_FOLLOW && ring_tone_valid(contact_tone)) {
        return contact_tone;
    }
    if (ring_tone_valid(global_tone)) {
        return global_tone;
    }
    return RING_TONE_CLASSIC;
}

bool ring_layout_ok(void)
{
    const uint32_t slots = RING_TOC_BYTES + (uint32_t)RING_CUSTOM_SLOTS * RING_SLOT_STRIDE;
    const uint32_t v1 = RING_TOC_BYTES + (uint32_t)RING_CUSTOM_SLOTS * RING_V1_SLOT_STRIDE;
    const uint32_t app0_end = RING_APP0_OFFSET + RING_APP_SIZE;
    const uint32_t app1_end = RING_APP1_OFFSET + RING_APP_SIZE;
    /* app0 ends before the old ringtone bytes, so the USB flash that writes
     * app0 leaves them. app1 covers that old address, so the copy has to
     * finish on first boot. NVS did not move. Both apps are 64 KB aligned.
     * The new ringtone partition still holds four 1 MB slots and ends at
     * the last byte of the 16 MB flash. */
    return RING_NVS_OFFSET == 0x9000u && RING_NVS_SIZE == 0x6000u && RING_PHY_OFFSET == 0xf000u &&
           RING_OTADATA_OFFSET == 0x10000u && RING_OTADATA_SIZE == 0x2000u && RING_APP0_OFFSET == 0x20000u &&
           (RING_APP0_OFFSET % 0x10000u) == 0 && (RING_APP_SIZE % 0x10000u) == 0 && RING_APP_SIZE >= 0x500000u &&
           RING_APP1_OFFSET == app0_end && app0_end <= RING_OLD_PART_OFFSET && app1_end == RING_PART_OFFSET &&
           RING_OLD_PART_OFFSET >= RING_APP1_OFFSET && RING_OLD_PART_OFFSET < app1_end &&
           RING_PART_OFFSET + RING_PART_SIZE == RING_FLASH_END && slots <= RING_PART_SIZE &&
           v1 <= RING_V1_PART_SIZE && RING_V1_PART_SIZE < RING_OLD_PART_SIZE &&
           RING_FILE_MAX <= RING_SLOT_STRIDE && RING_WAV_MAX_SAMPLES * 2u <= RING_SLOT_STRIDE &&
           RING_WAV_MAX_SECONDS >= 30 && (RING_SLOT_STRIDE % 4096u) == 0 && (RING_V1_SLOT_STRIDE % 4096u) == 0 &&
           (RING_PART_OFFSET % 65536u) == 0 && (RING_PART_SIZE % 65536u) == 0 &&
           RING_TONE_CUSTOM >= RING_TONE_COUNT && RING_TONE_FOLLOW > RING_TONE_CUSTOM + RING_CUSTOM_SLOTS;
}

uint32_t ring_out_samples(uint32_t src_samples, uint32_t src_rate)
{
    if (src_samples == 0 || src_rate == 0) {
        return 0;
    }
    return (uint32_t)(((uint64_t)src_samples * RING_RATE + src_rate - 1u) / src_rate);
}

int ring_volume_steps(int volume, bool low_power)
{
    if (volume < 0) {
        volume = 0;
    }
    if (volume > RING_VOL_MAX) {
        volume = RING_VOL_MAX;
    }
    const int cap = low_power ? RING_VOL_LOW_CAP : RING_VOL_GAIN_CAP;
    if (volume > cap) {
        volume = cap;
    }
    return volume;
}

int16_t ring_apply_gain(int16_t sample, int steps)
{
    if (steps < 0) {
        steps = 0;
    }
    if (steps > RING_VOL_GAIN_CAP) {
        steps = RING_VOL_GAIN_CAP;
    }
    return clamp16((int32_t)sample * steps / RING_VOL_DEFAULT);
}

int16_t ring_apply_volume(int16_t sample, int volume)
{
    return ring_apply_gain(sample, ring_volume_steps(volume, false));
}

int16_t ring_limit_sample(int16_t sample, bool low_power)
{
    const int knee = low_power ? RING_LIMIT_KNEE_LP : RING_LIMIT_KNEE;
    const int ceilv = low_power ? RING_LIMIT_CEIL_LP : RING_LIMIT_CEIL;
    int32_t x = sample;
    int32_t ax = x < 0 ? -x : x;
    if (ax <= knee || ceilv <= knee) {
        return sample;
    }
    const int32_t span = 32767 - knee;
    int32_t over = ax - knee;
    if (over > span) {
        over = span;
    }
    const int32_t t = (int32_t)(((int64_t)over << 16) / span);
    int32_t smooth = (int32_t)((2 * (int64_t)t) - (((int64_t)t * t) >> 16));
    if (smooth < 0) {
        smooth = 0;
    }
    if (smooth > 65536) {
        smooth = 65536;
    }
    int32_t y = knee + (int32_t)(((int64_t)(ceilv - knee) * smooth) >> 16);
    if (y > ceilv) {
        y = ceilv;
    }
    return (int16_t)(x < 0 ? -y : y);
}

int16_t ring_fade_in(int16_t sample, uint32_t index, uint32_t fade_n)
{
    if (fade_n == 0 || index >= fade_n) {
        return sample;
    }
    return (int16_t)((int32_t)sample * (int32_t)index / (int32_t)fade_n);
}

void ring_hpf_reset(ring_hpf_t *s)
{
    if (s) {
        s->x1 = 0;
        s->y1 = 0;
    }
}

int16_t ring_hpf(ring_hpf_t *s, int16_t x)
{
    /* a = exp(-2*pi*250/16000) ≈ 0.9065, in Q15. About -9 dB at 100 Hz
     * and about -1 dB at 440 Hz. */
    const int32_t a = 29704;
    if (!s) {
        return x;
    }
    int32_t y = (int32_t)(((int64_t)a * (s->y1 + (int32_t)x - s->x1)) >> 15);
    if (y > 32767) {
        y = 32767;
    }
    if (y < -32768) {
        y = -32768;
    }
    s->x1 = x;
    s->y1 = y;
    return (int16_t)y;
}

/* US ring, unchanged from the ringer this phone shipped with: 440 + 480 Hz,
 * 2 s on, 4 s off, 5 ms ramps, then the historical 12% mix. */
static int16_t classic_sample(ring_gen_t *g)
{
    const uint32_t cycle = RING_RATE * 6;
    const uint32_t on = RING_RATE * 2;
    const uint32_t ramp = RING_RATE * 5 / 1000;
    const uint32_t step440 = (uint32_t)(((uint64_t)440 << 32) / RING_RATE);
    const uint32_t step480 = (uint32_t)(((uint64_t)480 << 32) / RING_RATE);
    uint32_t t = g->n % cycle;
    int32_t env = 0;
    if (t < on) {
        env = 1000;
        if (ramp > 0 && t < ramp) {
            env = (int32_t)(t * 1000 / ramp);
        } else if (ramp > 0 && t > on - ramp) {
            env = (int32_t)((on - t) * 1000 / ramp);
        }
    }
    int32_t v = (int32_t)sine_at(g->phase_a) + (int32_t)sine_at(g->phase_b);
    g->phase_a += step440;
    g->phase_b += step480;
    g->n++;
    v = v * 12 / 100;
    v = v * env / 1000;
    return clamp16(v);
}

/* UK double ring: 400 + 450 Hz, 0.4 s on, 0.2 s off, 0.4 s on, 2 s off. */
static int16_t uk_sample(ring_gen_t *g)
{
    const uint32_t cycle = RING_RATE * 3;
    const uint32_t ramp = RING_RATE * 5 / 1000;
    const uint32_t a0 = 0;
    const uint32_t a1 = RING_RATE * 2 / 5;
    const uint32_t b0 = RING_RATE * 3 / 5;
    const uint32_t b1 = RING_RATE;
    const uint32_t step400 = (uint32_t)(((uint64_t)400 << 32) / RING_RATE);
    const uint32_t step450 = (uint32_t)(((uint64_t)450 << 32) / RING_RATE);
    uint32_t t = g->n % cycle;
    int32_t env = 0;
    if (t < a1) {
        uint32_t u = t - a0;
        uint32_t len = a1 - a0;
        env = 1000;
        if (u < ramp) {
            env = (int32_t)(u * 1000 / ramp);
        } else if (len > ramp && u > len - ramp) {
            env = (int32_t)((len - u) * 1000 / ramp);
        }
    } else if (t >= b0 && t < b1) {
        uint32_t u = t - b0;
        uint32_t len = b1 - b0;
        env = 1000;
        if (u < ramp) {
            env = (int32_t)(u * 1000 / ramp);
        } else if (len > ramp && u > len - ramp) {
            env = (int32_t)((len - u) * 1000 / ramp);
        }
    }
    int32_t v = (int32_t)sine_at(g->phase_a) + (int32_t)sine_at(g->phase_b);
    g->phase_a += step400;
    g->phase_b += step450;
    g->n++;
    v = v * 12 / 100;
    v = v * env / 1000;
    return clamp16(v);
}

static const score_t *score_for(int tone)
{
    static const score_t beeps = {k_beeps, (int)(sizeof(k_beeps) / sizeof(k_beeps[0])), 65535, 0};
    static const score_t marimba = {k_marimba, (int)(sizeof(k_marimba) / sizeof(k_marimba[0])), 65470, 1};
    static const score_t bounce = {k_bounce, (int)(sizeof(k_bounce) / sizeof(k_bounce[0])), 65280, 1};
    static const score_t sunny = {k_sunny, (int)(sizeof(k_sunny) / sizeof(k_sunny[0])), 65500, 1};
    static const score_t zigzag = {k_zigzag, (int)(sizeof(k_zigzag) / sizeof(k_zigzag[0])), 65380, 1};
    switch (tone) {
    case RING_TONE_BEEPS: return &beeps;
    case RING_TONE_MARIMBA: return &marimba;
    case RING_TONE_BOUNCE: return &bounce;
    case RING_TONE_SUNNY: return &sunny;
    case RING_TONE_ZIGZAG: return &zigzag;
    default: return NULL;
    }
}

static void enter_note(ring_gen_t *g, const score_t *sc)
{
    const note_t *n = &sc->notes[g->note_i];
    g->note_pos = 0;
    g->note_len = (uint32_t)n->ms * RING_RATE / 1000u;
    if (g->note_len == 0) {
        g->note_len = 1;
    }
    g->env = 26000;
    g->phase_a = 0;
    g->phase_c = 0;
}

static int16_t score_sample(ring_gen_t *g, const score_t *sc)
{
    if (g->note_pos >= g->note_len) {
        g->note_i++;
        if (g->note_i >= sc->count) {
            g->note_i = 0;
        }
        enter_note(g, sc);
    }
    const note_t *n = &sc->notes[g->note_i];
    int32_t v = 0;
    if (n->hz) {
        const uint32_t step = (uint32_t)(((uint64_t)n->hz << 32) / RING_RATE);
        int32_t s = sine_at(g->phase_a);
        g->phase_a += step;
        if (sc->mallet) {
            const uint32_t click = RING_RATE * 20 / 1000;
            if (g->note_pos < click && click > 0) {
                const uint32_t step_c = (uint32_t)(((uint64_t)n->hz * 4 << 32) / RING_RATE);
                int32_t c = sine_at(g->phase_c);
                g->phase_c += step_c;
                s += c * (int32_t)(click - g->note_pos) / (int32_t)click / 5;
            }
        }
        v = s * g->env / 32768;
        v = v * 22 / 100;
        if (sc->decay_q16 < 65535 && g->env > 0) {
            g->env = (int32_t)(((int64_t)g->env * sc->decay_q16) >> 16);
        }
    }
    g->note_pos++;
    g->n++;
    return clamp16(v);
}

void ring_gen_begin(ring_gen_t *g, int tone)
{
    memset(g, 0, sizeof(*g));
    if (!ring_tone_valid(tone) || ring_tone_is_custom(tone)) {
        tone = RING_TONE_CLASSIC;
    }
    g->tone = tone;
    ensure_sine();
    const score_t *sc = score_for(tone);
    if (sc) {
        enter_note(g, sc);
    }
}

int16_t ring_gen_sample(ring_gen_t *g)
{
    ensure_sine();
    if (g->tone == RING_TONE_UK) {
        return uk_sample(g);
    }
    const score_t *sc = score_for(g->tone);
    if (sc) {
        return score_sample(g, sc);
    }
    return classic_sample(g);
}

static uint16_t ru16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t ru32(const uint8_t *p)
{
    return (uint32_t)ru16(p) | ((uint32_t)ru16(p + 2) << 16);
}

static void fail(char *err, size_t err_len, const char *msg)
{
    if (err && err_len) {
        snprintf(err, err_len, "%s", msg);
    }
}

static int16_t wav_mono_at(const uint8_t *data, uint32_t frame, int channels, int bits)
{
    const uint32_t bps = (uint32_t)(bits / 8);
    const uint8_t *p = data + (size_t)frame * (size_t)channels * bps;
    int32_t sum = 0;
    for (int c = 0; c < channels; c++) {
        int32_t s;
        if (bits == 8) {
            s = ((int32_t)p[c] - 128) << 8;
        } else {
            s = (int16_t)ru16(p + (size_t)c * 2);
        }
        sum += s;
    }
    return clamp16(sum / channels);
}

static void fade_edges(int16_t *pcm, uint32_t n)
{
    const uint32_t ramp = RING_RATE * 5 / 1000;
    if (n < ramp * 2) {
        return;
    }
    for (uint32_t i = 0; i < ramp; i++) {
        pcm[i] = (int16_t)((int32_t)pcm[i] * (int32_t)i / (int32_t)ramp);
        pcm[n - 1 - i] = (int16_t)((int32_t)pcm[n - 1 - i] * (int32_t)i / (int32_t)ramp);
    }
}

static bool decode_wav(const uint8_t *in, size_t len, int16_t *out, uint32_t max_out, uint32_t *nsamples,
                       bool *truncated, char *err, size_t err_len)
{
    if (len < 44 || memcmp(in, "RIFF", 4) != 0 || memcmp(in + 8, "WAVE", 4) != 0) {
        fail(err, err_len, "Upload a WAV or an MP3.");
        return false;
    }
    const uint8_t *fmt = NULL;
    uint32_t fmt_n = 0;
    const uint8_t *data = NULL;
    uint32_t data_n = 0;
    size_t pos = 12;
    while (pos + 8 <= len) {
        uint32_t csz = ru32(in + pos + 4);
        if (pos + 8 + (size_t)csz > len) {
            break;
        }
        if (!fmt && memcmp(in + pos, "fmt ", 4) == 0) {
            fmt = in + pos + 8;
            fmt_n = csz;
        } else if (!data && memcmp(in + pos, "data", 4) == 0) {
            data = in + pos + 8;
            data_n = csz;
        }
        pos += 8 + (size_t)csz + (csz & 1u);
    }
    if (!fmt || fmt_n < 16 || !data) {
        fail(err, err_len, "That WAV is missing its format or its sound.");
        return false;
    }
    const uint16_t format = ru16(fmt);
    const int channels = ru16(fmt + 2);
    const uint32_t rate = ru32(fmt + 4);
    const int bits = ru16(fmt + 14);
    if (format != 1) {
        fail(err, err_len, "Use an uncompressed WAV (PCM), or an MP3.");
        return false;
    }
    if (channels < 1 || channels > 2 || (bits != 8 && bits != 16) || rate < 8000 || rate > 48000) {
        fail(err, err_len, "Use a WAV that is 8-bit or 16-bit, mono or stereo, between 8 and 48 kHz.");
        return false;
    }
    const uint32_t frame = (uint32_t)channels * (uint32_t)(bits / 8);
    if (frame == 0 || data_n < frame) {
        fail(err, err_len, "That WAV had no sound.");
        return false;
    }
    const uint32_t frames = data_n / frame;
    /* Resample from the WAV bytes. A scratch buffer of the source would be
     * larger than the phone needs to hold; one frame at a time is enough. */
    uint32_t produced = 0;
    for (uint32_t i = 0; i < max_out; i++) {
        const uint32_t idx = (uint32_t)(((uint64_t)i * rate) / RING_RATE);
        if (idx >= frames) {
            break;
        }
        const uint32_t frac = (uint32_t)(((uint64_t)i * rate) % RING_RATE);
        const int32_t s0 = wav_mono_at(data, idx, channels, bits);
        const int32_t s1 = idx + 1 < frames ? wav_mono_at(data, idx + 1, channels, bits) : s0;
        out[i] = clamp16(s0 + (s1 - s0) * (int32_t)frac / (int32_t)RING_RATE);
        produced++;
    }
    if (produced == 0) {
        fail(err, err_len, "That WAV had no sound.");
        return false;
    }
    *nsamples = produced;
    if (produced == max_out) {
        const uint32_t next = (uint32_t)(((uint64_t)max_out * rate) / RING_RATE);
        if (next < frames) {
            *truncated = true;
        }
    }
    return true;
}

static bool looks_mp3(const uint8_t *in, size_t len)
{
    if (len >= 3 && memcmp(in, "ID3", 3) == 0) {
        return true;
    }
    const size_t n = len < 4096 ? len : 4096;
    for (size_t i = 0; i + 1 < n; i++) {
        if (in[i] == 0xff && (in[i + 1] & 0xe0) == 0xe0) {
            return true;
        }
    }
    return false;
}

bool ring_decode(const uint8_t *in, size_t len, int16_t *out, uint32_t max_out, int16_t *scratch,
                 uint32_t scratch_n, uint32_t *nsamples, bool *truncated, char *err, size_t err_len)
{
    if (nsamples) {
        *nsamples = 0;
    }
    if (truncated) {
        *truncated = false;
    }
    (void)scratch;
    (void)scratch_n;
    if (!in || !out || !nsamples || !truncated || max_out == 0 || len == 0) {
        fail(err, err_len, "Upload a WAV or an MP3.");
        return false;
    }
    bool ok;
    if (len >= 12 && memcmp(in, "RIFF", 4) == 0) {
        ok = decode_wav(in, len, out, max_out, nsamples, truncated, err, err_len);
    } else if (looks_mp3(in, len)) {
        ok = ring_mp3_decode_16k(in, len, out, max_out, nsamples, truncated, err, err_len);
    } else {
        fail(err, err_len, "Upload a WAV or an MP3.");
        ok = false;
    }
    if (!ok) {
        return false;
    }
    fade_edges(out, *nsamples);
    return true;
}
