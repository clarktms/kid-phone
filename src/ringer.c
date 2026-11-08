#include "ringer.h"

#include <math.h>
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
/* Direct speaker check: 2 seconds of 1 kHz at half scale. The ringtone
 * generator and the volume slider are not in this path. */
#define RING_TEST_MS  2000
#define RING_TEST_HZ  1000
#define RING_TEST_AMP 16000

static SemaphoreHandle_t s_lock;
static i2s_chan_handle_t s_tx;
static uint32_t s_applied_gen;
/* config_generation() is 0 until a setting is saved this boot, and
 * s_applied_gen starts at 0 too. The task has to open I2S on that first
 * match; otherwise a reboot leaves the amplifier closed and Preview
 * returns before it ever writes a sample. */
static bool s_need_apply = true;
static _Atomic int s_configured;
static _Atomic int s_task_up;
static _Atomic int s_preview_tone;
static _Atomic uint32_t s_preview_until;
static _Atomic uint32_t s_test_until;
static ring_mp3_play_t *s_mp3;

static int read_slot(void *ctx, uint32_t offset, void *dst, uint32_t n)
{
    const int slot = (int)(intptr_t)ctx;
    return ring_store_read_bytes(slot, offset, dst, n) ? (int)n : -1;
}

static uint8_t s_open_bclk, s_open_ws, s_open_dout;

static void close_i2s(void)
{
    s_open_bclk = s_open_ws = s_open_dout = 0;
    if (!s_tx) {
        return;
    }
    i2s_channel_disable(s_tx);
    i2s_del_channel(s_tx);
    s_tx = NULL;
    atomic_store(&s_configured, 0);
}

/* One 1 kHz sample. Half scale, so a volume of 0 cannot hide a working amp. */
static int16_t test_1k(uint32_t *phase)
{
    static int16_t sine[256];
    static int ready;
    if (!ready) {
        for (int i = 0; i < 256; i++) {
            sine[i] = (int16_t)(sinf((6.28318530718f * (float)i) / 256.f) * (float)RING_TEST_AMP);
        }
        ready = 1;
    }
    const int16_t s = sine[*phase >> 24];
    *phase += (uint32_t)(((uint64_t)RING_TEST_HZ << 32) / RING_RATE);
    return s;
}

/* Caller holds s_lock. */
static void apply_cfg(void)
{
    uint8_t bclk = 0, ws = 0, dout = 0;
    config_get_ringer(&bclk, &ws, &dout);
    s_applied_gen = config_generation();
    s_need_apply = false;
    /* A hook-only save bumps the generation too. The clocks stay up when
     * the three pins did not change, so Preview is not cut off mid-tone. */
    if (s_tx && bclk && bclk == s_open_bclk && ws == s_open_ws && dout == s_open_dout) {
        return;
    }
    close_i2s();
    if (!bclk || !ws || !dout) {
        ESP_LOGI(TAG, "ringer off");
        return;
    }
    ESP_LOGI(TAG, "ringer on BCLK GPIO %u, LRC GPIO %u, DIN GPIO %u (Philips, 16-bit in 32-bit slots)", bclk, ws,
             dout);
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.dma_desc_num = 4;
    chan.dma_frame_num = RING_FRAMES;
    const esp_err_t ch = i2s_new_channel(&chan, &s_tx, NULL);
    if (ch != ESP_OK) {
        ESP_LOGE(TAG, "ringer I2S start %s", esp_err_to_name(ch));
        close_i2s();
        return;
    }
    /* Philips, one BCLK delay, WS low on the left channel. The sample is
     * 16-bit, left-aligned in a 32-bit slot (64 BCLK per frame). A 16-bit
     * slot clocks the MAX98357A but the bits it reads stay zero, so the
     * speaker is silent while I2S reports success. LRC is the WS pin. SD
     * left open plays the left slot; both slots carry the same sample. */
    i2s_std_slot_config_t slot = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    slot.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    slot.ws_width = 32;
    slot.bit_shift = true;
    slot.left_align = true;
    slot.ws_pol = false;
    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RING_RATE),
        .slot_cfg = slot,
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = (gpio_num_t)bclk,
            .ws = (gpio_num_t)ws,
            .dout = (gpio_num_t)dout,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {0},
        },
    };
    const esp_err_t init = i2s_channel_init_std_mode(s_tx, &std);
    if (init != ESP_OK) {
        ESP_LOGE(TAG, "ringer I2S start %s", esp_err_to_name(init));
        close_i2s();
        return;
    }
    const esp_err_t en = i2s_channel_enable(s_tx);
    if (en != ESP_OK) {
        ESP_LOGE(TAG, "ringer I2S start %s", esp_err_to_name(en));
        close_i2s();
        return;
    }
    s_open_bclk = bclk;
    s_open_ws = ws;
    s_open_dout = dout;
    atomic_store(&s_configured, 1);
    ESP_LOGI(TAG, "ringer I2S start %s", esp_err_to_name(en));
}

