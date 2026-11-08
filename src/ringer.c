#include "ringer.h"

#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "app_config.h"
#include "app_task.h"
#include "config_store.h"
#include "ring_store.h"
#include "ringtone.h"
#include "sip.h"

static const char *TAG = "ringer";

#define RING_MS     20
#define RING_FRAMES ((RING_RATE * RING_MS) / 1000)

static SemaphoreHandle_t s_lock;
static i2s_chan_handle_t s_tx;
static uint32_t s_applied_gen;
static _Atomic int s_configured;
static _Atomic int s_preview_tone;
static _Atomic uint32_t s_preview_until;
static ring_mp3_play_t *s_mp3;

static int read_slot(void *ctx, uint32_t offset, void *dst, uint32_t n)
{
    const int slot = (int)(intptr_t)ctx;
    return ring_store_read_bytes(slot, offset, dst, n) ? (int)n : -1;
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
    ESP_LOGI(TAG, "ringer on BCLK GPIO %u, LRC GPIO %u, DIN GPIO %u", bclk, ws, dout);
}

/* An empty upload falls back to the phone ringtone, then to classic. */
static int tone_playable(int tone, int *slot, uint32_t *samples)
{
    *slot = -1;
    *samples = 0;
    if (!ring_tone_is_custom(tone)) {
        return ring_tone_valid(tone) ? tone : RING_TONE_CLASSIC;
    }
    uint32_t n = 0;
    const int idx = ring_custom_index(tone);
    if (ring_store_get(idx, NULL, 0, &n) && n > 0) {
        *slot = idx;
        *samples = n;
        return tone;
    }
    const int global = config_ring_for_contact(-1);
    if (global != tone && !ring_tone_is_custom(global) && ring_tone_valid(global)) {
        return global;
    }
    if (global != tone && ring_tone_is_custom(global)) {
        n = 0;
        const int gidx = ring_custom_index(global);
        if (ring_store_get(gidx, NULL, 0, &n) && n > 0) {
            *slot = gidx;
            *samples = n;
            return global;
        }
    }
    return RING_TONE_CLASSIC;
}

static void render_block(int16_t *mono, int kind, int slot, uint32_t slot_n, uint32_t *pos, ring_gen_t *gen)
{
    if (kind == RING_KIND_MP3) {
        if (!s_mp3 || !ring_mp3_play_pull(s_mp3, mono, RING_FRAMES)) {
            memset(mono, 0, RING_FRAMES * sizeof(mono[0]));
        }
        return;
    }
    if (slot >= 0) {
        if (!ring_store_read(slot, *pos, mono, RING_FRAMES)) {
            memset(mono, 0, RING_FRAMES * sizeof(mono[0]));
        }
        *pos += RING_FRAMES;
        if (slot_n) {
            *pos %= slot_n;
        }
        return;
    }
    for (int i = 0; i < RING_FRAMES; i++) {
        mono[i] = ring_gen_sample(gen);
    }
}

static void fade_out(int16_t *mono)
{
    for (int i = 0; i < RING_FRAMES; i++) {
        mono[i] = (int16_t)((int32_t)mono[i] * (RING_FRAMES - i) / RING_FRAMES);
    }
}

static void ringer_task(void *arg)
{
    (void)arg;
    int16_t buf[RING_FRAMES * 2];
    int16_t mono[RING_FRAMES];
    ring_gen_t gen;
    int playing = -2;
    int slot = -1;
    int kind = 0;
    uint32_t slot_n = 0;
    uint32_t pos = 0;
    while (1) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (config_generation() != s_applied_gen) {
            apply_cfg();
        }
        i2s_chan_handle_t tx = s_tx;
        xSemaphoreGive(s_lock);

        if (!tx) {
            playing = -2;
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        const call_state_t st = sip_call_state();
        int tone = -1;
        if (st == CALL_INCOMING) {
            /* The matched button. Default on that button is the phone ringtone. */
            atomic_store(&s_preview_until, 0);
            tone = config_ring_for_contact(sip_call_contact_index());
        } else if (st == CALL_IDLE) {
            const uint32_t until = atomic_load(&s_preview_until);
            const uint32_t now = (uint32_t)xTaskGetTickCount();
            if (until && (int32_t)(until - now) > 0) {
                tone = atomic_load(&s_preview_tone);
            }
        }

        const int volume = config_ring_volume();
        /* One quiet ramp when the call is answered or the preview ends,
         * then silence. The ramp is this task only; answering does not wait. */
        const bool stopping = tone < 0 && playing != -2;
        if (tone < 0 && !stopping) {
            playing = -2;
            memset(buf, 0, sizeof(buf));
        } else {
            if (!stopping && tone != playing) {
                const int contact = sip_call_contact_index();
                int use_slot = -1;
                uint32_t use_n = 0;
                const int play = tone_playable(tone, &use_slot, &use_n);
                playing = tone;
                slot = use_slot;
                slot_n = use_n;
                pos = 0;
                kind = 0;
                if (slot >= 0) {
                    ring_slot_info_t info;
                    if (ring_store_info(slot, &info) && info.kind == RING_KIND_MP3 && s_mp3 &&
                        ring_mp3_play_start(s_mp3, read_slot, (void *)(intptr_t)slot, info.bytes, info.samples, info.rate)) {
                        kind = RING_KIND_MP3;
                    } else if (ring_store_info(slot, &info) && info.kind == RING_KIND_PCM) {
                        kind = RING_KIND_PCM;
                    } else {
                        slot = -1;
                        ring_gen_begin(&gen, RING_TONE_CLASSIC);
                    }
                } else {
                    ring_gen_begin(&gen, play);
                }
                if (st == CALL_INCOMING) {
                    ESP_LOGI(TAG, "ringtone %d for button %d", play, contact + 1);
                }
            }
            render_block(mono, kind, slot, slot_n, &pos, &gen);
            if (stopping) {
                fade_out(mono);
                playing = -2;
                slot = -1;
                kind = 0;
            }
            for (int i = 0; i < RING_FRAMES; i++) {
                const int16_t s = ring_apply_volume(mono[i], volume);
                buf[2 * i] = s;
                buf[2 * i + 1] = s;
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

int ringer_preview(int tone)
{
    if (!atomic_load(&s_configured)) {
        return -1;
    }
    if (sip_call_state() != CALL_IDLE) {
        return -2;
    }
    if (!ring_tone_valid(tone)) {
        return -3;
    }
    atomic_store(&s_preview_tone, tone);
    atomic_store(&s_preview_until, (uint32_t)xTaskGetTickCount() + pdMS_TO_TICKS(RING_PREVIEW_MS));
    return 0;
}

void ringer_preview_stop(void)
{
    atomic_store(&s_preview_until, 0);
}

void ringer_start(void)
{
    ring_store_init();
    s_mp3 = ring_mp3_play_new();
    s_lock = xSemaphoreCreateMutex();
    /* Decode runs here. minimp3's scratch is on the heap; the stack still
     * has to hold the decoder's call chain. Internal RAM: this task reads
     * the ringtone partition, and a PSRAM stack faults while the cache is off. */
    if (app_task_create(ringer_task, "ringer", 16384, NULL, 3, NULL, 0, APP_TASK_INTERNAL) != pdPASS) {
        ESP_LOGE(TAG, "ringer task failed (out of internal RAM)");
    }
    ESP_LOGI(TAG, "ringer task started");
}
