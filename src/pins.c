#include "pins.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#include "app_config.h"
#include "pin_choice.h"

static const char *TAG = "pins";

static const int k_assignable[APP_NUM_ASSIGNABLE] = APP_ASSIGNABLE_GPIOS;
_Static_assert(sizeof(k_assignable) / sizeof(k_assignable[0]) == APP_NUM_ASSIGNABLE,
               "APP_NUM_ASSIGNABLE must match APP_ASSIGNABLE_GPIOS");
_Static_assert(CFG_MAX_CONTACTS <= 32, "slot masks (pins_apply, schedule) are 32 bits");
_Static_assert(APP_DEFAULT_BUTTONS <= CFG_MAX_CONTACTS, "default wiring does not fit");

/* What pins_apply() made live. Written by the button task, read by the light
 * task; the spinlock keeps a copy from tearing. */
static cfg_pins_t s_live;
/* Published with s_live. The light task and the button reader use this,
 * which is the polarity the pins were actually configured for. */
static bool s_dial_3v3;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static const int k_dial_led[] = APP_PRESET_10_LED_GPIOS;
static const int k_dial_btn[] = APP_PRESET_10_BUTTON_GPIOS;
_Static_assert(sizeof(k_dial_led) / sizeof(k_dial_led[0]) == 10, "ten dial LEDs");
_Static_assert(sizeof(k_dial_btn) / sizeof(k_dial_btn[0]) == 10, "ten dial buttons");

void pins_defaults(cfg_pins_t *out)
{
    static const int8_t btn[APP_DEFAULT_BUTTONS] = APP_BUTTON_GPIOS;
    static const int8_t led[APP_DEFAULT_BUTTONS] = APP_CONTACT_LED_GPIOS;
    memset(out->button, -1, sizeof(out->button));
    memset(out->lamp, -1, sizeof(out->lamp));
    out->count = APP_DEFAULT_BUTTONS;
    memcpy(out->button, btn, sizeof(btn));
    memcpy(out->lamp, led, sizeof(led));
}

void pins_preset_case10(cfg_pins_t *out)
{
    static const int8_t btn[APP_PRESET_10_BUTTONS] = APP_PRESET_10_BUTTON_GPIOS;
    static const int8_t led[APP_PRESET_10_BUTTONS] = APP_PRESET_10_LED_GPIOS;
    memset(out->button, -1, sizeof(out->button));
    memset(out->lamp, -1, sizeof(out->lamp));
    out->count = APP_PRESET_10_BUTTONS;
    memcpy(out->button, btn, sizeof(btn));
    memcpy(out->lamp, led, sizeof(led));
}

bool pins_is_assignable(int gpio)
{
    for (int i = 0; i < APP_NUM_ASSIGNABLE; i++) {
        if (k_assignable[i] == gpio) {
            return true;
        }
    }
    return false;
}

int pins_assignable(int *out, int max)
{
    int n = max < APP_NUM_ASSIGNABLE ? max : APP_NUM_ASSIGNABLE;
    memcpy(out, k_assignable, sizeof(int) * (size_t)n);
    return n;
}

/* kind 1 = button, 2 = light. who_* is -1 until a pin is claimed. */
static const char *claim_pin(int gpio, int slot, int kind, int8_t *who_slot, int8_t *who_kind, char *err, size_t err_len)
{
    char why[160];
    if (pin_choice_block(gpio, why, sizeof(why))) {
        snprintf(err, err_len, "Button %d: %s", slot + 1, why);
        return err;
    }
    if (gpio < 0 || gpio > 48) {
        snprintf(err, err_len, "Button %d: GPIO %d does not exist on this board.", slot + 1, gpio);
        return err;
    }
    if (who_slot[gpio] >= 0) {
        const int other = who_slot[gpio];
        const char *was = who_kind[gpio] == 1 ? "button" : "the light for button";
        const char *now = kind == 1 ? "button" : "the light for button";
        snprintf(err, err_len, "GPIO %d is already %s %d, so it cannot also be %s %d.", gpio, was, other + 1, now, slot + 1);
        return err;
    }
    who_slot[gpio] = (int8_t)slot;
    who_kind[gpio] = (int8_t)kind;
    return NULL;
}

const char *pins_validate(const cfg_pins_t *p, char *err, size_t err_len)
{
    if (p->count < 1 || p->count > CFG_MAX_CONTACTS) {
        snprintf(err, err_len, "The phone needs 1 to %d buttons.", CFG_MAX_CONTACTS);
        return err;
    }
    int8_t who_slot[49];
    int8_t who_kind[49];
    memset(who_slot, -1, sizeof(who_slot));
    memset(who_kind, -1, sizeof(who_kind));
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        const int b = p->button[i], l = p->lamp[i];
        if (i >= p->count) {
            if (b != -1 || l != -1) {
                snprintf(err, err_len, "Bad pin list.");
                return err;
            }
            continue;
        }
        if (claim_pin(b, i, 1, who_slot, who_kind, err, err_len)) {
            return err;
        }
        if (l == -1) {
            continue;
        }
        if (claim_pin(l, i, 2, who_slot, who_kind, err, err_len)) {
            return err;
        }
    }
    return NULL;
}

