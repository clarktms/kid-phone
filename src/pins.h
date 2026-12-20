/*
 * Button and light pins, picked by the parent on the setup page.
 *
 * Which GPIO is button i and which one (if any) is its light is runtime
 * config (cfg_pins_t, NVS "pins"); with nothing saved the phone uses the
 * 0.4.x wiring (APP_BUTTON_GPIOS / APP_CONTACT_LED_GPIOS). Only the pins in
 * APP_ASSIGNABLE_GPIOS (app_config.h, with the reasons) can be picked.
 *
 * The button task owns the GPIO setup: it calls pins_apply() once at start and
 * again whenever the saved pins or the dial-common option change, so a Save
 * on the page takes effect within a fraction of a second, no restart. The
 * contact light task drives whatever pins_applied() says is live.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "config_store.h"

/* The 0.4.x wiring: buttons 4-7, lights 15-18. */
void pins_defaults(cfg_pins_t *out);

/* True if a parent may assign this GPIO (APP_ASSIGNABLE_GPIOS). */
bool pins_is_assignable(int gpio);

/* The assignable GPIOs in page order. Returns the count. */
int pins_assignable(int *out, int max);

/* Check a pin set: 1..CFG_MAX_CONTACTS buttons, every button and light pin
 * assignable, no pin used twice, unused slots cleared. Returns NULL if fine,
 * else a message for the parent (written to err). */
const char *pins_validate(const cfg_pins_t *p, char *err, size_t err_len);

/* pins_validate, then the hook and the MAX98357A speaker (BCLK, LRC, DIN).
 * Speaker pins are all set or all zero. A pin used twice, or one that does
 * not exist or is unsafe, is named in err. NULL if the layout is fine. */
const char *pins_layout_check(const cfg_pins_t *pins, int hook, int bclk, int ws, int dout, char *err, size_t err_len);

/* The 10-button case (APP_PRESET_10_*): 10 buttons and 10 lights. Hook and
 * ringer pins are not part of cfg_pins_t; the caller saves those too. */
void pins_preset_case10(cfg_pins_t *out);

/* Configure the GPIOs for this pin set: buttons as inputs with pull-up,
 * lights as outputs (off), pins no longer used back to disabled with no
 * pulls (so a light that moved goes dark). `keep` is a bitmask of GPIOs
 * that must not be reset (the hook switch and the ringer, which another
 * task owns). Returns a mask of the slots whose button pin changed (bit i
 * = slot i), so the caller can restart their debounce. Call from one task
 * only (the button task).
 *
 * When "dial common on 3.3 V" is saved, the ten dial LED GPIOs idle high
 * and light when driven low, and the ten dial button GPIOs use the internal
 * pull-down. Every other pin, including the hook, stays as above. */
uint32_t pins_apply(const cfg_pins_t *want, uint64_t keep);

/* The pin set pins_apply() made live (count 0 before the first apply). */
void pins_applied(cfg_pins_t *out);

/* True for the ten case-dial LED GPIOs (10, 11, 12, 13, 14, 38-42) and the
 * ten dial button GPIOs (4, 5, 6, 7, 15, 16, 17, 18, 8, 9). */
bool pins_is_dial_led(int gpio);
bool pins_is_dial_button(int gpio);

/* Button level after the dial-common option: 0 = pressed, 1 = released.
 * Dial buttons read the other way when that option is on. The hook and
 * every other GPIO are the raw pin (low = pressed). */
int pins_button_sense(int gpio);

/* Drive one contact light. `on` is "lit". A dial LED is active-low only
 * while the dial-common option is on. */
void pins_write_lamp(int gpio, bool on);
