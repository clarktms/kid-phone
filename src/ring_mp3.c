#include "ringtone.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

/* minimp3 is public domain (CC0). Scalar decode, on the host and on the
 * ESP32-S3. The scratch buffer is allocated inside the decoder so this
 * file's callers do not need a large stack. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#define MINIMP3_ONLY_MP3
#include "minimp3.h"
#pragma GCC diagnostic pop

#define RING_MP3_INPUT 8192

static void fail(char *err, size_t err_len, const char *msg)
{
    if (err && err_len) {
        snprintf(err, err_len, "%s", msg);
    }
}

static void *ring_alloc(size_t n)
{
#ifdef ESP_PLATFORM
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return malloc(n);
#endif
}

static uint32_t id3_skip(const uint8_t *h, uint32_t len)
{
    if (len < 10 || memcmp(h, "ID3", 3) != 0) {
        return 0;
    }
    const uint32_t sz = ((uint32_t)(h[6] & 0x7f) << 21) | ((uint32_t)(h[7] & 0x7f) << 14) |
                        ((uint32_t)(h[8] & 0x7f) << 7) | (uint32_t)(h[9] & 0x7f);
    uint32_t skip = 10u + sz;
    if (h[5] & 0x10) {
        skip += 10;
    }
    if (skip >= len) {
        return 0;
    }
    return skip;
}

struct ring_mp3_play {
    ring_mp3_read_fn read;
    void *ctx;
    uint32_t file_len;
    uint32_t audio_off;
    uint32_t base;
    uint32_t src_n;
    uint32_t src_rate;
    uint32_t src_base;
    uint32_t out_total;
    uint32_t out_pos;
    int in_len;
    int in_pos;
    int mono_n;
    bool fade;
    bool failed;
    bool started;
    mp3dec_t *dec;
    int16_t *pcm;
    int16_t *mono;
    uint8_t *in;
};

typedef struct {
    const uint8_t *p;
    uint32_t n;
} mem_src_t;

static int mem_src_read(void *ctx, uint32_t offset, void *dst, uint32_t n)
{
    mem_src_t *m = ctx;
    if ((uint64_t)offset + n > m->n) {
        return -1;
    }
    memcpy(dst, m->p + offset, n);
    return (int)n;
}

ring_mp3_play_t *ring_mp3_play_new(void)
{
    ring_mp3_play_t *p = calloc(1, sizeof(*p));
    if (!p) {
        return NULL;
    }
    p->dec = calloc(1, sizeof(*p->dec));
    p->pcm = ring_alloc(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t));
    p->mono = ring_alloc(1152 * sizeof(int16_t));
    p->in = ring_alloc(RING_MP3_INPUT);
    if (!p->dec || !p->pcm || !p->mono || !p->in) {
        ring_mp3_play_free(p);
        return NULL;
    }
    p->fade = true;
    return p;
}

void ring_mp3_play_free(ring_mp3_play_t *p)
{
    if (!p) {
        return;
    }
    free(p->dec);
    free(p->pcm);
    free(p->mono);
    free(p->in);
    free(p);
}

void ring_mp3_play_fade(ring_mp3_play_t *p, bool on)
{
    if (p) {
        p->fade = on;
    }
}

uint32_t ring_mp3_play_length(const ring_mp3_play_t *p)
{
    return p ? p->out_total : 0;
}

static void rewind_audio(ring_mp3_play_t *p)
{
    mp3dec_init(p->dec);
    p->base = p->audio_off;
    p->in_len = 0;
    p->in_pos = 0;
    p->src_base = 0;
    p->mono_n = 0;
    p->out_pos = 0;
}

bool ring_mp3_play_start(ring_mp3_play_t *p, ring_mp3_read_fn read, void *ctx, uint32_t file_len,
                         uint32_t src_samples, uint32_t src_rate)
{
    if (!p || !read || file_len == 0 || src_samples == 0 || src_rate < 8000 || src_rate > 48000) {
        return false;
    }
    p->read = read;
    p->ctx = ctx;
    p->file_len = file_len;
    p->src_n = src_samples;
    p->src_rate = src_rate;
    p->out_total = ring_out_samples(src_samples, src_rate);
    p->failed = p->out_total == 0;
    p->started = !p->failed;
    uint8_t hdr[10];
    p->audio_off = 0;
    if (file_len >= 10 && read(ctx, 0, hdr, 10) == 10) {
        p->audio_off = id3_skip(hdr, file_len);
    }
    rewind_audio(p);
    return p->started;
}

static int refill(ring_mp3_play_t *p)
{
    if (p->in_pos > 0) {
        const int keep = p->in_len - p->in_pos;
        if (keep > 0) {
            memmove(p->in, p->in + p->in_pos, (size_t)keep);
        }
        p->base += (uint32_t)p->in_pos;
        p->in_len = keep > 0 ? keep : 0;
        p->in_pos = 0;
    }
    while (p->in_len < RING_MP3_INPUT && p->base + (uint32_t)p->in_len < p->file_len) {
        const uint32_t off = p->base + (uint32_t)p->in_len;
        uint32_t n = (uint32_t)(RING_MP3_INPUT - p->in_len);
        const uint32_t left = p->file_len - off;
        if (n > left) {
            n = left;
        }
        if (p->read(p->ctx, off, p->in + p->in_len, n) != (int)n) {
            return -1;
        }
        p->in_len += (int)n;
    }
    return p->in_len;
}

/* One mono frame, or 0 at the end of the file, or -1 on a hard failure. */
static int pull_frame(ring_mp3_play_t *p)
{
    for (int spins = 0; spins < 48; spins++) {
        if (p->base + (uint32_t)p->in_len < p->file_len && p->in_len - p->in_pos < 4096) {
            if (refill(p) < 0) {
                return -1;
            }
        }
        const int avail = p->in_len - p->in_pos;
        if (avail <= 0) {
            return 0;
        }
        mp3dec_frame_info_t info;
        memset(&info, 0, sizeof(info));
        const int samples = mp3dec_decode_frame(p->dec, p->in + p->in_pos, avail, p->pcm, &info);
        if (info.frame_bytes > 0) {
            p->in_pos += info.frame_bytes;
            if (samples <= 0) {
                continue;
            }
            int ch = info.channels;
            if (ch < 1) {
                ch = 1;
            }
            if (ch > 2 || info.hz < 8000 || info.hz > 48000) {
                return -1;
            }
            if (p->src_rate == 0) {
                p->src_rate = (uint32_t)info.hz;
            } else if ((uint32_t)info.hz != p->src_rate) {
                return -1;
            }
            int n = samples;
            if (n > 1152) {
                n = 1152;
            }
            for (int i = 0; i < n; i++) {
                int32_t sum = 0;
                for (int c = 0; c < ch; c++) {
                    sum += p->pcm[i * ch + c];
                }
                p->mono[i] = (int16_t)(sum / ch);
            }
            return n;
        }
        if (p->base + (uint32_t)p->in_len < p->file_len && avail < 4096) {
            continue;
        }
        if (p->in_pos < p->in_len) {
            p->in_pos++;
            continue;
        }
        return 0;
    }
    return -1;
}

