#include "adapter_audio.h"

#include <math.h>
#include <string.h>

#include "driver/i2c.h"
#include "driver/i2s_std.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "g711.h"
#include "prompts.h"
#include "rtp.h"
#include "sip.h"

static const char *TAG = "aline";

#define RATE 8000
#define FRAME 160
#define ES_ADDR 0x18

/* MCLK GPIO1, BCLK GPIO2, WS GPIO4, DOUT (codec DI) GPIO43, DIN GPIO44.
 * I2C SDA GPIO5, SCL GPIO6. These are the XIAO pins Clark named. GPIO43/44
 * are also UART0, which is why this image logs over USB CDC. */
#define PIN_MCLK GPIO_NUM_1
#define PIN_BCLK GPIO_NUM_2
#define PIN_WS   GPIO_NUM_4
#define PIN_DOUT GPIO_NUM_43
#define PIN_DIN  GPIO_NUM_44
#define PIN_SDA  GPIO_NUM_5
#define PIN_SCL  GPIO_NUM_6

static i2s_chan_handle_t s_tx;
static i2s_chan_handle_t s_rx;
static QueueHandle_t s_digits;
static adapt_tone_t s_tone;
static bool s_codec;
static const uint8_t *s_prompt;
static size_t s_prompt_n;
static size_t s_prompt_at;
static bool s_prompt_on;

/* First hardware check: these gains and the 256*8 kHz clock table. The
 * NS4150B and the line level are not on the bench yet. */
static void es_write(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    esp_err_t err = i2c_master_write_to_device(I2C_NUM_0, ES_ADDR, buf, sizeof(buf), pdMS_TO_TICKS(50));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ES8311 reg 0x%02x: %s", reg, esp_err_to_name(err));
        s_codec = false;
    }
}

static void es8311_init(void)
{
    const i2c_config_t cfg = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = PIN_SDA,
        .scl_io_num = PIN_SCL,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = 100000,
    };
    if (i2c_param_config(I2C_NUM_0, &cfg) != ESP_OK ||
        i2c_driver_install(I2C_NUM_0, I2C_MODE_MASTER, 0, 0, 0) != ESP_OK) {
        ESP_LOGW(TAG, "I2C for the ES8311 did not start");
        return;
    }
    s_codec = true;
    /* Slave, I2S 16-bit, MCLK = 256 * 8 kHz. Register values follow the
     * usual ES8311 slave bring-up. Confirm on the module before trusting gain. */
    static const uint8_t seq[][2] = {
        {0x00, 0x1F}, {0x00, 0x00}, {0x00, 0x80}, {0x01, 0x3F}, {0x02, 0x00},
        {0x03, 0x10}, {0x16, 0x24}, {0x04, 0x10}, {0x05, 0x00}, {0x06, 0x03},
        {0x07, 0x00}, {0x08, 0xFF}, {0x09, 0x0C}, {0x0A, 0x0C}, {0x0B, 0x00},
        {0x0C, 0x00}, {0x10, 0x1F}, {0x11, 0x7F}, {0x00, 0x80}, {0x0D, 0x01},
        {0x01, 0x3F}, {0x14, 0x1A}, {0x12, 0x00}, {0x13, 0x10}, {0x0E, 0x02},
        {0x0F, 0x44}, {0x15, 0x00}, {0x1B, 0x0A}, {0x1C, 0x6A}, {0x37, 0x08},
        {0x32, 0xBF},
    };
    for (size_t i = 0; i < sizeof(seq) / sizeof(seq[0]); i++) {
        es_write(seq[i][0], seq[i][1]);
    }
    ESP_LOGI(TAG, "ES8311 init %s (gain and clock still need the real module)", s_codec ? "sent" : "had errors");
}

static bool i2s_open(void)
{
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.dma_desc_num = 4;
    chan.dma_frame_num = FRAME;
    if (i2s_new_channel(&chan, &s_tx, &s_rx) != ESP_OK) {
        ESP_LOGE(TAG, "I2S channel failed");
        return false;
    }
    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = PIN_MCLK,
            .bclk = PIN_BCLK,
            .ws = PIN_WS,
            .dout = PIN_DOUT,
            .din = PIN_DIN,
            .invert_flags = {0},
        },
    };
    std.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    if (i2s_channel_init_std_mode(s_tx, &std) != ESP_OK || i2s_channel_init_std_mode(s_rx, &std) != ESP_OK ||
        i2s_channel_enable(s_tx) != ESP_OK || i2s_channel_enable(s_rx) != ESP_OK) {
        ESP_LOGE(TAG, "I2S start failed");
        return false;
    }
    ESP_LOGI(TAG, "I2S 8 kHz MCLK GPIO%d BCLK GPIO%d WS GPIO%d DOUT GPIO%d DIN GPIO%d", PIN_MCLK, PIN_BCLK, PIN_WS,
             PIN_DOUT, PIN_DIN);
    return true;
}