static const char *used_by_button(const cfg_pins_t *pins, int gpio, char *err, size_t err_len, const char *job)
{
    for (int s = 0; s < pins->count && s < CFG_MAX_CONTACTS; s++) {
        if (pins->button[s] == gpio) {
            snprintf(err, err_len, "GPIO %d is already button %d, so it cannot be the %s.", gpio, s + 1, job);
            return err;
        }
        if (pins->lamp[s] == gpio) {
            snprintf(err, err_len, "GPIO %d is already the light for button %d, so it cannot be the %s.", gpio, s + 1, job);
            return err;
        }
    }
    return NULL;
}

const char *pins_layout_check(const cfg_pins_t *pins, int hook, int bclk, int ws, int dout, char *err, size_t err_len)
{
    if (pins_validate(pins, err, err_len)) {
        return err;
    }
    if (hook) {
        if (pin_choice_block(hook, err, err_len) || used_by_button(pins, hook, err, err_len, "hook switch")) {
            return err;
        }
    }
    if ((bclk || ws || dout) && !(bclk && ws && dout)) {
        snprintf(err, err_len, "The speaker needs all three pins (BCLK, LRC and DIN), or none.");
        return err;
    }
    if (!bclk) {
        return NULL;
    }
    const int spk[3] = {bclk, ws, dout};
    const char *job[3] = {"speaker BCLK", "speaker LRC", "speaker DIN"};
    for (int i = 0; i < 3; i++) {
        if (pin_choice_block(spk[i], err, err_len)) {
            return err;
        }
        if (hook && spk[i] == hook) {
            snprintf(err, err_len, "GPIO %d is the hook switch, so it cannot be the %s.", spk[i], job[i]);
            return err;
        }
        for (int j = 0; j < i; j++) {
            if (spk[j] == spk[i]) {
                snprintf(err, err_len, "GPIO %d is already the %s, so it cannot also be the %s.", spk[i], job[j], job[i]);
                return err;
            }
        }
        if (used_by_button(pins, spk[i], err, err_len, job[i])) {
            return err;
        }
    }
    return NULL;
}

static uint64_t button_mask(const cfg_pins_t *p)
{
    uint64_t m = 0;
    for (int i = 0; i < p->count && i < CFG_MAX_CONTACTS; i++) {
        if (p->button[i] >= 0) {
            m |= 1ULL << p->button[i];
        }
    }
    return m;
}

static uint64_t lamp_mask(const cfg_pins_t *p)
{
    uint64_t m = 0;
    for (int i = 0; i < p->count && i < CFG_MAX_CONTACTS; i++) {
        if (p->lamp[i] >= 0) {
            m |= 1ULL << p->lamp[i];
        }
    }
    return m;
}

static bool in_list(const int *list, int n, int gpio)
{
    for (int i = 0; i < n; i++) {
        if (list[i] == gpio) {
            return true;
        }
    }
    return false;
}

bool pins_is_dial_led(int gpio)
{
    return in_list(k_dial_led, (int)(sizeof(k_dial_led) / sizeof(k_dial_led[0])), gpio);
}

bool pins_is_dial_button(int gpio)
{
    return in_list(k_dial_btn, (int)(sizeof(k_dial_btn) / sizeof(k_dial_btn[0])), gpio);
}

static bool dial_3v3_live(void)
{
    portENTER_CRITICAL(&s_mux);
    const bool on = s_dial_3v3;
    portEXIT_CRITICAL(&s_mux);
    return on;
}

int pins_button_sense(int gpio)
{
    if (gpio < 0) {
        return 1;
    }
    int level = gpio_get_level(gpio) ? 1 : 0;
    if (dial_3v3_live() && pins_is_dial_button(gpio)) {
        level ^= 1;
    }
    return level;
}

void pins_write_lamp(int gpio, bool on)
{
    if (gpio < 0) {
        return;
    }
    const bool active_low = dial_3v3_live() && pins_is_dial_led(gpio);
    gpio_set_level(gpio, (on != active_low) ? 1 : 0);
}

/* 1 = dark for this pin under `rev` (dial common on 3.3 V). */
static int lamp_off_level(int gpio, bool rev)
{
    return (rev && pins_is_dial_led(gpio)) ? 1 : 0;
}

static uint64_t dial_led_mask(void)
{
    uint64_t m = 0;
    for (size_t i = 0; i < sizeof(k_dial_led) / sizeof(k_dial_led[0]); i++) {
        m |= 1ULL << k_dial_led[i];
    }
    return m;
}