static bool next_mono(ring_mp3_play_t *p)
{
    if (p->mono_n > 0) {
        p->src_base += (uint32_t)p->mono_n;
    }
    const int n = pull_frame(p);
    if (n < 0) {
        p->failed = true;
        p->mono_n = 0;
        return false;
    }
    if (n == 0) {
        p->mono_n = 0;
        return false;
    }
    p->mono_n = n;
    return true;
}

static bool source_at(ring_mp3_play_t *p, uint32_t idx, int16_t *out)
{
    if (idx >= p->src_n) {
        return false;
    }
    while (p->src_base + (uint32_t)p->mono_n <= idx) {
        if (!next_mono(p)) {
            return false;
        }
    }
    if (idx < p->src_base || idx >= p->src_base + (uint32_t)p->mono_n) {
        return false;
    }
    *out = p->mono[idx - p->src_base];
    return true;
}

static int16_t faded(int16_t s, uint32_t pos, uint32_t total)
{
    const uint32_t ramp = RING_RATE * 5 / 1000;
    if (total < ramp * 2) {
        return s;
    }
    if (pos < ramp) {
        return (int16_t)((int32_t)s * (int32_t)pos / (int32_t)ramp);
    }
    if (pos + ramp >= total) {
        const uint32_t left = total - pos;
        return (int16_t)((int32_t)s * (int32_t)left / (int32_t)ramp);
    }
    return s;
}