static int16_t sine(uint32_t *phase, int hz, int amp)
{
    static int16_t table[256];
    static int ready;
    if (!ready) {
        for (int i = 0; i < 256; i++) {
            table[i] = (int16_t)(sinf((6.28318530718f * (float)i) / 256.f) * 32767.f);
        }
        ready = 1;
    }
    int16_t s = (int16_t)((table[*phase >> 24] * amp) / 32767);
    *phase += (uint32_t)(((uint64_t)hz << 32) / RATE);
    return s;
}

static int16_t mix_tone(adapt_tone_t kind, uint32_t sample)
{
    static uint32_t p1, p2;
    const int ms = (int)((sample * 1000) / RATE);
    int a = 7000, b = 7000, f1 = 0, f2 = 0;
    bool on = true;
    switch (kind) {
    case ADAPT_TONE_DIAL:
        f1 = 350;
        f2 = 440;
        break;
    case ADAPT_TONE_STUTTER:
        f1 = 350;
        f2 = 440;
        on = ((ms / 100) % 2) == 0;
        break;
    case ADAPT_TONE_RINGBACK:
        f1 = 440;
        f2 = 480;
        on = (ms % 6000) < 2000;
        break;
    case ADAPT_TONE_BUSY:
        f1 = 480;
        f2 = 620;
        on = (ms % 1000) < 500;
        break;
    case ADAPT_TONE_REORDER:
        f1 = 480;
        f2 = 620;
        on = (ms % 500) < 250;
        break;
    default:
        return 0;
    }
    if (!on) {
        return 0;
    }
    return (int16_t)(sine(&p1, f1, a) / 2 + sine(&p2, f2, b) / 2);
}

#define DTMF_BLOCK_SAMPLES 205

static volatile char s_digit_down;
static volatile char s_digit_held;

