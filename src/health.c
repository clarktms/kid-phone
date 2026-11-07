#include "health.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"
#include "config_store.h"
#include "sip.h"
#include "wifi.h"

static const char *TAG = "health";

static char s_code[16] = "poweron";
static char s_text[96] = "Power was turned on";
static int64_t s_offline_ms;
static bool s_confirmed;

static void remember(const char *code, const char *text)
{
    snprintf(s_code, sizeof(s_code), "%s", code);
    snprintf(s_text, sizeof(s_text), "%s", text);
}

static void remember_reset_reason(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON:
        remember("poweron", "Power was turned on");
        break;
    case ESP_RST_SW:
        remember("software", "The phone restarted itself");
        break;
    case ESP_RST_PANIC:
        remember("panic", "A software crash");
        break;
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
        remember("watchdog", "A task was stuck, so the watchdog restarted the phone");
        break;
    case ESP_RST_BROWNOUT:
        remember("brownout", "The power dipped");
        break;
    case ESP_RST_USB:
        remember("usb", "Restarted over USB");
        break;
    case ESP_RST_DEEPSLEEP:
        remember("sleep", "Woke from sleep");
        break;
    default:
        remember("unknown", "Restarted");
        break;
    }
}

static void apply_saved_why(const char *why)
{
    if (strcmp(why, "ota") == 0) {
        remember("ota", "Firmware update");
    } else if (strcmp(why, "offline") == 0) {
        remember("offline", "The phone was off Wi-Fi for 30 minutes");
    } else if (strcmp(why, "factory") == 0) {
        remember("factory", "Factory reset");
    }
}

const char *health_boot_text(void)
{
    return s_text;
}

const char *health_boot_code(void)
{
    return s_code;
}

void health_feed(void)
{
    esp_task_wdt_reset();
}

void health_restart(const char *why)
{
    config_set_boot_why(why ? why : "");
    ESP_LOGW(TAG, "restarting (%s)", why ? why : "");
    esp_restart();
    while (1) {
    }
}

/* The running image is pending until Wi-Fi has come up. Confirming it
 * cancels rollback. Doing it more than once is harmless. */
static void confirm_if_wifi_up(void)
{
    if (s_confirmed || !wifi_is_connected()) {
        return;
    }
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (!run || esp_ota_get_state_partition(run, &st) != ESP_OK || st != ESP_OTA_IMG_PENDING_VERIFY) {
        s_confirmed = true;
        return;
    }
    if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
        s_confirmed = true;
        ESP_LOGI(TAG, "firmware confirmed after Wi-Fi came up");
    }
}

void health_poll(void)
{
    confirm_if_wifi_up();
    const int64_t now = esp_timer_get_time() / 1000;
    /* A call in progress, or a phone that has never had Wi-Fi saved, does
     * not count toward the offline restart. */
    if (wifi_is_connected() || !config_has_wifi() || sip_call_state() != CALL_IDLE) {
        s_offline_ms = 0;
        return;
    }
    if (!s_offline_ms) {
        s_offline_ms = now;
        return;
    }
    if (now - s_offline_ms >= APP_OFFLINE_REBOOT_MS) {
        ESP_LOGW(TAG, "off Wi-Fi for 30 minutes with no call up, restarting");
        health_restart("offline");
    }
}

static void health_task(void *arg)
{
    (void)arg;
    while (1) {
        health_poll();
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void health_init(void)
{
    remember_reset_reason();
    char why[16];
    config_take_boot_why(why, sizeof(why));
    if (why[0]) {
        apply_saved_why(why);
    }
    ESP_LOGI(TAG, "last restart: %s (%s)", s_text, s_code);
    if (xTaskCreatePinnedToCore(health_task, "health", 4096, NULL, 2, NULL, 0) != pdPASS) {
        ESP_LOGE(TAG, "health task did not start");
    }
}

/* Subscribe the calling task. The watchdog itself is started at boot
 * (CONFIG_ESP_TASK_WDT_INIT). A second subscribe is ignored. */
void health_subscribe(void)
{
    const esp_err_t err = esp_task_wdt_add(NULL);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "watchdog subscribe failed: %s", esp_err_to_name(err));
    }
}