bool ring_mp3_play_pull(ring_mp3_play_t *p, int16_t *dst, uint32_t n)
{
    if (!p || !dst || !p->started) {
        return false;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (p->failed) {
            dst[i] = 0;
            continue;
        }
        if (p->out_pos >= p->out_total) {
            rewind_audio(p);
        }
        const uint32_t idx = (uint32_t)(((uint64_t)p->out_pos * p->src_rate) / RING_RATE);
        const uint32_t frac = (uint32_t)(((uint64_t)p->out_pos * p->src_rate) % RING_RATE);
        int16_t s0 = 0;
        int16_t s1 = 0;
        if (!source_at(p, idx, &s0)) {
            if (p->out_pos == 0) {
                p->failed = true;
                dst[i] = 0;
                continue;
            }
            rewind_audio(p);
            if (!source_at(p, 0, &s0)) {
                p->failed = true;
                dst[i] = 0;
                continue;
            }
        } else if (idx + 1 >= p->src_n) {
            s1 = s0;
        } else if (!source_at(p, idx + 1, &s1)) {
            s1 = s0;
        }
        int16_t s = (int16_t)(s0 + (int32_t)(s1 - s0) * (int32_t)frac / (int32_t)RING_RATE);
        if (p->fade) {
            s = faded(s, p->out_pos, p->out_total);
        }
        dst[i] = s;
        p->out_pos++;
    }
    return !p->failed;
}

static bool open_mem(ring_mp3_play_t *p, mem_src_t *mem, const uint8_t *in, size_t len, uint32_t src_n,
                     uint32_t rate)
{
    mem->p = in;
    mem->n = (uint32_t)len;
    return ring_mp3_play_start(p, mem_src_read, mem, (uint32_t)len, src_n, rate);
}

bool ring_mp3_probe(const uint8_t *in, size_t len, uint32_t *src_samples, uint32_t *rate_hz, char *err,
                    size_t err_len)
{
    if (src_samples) {
        *src_samples = 0;
    }
    if (rate_hz) {
        *rate_hz = 0;
    }
    if (!in || !src_samples || !rate_hz || len == 0 || len > RING_FILE_MAX) {
        fail(err, err_len, "That MP3 could not be read.");
        return false;
    }
    ring_mp3_play_t *p = ring_mp3_play_new();
    if (!p) {
        fail(err, err_len, "The phone could not read that MP3.");
        return false;
    }
    mem_src_t mem = {in, (uint32_t)len};
    p->read = mem_src_read;
    p->ctx = &mem;
    p->file_len = (uint32_t)len;
    p->audio_off = 0;
    uint8_t hdr[10];
    if (len >= 10 && mem_src_read(&mem, 0, hdr, 10) == 10) {
        p->audio_off = id3_skip(hdr, (uint32_t)len);
    }
    mp3dec_init(p->dec);
    p->base = p->audio_off;
    p->in_len = 0;
    p->in_pos = 0;
    uint32_t rate = 0;
    uint32_t total = 0;
    bool ok = true;
    for (;;) {
        const int n = pull_frame(p);
        if (n < 0) {
            ok = false;
            break;
        }
        if (n == 0) {
            break;
        }
        /* pull_frame checks the rate against p->src_rate once it is set.
         * The first frame records it. */
        if ((uint64_t)total + (uint32_t)n > 0xffffffffu) {
            ok = false;
            break;
        }
        total += (uint32_t)n;
    }
    rate = p->src_rate;
    ring_mp3_play_free(p);
    if (!ok || total == 0 || rate < 8000 || rate > 48000) {
        fail(err, err_len, total == 0 ? "That MP3 could not be read." : "That MP3 sample rate is not supported. Use 8 to 48 kHz.");
        return false;
    }
    *src_samples = total;
    *rate_hz = rate;
    return true;
}