/* N = 205 at 8 kHz. k is the nearest bin for each DTMF tone. */
static float goertzel(const int16_t *x, int n, int k)
{
    const float w = 2.f * cosf(6.28318530718f * (float)k / (float)n);
    float s0 = 0, s1 = 0, s2 = 0;
    for (int i = 0; i < n; i++) {
        s0 = (float)x[i] + w * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return s1 * s1 + s2 * s2 - w * s1 * s2;
}

static char dtmf_of(const int16_t *mono, int n)
{
    static const int bins[8] = {18, 20, 22, 24, 31, 34, 38, 42};
    static const char map[4][4] = {{'1', '2', '3', 'A'}, {'4', '5', '6', 'B'}, {'7', '8', '9', 'C'}, {'*', '0', '#', 'D'}};
    float mag[8];
    float energy = 0;
    for (int i = 0; i < n; i++) {
        energy += (float)mono[i] * (float)mono[i];
    }
    if (energy < 1.0e6f) {
        return 0;
    }
    int row = 0, col = 4;
    for (int i = 0; i < 8; i++) {
        mag[i] = goertzel(mono, n, bins[i]);
        if (i < 4 && mag[i] > mag[row]) {
            row = i;
        }
        if (i >= 4 && mag[i] > mag[col]) {
            col = i;
        }
    }
    float row2 = 0, col2 = 0;
    for (int i = 0; i < 4; i++) {
        if (i != row && mag[i] > row2) {
            row2 = mag[i];
        }
    }
    for (int i = 4; i < 8; i++) {
        if (i != col && mag[i] > col2) {
            col2 = mag[i];
        }
    }
    if (mag[row] < energy * 0.02f || mag[col] < energy * 0.02f) {
        return 0;
    }
    if (mag[row] < row2 * 4.f || mag[col] < col2 * 4.f) {
        return 0;
    }
    return map[row][col - 4];
}

static void publish_tone(char digit, int blocks)
{
    if (!digit || blocks < 2) {
        s_digit_down = 0;
        s_digit_held = 0;
        return;
    }
    s_digit_down = digit;
    const int ms = (blocks * DTMF_BLOCK_SAMPLES * 1000) / RATE;
    s_digit_held = ms >= DTMF_HOLD_MS ? digit : 0;
}

static void consider_digit(const int16_t *mono, int n)
{
    static char held;
    static int seen;
    static int gap;
    static bool sent;
    const char d = dtmf_of(mono, n);
    if (d && d == held) {
        gap = 0;
        if (seen < 10000) {
            seen++;
        }
        publish_tone(d, seen);
        if (!sent && seen >= 2 && s_digits) {
            xQueueSend(s_digits, &d, 0);
            sent = true;
        }
        return;
    }
    /* One quiet block is not a release, and it must not queue the key again.
     * A second quiet block, or a different key, ends the tone. */
    if (sent && held && !d && gap < 1) {
        gap++;
        publish_tone(held, seen);
        return;
    }
    gap = 0;
    held = d;
    seen = d ? 1 : 0;
    sent = false;
    publish_tone(0, 0);
}

static void audio_task(void *arg)
{
    (void)arg;
    int16_t stereo[FRAME * 2];
    int16_t mono[FRAME];
    int16_t play[FRAME];
    uint8_t ulaw[FRAME];
    uint32_t sample = 0;
    int16_t dtmf_buf[DTMF_BLOCK_SAMPLES];
    int dtmf_n = 0;
    while (1) {
        size_t got = 0;
        if (s_rx && i2s_channel_read(s_rx, stereo, sizeof(stereo), &got, pdMS_TO_TICKS(40)) == ESP_OK && got >= 4) {
            int n = (int)(got / 4);
            if (n > FRAME) {
                n = FRAME;
            }
            for (int i = 0; i < n; i++) {
                mono[i] = stereo[i * 2];
            }
            const call_state_t st = sip_call_state();
            if (st == CALL_CALLING || st == CALL_RINGING || st == CALL_IN_CALL) {
                g711_ulaw_encode_buf(mono, ulaw, (size_t)n);
                rtp_audio_tx_push(ulaw, (size_t)n);
            }
            for (int i = 0; i < n; i++) {
                dtmf_buf[dtmf_n++] = mono[i];
                if (dtmf_n == DTMF_BLOCK_SAMPLES) {
                    consider_digit(dtmf_buf, DTMF_BLOCK_SAMPLES);
                    dtmf_n = 0;
                }
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(5));
        }

        const call_state_t st = sip_call_state();
        const bool media = st == CALL_IN_CALL || (st != CALL_IDLE && rtp_media_received());
        if (media) {
            rtp_audio_rx_pull(ulaw, FRAME);
            g711_ulaw_decode_buf(ulaw, play, FRAME);
        } else if (s_prompt_on && s_prompt) {
            for (int i = 0; i < FRAME; i++) {
                if (s_prompt_at + 1 < s_prompt_n) {
                    const int16_t a = (int16_t)(s_prompt[s_prompt_at * 2] | (s_prompt[s_prompt_at * 2 + 1] << 8));
                    const int16_t b = (int16_t)(s_prompt[(s_prompt_at + 1) * 2] | (s_prompt[(s_prompt_at + 1) * 2 + 1] << 8));
                    play[i] = (int16_t)(((int)a + (int)b) / 2);
                    s_prompt_at += 2;
                } else {
                    play[i] = 0;
                    s_prompt_on = false;
                }
            }
        } else {
            for (int i = 0; i < FRAME; i++) {
                play[i] = mix_tone(s_tone, sample++);
            }
        }
        for (int i = 0; i < FRAME; i++) {
            stereo[i * 2] = play[i];
            stereo[i * 2 + 1] = play[i];
        }
        if (s_tx) {
            size_t wrote = 0;
            i2s_channel_write(s_tx, stereo, sizeof(stereo), &wrote, pdMS_TO_TICKS(40));
        }
    }
}

void adapter_audio_set_tone(adapt_tone_t tone)
{
    s_tone = tone;
}

bool adapter_audio_take_digit(char *out)
{
    if (!s_digits || !out) {
        return false;
    }
    return xQueueReceive(s_digits, out, 0) == pdTRUE;
}

char adapter_audio_digit_down(void)
{
    return s_digit_down;
}

char adapter_audio_held_digit(void)
{
    return s_digit_held;
}

void adapter_audio_play_approve(void)
{
    size_t n = 0;
    const uint8_t *clip = prompt_clip(PROMPT_APPROVE, &n);
    s_prompt = clip;
    s_prompt_n = n;
    s_prompt_at = 0;
    s_prompt_on = clip && n > 1;
    ESP_LOGI(TAG, "approval prompt %u samples", (unsigned)n);
}

void adapter_audio_stop_prompt(void)
{
    s_prompt_on = false;
}

bool adapter_audio_prompt_playing(void)
{
    return s_prompt_on;
}

void adapter_audio_start(void)
{
    s_digits = xQueueCreate(8, sizeof(char));
    es8311_init();
    if (!i2s_open()) {
        ESP_LOGW(TAG, "line audio is not running");
        return;
    }
    if (xTaskCreatePinnedToCore(audio_task, "aline", 6144, NULL, 5, NULL, 1) != pdPASS) {
        ESP_LOGE(TAG, "line audio task failed");
    }
}
