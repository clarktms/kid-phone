/*
 * The last slice of firmware log output, kept in PSRAM so the setup page
 * can show it (the owner has no serial monitor). esp_log_set_vprintf tees
 * every ESP_LOG line here and still prints it on the console UART.
 *
 * 24 KB is the retained window. Older bytes fall out. The text is the same
 * lines the serial port prints, with ANSI color codes removed.
 *
 * The tee never waits. If the format buffer or the ring is busy, or the
 * caller is in an interrupt or a critical section, that line is printed
 * and not stored. Formatting happens with interrupts on: doing it while
 * they are off stalls Wi-Fi, the image never marks itself valid, and the
 * next boot rolls back.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LOG_BUF_BYTES (24 * 1024)

/* Install the tee. Call once, before the first log line that should be kept. */
void log_buf_install(void);

/* Drop everything currently retained. The byte counter goes back to 0. */
void log_buf_clear(void);

/*
 * Copy log bytes with absolute index > since (the first byte is index 0).
 * `cap` is the size of `out` and includes room for a NUL. *seq is the index
 * one past the last retained byte. *gap is set when `since` was already
 * overwritten or was ahead of *seq; `out` is then the whole retained window,
 * not a delta from the caller's old cursor.
 */
size_t log_buf_read(uint32_t since, char *out, size_t cap, uint32_t *seq, bool *gap);