static void config_io(uint64_t mask, gpio_mode_t mode, bool pullup, bool pulldown)
{
    if (!mask) {
        return;
    }
    const gpio_config_t cfg = {
        .pin_bit_mask = mask,
        .mode = mode,
        .pull_up_en = pullup ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = pulldown ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
}

static void latch_mask(uint64_t mask, int level)
{
    for (int g = 0; g < 64; g++) {
        if (mask & (1ULL << g)) {
            gpio_set_level(g, level);
        }
    }
}

static void release_pin(int g)
{
    gpio_reset_pin(g);
    gpio_set_direction(g, GPIO_MODE_DISABLE);
    gpio_pullup_dis(g);
    gpio_pulldown_dis(g);
}

uint32_t pins_apply(const cfg_pins_t *want, uint64_t keep)
{
    cfg_pins_t old;
    pins_applied(&old);
    const uint64_t old_b = button_mask(&old), old_l = lamp_mask(&old);
    const uint64_t new_b = button_mask(want), new_l = lamp_mask(want);
    const bool rev = config_dial_common_3v3();
    const bool was = dial_3v3_live();
    const bool flip = rev != was;
    const uint64_t dial_leds = dial_led_mask();

    /* Active-low LEDs light while the pin is low. Park those outputs high
     * before anything else, including a soft restart that left them driven. */
    if (rev) {
        latch_mask(dial_leds & ~new_b & ~keep, 1);
    }

    /* Publish "no lights" first, so the light task stops driving pins that
     * are about to change role; the new set goes live at the end. */
    cfg_pins_t none = *want;
    memset(none.lamp, -1, sizeof(none.lamp));
    portENTER_CRITICAL(&s_mux);
    s_live = none;
    portEXIT_CRITICAL(&s_mux);

    /* Pins that are no longer a button or light: disabled, no pulls. A light
     * goes dark first. A reversed dial LED stays driven high instead of
     * floating, which can glow with the pour on 3.3 V. */
    const uint64_t released = (old_b | old_l) & ~(new_b | new_l) & ~keep;
    for (int g = 0; g < 64; g++) {
        if ((released & (1ULL << g)) == 0) {
            continue;
        }
        if (rev && (dial_leds & (1ULL << g))) {
            gpio_set_level(g, 1);
            continue;
        }
        if (old_l & (1ULL << g)) {
            gpio_set_level(g, lamp_off_level(g, was));
        }
        release_pin(g);
    }
    /* A polarity change has to retune pulls and idle levels on pins that
     * were already configured. Any other save still touches only new pins. */
    const uint64_t cfg_b = flip ? new_b : (new_b & ~old_b);
    const uint64_t cfg_l = flip ? new_l : (new_l & ~old_l);
    uint64_t btn_down = 0;
    if (rev) {
        for (int g = 0; g < 64; g++) {
            if ((cfg_b & (1ULL << g)) && pins_is_dial_button(g)) {
                btn_down |= 1ULL << g;
            }
        }
    }
    config_io(cfg_b & ~btn_down, GPIO_MODE_INPUT, true, false);
    config_io(btn_down, GPIO_MODE_INPUT, false, true);

    uint64_t lamp_high = 0, lamp_low = 0;
    for (int g = 0; g < 64; g++) {
        if ((cfg_l & (1ULL << g)) == 0) {
            continue;
        }
        if (lamp_off_level(g, rev)) {
            lamp_high |= 1ULL << g;
        } else {
            lamp_low |= 1ULL << g;
        }
    }
    /* Latch the dark level, then enable the output, then latch again so the
     * pin never sits in the "on" level while the driver turns on. */
    latch_mask(lamp_high, 1);
    latch_mask(lamp_low, 0);
    config_io(cfg_l, GPIO_MODE_OUTPUT, false, false);
    latch_mask(lamp_high, 1);
    latch_mask(lamp_low, 0);

    /* Dial LEDs that are not a button, a light, or a kept pin still idle
     * high while the common is on 3.3 V. Turning the option off releases
     * those pins. */
    if (rev) {
        const uint64_t force = dial_leds & ~new_b & ~new_l & ~keep;
        latch_mask(force, 1);
        config_io(force, GPIO_MODE_OUTPUT, false, false);
        latch_mask(force, 1);
    } else if (was) {
        const uint64_t drop = dial_leds & ~new_b & ~new_l & ~keep;
        for (int g = 0; g < 64; g++) {
            if (drop & (1ULL << g)) {
                gpio_set_level(g, 0);
                release_pin(g);
            }
        }
    }

    uint32_t changed = 0;
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        const int ob = i < old.count ? old.button[i] : -1;
        const int nb = i < want->count ? want->button[i] : -1;
        if (ob != nb) {
            changed |= 1u << i;
        }
    }
    portENTER_CRITICAL(&s_mux);
    s_dial_3v3 = rev;
    s_live = *want;
    portEXIT_CRITICAL(&s_mux);
    if (flip) {
        ESP_LOGI(TAG, "dial common %s",
                 rev ? "3.3 V: dial LEDs active-low, dial buttons pull-down" : "GND");
    }

    for (int i = 0; i < want->count; i++) {
        if (want->lamp[i] >= 0) {
            ESP_LOGI(TAG, "button %d on GPIO %d, light on GPIO %d", i + 1, want->button[i], want->lamp[i]);
        } else {
            ESP_LOGI(TAG, "button %d on GPIO %d, no light", i + 1, want->button[i]);
        }
    }
    return changed;
}

void pins_applied(cfg_pins_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_live;
    portEXIT_CRITICAL(&s_mux);
}
