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

/* Next DTMF digit, if the line audio had one. */
bool adapter_audio_take_digit(char *out);
