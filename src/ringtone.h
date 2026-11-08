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
 * Custom sounds live in the ringtones partition (ring_store.c). A parent
 * uploads a WAV or MP3 they have the right to use. WAV is stored as 16 kHz
 * mono PCM, capped at RING_WAV_MAX_SAMPLES. MP3 is stored compressed and
 * decoded while it rings. Either file can be up to RING_FILE_MAX bytes.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RING_RATE           16000
#define RING_CUSTOM_SLOTS   4
/* One file, MP3 or WAV. 1 MiB is about a minute of MP3 at the bitrate of a
 * 30 s, 470 KB file, and it is the cap for a WAV before it is converted. */
#define RING_FILE_MAX       0x100000u
#define RING_UPLOAD_MAX     RING_FILE_MAX
/* WAV is stored as 16 kHz mono PCM, so the same byte cap is just over 32 s. */
#define RING_WAV_MAX_SAMPLES (RING_FILE_MAX / 2u)
#define RING_WAV_MAX_SECONDS (RING_WAV_MAX_SAMPLES / RING_RATE)
#define RING_VOL_DEFAULT    24
#define RING_VOL_MAX        100
/* Without low-power the slider stops amplifying at twice the old level.
 * Low-power stops at the old level (24), then the limiter holds peaks
 * near -10 dB so a loud file cannot outrun that. */
#define RING_VOL_GAIN_CAP   48
#define RING_VOL_LOW_CAP    RING_VOL_DEFAULT
#define RING_LIMIT_KNEE     14000
#define RING_LIMIT_CEIL     22000
#define RING_LIMIT_KNEE_LP  7000
#define RING_LIMIT_CEIL_LP  10000
#define RING_FADE_MS        40
#define RING_FADE_MS_LP     250
#define RING_PREVIEW_MS     15000
#define RING_KIND_PCM       1
#define RING_KIND_MP3       2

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

/* 16 MB flash. NVS and phy_init stay where they have been since before
 * 0.7.0. Two OTA apps of 0x5A0000 follow otadata. app0 ends at 0x5C0000,
 * before the 0.8.x ringtone bytes at 0x800000, so the one USB flash that
 * installs this table does not erase them. app1 covers that old address.
 * First boot copies those sounds to the ringtones partition at the end of
 * the flash (ring_store.c) before any OTA can land in app1. Four 1 MB
 * slots still fit. 0.8.2 used a 1 MB region at 0x800000 with a smaller
 * stride; 0.8.3 grew it in place to 5 MB. Both layouts are readable from
 * the old address. */
#define RING_FLASH_END       0x1000000u
#define RING_NVS_OFFSET      0x9000u
#define RING_NVS_SIZE        0x6000u
#define RING_PHY_OFFSET      0xf000u
#define RING_PHY_SIZE        0x1000u
#define RING_OTADATA_OFFSET  0x10000u
#define RING_OTADATA_SIZE    0x2000u
#define RING_APP0_OFFSET     0x20000u
#define RING_APP_SIZE        0x5A0000u
#define RING_APP1_OFFSET     (RING_APP0_OFFSET + RING_APP_SIZE)
#define RING_PART_OFFSET     (RING_APP1_OFFSET + RING_APP_SIZE)
#define RING_PART_SIZE       (RING_FLASH_END - RING_PART_OFFSET)
#define RING_OLD_PART_OFFSET 0x800000u
#define RING_OLD_PART_SIZE   0x500000u
#define RING_V1_PART_SIZE    0x100000u
#define RING_TOC_BYTES       0x1000u
#define RING_SLOT_STRIDE     0x100000u
#define RING_V1_SLOT_STRIDE  0x3F000u
#define RING_PART_SUBTYPE    0x40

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

/* How many 16 kHz samples a source of src_samples at src_rate becomes.
 * Matches the resampler: the first index that falls off the end of the source. */
uint32_t ring_out_samples(uint32_t src_samples, uint32_t src_rate);

void ring_gen_begin(ring_gen_t *g, int tone);
/* One 16 kHz sample at the historical loudness (volume RING_VOL_DEFAULT). */
int16_t ring_gen_sample(ring_gen_t *g);
/* Steps actually applied, over RING_VOL_DEFAULT. Low-power ignores the part
 * of the slider above RING_VOL_LOW_CAP. */
int ring_volume_steps(int volume, bool low_power);
int16_t ring_apply_gain(int16_t sample, int steps);
int16_t ring_apply_volume(int16_t sample, int volume);
/* Soft limiter. Low-power holds a full-scale peak at RING_LIMIT_CEIL_LP. */
int16_t ring_limit_sample(int16_t sample, bool low_power);
/* index 0 is silence. index >= fade_n is the sample unchanged. */
int16_t ring_fade_in(int16_t sample, uint32_t index, uint32_t fade_n);

/* One-pole high-pass near 250 Hz at RING_RATE. Bass is what a small speaker
 * pulls the hardest. */
typedef struct {
    int32_t x1;
    int32_t y1;
} ring_hpf_t;
void ring_hpf_reset(ring_hpf_t *s);
int16_t ring_hpf(ring_hpf_t *s, int16_t x);

/* WAV (PCM 8- or 16-bit, mono or stereo, 8–48 kHz) or MP3 into 16 kHz mono.
 * scratch is unused (kept so older callers still compile). *truncated is set
 * when the file was longer than max_out. MP3 output is for tests; the phone
 * stores an MP3 compressed and decodes it while ringing. */
bool ring_decode(const uint8_t *in, size_t len, int16_t *out, uint32_t max_out,
                 int16_t *scratch, uint32_t scratch_n, uint32_t *nsamples, bool *truncated,
                 char *err, size_t err_len);

/* MP3 (or ID3-wrapped MP3) to mono at the file's own rate. ring_mp3.c. */
bool ring_mp3_to_mono(const uint8_t *in, size_t len, int16_t *mono, uint32_t max_mono,
                      uint32_t *nsamples, uint32_t *rate_hz, bool *truncated,
                      char *err, size_t err_len);

/* Count source samples. Does not keep PCM. Fails if no frame decodes, or the
 * rate is outside 8–48 kHz, or the rate changes mid-file. */
bool ring_mp3_probe(const uint8_t *in, size_t len, uint32_t *src_samples, uint32_t *rate_hz,
                    char *err, size_t err_len);

/* Whole MP3 to 16 kHz mono, at most max_out samples. */
bool ring_mp3_decode_16k(const uint8_t *in, size_t len, int16_t *out, uint32_t max_out,
                         uint32_t *nsamples, bool *truncated, char *err, size_t err_len);

typedef int (*ring_mp3_read_fn)(void *ctx, uint32_t offset, void *dst, uint32_t n);

typedef struct ring_mp3_play ring_mp3_play_t;

ring_mp3_play_t *ring_mp3_play_new(void);
void ring_mp3_play_free(ring_mp3_play_t *p);
/* src_samples / src_rate describe one pass. pull() loops until the caller stops. */
bool ring_mp3_play_start(ring_mp3_play_t *p, ring_mp3_read_fn read, void *ctx, uint32_t file_len,
                         uint32_t src_samples, uint32_t src_rate);
void ring_mp3_play_fade(ring_mp3_play_t *p, bool on);
uint32_t ring_mp3_play_length(const ring_mp3_play_t *p);
/* 16 kHz mono. Loops. False only after the decoder cannot continue. */
bool ring_mp3_play_pull(ring_mp3_play_t *p, int16_t *dst, uint32_t n);
