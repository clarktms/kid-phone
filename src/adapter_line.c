#include "adapter_line.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "adapter_audio.h"
#include "approve_call.h"
#include "call_allow.h"
#include "config_store.h"
#include "rtp.h"
#include "schedule.h"
#include "sip.h"
#include "wifi.h"

static const char *TAG = "slic";

/* AG1171. RM and F/R are inputs to the SLIC. SHK is the hook switch, high
 * when the phone is off-hook. PD is left unconnected. */
#define PIN_RM  GPIO_NUM_7
#define PIN_FR  GPIO_NUM_8
#define PIN_SHK GPIO_NUM_9
#define PIN_LED GPIO_NUM_21

#define POLL_MS 5
#define RING_ON_MS 2000
#define RING_OFF_MS 4000
#define RING_HZ_MS 20 /* 25 Hz forward/reverse while RM is high */

static bool s_missed;
static adapt_tone_t s_fail = ADAPT_TONE_SILENCE;
static int64_t s_fail_until;

static void note_fail(adapt_tone_t tone)
{
    s_fail = tone;
    s_fail_until = esp_timer_get_time() + 4000000;
}

static void outputs_idle(void)
{
    gpio_set_level(PIN_RM, 0);
    gpio_set_level(PIN_FR, 0);
}

/* 2 s on, 4 s off is 33 percent, the longest RM may stay high. F/R toggles
 * only during the on window. */
static void ring_tick(int ms_in_cycle, bool off_hook)
{
    if (off_hook || sip_call_state() != CALL_INCOMING) {
        outputs_idle();
        return;
    }
    if (ms_in_cycle < RING_ON_MS) {
        gpio_set_level(PIN_RM, 1);
        gpio_set_level(PIN_FR, ((ms_in_cycle / RING_HZ_MS) % 2) == 0);
    } else {
        outputs_idle();
    }
}

static void push_digit(char *digits, int *n, int *since, char ch)
{
    if (ch == '*') {
        *n = 0;
        digits[0] = '\0';
        return;
    }
    if (ch < '0' || ch > '9' || *n >= 18) {
        return;
    }
    digits[(*n)++] = ch;
    digits[*n] = '\0';
    *since = 0;
}

static void place(char *digits, int *n)
{
    char buf[20];
    strlcpy(buf, digits, sizeof(buf));
    *n = 0;
    digits[0] = '\0';
    s_missed = false;
    if (!buf[0]) {
        return;
    }
    if (!wifi_is_connected() || !config_is_provisioned()) {
        ESP_LOGW(TAG, "not ready to dial");
        note_fail(ADAPT_TONE_REORDER);
        return;
    }
    if (strlen(buf) == 1) {
        const int d = buf[0] - '0';
        const int idx = d == 0 ? 9 : d - 1;
        cfg_contact_t c;
        if (!config_get_contact(idx, &c)) {
            ESP_LOGI(TAG, "speed dial %c is empty", buf[0]);
            note_fail(ADAPT_TONE_REORDER);
            return;
        }
        const bool call_911 = config_allow_911() && call_is_911(c.number);
        if (!call_911 && !config_is_grownup()) {
            if (schedule_bedtime_active()) {
                note_fail(ADAPT_TONE_REORDER);
                return;
            }
            sched_state_t st;
            schedule_eval(&c.sched, &st);
            if (!st.available) {
                note_fail(ADAPT_TONE_REORDER);
                return;
            }
        }
        ESP_LOGI(TAG, "speed dial %c -> button %d", buf[0], idx + 1);
        sip_call_contact(idx);
        return;
    }
    char num[20];
    if (call_is_911(buf)) {
        strlcpy(num, "911", sizeof(num));
    } else if (strlen(buf) == 10) {
        snprintf(num, sizeof(num), "+1%s", buf);
    } else if (strlen(buf) == 11 && buf[0] == '1') {
        snprintf(num, sizeof(num), "+%s", buf);
    } else {
        ESP_LOGI(TAG, "dial %s is not a 10-digit number, 911, or a one-digit shortcut", buf);
        note_fail(ADAPT_TONE_REORDER);
        return;
    }
    if (!config_call_out_ok(num)) {
        ESP_LOGI(TAG, "dial not allowed");
        note_fail(ADAPT_TONE_REORDER);
        return;
    }
    /* Kid mode keeps bedtime for a dialled number, including an approved extra.
     * 911, when turned on, still goes through. */
    if (!config_is_grownup() && !(config_allow_911() && call_is_911(num)) && schedule_bedtime_active()) {
        ESP_LOGI(TAG, "dial during bedtime");
        note_fail(ADAPT_TONE_REORDER);
        return;
    }
    if (config_add_by_prompt() && !config_call_listed(num) && !call_is_911(num)) {
        ESP_LOGI(TAG, "dial ...%s needs approval", num + strlen(num) - 4);
        if (!approve_call_begin(num)) {
            note_fail(ADAPT_TONE_REORDER);
        }
        return;
    }
    ESP_LOGI(TAG, "dial ...%s", num + strlen(num) - 4);
    sip_call_target(num);
}

