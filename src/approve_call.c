#include "approve_call.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "config_store.h"
#include "prompts.h"
#include "sip.h"
#include "twilio_provision.h"

#if APP_HW_ADAPTER
#include "adapter_audio.h"
#endif

static const char *TAG = "approve";

static char s_num[20];
static bool s_pending;
static bool s_heard_end;
static int64_t s_end_ms;
static bool s_placing;
static bool s_add;
static bool s_sync_started;
static int64_t s_sync_until;

static void place_now(void)
{
    if (!s_pending && !s_placing) {
        return;
    }
    char num[20];
    strlcpy(num, s_num, sizeof(num));
    s_pending = false;
    s_placing = false;
    s_heard_end = false;
    s_add = false;
    s_sync_started = false;
    s_num[0] = '\0';
    if (!num[0]) {
        return;
    }
    ESP_LOGI(TAG, "calling %s", num);
    sip_call_target(num);
}

static void finish(bool add)
{
    if (!s_pending || s_placing) {
        return;
    }
#if APP_HW_ADAPTER
    adapter_audio_stop_prompt();
#endif
    if (!add) {
        ESP_LOGI(TAG, "calling without adding");
        place_now();
        return;
    }
    const esp_err_t err = config_extra_add("", s_num);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "could not add the number (%s), calling anyway", esp_err_to_name(err));
        place_now();
        return;
    }
    ESP_LOGI(TAG, "added the number, updating Twilio before the call");
    s_placing = true;
    s_add = true;
    s_sync_started = false;
    s_sync_until = esp_timer_get_time() + 15000000;
}

bool approve_call_begin(const char *number)
{
    if (s_pending || !number || !number[0] || sip_call_state() != CALL_IDLE) {
        return false;
    }
    strlcpy(s_num, number, sizeof(s_num));
    s_pending = true;
    s_heard_end = false;
    s_add = false;
    s_end_ms = 0;
    ESP_LOGI(TAG, "asking before calling %s", s_num);
#if APP_HW_ADAPTER
    adapter_audio_play_approve();
#else
    prompt_play(PROMPT_APPROVE);
#endif
    return true;
}

void approve_call_digit(char digit)
{
    if (!s_pending) {
        return;
    }
    if (digit == '1') {
        finish(true);
    } else if (digit == '2') {
        finish(false);
    }
}

void approve_call_cancel(void)
{
    if (!s_pending) {
        return;
    }
    ESP_LOGI(TAG, "prompt cancelled, no call");
    s_pending = false;
    s_placing = false;
    s_heard_end = false;
    s_add = false;
    s_sync_started = false;
    s_num[0] = '\0';
#if APP_HW_ADAPTER
    adapter_audio_stop_prompt();
#else
    prompt_cancel();
#endif
}

void approve_call_poll(void)
{
    if (s_placing) {
        if (!s_sync_started) {
            s_sync_started = true;
            if (config_has_twilio_key() && config_is_provisioned() && !twilio_provision_running()) {
                cfg_contact_t *ct = calloc(CFG_MAX_CONTACTS, sizeof(*ct));
                app_cfg_t *c = malloc(sizeof(*c));
                if (ct && c) {
                    config_get(c);
                    memcpy(ct, c->contacts, sizeof(c->contacts));
                    config_wipe(c);
                    if (!twilio_provision_start_with_key(ct)) {
                        char why[200];
                        twilio_provision_last_error(why, sizeof(why));
                        ESP_LOGW(TAG, "Twilio list update did not start%s%s", why[0] ? ": " : "", why);
                        free(ct);
                        free(c);
                        place_now();
                        return;
                    }
                }
                free(ct);
                free(c);
            } else {
                ESP_LOGW(TAG, "Twilio was not updated");
                place_now();
                return;
            }
        }
        if (!twilio_provision_running() || esp_timer_get_time() >= s_sync_until) {
            place_now();
        }
        return;
    }
    if (!s_pending) {
        return;
    }
    bool playing;
#if APP_HW_ADAPTER
    playing = adapter_audio_prompt_playing();
#else
    playing = prompt_active();
#endif
    if (playing) {
        return;
    }
    const int64_t now = esp_timer_get_time() / 1000;
    if (!s_heard_end) {
        s_heard_end = true;
        s_end_ms = now;
        return;
    }
    if (now - s_end_ms >= 5000) {
        finish(false);
    }
}

bool approve_call_pending(void)
{
    return s_pending;
}

bool approve_call_busy(void)
{
    return s_pending || s_placing;
}

const char *approve_call_number(void)
{
    return s_pending ? s_num : "";
}