/* Open the amplifier if the task has not yet. Caller does not hold s_lock. */
static bool open_for_play(void)
{
    if (!s_lock || !atomic_load(&s_task_up)) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_tx) {
        apply_cfg();
    }
    const bool ok = s_tx != NULL;
    xSemaphoreGive(s_lock);
    return ok;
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
    uint32_t test_phase = 0;
    /* 0 idle, 1 preview or inbound ring, 2 the 1 kHz test. */
    int session = 0;
    uint32_t samples = 0;
    bool write_logged = false;
    while (1) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_need_apply || config_generation() != s_applied_gen) {
            apply_cfg();
        }
        i2s_chan_handle_t tx = s_tx;
        xSemaphoreGive(s_lock);

        if (!tx) {
            if (session == 1) {
                ESP_LOGI(TAG, "preview stop, %u samples", (unsigned)samples);
            } else if (session == 2) {
                ESP_LOGI(TAG, "test ringer stop, %u samples", (unsigned)samples);
            }
            session = 0;
            samples = 0;
            playing = -2;
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        const call_state_t st = sip_call_state();
        int tone = -1;
        bool testing = false;
        const uint32_t now = (uint32_t)xTaskGetTickCount();
        if (st == CALL_INCOMING) {
            /* The matched button. Default on that button is the phone ringtone. */
            atomic_store(&s_preview_until, 0);
            atomic_store(&s_test_until, 0);
            tone = config_ring_for_contact(sip_call_contact_index());
        } else if (st == CALL_IDLE) {
            const uint32_t test_until = atomic_load(&s_test_until);
            if (test_until && (int32_t)(test_until - now) > 0) {
                testing = true;
            } else {
                const uint32_t until = atomic_load(&s_preview_until);
                if (until && (int32_t)(until - now) > 0) {
                    tone = atomic_load(&s_preview_tone);
                }
            }
        }

        /* A finished test must not fade out through the ringtone generator. */
        if (!testing && playing == -3) {
            playing = -2;
        }

        const int volume = config_ring_volume();
        /* One quiet ramp when the call is answered or the preview ends,
         * then silence. The ramp is this task only; answering does not wait. */
        const bool stopping = !testing && tone < 0 && playing != -2;
        int sounded = tone;
        if (testing) {
            if (playing != -3) {
                playing = -3;
                test_phase = 0;
                slot = -1;
                kind = 0;
            }
            for (int i = 0; i < RING_FRAMES; i++) {
                mono[i] = test_1k(&test_phase);
                buf[2 * i] = mono[i];
                buf[2 * i + 1] = mono[i];
            }
        } else if (tone < 0 && !stopping) {
            playing = -2;
            memset(buf, 0, sizeof(buf));
        } else {
            if (!stopping && tone != playing) {
                const int contact = sip_call_contact_index();
                int use_slot = -1;
                uint32_t use_n = 0;
                const int play = tone_playable(tone, &use_slot, &use_n);
                sounded = play;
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

        /* 1 preview, 2 test tone, 3 inbound ring. A fade stays in the
         * session that started it, so the end of a ring is not a preview. */
        int heard = 0;
        if (testing) {
            heard = 2;
        } else if (tone >= 0) {
            heard = st == CALL_INCOMING ? 3 : 1;
        } else if (stopping) {
            heard = session;
        }
        if (heard != session) {
            if (session == 1) {
                ESP_LOGI(TAG, "preview stop, %u samples", (unsigned)samples);
            } else if (session == 2) {
                ESP_LOGI(TAG, "test ringer stop, %u samples", (unsigned)samples);
            } else if (session == 3) {
                ESP_LOGI(TAG, "ringtone stop, %u samples", (unsigned)samples);
            }
            session = heard;
            samples = 0;
            write_logged = false;
            if (session == 2) {
                ESP_LOGI(TAG, "test ringer playing 1 kHz for 2 s");
            } else if (session == 1) {
                ESP_LOGI(TAG, "preview playing %s (%d), volume %d", ring_tone_name(sounded), sounded, volume);
            }
        }

        /* The lock is only held for the write. Silence while idle keeps the
         * clocks running so the amp does not hiss, and there is no extra
         * delay after a full buffer (that delay underran the DMA). */
        xSemaphoreTake(s_lock, portMAX_DELAY);
        size_t wrote = 0;
        esp_err_t werr = ESP_OK;
        if (s_tx == tx) {
            werr = i2s_channel_write(s_tx, buf, sizeof(buf), &wrote, RING_MS + 20);
        } else {
            werr = ESP_ERR_INVALID_STATE;
        }
        xSemaphoreGive(s_lock);
        if (session) {
            if (!write_logged) {
                const char *what = session == 2 ? "test ringer" : (session == 3 ? "ringtone" : "preview");
                ESP_LOGI(TAG, "%s I2S write %s, %u bytes", what, esp_err_to_name(werr), (unsigned)wrote);
                write_logged = true;
            }
            samples += (uint32_t)(wrote / 4);
        }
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
    /* The task opens the pins again. Leaving the generation at 0 would
     * match a fresh boot and skip that open. */
    s_need_apply = true;
    xSemaphoreGive(s_lock);
}

bool ringer_is_configured(void)
{
    return atomic_load(&s_configured) != 0;
}

int ringer_preview(int tone)
{
    if (sip_call_state() != CALL_IDLE) {
        return -2;
    }
    if (!ring_tone_valid(tone)) {
        return -3;
    }
    if (!open_for_play()) {
        return -1;
    }
    atomic_store(&s_preview_tone, tone);
    atomic_store(&s_preview_until, (uint32_t)xTaskGetTickCount() + pdMS_TO_TICKS(RING_PREVIEW_MS));
    return 0;
}

void ringer_preview_stop(void)
{
    atomic_store(&s_preview_until, 0);
    atomic_store(&s_test_until, 0);
}

int ringer_test(void)
{
    if (sip_call_state() != CALL_IDLE) {
        return -2;
    }
    if (!open_for_play()) {
        return -1;
    }
    atomic_store(&s_test_until, (uint32_t)xTaskGetTickCount() + pdMS_TO_TICKS(RING_TEST_MS));
    return 0;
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
        return;
    }
    atomic_store(&s_task_up, 1);
    ESP_LOGI(TAG, "ringer task started");
}
