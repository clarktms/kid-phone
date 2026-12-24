#include "ringer.h"

#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "soc/gpio_sig_map.h"

#include "app_config.h"
#include "app_task.h"
#include "config_store.h"
#include "resampler.h"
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
/* The button task asks the ringer task to drop I2S. The ringer task is the
 * one that writes, so it is the one that closes the channel. */
static _Atomic int s_release_req;
static _Atomic int s_released;
static bool s_dump_pending;
static uint8_t s_dump_bclk, s_dump_ws, s_dump_dout;
static _Atomic int s_preview_tone;
static _Atomic uint32_t s_preview_until;
static _Atomic uint32_t s_test_until;
static _Atomic int s_earpiece;
static ring_mp3_play_t *s_mp3;

/* 16 kHz mono for the earpiece monitor. The ringer task pushes, the audio
 * task pops. About 128 ms, in PSRAM so it does not take internal RAM. */
#define MON_CAP 2048
static EXT_RAM_BSS_ATTR int16_t s_mon[MON_CAP];
static size_t s_mon_r, s_mon_n;
static portMUX_TYPE s_mon_mux = portMUX_INITIALIZER_UNLOCKED;

static void mon_clear(void)
{
    portENTER_CRITICAL(&s_mon_mux);
    s_mon_r = 0;
    s_mon_n = 0;
    portEXIT_CRITICAL(&s_mon_mux);
}

static void mon_push(const int16_t *mono, int n)
{
    if (!atomic_load(&s_earpiece)) {
        return;
    }
    portENTER_CRITICAL(&s_mon_mux);
    for (int i = 0; i < n; i++) {
        if (s_mon_n == MON_CAP) {
            s_mon_r = (s_mon_r + 1) % MON_CAP;
            s_mon_n--;
        }
        s_mon[(s_mon_r + s_mon_n) % MON_CAP] = mono[i];
        s_mon_n++;
    }
    portEXIT_CRITICAL(&s_mon_mux);
}

void ringer_earpiece_set(bool on)
{
    atomic_store(&s_earpiece, on ? 1 : 0);
    if (!on) {
        mon_clear();
    }
}

bool ringer_earpiece(void)
{
    return atomic_load(&s_earpiece) != 0;
}

/* 8 kHz far-end audio for speakerphone. About 80 ms. The audio task
 * pushes, this task pulls. */
#define SPK_CAP 640
static int16_t s_spk_q[SPK_CAP];
static size_t s_spk_r, s_spk_n;
static portMUX_TYPE s_spk_mux = portMUX_INITIALIZER_UNLOCKED;
static _Atomic int s_speaker;
static resampler_t s_up;
static bool s_up_ok;
static ring_hpf_t s_sp_hpf;

static void speaker_queue_clear(void)
{
    portENTER_CRITICAL(&s_spk_mux);
    s_spk_r = 0;
    s_spk_n = 0;
    portEXIT_CRITICAL(&s_spk_mux);
    if (s_up_ok) {
        resampler_reset(&s_up);
    }
    ring_hpf_reset(&s_sp_hpf);
}

bool speaker_on(void)
{
    return atomic_load(&s_speaker) != 0 && sip_call_state() == CALL_IN_CALL && atomic_load(&s_configured) != 0;
}

bool speaker_toggle(void)
{
    if (sip_call_state() != CALL_IN_CALL) {
        return false;
    }
    if (!atomic_load(&s_configured)) {
        ESP_LOGW(TAG, "speakerphone stays on the handset (no ringer)");
        return false;
    }
    const bool on = atomic_load(&s_speaker) == 0;
    speaker_queue_clear();
    atomic_store(&s_speaker, on ? 1 : 0);
    ESP_LOGI(TAG, "speakerphone %s", on ? "on (ringer, earpiece muted)" : "off (handset)");
    return true;
}

void speaker_rx_push(const int16_t *pcm, size_t n)
{
    if (!pcm || !n || !speaker_on()) {
        return;
    }
    portENTER_CRITICAL(&s_spk_mux);
    for (size_t i = 0; i < n; i++) {
        if (s_spk_n == SPK_CAP) {
            s_spk_r = (s_spk_r + 1) % SPK_CAP;
            s_spk_n--;
        }
        s_spk_q[(s_spk_r + s_spk_n) % SPK_CAP] = pcm[i];
        s_spk_n++;
    }
    portEXIT_CRITICAL(&s_spk_mux);
}

