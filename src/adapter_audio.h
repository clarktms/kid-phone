/*
 * Line audio for the VoIP adapter: ES8311 at 8 kHz, G.711 straight to RTP.
 * The kid-phone USB path is not used.
 */
#pragma once

#include <stdbool.h>

typedef enum {
    ADAPT_TONE_SILENCE = 0,
    ADAPT_TONE_DIAL,
    ADAPT_TONE_STUTTER, /* dial tone chopped: missed-call indication, not a mailbox */
    ADAPT_TONE_RINGBACK,
    ADAPT_TONE_BUSY,
    ADAPT_TONE_REORDER,
} adapt_tone_t;

void adapter_audio_start(void);
void adapter_audio_set_tone(adapt_tone_t tone);

/* First off-hook DTMF tone still sounding this long speed-dials that button.
 * Counted in the detector: 40 blocks of 205 samples at 8 kHz is 1.025 s. */
#define DTMF_HOLD_MS 1000

/* Next DTMF digit, if the line audio had one. A digit is reported once, when
 * it has been present for two blocks, and not again until the tone stops. */
bool adapter_audio_take_digit(char *out);

/* Digit whose tone is sounding now (0 if none). Valid after the two-block
 * check above. One quiet block does not clear it. */
char adapter_audio_digit_down(void);

/* That same digit once it has sounded for DTMF_HOLD_MS, else 0. */
char adapter_audio_held_digit(void);

/* Play the approval prompt on the handset. The line stays at 8 kHz; the
 * 16 kHz clip is averaged down while it plays. */
void adapter_audio_play_approve(void);
void adapter_audio_stop_prompt(void);
bool adapter_audio_prompt_playing(void);
