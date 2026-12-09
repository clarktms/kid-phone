/*
 * Audio engine: one FreeRTOS task (core 1) that moves APP_BLOCK_MS blocks.
 *
 *   USB mic ring (driver) -> unpack to mono int16 -> mic jitter ring
 *   mic jitter ring -> mode processing -> pack to device format -> USB earpiece ring (driver)
 *
 * The blocking write into the earpiece ring paces the loop to the device clock.
 *
 * Spoken prompts (prompts.h) are 16 kHz clips in flash, upsampled block by
 * block with their own interpolator, so they never stall the loop.
 *
 * Secret messages (secret.h): MODE_SECRET hands the mic ring to the
 * recorder instead of the earpiece, and MODE_BEEP is its beep.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void audio_engine_start(void);

/* Record 5 s of the mic (raw rate and the 8 kHz signal that is encoded).
 * A call starts this on its own. Returns false if a download is in progress
 * or PSRAM could not be allocated. */
bool audio_mic_capture_begin(void);

/* While this returns true the buffers stay put. Call release after the send. */
bool audio_mic_wav_acquire(bool raw, const int16_t **pcm, size_t *n, uint32_t *rate);
void audio_mic_wav_release(void);
