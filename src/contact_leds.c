#include "contact_leds.h"

#include <stdatomic.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"
#include "config_store.h"
#include "hwtest.h"
#include "modes.h"
#include "pins.h"
#include "schedule.h"
#include "secret.h"
#include "sip.h"
#include "wifi.h"

static const char *TAG = "leds";

/* One blink is 100 ms on and 100 ms off, starting on. */
static _Atomic int64_t s_confirm_until_us;
static _Atomic int s_confirm_n;

void contact_leds_confirm(int blinks)
{
    if (blinks < 1) {
        blinks = 1;
    }
    if (blinks > 4) {
        blinks = 4;
    }
    const int64_t us = esp_timer_get_time();
    atomic_store(&s_confirm_n, blinks);
    atomic_store(&s_confirm_until_us, us + (int64_t)blinks * 200000);
}

static void leds_task(void *arg)
{
    (void)arg;
    while (1) {
        const int64_t us = esp_timer_get_time();
        const int64_t ms = us / 1000;
        cfg_pins_t pins;
        pins_applied(&pins);
        /* The test page owns the lamps until the browser goes away. */
        if (hwtest_drive_lamps(&pins, ms)) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        const int64_t confirm_until = atomic_load(&s_confirm_until_us);
        if (us < confirm_until) {
            const int n = atomic_load(&s_confirm_n);
            const int64_t start = confirm_until - (int64_t)n * 200000;
            const bool on = ((us - start) / 100000) % 2 == 0;
            for (int i = 0; i < pins.count && i < CFG_MAX_CONTACTS; i++) {
                if (pins.lamp[i] >= 0) {
                    pins_write_lamp(pins.lamp[i], on);
                }
            }
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        const bool blink_on = (ms / APP_CONTACT_LED_BLINK_MS) % 2 == 0;
        const int calling = sip_call_contact_index();
        /* No WiFi or not set up: the phone cannot call anyone, so every light
         * is off (a press then says why). */
        const bool can_call = wifi_is_connected() && config_is_provisioned();
        /* Bedtime: every light off, whatever each contact's own hours say.
         * A call already going keeps blinking (it is not cut off). */
        const bool asleep = schedule_bedtime_active();
        /* A secret being recorded blinks its button's light. */
        const int recording = secret_slot();
        /* No call and no recording: show the connection. No Wi-Fi is a
         * quick blink of every light. Wi-Fi without a Twilio sign-in is a
         * slow blink. Signed in, the light for each person who can be called
         * stays on, handset up or down. Every write goes through
         * pins_write_lamp, so the 3.3 V dial common and the original wiring
         * show the same pattern. */
        const bool dialing = app_manual_dial_active();
        const bool busy = calling >= 0 || recording >= 0;
        const bool wifi_up = wifi_is_connected();
        const bool signed_in = wifi_up && config_is_provisioned() && sip_reg_state() == SIP_REG_OK;
        bool status_on = false;
        if (!busy && !signed_in) {
            const int period = wifi_up ? 1000 : 200;
            status_on = (ms / period) % 2 == 0;
        }
        /* The pins the button task made live (pins.h); a contact with no
         * light is skipped, it calls all the same. */
        for (int i = 0; i < pins.count && i < CFG_MAX_CONTACTS; i++) {
            if (pins.lamp[i] < 0) {
                continue;
            }
            bool on;
            if (dialing) {
                on = true; /* keypad lights stay on while a number is typed */
            } else if (!busy && !signed_in) {
                on = status_on;
            } else if (i == calling || i == recording) {
                on = blink_on;
            } else if (config_slot_secret(i, NULL, 0) == CFG_SECRET_DEDICATED) {
                /* A secret button: on whenever a press would record. */
                on = secret_slot_ready(i, asleep);
            } else {
                cfg_contact_t c;
                const bool has = config_get_contact(i, &c);
                on = can_call && !asleep && has && schedule_available(i);
            }
            pins_write_lamp(pins.lamp[i], on);
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

/* The pins themselves are set up by pins_apply() (app_main, then the button
 * task on every change). */
void contact_leds_start(void)
{
    xTaskCreatePinnedToCore(leds_task, "contact_leds", 3072, NULL, 1, NULL, 0);
    ESP_LOGI(TAG, "contact lights task started");
}
