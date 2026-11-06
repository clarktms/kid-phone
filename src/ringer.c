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
static int16_t s_sine[256];
static bool s_sine_ready;

static void ensure_sine(void)
{
    if (s_sine_ready) {
        return;
    }
    for (int i = 0; i < 256; i++) {
        s_sine[i] = (int16_t)(sinf((6.28318530718f * (float)i) / 256.f) * 32767.f);
    }
    s_sine_ready = true;
}

static int16_t sine_at(uint32_t phase)
{
    return s_sine[phase >> 24];
}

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

/* US ring cadence: 2 s on, 4 s off. 5 ms ramps so the speaker does not click.
 * The sine table is filled once; this runs on core 0 and does not call sinf. */
static int16_t ring_sample(uint32_t sample_in_cycle)
{
    const uint32_t cycle = RING_RATE * 6;
    const uint32_t on = RING_RATE * 2;
    const uint32_t ramp = RING_RATE * 5 / 1000;
    const uint32_t step440 = (uint32_t)(((uint64_t)440 << 32) / RING_RATE);
    const uint32_t step480 = (uint32_t)(((uint64_t)480 << 32) / RING_RATE);
    uint32_t t = sample_in_cycle % cycle;
    int32_t env = 0;
    if (t < on) {
        env = 1000;
        if (ramp > 0 && t < ramp) {
            env = (int32_t)(t * 1000 / ramp);
        } else if (ramp > 0 && t > on - ramp) {
            env = (int32_t)((on - t) * 1000 / ramp);
        }
    }
    int32_t v = (int32_t)sine_at(s_phase440) + (int32_t)sine_at(s_phase480);
    s_phase440 += step440;
    s_phase480 += step480;
    v = v * 12 / 100;
    v = v * env / 1000;
    if (v > 32767) {
        v = 32767;
    } else if (v < -32767) {
        v = -32767;
    }
    return (int16_t)v;
}

static void ringer_task(void *arg)
{
    (void)arg;
    ensure_sine();
    uint32_t sample = 0;
    bool was_ringing = false;
    int16_t buf[RING_FRAMES * 2];
    while (1) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (config_generation() != s_applied_gen) {
            apply_cfg();
        }
        i2s_chan_handle_t tx = s_tx;
        const bool ring = tx && sip_call_state() == CALL_INCOMING;
        xSemaphoreGive(s_lock);

        if (!tx) {
            sample = 0;
            was_ringing = false;
            s_phase440 = s_phase480 = 0;
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (!ring) {
            if (was_ringing) {
                sample = 0;
                s_phase440 = s_phase480 = 0;
            }
            was_ringing = false;
            memset(buf, 0, sizeof(buf));
        } else {
            was_ringing = true;
            for (int i = 0; i < RING_FRAMES; i++) {
                int16_t s = ring_sample(sample);
                buf[2 * i] = s;
                buf[2 * i + 1] = s;
                sample++;
            }
        }
        /* The lock is only held for the write. Silence while idle keeps the
         * clocks running so the amp does not hiss, and there is no extra
         * delay after a full buffer (that delay underran the DMA). */
        xSemaphoreTake(s_lock, portMAX_DELAY);
        size_t wrote = 0;
        if (s_tx == tx) {
            i2s_channel_write(s_tx, buf, sizeof(buf), &wrote, RING_MS + 20);
        }
        xSemaphoreGive(s_lock);
        if (wrote < sizeof(buf)) {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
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
    ensure_sine();
    s_lock = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(ringer_task, "ringer", 6144, NULL, 3, NULL, 0);
    ESP_LOGI(TAG, "ringer task started");
}
