#include "hwtest.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stdio.h>
#include "freertos/FreeRTOS.h"

#include "boot_diag.h"
#include "pins.h"

/* The page polls a few times a second. This is how long the test keeps
 * owning the lights after the last poll, so closing the tab puts them back
 * even if the browser never sends "leave". */
#define HWTEST_HOLD_MS 4000
#define HWTEST_CHASE_MS 150

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_until;
static bool s_published;
static bool s_chase;
static uint32_t s_lamps;
static uint32_t s_press[CFG_MAX_CONTACTS];
static uint32_t s_hook;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static bool live_locked(int64_t now)
{
    return s_until != 0 && now < s_until;
}

static void begin_if_needed_locked(int64_t now)
{
    if (!live_locked(now)) {
        s_chase = false;
        s_lamps = 0;
        s_hook = 0;
        for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
            s_press[i] = 0;
        }
    }
    s_until = now + HWTEST_HOLD_MS;
}

bool hwtest_active(void)
{
    const int64_t now = now_ms();
    bool on;
    bool announce = false;
    bool ended = false;
    portENTER_CRITICAL(&s_mux);
    on = live_locked(now);
    if (!on && s_until) {
        s_until = 0;
        s_chase = false;
    }
    if (on != s_published) {
        s_published = on;
        announce = on;
        ended = !on;
    }
    portEXIT_CRITICAL(&s_mux);
    if (announce) {
        boot_diag_hw("button test on");
    } else if (ended) {
        boot_diag_hw("button test off");
    }
    return on;
}

void hwtest_touch(void)
{
    const int64_t now = now_ms();
    portENTER_CRITICAL(&s_mux);
    begin_if_needed_locked(now);
    portEXIT_CRITICAL(&s_mux);
}

void hwtest_leave(void)
{
    portENTER_CRITICAL(&s_mux);
    s_until = 0;
    s_chase = false;
    s_lamps = 0;
    portEXIT_CRITICAL(&s_mux);
    (void)hwtest_active();
}

void hwtest_note_press(int idx)
{
    if (idx < 0 || idx >= CFG_MAX_CONTACTS) {
        return;
    }
    const int64_t now = now_ms();
    portENTER_CRITICAL(&s_mux);
    const bool live = live_locked(now);
    if (live) {
        s_press[idx]++;
    }
    portEXIT_CRITICAL(&s_mux);
    if (live) {
        char line[32];
        snprintf(line, sizeof(line), "button %d pressed", idx + 1);
        boot_diag_hw(line);
    }
}

void hwtest_note_hook_edge(void)
{
    const int64_t now = now_ms();
    portENTER_CRITICAL(&s_mux);
    const bool live = live_locked(now);
    if (live) {
        s_hook++;
    }
    portEXIT_CRITICAL(&s_mux);
    if (live) {
        boot_diag_hw("hook changed");
    }
}

uint32_t hwtest_press_count(int idx)
{
    if (idx < 0 || idx >= CFG_MAX_CONTACTS) {
        return 0;
    }
    portENTER_CRITICAL(&s_mux);
    const uint32_t n = s_press[idx];
    portEXIT_CRITICAL(&s_mux);
    return n;
}

uint32_t hwtest_hook_count(void)
{
    portENTER_CRITICAL(&s_mux);
    const uint32_t n = s_hook;
    portEXIT_CRITICAL(&s_mux);
    return n;
}

void hwtest_set_lamp(int index, bool on)
{
    if (index < 0 || index >= CFG_MAX_CONTACTS) {
        return;
    }
    const int64_t now = now_ms();
    portENTER_CRITICAL(&s_mux);
    begin_if_needed_locked(now);
    s_chase = false;
    if (on) {
        s_lamps |= 1u << index;
    } else {
        s_lamps &= ~(1u << index);
    }
    portEXIT_CRITICAL(&s_mux);
    char line[32];
    snprintf(line, sizeof(line), "light %d %s", index + 1, on ? "on" : "off");
    boot_diag_hw(line);
}

void hwtest_set_all(bool on)
{
    const int64_t now = now_ms();
    portENTER_CRITICAL(&s_mux);
    begin_if_needed_locked(now);
    s_chase = false;
    s_lamps = on ? 0xffffffffu : 0;
    portEXIT_CRITICAL(&s_mux);
    boot_diag_hw(on ? "all lights on" : "all lights off");
}

void hwtest_set_chase(bool on)
{
    const int64_t now = now_ms();
    portENTER_CRITICAL(&s_mux);
    begin_if_needed_locked(now);
    s_chase = on;
    portEXIT_CRITICAL(&s_mux);
    boot_diag_hw(on ? "chase on" : "chase off");
}

bool hwtest_chase_on(void)
{
    portENTER_CRITICAL(&s_mux);
    const bool on = s_chase;
    portEXIT_CRITICAL(&s_mux);
    return on;
}

/* Slot whose light is lit by the chase, or -1. Walks only slots that have
 * a light, so a button with no lamp is not a dark step. */
static int chase_slot(const cfg_pins_t *pins, int64_t ms)
{
    int n = 0;
    const int count = pins->count < CFG_MAX_CONTACTS ? pins->count : CFG_MAX_CONTACTS;
    for (int i = 0; i < count; i++) {
        if (pins->lamp[i] >= 0) {
            n++;
        }
    }
    if (n <= 0) {
        return -1;
    }
    const int want = (int)((ms / HWTEST_CHASE_MS) % n);
    int seen = 0;
    for (int i = 0; i < count; i++) {
        if (pins->lamp[i] < 0) {
            continue;
        }
        if (seen == want) {
            return i;
        }
        seen++;
    }
    return -1;
}

bool hwtest_lamp_is_on(int index, const cfg_pins_t *pins, int64_t ms)
{
    if (index < 0 || index >= CFG_MAX_CONTACTS) {
        return false;
    }
    portENTER_CRITICAL(&s_mux);
    const bool chase = s_chase;
    const uint32_t mask = s_lamps;
    portEXIT_CRITICAL(&s_mux);
    if (chase) {
        return chase_slot(pins, ms) == index;
    }
    return (mask & (1u << index)) != 0;
}

bool hwtest_drive_lamps(const cfg_pins_t *pins, int64_t ms)
{
    if (!hwtest_active() || !pins) {
        return false;
    }
    const int count = pins->count < CFG_MAX_CONTACTS ? pins->count : CFG_MAX_CONTACTS;
    for (int i = 0; i < count; i++) {
        if (pins->lamp[i] < 0) {
            continue;
        }
        pins_write_lamp(pins->lamp[i], hwtest_lamp_is_on(i, pins, ms));
    }
    return true;
}
