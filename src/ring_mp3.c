#include "ringtone.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* minimp3 is public domain (CC0). Scalar decode: the clip is a few seconds,
 * and this file is built for the host test as well as the ESP32-S3. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#define MINIMP3_ONLY_MP3
#include "minimp3.h"
#pragma GCC diagnostic pop

static void fail(char *err, size_t err_len, const char *msg)
{
    if (err && err_len) {
        snprintf(err, err_len, "%s", msg);
    }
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
    if (!in || !mono || !nsamples || !rate_hz || !truncated || max_mono == 0 || len == 0 || len > 0x7fffffff) {
        fail(err, err_len, "That MP3 could not be read.");
        return false;
    }
    size_t off = 0;
    if (len >= 10 && memcmp(in, "ID3", 3) == 0) {
        const uint32_t sz = ((uint32_t)(in[6] & 0x7f) << 21) | ((uint32_t)(in[7] & 0x7f) << 14) |
                            ((uint32_t)(in[8] & 0x7f) << 7) | (uint32_t)(in[9] & 0x7f);
        size_t skip = 10u + (size_t)sz;
        if (in[5] & 0x10) {
            skip += 10; /* footer */
        }
        if (skip < len) {
            off = skip;
        }
    }
    mp3dec_t *dec = calloc(1, sizeof(*dec));
    mp3d_sample_t *pcm = malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(*pcm));
    if (!dec || !pcm) {
        free(dec);
        free(pcm);
        fail(err, err_len, "The phone could not read that MP3.");
        return false;
    }
    mp3dec_init(dec);
    uint32_t filled = 0;
    uint32_t hz = 0;
    bool more = false;
    while (off < len && !more) {
        mp3dec_frame_info_t info;
        memset(&info, 0, sizeof(info));
        const int samples = mp3dec_decode_frame(dec, in + off, (int)(len - off), pcm, &info);
        if (info.frame_bytes <= 0) {
            break;
        }
        off += (size_t)info.frame_bytes;
        if (samples <= 0) {
            continue;
        }
        int ch = info.channels;
        if (ch < 1) {
            ch = 1;
        }
        if (ch > 2) {
            free(pcm);
            free(dec);
            fail(err, err_len, "That MP3 has too many channels.");
            return false;
        }
        if (hz == 0) {
            hz = (uint32_t)info.hz;
            if (hz < 8000 || hz > 48000) {
                free(pcm);
                free(dec);
                fail(err, err_len, "That MP3 sample rate is not supported. Use 8 to 48 kHz.");
                return false;
            }
        }
        for (int i = 0; i < samples; i++) {
            if (filled >= max_mono) {
                more = true;
                break;
            }
            int32_t sum = 0;
            for (int c = 0; c < ch; c++) {
                sum += pcm[i * ch + c];
            }
            mono[filled++] = (int16_t)(sum / ch);
        }
    }
    free(pcm);
    free(dec);
    if (filled == 0 || hz == 0) {
        fail(err, err_len, "That MP3 could not be read.");
        return false;
    }
    *nsamples = filled;
    *rate_hz = hz;
    *truncated = more;
    return true;
}