bool ring_mp3_decode_16k(const uint8_t *in, size_t len, int16_t *out, uint32_t max_out, uint32_t *nsamples,
                         bool *truncated, char *err, size_t err_len)
{
    if (nsamples) {
        *nsamples = 0;
    }
    if (truncated) {
        *truncated = false;
    }
    uint32_t src_n = 0, rate = 0;
    if (!ring_mp3_probe(in, len, &src_n, &rate, err, err_len)) {
        return false;
    }
    const uint32_t total = ring_out_samples(src_n, rate);
    if (total == 0 || !out || max_out == 0) {
        fail(err, err_len, "That MP3 had no sound.");
        return false;
    }
    ring_mp3_play_t *p = ring_mp3_play_new();
    mem_src_t mem = {0, 0};
    if (!p || !open_mem(p, &mem, in, len, src_n, rate)) {
        ring_mp3_play_free(p);
        fail(err, err_len, "The phone could not read that MP3.");
        return false;
    }
    ring_mp3_play_fade(p, false);
    const uint32_t take = total < max_out ? total : max_out;
    const bool ok = ring_mp3_play_pull(p, out, take);
    ring_mp3_play_free(p);
    if (!ok || take == 0) {
        fail(err, err_len, "That MP3 had no sound.");
        return false;
    }
    *nsamples = take;
    *truncated = total > max_out;
    return true;
}

bool ring_mp3_to_mono(const uint8_t *in, size_t len, int16_t *mono, uint32_t max_mono, uint32_t *nsamples,
                      uint32_t *rate_hz, bool *truncated, char *err, size_t err_len)
{
    if (nsamples) {
        *nsamples = 0;
    }
    if (rate_hz) {
        *rate_hz = 0;
    }
    if (truncated) {
        *truncated = false;
    }
    uint32_t src_n = 0, rate = 0;
    if (!ring_mp3_probe(in, len, &src_n, &rate, err, err_len)) {
        return false;
    }
    if (!mono || max_mono == 0) {
        fail(err, err_len, "That MP3 could not be read.");
        return false;
    }
    /* Probe already decoded every frame. A second pass fills the caller's
     * buffer at the file's own rate, up to max_mono. */
    ring_mp3_play_t *p = ring_mp3_play_new();
    if (!p) {
        fail(err, err_len, "The phone could not read that MP3.");
        return false;
    }
    mem_src_t mem = {in, (uint32_t)len};
    p->read = mem_src_read;
    p->ctx = &mem;
    p->file_len = (uint32_t)len;
    p->audio_off = 0;
    p->src_rate = rate;
    uint8_t hdr[10];
    if (len >= 10 && mem_src_read(&mem, 0, hdr, 10) == 10) {
        p->audio_off = id3_skip(hdr, (uint32_t)len);
    }
    mp3dec_init(p->dec);
    p->base = p->audio_off;
    uint32_t filled = 0;
    bool more = false;
    bool ok = true;
    while (filled < max_mono) {
        const int n = pull_frame(p);
        if (n < 0) {
            ok = false;
            break;
        }
        if (n == 0) {
            break;
        }
        for (int i = 0; i < n; i++) {
            if (filled >= max_mono) {
                more = true;
                break;
            }
            mono[filled++] = p->mono[i];
        }
        if (more) {
            break;
        }
    }
    if (filled < src_n) {
        more = true;
    }
    ring_mp3_play_free(p);
    if (!ok || filled == 0) {
        fail(err, err_len, "That MP3 could not be read.");
        return false;
    }
    *nsamples = filled;
    *rate_hz = rate;
    *truncated = more && filled >= max_mono;
    return true;
}
