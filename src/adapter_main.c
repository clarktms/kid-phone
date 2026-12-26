/*
 * VoIP adapter: a plain phone on the AG1171, instead of the kid-phone
 * buttons and USB handset. Shared SIP, contacts, setup page and OTA.
 */
#include <stdatomic.h>

#include "esp_log.h"
#include "app_config.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "adapter_audio.h"
#include "adapter_line.h"
#include "boot_diag.h"
#include "config_store.h"
#include "health.h"
#include "hook.h"
#include "log_buf.h"
#include "modes.h"
#include "prompts.h"
#include "ring_store.h"
#include "schedule.h"
#include "secret.h"
#include "setup_server.h"
#include "sip.h"
#include "twilio_provision.h"
#include "status_led.h"
#include "wifi.h"

static const char *TAG = "adapter";

static _Atomic int s_hook_exempt;

bool app_emergency_last(int *slot, int64_t *ago_ms)
{
    (void)slot;
    (void)ago_ms;
    return false;
}

app_mode_t app_mode_get(void)
{
    return MODE_D_SILENCE;
}

const char *app_mode_name(app_mode_t m)
{
    (void)m;
    return "adapter";
}

const char *app_mode_short(app_mode_t m)
{
    (void)m;
    return "adapter";
}

const char *app_mode_label(app_mode_t m)
{
    return app_mode_short(m);
}

int hook_state(void)
{
    /* The line hook is the SLIC SHK pin, not the kid-phone handset switch. */
    return -1;
}

void app_hook_exempt_this_call(void)
{
    atomic_store(&s_hook_exempt, 1);
}

bool app_manual_dial_active(void)
{
    return false;
}

void app_factory_reset(const char *source)
{
    ESP_LOGW(TAG, "FACTORY RESET (%s)", source);
    sip_call_hangup();
    config_factory_reset();
    if (ring_store_erase_all() != ESP_OK) {
        ESP_LOGW(TAG, "no ringtone partition on this board");
    }
    esp_wifi_restore();
    vTaskDelay(pdMS_TO_TICKS(300));
    health_restart("factory");
}

void app_main(void)
{
    boot_diag_prepare();
    log_buf_install();
    ESP_LOGI(TAG, "voip adapter %s", APP_VERSION);
    ESP_LOGI(TAG, "XIAO ESP32S3, ES8311, AG1171. Log is USB CDC because GPIO43/44 are I2S.");
    config_store_init();
    twilio_provision_init();
    health_init();
    prompt_set_lang((prompt_lang_t)config_lang());
    wifi_start();
    secret_start();
    setup_server_start();
    status_led_start();
    schedule_start();
    sip_start();
    adapter_audio_start();
    adapter_line_start();
}