static size_t speaker_rx_take(int16_t *dst, size_t n)
{
    size_t got = 0;
    portENTER_CRITICAL(&s_spk_mux);
    while (got < n && s_spk_n) {
        dst[got++] = s_spk_q[s_spk_r];
        s_spk_r = (s_spk_r + 1) % SPK_CAP;
        s_spk_n--;
    }
    portEXIT_CRITICAL(&s_spk_mux);
    return got;
}

/* 8 kHz far end -> 16 kHz, then the 3V3 ringer cap: unity gain, the 250 Hz
 * high-pass, and the low-power limiter (peaks held near 10000). */
static void fill_speaker(int16_t *stereo)
{
    static int16_t in[RING_FRAMES / 2];
    static int16_t up[RING_FRAMES];
    const size_t got = speaker_rx_take(in, RING_FRAMES / 2);
    size_t nup = 0;
    if (got && s_up_ok) {
        nup = resampler_interp_process(&s_up, in, got, up);
    } else {
        for (size_t i = 0; i < got && nup + 1 < RING_FRAMES; i++) {
            up[nup++] = in[i];
            up[nup++] = in[i];
        }
    }
    if (nup > RING_FRAMES) {
        nup = RING_FRAMES;
    }
    for (int i = 0; i < RING_FRAMES; i++) {
        int16_t s = 0;
        if ((size_t)i < nup) {
            s = ring_apply_gain(up[i], RING_VOL_DEFAULT);
            s = ring_hpf(&s_sp_hpf, s);
            s = ring_limit_sample(s, true);
        }
        stereo[2 * i] = s;
        stereo[2 * i + 1] = s;
    }
}

bool ringer_monitor_pop(int16_t *sample)
{
    bool ok = false;
    portENTER_CRITICAL(&s_mon_mux);
    if (s_mon_n) {
        *sample = s_mon[s_mon_r];
        s_mon_r = (s_mon_r + 1) % MON_CAP;
        s_mon_n--;
        ok = true;
    }
    portEXIT_CRITICAL(&s_mon_mux);
    return ok;
}

/* Philips I2S on I2S0: BCLK signal 22, WS signal 24, data out signal 25.
 * MCLK is signal 23 and is not connected to a GPIO. */
static void log_one_pin(const char *name, int gpio, uint32_t expect)
{
    gpio_io_config_t c = {0};
    if (gpio_get_io_config((gpio_num_t)gpio, &c) != ESP_OK) {
        ESP_LOGW(TAG, "%s GPIO %d: unreadable", name, gpio);
        return;
    }
    ESP_LOGI(TAG,
             "%s GPIO %d: fun %u sig %u oe %d periph %d pu %d pd %d (I2S signal %u)",
             name, gpio, (unsigned)c.fun_sel, (unsigned)c.sig_out, (int)c.oe,
             (int)c.oe_ctrl_by_periph, (int)c.pu, (int)c.pd, (unsigned)expect);
    if (c.sig_out != expect || !c.oe) {
        ESP_LOGW(TAG, "%s GPIO %d is not driven by I2S (sig %u, oe %d)", name, gpio,
                 (unsigned)c.sig_out, (int)c.oe);
    }
}

static void log_io(uint8_t bclk, uint8_t ws, uint8_t dout)
{
    /* MAX98357A: Philips, WS low = left, 8–96 kHz, no MCLK. 16-bit data
     * accepts BCLK at 32 x fs (16-bit slots) or 64 x fs (32-bit slots). */
    ESP_LOGI(TAG,
             "ringer clock %u Hz, Philips, WS low = left, 16-bit in 32-bit slots, BCLK %u Hz (64 x fs), MCLK not on a pin",
             (unsigned)RING_RATE, (unsigned)RING_RATE * 64);
    log_one_pin("BCLK", bclk, I2S0O_BCK_OUT_IDX);
    log_one_pin("LRC", ws, I2S0O_WS_OUT_IDX);
    log_one_pin("DIN", dout, I2S0O_SD_OUT_IDX);
    cfg_pins_t pins;
    config_get_pins(&pins);
    for (int i = 0; i < pins.count && i < CFG_MAX_CONTACTS; i++) {
        const int b = pins.button[i];
        const int l = pins.lamp[i];
        if (b == bclk || b == ws || b == dout || l == bclk || l == ws || l == dout) {
            ESP_LOGW(TAG, "ringer pin also used by button %d (button GPIO %d, light GPIO %d)", i + 1, b, l);
        }
    }
    gpio_dump_io_configuration(stdout, (1ULL << bclk) | (1ULL << ws) | (1ULL << dout));
}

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
    close_i2s();
    uint8_t bclk = 0, ws = 0, dout = 0;
    config_get_ringer(&bclk, &ws, &dout);
    s_applied_gen = config_generation();
    s_need_apply = false;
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
    atomic_store(&s_configured, 1);
    ESP_LOGI(TAG, "ringer I2S start %s", esp_err_to_name(en));
    /* Dump the pins after the lock is released. The dump writes the console,
     * and the button task must not sit behind that on the watchdog. */
    s_dump_bclk = bclk;
    s_dump_ws = ws;
    s_dump_dout = dout;
    s_dump_pending = true;
}

