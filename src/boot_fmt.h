/* Crash-detail words that the host test can compile. No ESP-IDF types. */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* Short name for an Xtensa exception cause, or "exception" if unknown. */
const char *boot_exc_name(uint32_t exc);

/* Append " exc N (name)" when exc is a real Xtensa cause (1..63). Returns the new length. */
int boot_fmt_exc(char *dst, size_t cap, int used, uint32_t exc);
