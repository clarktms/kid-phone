#include "ringer.h"

#include <math.h>
#include <stdatomic.h>
#include <string.h>

#include "driver/gpio.h"

#include "driver/i2s_std.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "app_config.h"
#include "config_store.h"
#include "sip.h"

static const char *TAG = "ringer";

#define RING_RATE 16000
#define RING_MS   20
#define RING_FRAMES ((RING_RATE * RING_MS) / 1000)

static SemaphoreHandle_t s_lock;
static i2s_chan_handle_t s_tx;
static uint32_t s_applied_gen;
static _Atomic int s_configured;
static uint32_t s_phase440;
static uint32_t s_phase480;

static void close_i2s(void)
{
    if (!s_tx) {
        return;
    }
    i2s_channel_disable(s_tx);
    i2s_del_channel(s_tx);
    s_tx = NULL;
    atomic_store(&s_configured, 0);
}

/* Caller holds s_lock. */
static void apply_cfg(void)
{
    close_i2s();
    uint8_t bclk = 0, ws = 0, dout = 0;
    config_get_ringer(&bclk, &ws, &dout);
    s_applied_gen = config_generation();
    if (!bclk || !ws || !dout) {
        return;
    }
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.dma_desc_num = 4;
    chan.dma_frame_num = RING_FRAMES;
    if (i2s_new_channel(&chan, &s_tx, NULL) != ESP_OK) {
        ESP_LOGE(TAG, "I2S channel failed");
        s_tx = NULL;
        return;
    }
    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RING_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = (gpio_num_t)bclk,
            .ws = (gpio_num_t)ws,
            .dout = (gpio_num_t)dout,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {0},
        },
    };
    if (i2s_channel_init_std_mode(s_tx, &std) != ESP_OK || i2s_channel_enable(s_tx) != ESP_OK) {
        ESP_LOGE(TAG, "I2S start failed (BCLK %u LRC %u DIN %u)", bclk, ws, dout);
        close_i2s();
        return;
    }
    atomic_store(&s_configured, 1);
    s_phase440 = s_phase480 = 0;
    ESP_LOGI(TAG, "ringer on BCLK GPIO %u, LRC GPIO %u, DIN GPIO %u", bclk, ws, dout);
}

static int16_t ring_sample(uint32_t ms_in_cycle)
{
    /* US ring cadence: 2 s on, 4 s off. 5 ms ramps so the speaker does not click. */
    const uint32_t on_ms = 2000;
    const uint32_t ramp = 5;
    float env = 0.f;
    if (ms_in_cycle < on_ms) {
        env = 1.f;
        if (ms_in_cycle < ramp) {
            env = (float)ms_in_cycle / (float)ramp;
        } else if (ms_in_cycle > on_ms - ramp) {
            env = (float)(on_ms - ms_in_cycle) / (float)ramp;
        }
    }
    const float two_pi = 6.2831853f;
    float s440 = sinf(two_pi * (float)s_phase440 / (float)RING_RATE);
    float s480 = sinf(two_pi * (float)s_phase480 / (float)RING_RATE);
    s_phase440 = (s_phase440 + 440) % RING_RATE;
    s_phase480 = (s_phase480 + 480) % RING_RATE;
    float v = env * 0.12f * (s440 + s480);
    if (v > 1.f) {
        v = 1.f;
    } else if (v < -1.f) {
        v = -1.f;
    }
    return (int16_t)(v * 32767.f);
}

static void ringer_task(void *arg)
{
    (void)arg;
    uint32_t ms = 0;
    while (1) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (config_generation() != s_applied_gen) {
            apply_cfg();
        }
        const bool ring = s_tx && sip_call_state() == CALL_INCOMING;
        if (ring) {
            int16_t buf[RING_FRAMES * 2];
            for (int i = 0; i < RING_FRAMES; i++) {
                int16_t s = ring_sample(ms % 6000);
                buf[2 * i] = s;
                buf[2 * i + 1] = s;
                ms++;
            }
            size_t wrote = 0;
            i2s_channel_write(s_tx, buf, sizeof(buf), &wrote, RING_MS + 20);
        } else {
            ms = 0;
            s_phase440 = s_phase480 = 0;
        }
        xSemaphoreGive(s_lock);
        vTaskDelay(pdMS_TO_TICKS(ring ? 5 : 50));
    }
}

void ringer_release(void)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    close_i2s();
    s_applied_gen = 0; /* the task opens the pins again if they are still set */
    xSemaphoreGive(s_lock);
}

bool ringer_is_configured(void)
{
    return atomic_load(&s_configured) != 0;
}

void ringer_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(ringer_task, "ringer", 6144, NULL, 3, NULL, 0);
    ESP_LOGI(TAG, "ringer task started");
}