static void dump_pins_if_pending(void)
{
    if (!s_dump_pending) {
        return;
    }
    s_dump_pending = false;
    log_io(s_dump_bclk, s_dump_ws, s_dump_dout);
}

/* Caller holds s_lock. */
static void honor_release_locked(void)
{
    if (!atomic_load(&s_release_req)) {
        return;
    }
    close_i2s();
    s_need_apply = true;
    s_dump_pending = false;
    atomic_store(&s_release_req, 0);
    atomic_store(&s_released, 1);
}

/* Open the amplifier if the task has not yet. Caller does not hold s_lock. */
static bool open_for_play(void)
{
    if (!s_lock || !atomic_load(&s_task_up)) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    honor_release_locked();
    if (!s_tx) {
        apply_cfg();
    }
    const bool ok = s_tx != NULL;
    xSemaphoreGive(s_lock);
    dump_pins_if_pending();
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

/* Volume, then the low-power high-pass, then the fade-in, then the limiter.
 * The peak before the limiter is what a loud file wanted to do. */
static int16_t shape_sample(int16_t s, int steps, bool low, ring_hpf_t *hpf, uint32_t fade_i, uint32_t fade_n,
                            int *pre_peak)
{
    s = ring_apply_gain(s, steps);
    if (low) {
        s = ring_hpf(hpf, s);
    }
    s = ring_fade_in(s, fade_i, fade_n);
    int v = s;
    if (v < 0) {
        v = -v;
    }
    if (pre_peak && v > *pre_peak) {
        *pre_peak = v;
    }
    return ring_limit_sample(s, low);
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
    /* 0 idle, 1 preview, 2 the 1 kHz test, 3 inbound ring. */
    int session = 0;
    uint32_t samples = 0;
    uint32_t bytes = 0;
    int peak_sec = 0;
    int peak_all = 0;
    int64_t t0 = 0;
    int64_t next_log = 0;
    bool write_logged = false;
    uint32_t fade_i = 0;
    ring_hpf_t hpf;
    int logged_steps = -2;
    int logged_low = -1;
    ring_hpf_reset(&hpf);
    while (1) {
        /* Read the generation before the ringer lock. A save holds the
         * config lock while it writes flash; waiting for that lock must
         * not also hold the lock the button task needs. */
        const uint32_t cfg_gen = config_generation();
        xSemaphoreTake(s_lock, portMAX_DELAY);
        honor_release_locked();
        if (s_need_apply || cfg_gen != s_applied_gen) {
            apply_cfg();
        }
        i2s_chan_handle_t tx = s_tx;
        xSemaphoreGive(s_lock);
        dump_pins_if_pending();

        /* No amplifier and the earpiece monitor is off: nothing to play. */
        if (!tx && !atomic_load(&s_earpiece)) {
            if (session) {
                const unsigned ms = t0 ? (unsigned)((esp_timer_get_time() - t0) / 1000) : 0;
                const char *what = session == 2 ? "test ringer" : (session == 3 ? "ringtone" : "preview");
                ESP_LOGI(TAG, "%s stop, %u samples, %u bytes, %u ms, peak %d", what, (unsigned)samples,
                         (unsigned)bytes, ms, peak_all);
            }
            session = 0;
            samples = 0;
            bytes = 0;
            playing = -2;
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        const call_state_t st = sip_call_state();
        if (st != CALL_IN_CALL && atomic_load(&s_speaker)) {
            atomic_store(&s_speaker, 0);
            speaker_queue_clear();
            ESP_LOGI(TAG, "speakerphone off (call ended)");
        }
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
        const bool low = config_ring_low_power();
        const int steps = ring_volume_steps(volume, low);
        const uint32_t fade_n = ((low ? RING_FADE_MS_LP : RING_FADE_MS) * (uint32_t)RING_RATE) / 1000u;
        /* One quiet ramp when the call is answered or the preview ends,
         * then silence. The ramp is this task only; answering does not wait. */
        const bool stopping = !testing && tone < 0 && playing != -2;
        int sounded = tone;
        int pre_peak = 0;
        if (testing) {
            if (playing != -3) {
                playing = -3;
                test_phase = 0;
                slot = -1;
                kind = 0;
                fade_i = 0;
                ring_hpf_reset(&hpf);
            }
            for (int i = 0; i < RING_FRAMES; i++) {
                mono[i] = test_1k(&test_phase);
                int16_t s = mono[i];
                if (low) {
                    s = shape_sample(s, RING_VOL_DEFAULT, true, &hpf, fade_i, fade_n, &pre_peak);
                    if (fade_i < fade_n) {
                        fade_i++;
                    }
                }
                buf[2 * i] = s;
                buf[2 * i + 1] = s;
            }
        } else if (tone < 0 && !stopping) {
            playing = -2;
            if (speaker_on()) {
                fill_speaker(buf);
            } else {
                memset(buf, 0, sizeof(buf));
            }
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
                fade_i = 0;
                ring_hpf_reset(&hpf);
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
                    ESP_LOGI(TAG, "ringtone %d for button %d, volume %d, gain %d/%d%s", play, contact + 1, volume,
                             steps, RING_VOL_DEFAULT, low ? ", low-power" : "");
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
                const int16_t s = shape_sample(mono[i], steps, low, &hpf, fade_i, fade_n, &pre_peak);
                if (fade_i < fade_n) {
                    fade_i++;
                }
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
            if (session) {
                const unsigned ms = t0 ? (unsigned)((esp_timer_get_time() - t0) / 1000) : 0;
                const char *what = session == 2 ? "test ringer" : (session == 3 ? "ringtone" : "preview");
                ESP_LOGI(TAG, "%s stop, %u samples, %u bytes, %u ms, peak %d", what, (unsigned)samples,
                         (unsigned)bytes, ms, peak_all);
            }
            session = heard;
            samples = 0;
            bytes = 0;
            peak_sec = 0;
            peak_all = 0;
            t0 = session ? esp_timer_get_time() : 0;
            next_log = t0 ? t0 + 1000000 : 0;
            write_logged = false;
            logged_steps = -2;
            logged_low = -1;
            if (session == 2) {
                if (low) {
                    ESP_LOGI(TAG, "test ringer playing 1 kHz for 2 s, volume ignored, low-power, limit %d",
                             RING_LIMIT_CEIL_LP);
                } else {
                    ESP_LOGI(TAG, "test ringer playing 1 kHz for 2 s, volume ignored");
                }
            } else if (session == 1) {
                if (low) {
                    ESP_LOGI(TAG,
                             "preview playing %s (%d), volume %d, gain %d/%d, low-power, fade %d ms, limit %d",
                             ring_tone_name(sounded), sounded, volume, steps, RING_VOL_DEFAULT, RING_FADE_MS_LP,
                             RING_LIMIT_CEIL_LP);
                } else {
                    ESP_LOGI(TAG, "preview playing %s (%d), volume %d, gain %d/%d", ring_tone_name(sounded), sounded,
                             volume, steps, RING_VOL_DEFAULT);
                }
            }
            if (session == 1 || session == 3) {
                logged_steps = steps;
                logged_low = low ? 1 : 0;
            }
            if (session == 1 || session == 2) {
                uint8_t bclk = 0, ws = 0, dout = 0;
                config_get_ringer(&bclk, &ws, &dout);
                if (bclk && ws && dout) {
                    log_io(bclk, ws, dout);
                }
            }
        }

        if ((session == 1 || session == 3) && (steps != logged_steps || (low ? 1 : 0) != logged_low)) {
            ESP_LOGI(TAG, "ringer gain volume %d, scale %d/%d%s", volume, steps, RING_VOL_DEFAULT,
                     low ? ", low-power" : "");
            logged_steps = steps;
            logged_low = low ? 1 : 0;
        }

        if (session) {
            int16_t sent[RING_FRAMES];
            for (int i = 0; i < RING_FRAMES; i++) {
                const int16_t s = buf[2 * i];
                sent[i] = s;
                int v = s;
                if (v < 0) {
                    v = -v;
                }
                if (v > peak_sec) {
                    peak_sec = v;
                }
                if (v > peak_all) {
                    peak_all = v;
                }
            }
            mon_push(sent, RING_FRAMES);
            samples += RING_FRAMES;
        }

        /* Logged before the write. A brownout on this buffer still leaves
         * the peak and the gain in the serial log. */
        if (session && !write_logged) {
            const char *what = session == 2 ? "test ringer" : (session == 3 ? "ringtone" : "preview");
            if (session == 2 && !low) {
                ESP_LOGI(TAG, "test ringer first block peak %d, volume ignored", peak_sec);
            } else if (low) {
                ESP_LOGI(TAG, "%s first block peak %d (before limit %d), volume %d, gain %d/%d, low-power", what,
                         peak_sec, pre_peak, volume, session == 2 ? RING_VOL_DEFAULT : steps, RING_VOL_DEFAULT);
            } else {
                ESP_LOGI(TAG, "%s first block peak %d (before limit %d), volume %d, gain %d/%d", what, peak_sec,
                         pre_peak, volume, steps, RING_VOL_DEFAULT);
            }
        }

        /* The lock is only held for the write. Silence while idle keeps the
         * clocks running so the amp does not hiss, and there is no extra
         * delay after a full buffer (that delay underran the DMA). */
        size_t wrote = 0;
        esp_err_t werr = ESP_OK;
        if (tx) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            if (s_tx == tx) {
                werr = i2s_channel_write(s_tx, buf, sizeof(buf), &wrote, RING_MS + 20);
            } else {
                werr = ESP_ERR_INVALID_STATE;
            }
            xSemaphoreGive(s_lock);
        } else {
            vTaskDelay(pdMS_TO_TICKS(RING_MS));
        }
        if (session) {
            bytes += (uint32_t)wrote;
            if (!write_logged) {
                const char *what = session == 2 ? "test ringer" : (session == 3 ? "ringtone" : "preview");
                ESP_LOGI(TAG, "%s I2S write %s, %u bytes", what, esp_err_to_name(werr), (unsigned)wrote);
                write_logged = true;
            }
            const int64_t now_us = esp_timer_get_time();
            if (next_log && now_us >= next_log) {
                const char *what = session == 2 ? "test ringer" : (session == 3 ? "ringtone" : "preview");
                const unsigned sec = (unsigned)((now_us - t0) / 1000000);
                if (session == 2 && !low) {
                    ESP_LOGI(TAG, "%s %u s: %u samples, %u bytes, peak %d, volume ignored", what, sec,
                             (unsigned)samples, (unsigned)bytes, peak_sec);
                } else {
                    ESP_LOGI(TAG, "%s %u s: %u samples, %u bytes, peak %d, gain %d/%d%s", what, sec,
                             (unsigned)samples, (unsigned)bytes, peak_sec,
                             session == 2 ? RING_VOL_DEFAULT : steps, RING_VOL_DEFAULT, low ? ", low-power" : "");
                }
                peak_sec = 0;
                next_log += 1000000;
                if (next_log <= now_us) {
                    next_log = now_us + 1000000;
                }
            }
        }
        if (tx && wrote < sizeof(buf)) {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
}

void ringer_release(void)
{
    if (!s_lock || !atomic_load(&s_task_up)) {
        return;
    }
    /* Do not close I2S on this task. i2s_channel_disable waits forever for
     * a write to finish, and this caller is the button task, which has to
     * keep checking in with the task watchdog. The ringer task closes the
     * channel on its next pass, after the write it may be inside returns. */
    atomic_store(&s_released, 0);
    atomic_store(&s_release_req, 1);
    const TickType_t start = xTaskGetTickCount();
    while (!atomic_load(&s_released)) {
        if ((TickType_t)(xTaskGetTickCount() - start) >= pdMS_TO_TICKS(2000)) {
            ESP_LOGW(TAG, "ringer did not release the speaker pins in time");
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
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
    if (!open_for_play() && !atomic_load(&s_earpiece)) {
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
    if (!open_for_play() && !atomic_load(&s_earpiece)) {
        return -1;
    }
    atomic_store(&s_test_until, (uint32_t)xTaskGetTickCount() + pdMS_TO_TICKS(RING_TEST_MS));
    return 0;
}

void ringer_start(void)
{
    s_up_ok = resampler_interp_init(&s_up, 2, (float)RING_RATE, 3400.0f);
    if (!s_up_ok) {
        ESP_LOGW(TAG, "speakerphone resampler unavailable, using sample repeat");
    }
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
