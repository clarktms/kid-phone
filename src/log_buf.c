#include "log_buf.h"

#include "boot_diag.h"

#include <stdarg.h>
#include <stdio.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* External BSS: this is a diagnostic buffer, not something that should take
 * internal RAM from Wi-Fi and USB. */
EXT_RAM_BSS_ATTR static char s_buf[LOG_BUF_BYTES];
static size_t s_w;
static uint32_t s_total;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_prev;
static bool s_installed;

/* One formatted line, claimed with s_fmt_busy. Not on the caller's stack:
 * the Wi-Fi event task is only a few KB, and newlib vsnprintf needs most
 * of a kilobyte of frame. */
static char s_fmt[400];
static uint32_t s_fmt_busy;

static void append_locked(const char *data, size_t n)
{
    size_t i = 0;
    while (i < n) {
        if (data[i] == '\033' && i + 1 < n && data[i + 1] == '[') {
            i += 2;
            while (i < n && data[i] != 'm') {
                i++;
            }
            if (i < n) {
                i++;
            }
            continue;
        }
        unsigned char c = (unsigned char)data[i++];
        if (c >= 0x7f || (c < 0x20 && c != '\n' && c != '\r' && c != '\t')) {
            c = '.';
        }
        s_buf[s_w++] = (char)c;
        if (s_w >= LOG_BUF_BYTES) {
            s_w = 0;
        }
        s_total++;
    }
}

/* UART when this task cannot safely format into the ring. ROM printf does
 * not take the libc lock or the heap lock. */
static int rom_vprintf(const char *fmt, va_list ap)
{
    return esp_rom_vprintf(fmt, ap);
}

static int uart_vprintf(const char *fmt, va_list ap)
{
    return s_prev ? s_prev(fmt, ap) : vprintf(fmt, ap);
}

/*
 * ESP-IDF calls this with flockfile(stdout) already held, from whichever
 * task logged, including the Wi-Fi event task and the Wi-Fi driver.
 *
 * The previous hook took portENTER_CRITICAL and then called vsnprintf.
 * That raises the interrupt level (xPortCanYield() is false) and newlib's
 * vsnprintf can call _malloc_r, which takes the heap spinlock, or a libc
 * lock. A libc recursive lock from that context abort()s; a spinlock taken
 * while interrupts are off deadlocks the core that is trying to associate.
 * Wi-Fi then never comes up, health never marks the image valid, and the
 * next reset rolls back.
 *
 * Format with interrupts still on, into a static buffer. If that buffer or
 * the ring is busy, drop this line. Never call ESP_LOG from here.
 */
static int log_vprintf(const char *fmt, va_list ap)
{
    if (xPortInIsrContext() || !xPortCanYield() ||
        xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return rom_vprintf(fmt, ap);
    }

    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&s_fmt_busy, &expected, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        return uart_vprintf(fmt, ap);
    }

    va_list copy;
    va_copy(copy, ap);
    const int n = vsnprintf(s_fmt, sizeof(s_fmt), fmt, copy);
    va_end(copy);
    if (n < 0) {
        __atomic_store_n(&s_fmt_busy, 0, __ATOMIC_RELEASE);
        return uart_vprintf(fmt, ap);
    }

    size_t take = (size_t)n;
    bool cut = false;
    if (take >= sizeof(s_fmt)) {
        take = sizeof(s_fmt) - 1;
        cut = true;
    }
    int ret = 0;
    if (take > 0) {
        const size_t wrote = fwrite(s_fmt, 1, take, stdout);
        ret = (int)wrote;
    }
    /* Try once. A blocked reader or the other core holds the ring for a
     * short copy; dropping the line is safer than waiting. */
    if ((take > 0 || cut) && portTRY_ENTER_CRITICAL(&s_mux, 0) == pdPASS) {
        if (take > 0) {
            append_locked(s_fmt, take);
        }
        if (cut) {
            append_locked("\n", 1);
        }
        if (take > 0) {
            boot_diag_note(s_fmt, take);
        }
        if (cut) {
            boot_diag_note("\n", 1);
        }
        portEXIT_CRITICAL(&s_mux);
    }
    __atomic_store_n(&s_fmt_busy, 0, __ATOMIC_RELEASE);
    return ret;
}

void log_buf_install(void)
{
    if (s_installed) {
        return;
    }
    s_prev = esp_log_set_vprintf(log_vprintf);
    s_installed = true;
}

void log_buf_clear(void)
{
    portENTER_CRITICAL(&s_mux);
    s_w = 0;
    s_total = 0;
    portEXIT_CRITICAL(&s_mux);
}

size_t log_buf_read(uint32_t since, char *out, size_t cap, uint32_t *seq, bool *gap)
{
    if (!out || cap == 0) {
        if (seq) {
            *seq = 0;
        }
        if (gap) {
            *gap = false;
        }
        return 0;
    }
    /* Snapshot the indexes, then copy with interrupts on. Holding the
     * spinlock across the whole 24 KB window stalls the core Wi-Fi runs
     * on. A reader can tear a line; the next poll catches up. */
    uint32_t total;
    size_t w;
    portENTER_CRITICAL(&s_mux);
    total = s_total;
    w = s_w;
    portEXIT_CRITICAL(&s_mux);

    const uint32_t kept = total > LOG_BUF_BYTES ? LOG_BUF_BYTES : total;
    const uint32_t start = total - kept;
    bool missed = false;
    if (since < start || since > total) {
        missed = since != 0;
        since = start;
    }
    uint32_t n = total - since;
    const size_t room = cap - 1;
    if (n > room) {
        since = total - (uint32_t)room;
        n = (uint32_t)room;
        missed = true;
    }
    /* Byte `since` lives at s_w - (total - since), modulo the window. */
    size_t idx = w;
    const uint32_t back = total - since;
    idx = (idx + LOG_BUF_BYTES - (back % LOG_BUF_BYTES)) % LOG_BUF_BYTES;
    for (uint32_t i = 0; i < n; i++) {
        out[i] = s_buf[idx];
        idx++;
        if (idx >= LOG_BUF_BYTES) {
            idx = 0;
        }
    }
    out[n] = '\0';
    if (seq) {
        *seq = total;
    }
    if (gap) {
        *gap = missed;
    }
    return (size_t)n;
}
