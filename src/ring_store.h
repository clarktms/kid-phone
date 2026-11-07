/*
 * Custom ringtones in the flash partition "ringtones" (partitions.csv).
 * 0.9.0 moves that partition to the end of the 16 MB flash so two OTA app
 * slots fit. The 0.8.x sounds stay at 0x800000 through the one USB flash
 * that installs the new table (app0 ends before that address). First boot
 * copies them here, reading every slot into RAM first because the tail of
 * the old fourth slot overlaps this partition. A later OTA writes an app
 * slot only, so these files stay. A factory reset erases them. A browser
 * install that erases the whole chip erases them too.
 *
 * WAV is 16 kHz mono PCM. MP3 is the uploaded file, played by decoding it
 * from this partition while the phone rings.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

void ring_store_init(void);

typedef struct {
    int kind; /* 0 empty, RING_KIND_PCM, RING_KIND_MP3 */
    uint32_t bytes;
    uint32_t samples; /* PCM: 16 kHz count. MP3: samples at `rate`. */
    uint32_t rate;
    char name[24];
} ring_slot_info_t;

bool ring_store_info(int index, ring_slot_info_t *info);

/* index is 0..RING_CUSTOM_SLOTS-1. name may be empty when the slot is. */
bool ring_store_get(int index, char *name, size_t name_len, uint32_t *samples);

esp_err_t ring_store_write_pcm(int index, const char *name, const int16_t *pcm, uint32_t nsamples);
esp_err_t ring_store_write_mp3(int index, const char *name, const uint8_t *mp3, uint32_t nbytes,
                               uint32_t src_samples, uint32_t src_rate);

/* n PCM samples from start, wrapping at the end of the slot. False if empty
 * or the slot is not PCM. */
bool ring_store_read(int index, uint32_t start, int16_t *dst, uint32_t n);

/* Raw bytes (an MP3). Does not wrap. */
bool ring_store_read_bytes(int index, uint32_t offset, void *dst, uint32_t n);

esp_err_t ring_store_clear(int index);
esp_err_t ring_store_erase_all(void);
