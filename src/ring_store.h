/*
 * Custom ringtones in the flash partition "ringtones" (partitions.csv).
 * It starts where the application ends, so a USB update that writes the
 * bootloader, the partition table and the app leaves these sounds in place.
 * A factory reset erases them. A browser install that erases the whole chip
 * erases them too.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

void ring_store_init(void);

/* index is 0..RING_CUSTOM_SLOTS-1. name may be empty when the slot is. */
bool ring_store_get(int index, char *name, size_t name_len, uint32_t *samples);

esp_err_t ring_store_write(int index, const char *name, const int16_t *pcm, uint32_t nsamples);

/* n samples from start, wrapping at the end of the slot. False if empty. */
bool ring_store_read(int index, uint32_t start, int16_t *dst, uint32_t n);

esp_err_t ring_store_clear(int index);
esp_err_t ring_store_erase_all(void);
