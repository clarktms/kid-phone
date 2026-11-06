/*
 * Ringtones for the MAX98357A speaker.
 *
 * Built-in tones are synthesized here. They are original (or a plain
 * telephone cadence). Nothing in this file is a song, a show theme, or a
 * ringtone from another phone.
 *
 * A contact set to RING_TONE_FOLLOW plays the phone's ringtone. Any other
 * saved id plays that sound when that contact calls. ring_resolve() is that
 * rule, with no flash and no SIP, so the host test can pin it.
 *
 * Custom sounds are PCM in the ringtones partition (ring_store.c). A parent
 * uploads a WAV or MP3 they have the right to use; this file turns it into
 * 16 kHz mono 16-bit, at most RING_MAX_SECONDS long.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RING_RATE           16000
#define RING_CUSTOM_SLOTS   4
#define RING_MAX_SECONDS    8
#define RING_MAX_SAMPLES    (RING_RATE * RING_MAX_SECONDS)
#define RING_UPLOAD_MAX     (1536 * 1024)
/* One MP3 decode buffer: 8 seconds at the highest rate we accept. */
#define RING_MP3_SCRATCH    (48000 * RING_MAX_SECONDS)
#define RING_VOL_DEFAULT    24
#define RING_VOL_MAX        100
#define RING_PREVIEW_MS     5000

/* 0 is the classic US ring, the sound the phone made before ringtones.
 * Ids 1..RING_TONE_COUNT-1 are the other built-ins. Custom slots are
 * RING_TONE_CUSTOM + index, so a later built-in does not shift a saved
 * upload. 255 means "play the phone's ringtone". */
#define RING_TONE_FOLLOW    255
#define RING_TONE_CUSTOM    32

enum {
    RING_TONE_CLASSIC = 0,
    RING_TONE_UK,
    RING_TONE_BEEPS,
    RING_TONE_MARIMBA,
    RING_TONE_BOUNCE,
    RING_TONE_SUNNY,
    RING_TONE_ZIGZAG,
    RING_TONE_COUNT
};

/* The app partition ends at 8 MB (0x10000 + 0x7F0000). Custom sounds live
 * in the next 1 MB, which `pio run -t upload` does not write. */
#define RING_PART_OFFSET    0x800000u
#define RING_PART_SIZE      0x100000u
#define RING_APP_END        (0x10000u + 0x7F0000u)
#define RING_TOC_BYTES      0x1000u
#define RING_SLOT_STRIDE    0x3F000u
#define RING_PART_SUBTYPE   0x40

typedef struct ring_gen {
    int tone;
    uint32_t n;
    uint32_t phase_a;
    uint32_t phase_b;
    uint32_t phase_c;
    int32_t env;
    int note_i;
    uint32_t note_pos;
    uint32_t note_len;
} ring_gen_t;

int ring_builtin_count(void);
const char *ring_tone_name(int id);
bool ring_tone_valid(int id);
bool ring_tone_is_custom(int id);
int ring_custom_index(int id);
int ring_custom_id(int index);

/* Contact FOLLOW (or an id this firmware does not know) plays global.
 * An explicit built-in or upload plays that, including classic (0), which
 * is not the same as Default. An unusable global plays classic. */
int ring_resolve(int contact_tone, int global_tone);

bool ring_layout_ok(void);

void ring_gen_begin(ring_gen_t *g, int tone);
/* One 16 kHz sample at the historical loudness (volume RING_VOL_DEFAULT). */
int16_t ring_gen_sample(ring_gen_t *g);
int16_t ring_apply_volume(int16_t sample, int volume);

/* WAV (PCM 8- or 16-bit, mono or stereo, 8–48 kHz) or MP3 into 16 kHz mono.
 * scratch is required for MP3 (RING_MP3_SCRATCH samples) and ignored for WAV.
 * *truncated is set when the file was longer than max_out. */
bool ring_decode(const uint8_t *in, size_t len, int16_t *out, uint32_t max_out,
                 int16_t *scratch, uint32_t scratch_n, uint32_t *nsamples, bool *truncated,
                 char *err, size_t err_len);

/* MP3 (or ID3-wrapped MP3) to mono at the file's own rate. ring_mp3.c. */
bool ring_mp3_to_mono(const uint8_t *in, size_t len, int16_t *mono, uint32_t max_mono,
                      uint32_t *nsamples, uint32_t *rate_hz, bool *truncated,
                      char *err, size_t err_len);
