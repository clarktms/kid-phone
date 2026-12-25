/*
 * Receive-side call recovery that does not need the ESP-IDF runtime:
 * adaptive playout target, short mu-law fade-out concealment, and
 * quiet-frame catch-up after a burst. rtp.c uses these on the phone;
 * test/host_test.c compiles the same functions on the host.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RTP_PLC_FRAME 160

typedef struct {
    int prime;        /* active playout target, in 20 ms frames */
    int clean_frames; /* good frames since the last underrun */
} rtp_prime_t;

typedef struct {
    uint8_t last[RTP_PLC_FRAME];
    bool have_last;
    int conceal_n; /* concealed frames already started, 0..APP_JB_PLC_MAX_FRAMES */
} rtp_plc_t;

typedef struct {
    int waited; /* loud frames seen while waiting for a pause */
} rtp_catchup_t;

void rtp_prime_reset(rtp_prime_t *p);
void rtp_prime_on_underrun(rtp_prime_t *p);
void rtp_prime_on_good_frame(rtp_prime_t *p);

void rtp_plc_reset(rtp_plc_t *p);
void rtp_plc_note_good(rtp_plc_t *p, const uint8_t *frame);
/* True if another concealed frame may start. Advances the conceal count. */
bool rtp_plc_begin_conceal(rtp_plc_t *p);
/* Fade `last` into `out` for conceal index 0 or 1, starting at frame_off. */
void rtp_plc_fade(const uint8_t *last, int conceal_idx, size_t frame_off,
                  uint8_t *out, size_t n);

bool rtp_frame_quiet(const uint8_t *ulaw, size_t n);

void rtp_catchup_reset(rtp_catchup_t *c);
/* True when this next frame should be skipped to drain latency. */
bool rtp_catchup_should_skip(rtp_catchup_t *c, int depth, int prime, bool quiet);
