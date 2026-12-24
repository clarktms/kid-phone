/*
 * Optional loud ringer: a MAX98357A I2S amplifier on three GPIOs
 * (BCLK, LRC/WS, DIN) and a speaker. VIN to 5 V, GND to GND. The SD pin
 * can be left open (the chip pulls it on) and GAIN left open (9 dB).
 *
 * Silent unless an inbound call is ringing, Preview is playing, or Test
 * ringer is running. With no pins saved there is no amplifier and this
 * task does nothing.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Start the ringer task. Call once from app_main. */
void ringer_start(void);

/* True once pins are saved and the amplifier was opened. */
bool ringer_is_configured(void);

/* Ask the ringer task to drop the I2S channel so those GPIOs can be reused
 * (the button task calls this before it applies a new pin set). The ringer
 * task opens the pins again afterwards. The wait is bounded, so the button
 * task can keep feeding the task watchdog. Safe to call before ringer_start(). */
void ringer_release(void);

/* Play tone on the speaker for a few seconds. 0 = started, -1 = no speaker
 * and the earpiece monitor is off, -2 = a call is up, -3 = unknown tone.
 * An inbound ring replaces it. */
int ringer_preview(int tone);
void ringer_preview_stop(void);

/* Play a plain 1 kHz tone for 2 seconds on the I2S pins. Does not read a
 * saved ringtone or the volume slider. 0 = started, -1 = no speaker and the
 * earpiece monitor is off, -2 = a call is up. An inbound ring replaces it. */
int ringer_test(void);

/* RAM only, off after every boot. While on, Preview, Test ringer, and a
 * real ring also feed the handset earpiece. While off, a real ring stays
 * on the loudspeaker only. */
void ringer_earpiece_set(bool on);
bool ringer_earpiece(void);

/* One 16 kHz mono sample from that feed. False when the feed is empty.
 * The audio task calls this. */
bool ringer_monitor_pop(int16_t *sample);

/* Loudspeaker for a connected call. Off at the start of every call, and
 * again when the call ends. The USB mic stays the mic. Needs a ringer. */
bool speaker_on(void);
/* Flip it. False if the call is not connected or there is no amplifier. */
bool speaker_toggle(void);
/* 8 kHz mono from the call's decoded far end. The ringer task plays it. */
void speaker_rx_push(const int16_t *pcm, size_t n);