static void line_task(void *arg)
{
    (void)arg;
    int last_raw = 0, same_ms = 0, stable = 0;
    int onhook_ms = 0, pulses = 0, since_pulse = 0;
    bool session = false;
    char digits[20] = "";
    int ndigits = 0, since_digit = 0;
    /* The first DTMF digit after off-hook, while that tone can still be a hold.
     * dtmf_used stays set for the rest of the off-hook, so a later key does not. */
    char first_dtmf = 0;
    bool dtmf_used = false;
    int ring_ms = 0;
    call_state_t prev = CALL_IDLE;
    uint32_t seen_seq = sip_result_seq();
    while (1) {
        const int raw = gpio_get_level(PIN_SHK);
        if (raw == last_raw) {
            if (same_ms < 20) {
                same_ms += POLL_MS;
            }
        } else {
            last_raw = raw;
            same_ms = 0;
        }
        if (same_ms == 20 && raw != stable) {
            if (raw) {
                const call_state_t st = sip_call_state();
                if (session && onhook_ms >= 20 && onhook_ms <= 120 && st == CALL_IDLE) {
                    pulses++;
                    since_pulse = 0;
                } else if (session && onhook_ms >= 200 && onhook_ms <= 800 &&
                           (st == CALL_IN_CALL || st == CALL_RINGING || st == CALL_CALLING)) {
                    ESP_LOGI(TAG, "hook flash (%d ms), not a hangup and not a pulse", onhook_ms);
                } else if (st == CALL_INCOMING) {
                    ESP_LOGI(TAG, "off-hook, answering");
                    s_missed = false;
                    sip_call_answer();
                    session = true;
                } else {
                    session = true;
                    ndigits = 0;
                    digits[0] = '\0';
                    pulses = 0;
                    first_dtmf = 0;
                    dtmf_used = false;
                }
                onhook_ms = 0;
            }
            stable = raw;
        }
        if (!stable) {
            onhook_ms += POLL_MS;
        }
        if (!stable && onhook_ms >= 1000) {
            if (approve_call_busy()) {
                ESP_LOGI(TAG, "on-hook during the approval prompt");
                approve_call_cancel();
            } else if (session && sip_call_state() != CALL_IDLE) {
                ESP_LOGI(TAG, "on-hook, hanging up");
                sip_call_hangup();
            }
            if (session) {
                s_missed = false;
            }
            session = false;
            ndigits = 0;
            digits[0] = '\0';
            pulses = 0;
            first_dtmf = 0;
            dtmf_used = false;
        }

        if (stable && pulses && since_pulse >= 300) {
            const int n = pulses;
            pulses = 0;
            char digit = 0;
            if (n == 10) {
                digit = '0';
            } else if (n >= 1 && n <= 9) {
                digit = (char)('0' + n);
            }
            if (digit && approve_call_pending()) {
                approve_call_digit(digit);
            } else if (digit) {
                push_digit(digits, &ndigits, &since_digit, digit);
            }
        }
        if (pulses) {
            since_pulse += POLL_MS;
        }

        char ch;
        while (adapter_audio_take_digit(&ch)) {
            if (!stable || pulses) {
                continue;
            }
            /* Only the first DTMF key of this off-hook can be a hold. A later
             * key, '*', or '#' leaves the pause-or-'#' path to finish the number. */
            const bool arm = !dtmf_used && ndigits == 0 && ch >= '0' && ch <= '9' &&
                             sip_call_state() == CALL_IDLE;
            dtmf_used = true;
            if (!arm) {
                first_dtmf = 0;
            }
            if (approve_call_pending()) {
                approve_call_digit(ch);
                continue;
            }
            if (ch == '#') {
                place(digits, &ndigits);
            } else {
                push_digit(digits, &ndigits, &since_digit, ch);
                if (arm && ndigits == 1 && digits[0] == ch) {
                    first_dtmf = ch;
                }
            }
        }
        if (first_dtmf && stable && !pulses && ndigits == 1 && digits[0] == first_dtmf &&
            sip_call_state() == CALL_IDLE && adapter_audio_held_digit() == first_dtmf) {
            ESP_LOGI(TAG, "held %c for %d ms, speed dial", first_dtmf, DTMF_HOLD_MS);
            first_dtmf = 0;
            place(digits, &ndigits);
        } else if (first_dtmf && adapter_audio_digit_down() != first_dtmf) {
            first_dtmf = 0;
        }
        approve_call_poll();
        if (stable && ndigits && since_digit >= 5000 && sip_call_state() == CALL_IDLE && !approve_call_busy()) {
            place(digits, &ndigits);
        }
        if (stable && ndigits) {
            since_digit += POLL_MS;
        }

        const call_state_t st = sip_call_state();
        if (prev == CALL_INCOMING && st == CALL_IDLE) {
            s_missed = true;
            ESP_LOGI(TAG, "missed call, stutter dial tone until the phone is used");
        }
        if (st == CALL_IN_CALL) {
            s_missed = false;
        }
        const uint32_t seq = sip_result_seq();
        if (st == CALL_IDLE && prev != CALL_IDLE && prev != CALL_INCOMING && seq != seen_seq) {
            sip_result_t result;
            sip_last_result(&result);
            seen_seq = seq;
            if (result.failed) {
                note_fail(strcmp(result.kind, "busy") == 0 ? ADAPT_TONE_BUSY : ADAPT_TONE_REORDER);
            }
        } else if (seq != seen_seq) {
            seen_seq = seq;
        }
        prev = st;

        ring_tick(ring_ms, stable);
        if (st == CALL_INCOMING && !stable) {
            ring_ms = (ring_ms + POLL_MS) % (RING_ON_MS + RING_OFF_MS);
        } else {
            ring_ms = 0;
        }

        if (st == CALL_IN_CALL || (st != CALL_IDLE && rtp_media_received())) {
            adapter_audio_set_tone(ADAPT_TONE_SILENCE);
        } else if (st == CALL_CALLING || st == CALL_RINGING) {
            adapter_audio_set_tone(ADAPT_TONE_RINGBACK);
        } else if (!stable || st == CALL_INCOMING) {
            adapter_audio_set_tone(ADAPT_TONE_SILENCE);
        } else if (approve_call_busy() || adapter_audio_prompt_playing()) {
            adapter_audio_set_tone(ADAPT_TONE_SILENCE);
        } else if (s_fail_until > esp_timer_get_time() && ndigits == 0) {
            adapter_audio_set_tone(s_fail);
        } else if (s_missed && ndigits == 0) {
            adapter_audio_set_tone(ADAPT_TONE_STUTTER);
        } else {
            adapter_audio_set_tone(ADAPT_TONE_DIAL);
        }

        const int64_t ms = esp_timer_get_time() / 1000;
        const bool blink = s_missed && ((ms / 200) % 2 == 0);
        gpio_set_level(PIN_LED, blink ? 0 : 1);

        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

void adapter_line_start(void)
{
    const gpio_config_t out = {
        .pin_bit_mask = (1ULL << PIN_RM) | (1ULL << PIN_FR) | (1ULL << PIN_LED),
        .mode = GPIO_MODE_OUTPUT,
    };
    const gpio_config_t in = {
        .pin_bit_mask = 1ULL << PIN_SHK,
        .mode = GPIO_MODE_INPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
    };
    gpio_config(&out);
    gpio_config(&in);
    outputs_idle();
    gpio_set_level(PIN_LED, 1);
    ESP_LOGI(TAG, "SLIC RM GPIO%d F/R GPIO%d SHK GPIO%d (PD open). LED GPIO%d active low", PIN_RM, PIN_FR, PIN_SHK,
             PIN_LED);
    if (xTaskCreatePinnedToCore(line_task, "slic", 8192, NULL, 4, NULL, 0) != pdPASS) {
        ESP_LOGE(TAG, "line task failed");
    }
}
