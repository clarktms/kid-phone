#include "usb_audio.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb/usb_host.h"
#include "soc/soc.h"

#include "app_config.h"
#include "app_task.h"

static const char *TAG = "usb_audio";

/* USB host FIFO split, in 4-byte lines (200 total on the ESP32-S3). */
#define FIFO_NPTX_LINES 16
#define FIFO_PTX_LINES  96
#define FIFO_RX_LINES   88
#define PERIODIC_OUT_MPS_LIMIT (FIFO_PTX_LINES * 4)

/* Rates in order of preference. All are integer multiples of 8 kHz, so the
 * telephone path (mode B) can use a plain integer decimator. */
static const uint32_t k_pref_rates[] = {48000, 16000, 32000, 24000, 8000};
#define N_PREF_RATES (sizeof(k_pref_rates) / sizeof(k_pref_rates[0]))

typedef enum {
    EVT_DRIVER,
    EVT_DEVICE,
} evt_kind_t;

typedef struct {
    evt_kind_t kind;
    union {
        struct {
            uint8_t addr;
            uint8_t iface_num;
            uac_host_driver_event_t event;
        } drv;
        struct {
            uac_host_device_handle_t handle;
            uac_host_device_event_t event;
        } dev;
    };
} evt_t;

static QueueHandle_t s_evt_q;
static SemaphoreHandle_t s_lock;
static ua_state_t s_state;
/* Status and the setup page read this without the audio lock. The audio
 * task holds that lock across a USB write that can wait up to 50 ms, and a
 * 20 ms lock timeout used to look like the handset had been unplugged.
 * That false "Not detected" showed up while the handset was hung up: idle
 * still writes silence to the earpiece, and the mic read returning
 * ESP_ERR_TIMEOUT is an empty IN pipe, not an unplug. */
static _Atomic bool s_handset_up;

static void publish_handset_locked(void)
{
    atomic_store(&s_handset_up, s_state.spk.active || s_state.mic.active);
}

bool usb_audio_lock(TickType_t timeout)
{
    return xSemaphoreTake(s_lock, timeout) == pdTRUE;
}

void usb_audio_unlock(void)
{
    xSemaphoreGive(s_lock);
}

ua_state_t *usb_audio_state(void)
{
    return &s_state;
}

/* ---------------------------------------------------------------------------
 * Callbacks: run in the UAC driver task. Only enqueue, never block.
 * RX_DONE / TX_DONE fire on nearly every transfer; the engine polls the
 * driver ring buffers instead, so those are dropped here.
 * ------------------------------------------------------------------------- */

static void uac_driver_cb(uint8_t addr, uint8_t iface_num, const uac_host_driver_event_t event, void *arg)
{
    (void)arg;
    evt_t e = {.kind = EVT_DRIVER, .drv = {.addr = addr, .iface_num = iface_num, .event = event}};
    xQueueSend(s_evt_q, &e, 0);
}

static void uac_device_cb(uac_host_device_handle_t handle, const uac_host_device_event_t event, void *arg)
{
    (void)arg;
    if (event == UAC_HOST_DEVICE_EVENT_RX_DONE || event == UAC_HOST_DEVICE_EVENT_TX_DONE) {
        return;
    }
    evt_t e = {.kind = EVT_DEVICE, .dev = {.handle = handle, .event = event}};
    xQueueSend(s_evt_q, &e, 0);
}

/* ---------------------------------------------------------------------------
 * Descriptor logging
 * ------------------------------------------------------------------------- */

static void wstr_to_ascii(const wchar_t *w, char *out, size_t out_len)
{
    size_t i = 0;
    for (; i + 1 < out_len && i < UAC_STR_DESC_MAX_LENGTH && w[i]; i++) {
        out[i] = (w[i] >= 0x20 && w[i] < 0x7f) ? (char)w[i] : '?';
    }
    out[i] = '\0';
}

static void log_alt(uint8_t alt, const uac_host_dev_alt_param_t *p)
{
    char rates[96];
    int n = 0;
    if (p->sample_freq_type > 0) {
        for (int i = 0; i < p->sample_freq_type && i < UAC_FREQ_NUM_MAX; i++) {
            n += snprintf(rates + n, sizeof(rates) - n, "%s%" PRIu32, i ? ", " : "", p->sample_freq[i]);
            if (n >= (int)sizeof(rates)) {
                break;
            }
        }
        if (p->sample_freq_type > UAC_FREQ_NUM_MAX) {
            snprintf(rates + n, sizeof(rates) - n, " (+%d more not stored)", p->sample_freq_type - UAC_FREQ_NUM_MAX);
        }
    } else {
        snprintf(rates, sizeof(rates), "continuous %" PRIu32 " .. %" PRIu32, p->sample_freq_lower, p->sample_freq_upper);
    }
    ESP_LOGI(TAG, "    alt %u: format=%s, %u ch, %u-bit in %u-byte subframe, rates Hz: %s",
             alt, p->format == 1 ? "PCM" : "non-PCM", p->channels, p->bit_resolution, p->subframe_size, rates);
}

static void log_controls(uac_host_device_handle_t h, const char *what)
{
    int16_t vol_db = 0;
    uint8_t vol_pct = 0;
    esp_err_t r_db = uac_host_device_get_volume_db(h, &vol_db);
    esp_err_t r_pct = uac_host_device_get_volume(h, &vol_pct);
    /* No GET_CUR mute (upstream 0a65b06, issues #1 and #2). It only fed a
     * log line. A feature unit with no mute control never answers, the
     * transfer times out, and EP0 never recovers, so the earpiece then
     * fails SET_INTERFACE. usb_host_uac skips SET mute when the mute map
     * is empty but still sends this GET. */

    if (r_db == ESP_OK) {
        ESP_LOGI(TAG, "    %s volume control: YES, now %.2f dB (%u%% of driver range)",
                 what, vol_db / 256.0f, r_pct == ESP_OK ? vol_pct : 0);
    } else {
        ESP_LOGI(TAG, "    %s volume control: no (%s)", what, esp_err_to_name(r_db));
    }
}

/* ---------------------------------------------------------------------------
 * Format selection
 * ------------------------------------------------------------------------- */

static bool alt_has_rate(const uac_host_dev_alt_param_t *p, uint32_t rate)
{
    if (p->sample_freq_type > 0) {
        for (int i = 0; i < p->sample_freq_type && i < UAC_FREQ_NUM_MAX; i++) {
            if (p->sample_freq[i] == rate) {
                return true;
            }
        }
        return false;
    }
    return rate >= p->sample_freq_lower && rate <= p->sample_freq_upper;
}

static int bits_score(const uac_host_dev_alt_param_t *p)
{
    if (p->subframe_size == 2 && p->bit_resolution == 16) {
        return 4;
    }
    if (p->subframe_size == 3) {
        return 3;
    }
    if (p->subframe_size == 4) {
        return 2;
    }
    if (p->subframe_size == 2) {
        return 1;
    }
    return 0; /* 8-bit or odd: not supported by this firmware */
}

/*
 * Pick channels, bit depth and rate for one stream.
 * prefer_rate (if nonzero) is the other direction's rate, so both sides can
 * run at the same rate and mode A stays a straight copy.
 */
static bool pick_format(uac_host_device_handle_t h, uint8_t n_alts, bool is_mic, uint32_t prefer_rate,
                        ua_stream_t *out)
{
    int best = -1;
    for (uint8_t alt = 1; alt <= n_alts; alt++) {
        uac_host_dev_alt_param_t p;
        if (uac_host_get_device_alt_param(h, alt, &p) != ESP_OK || p.format != 1) {
            continue;
        }
        int bs = bits_score(&p);
        if (bs == 0 || p.channels == 0 || p.channels > 2) {
            continue;
        }
        /* Candidate rates: the other side's rate, then the preference list,
         * then (discrete only) whatever the device lists. */
        uint32_t cands[1 + N_PREF_RATES + UAC_FREQ_NUM_MAX];
        int nc = 0;
        if (prefer_rate) {
            cands[nc++] = prefer_rate;
        }
        for (size_t i = 0; i < N_PREF_RATES; i++) {
            cands[nc++] = k_pref_rates[i];
        }
        if (p.sample_freq_type > 0) {
            for (int i = 0; i < p.sample_freq_type && i < UAC_FREQ_NUM_MAX; i++) {
                cands[nc++] = p.sample_freq[i];
            }
        } else if (p.sample_freq_lower) {
            cands[nc++] = p.sample_freq_lower;
        }
        for (int c = 0; c < nc; c++) {
            uint32_t r = cands[c];
            if (r == 0 || r % 100 != 0 || !alt_has_rate(&p, r)) {
                continue;
            }
            int rate_score = 100 - c; /* earlier candidate wins */
            int ch_score = is_mic ? (p.channels == 1 ? 1 : 0) : 1; /* stereo out is fine */
            int score = rate_score * 100 + bs * 10 + ch_score;
            if (score > best) {
                best = score;
                out->rate = r;
                out->channels = p.channels;
                out->subframe = p.subframe_size;
                out->bits = p.bit_resolution;
            }
            break; /* first usable candidate is the best for this alt */
        }
    }
    return best >= 0;
}

/* ---------------------------------------------------------------------------
 * Open / close
 * ------------------------------------------------------------------------- */

/* The UAC driver caches wMaxPacketSize and bInterval from the host's copy of
 * the config descriptor, before the interface is claimed. Two fixes have to
 * land in that copy first:
 *   - wMaxPacketSize bits 11-15 are not the packet size (USB 2.0). The driver
 *     stores the raw word and then asks the host for that many bytes per
 *     isoc packet. On a mic that sets those bits the IN transfer never
 *     completes, the driver does not resubmit, and the mic ring stays empty.
 *   - Full-speed audio bInterval must be 1 (every frame). The driver tries
 *     to patch it and gives up if it thinks the bytes are read-only.
 * An earpiece isoc OUT whose real MPS exceeds the periodic TX FIFO is also
 * clamped: the host refuses the interface otherwise, and an OUT endpoint
 * accepts any packet up to its MPS. IN endpoints keep their real MPS. The
 * device may send up to it. Uses a short-lived client because the UAC
 * driver's client is private.
 *
 * ep_addr, when non-NULL, receives the isoc endpoint of iface_num in the
 * requested direction (the streaming alt, not alt 0). */
static void clamp_client_cb(const usb_host_client_event_msg_t *msg, void *arg)
{
    (void)msg;
    (void)arg;
}

static uint8_t s_mic_usb_addr;
static uint8_t s_mic_ep;
static uint32_t s_mic_rate;
static int s_mic_kicks;
static bool s_mic_gave_up;

static void prepare_uac_descriptors(uint8_t addr, uint8_t iface_num, bool want_in, uint8_t *ep_addr)
{
    if (ep_addr) {
        *ep_addr = 0;
    }
    const usb_host_client_config_t ccfg = {
        .is_synchronous = false,
        .max_num_event_msg = 2,
        .async = {.client_event_callback = clamp_client_cb, .callback_arg = NULL},
    };
    usb_host_client_handle_t client = NULL;
    if (usb_host_client_register(&ccfg, &client) != ESP_OK) {
        ESP_LOGW(TAG, "  descriptor check: client register failed");
        return;
    }
    usb_device_handle_t dev = NULL;
    if (usb_host_device_open(client, addr, &dev) == ESP_OK) {
        const usb_config_desc_t *cfg = NULL;
        if (usb_host_get_active_config_descriptor(dev, &cfg) == ESP_OK && cfg) {
            uint8_t *p = (uint8_t *)cfg; /* host's heap copy, writable */
            uint8_t cur_iface = 0xff;
            uint8_t cur_alt = 0;
            for (uint16_t off = 0; off + 2 <= cfg->wTotalLength && p[off] >= 2; off += p[off]) {
                if (p[off + 1] == USB_B_DESCRIPTOR_TYPE_INTERFACE && p[off] >= 4) {
                    cur_iface = p[off + 2];
                    cur_alt = p[off + 3];
                    continue;
                }
                if (p[off + 1] != USB_B_DESCRIPTOR_TYPE_ENDPOINT || off + sizeof(usb_ep_desc_t) > cfg->wTotalLength) {
                    continue;
                }
                usb_ep_desc_t *ep = (usb_ep_desc_t *)(p + off);
                bool isoc = (ep->bmAttributes & USB_BM_ATTRIBUTES_XFERTYPE_MASK) == USB_BM_ATTRIBUTES_XFER_ISOC;
                if (!isoc) {
                    continue;
                }
                bool in_dir = (ep->bEndpointAddress & USB_B_ENDPOINT_ADDRESS_EP_DIR_MASK) != 0;
                uint16_t raw = ep->wMaxPacketSize;
                uint16_t mps = USB_EP_DESC_GET_MPS(ep);
                if ((raw & ~0x07ff) != 0) {
                    ESP_LOGW(TAG, "  EP 0x%02X wMaxPacketSize 0x%04X has extra bits, using %u", ep->bEndpointAddress,
                             raw, mps);
                    ep->wMaxPacketSize = mps;
                }
                if (ep->bInterval != 1) {
                    ESP_LOGW(TAG, "  EP 0x%02X bInterval %u, set to 1 (full-speed audio frame)", ep->bEndpointAddress,
                             ep->bInterval);
                    ep->bInterval = 1;
                }
                if (!in_dir && mps > PERIODIC_OUT_MPS_LIMIT) {
                    ep->wMaxPacketSize = PERIODIC_OUT_MPS_LIMIT;
                    ESP_LOGW(TAG, "  earpiece EP 0x%02X declares MPS %u, clamped to %u (FIFO limit)",
                             ep->bEndpointAddress, mps, PERIODIC_OUT_MPS_LIMIT);
                    mps = PERIODIC_OUT_MPS_LIMIT;
                }
                ESP_LOGI(TAG, "  isoc EP 0x%02X iface %u alt %u MPS %u interval %u %s", ep->bEndpointAddress, cur_iface,
                         cur_alt, mps, ep->bInterval, in_dir ? "IN" : "OUT");
                if (ep_addr && cur_iface == iface_num && in_dir == want_in && cur_alt >= 1) {
                    *ep_addr = ep->bEndpointAddress;
                }
            }
        }
        usb_host_device_close(client, dev);
    } else {
        ESP_LOGW(TAG, "  descriptor check: device open failed");
    }
    usb_host_client_deregister(client);
}

/* SET_CUR sampling frequency on the streaming endpoint. The UAC driver only
 * sends this when the class-specific endpoint descriptor sets the bit, and
 * some handsets (this AB13X) send empty isoc IN packets until it arrives.
 * A stall means the device really has no frequency control; EP0 is cleared
 * so the next volume request still works. The isoc stream is left running. */
static volatile int s_ctrl_done;
static usb_transfer_status_t s_ctrl_status;
static SemaphoreHandle_t s_rate_mux;

static void ctrl_done_cb(usb_transfer_t *t)
{
    s_ctrl_status = t->status;
    s_ctrl_done = 1;
}

static void force_sample_rate(uint8_t addr, uint8_t ep, uint32_t rate, const char *what)
{
    if (!ep || !rate) {
        return;
    }
    if (s_rate_mux && xSemaphoreTake(s_rate_mux, pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGW(TAG, "  %s SET_CUR: busy", what);
        return;
    }
    const usb_host_client_config_t ccfg = {
        .is_synchronous = false,
        .max_num_event_msg = 4,
        .async = {.client_event_callback = clamp_client_cb, .callback_arg = NULL},
    };
    usb_host_client_handle_t client = NULL;
    if (usb_host_client_register(&ccfg, &client) != ESP_OK) {
        ESP_LOGW(TAG, "  %s SET_CUR: client register failed", what);
        if (s_rate_mux) {
            xSemaphoreGive(s_rate_mux);
        }
        return;
    }
    usb_device_handle_t dev = NULL;
    usb_transfer_t *xfer = NULL;
    esp_err_t err = usb_host_device_open(client, addr, &dev);
    if (err == ESP_OK) {
        err = usb_host_transfer_alloc(8 + 3, 0, &xfer);
    }
    if (err == ESP_OK && xfer) {
        usb_setup_packet_t *setup = (usb_setup_packet_t *)xfer->data_buffer;
        setup->bmRequestType = USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_CLASS |
                               USB_BM_REQUEST_TYPE_RECIP_ENDPOINT;
        setup->bRequest = 0x01; /* SET_CUR */
        setup->wValue = 0x0100; /* SAMPLING_FREQ_CONTROL */
        setup->wIndex = ep;
        setup->wLength = 3;
        xfer->data_buffer[8] = (uint8_t)(rate & 0xff);
        xfer->data_buffer[9] = (uint8_t)((rate >> 8) & 0xff);
        xfer->data_buffer[10] = (uint8_t)((rate >> 16) & 0xff);
        xfer->device_handle = dev;
        xfer->bEndpointAddress = 0;
        xfer->callback = ctrl_done_cb;
        xfer->timeout_ms = 200;
        xfer->num_bytes = 8 + 3;
        s_ctrl_done = 0;
        s_ctrl_status = USB_TRANSFER_STATUS_ERROR;
        err = usb_host_transfer_submit_control(client, xfer);
        int64_t t0 = esp_timer_get_time();
        while (err == ESP_OK && !s_ctrl_done && esp_timer_get_time() - t0 < 300000) {
            usb_host_client_handle_events(client, pdMS_TO_TICKS(20));
        }
        if (err == ESP_OK && !s_ctrl_done && dev) {
            usb_host_endpoint_halt(dev, 0);
            usb_host_endpoint_flush(dev, 0);
            int64_t t1 = esp_timer_get_time();
            while (!s_ctrl_done && esp_timer_get_time() - t1 < 100000) {
                usb_host_client_handle_events(client, pdMS_TO_TICKS(10));
            }
            usb_host_endpoint_clear(dev, 0);
        }
        if (err != ESP_OK || !s_ctrl_done || s_ctrl_status != USB_TRANSFER_STATUS_COMPLETED) {
            ESP_LOGW(TAG, "  %s EP 0x%02X SET_CUR %" PRIu32 " Hz: %s", what, ep, rate,
                     err != ESP_OK ? esp_err_to_name(err) : (s_ctrl_done ? "not completed" : "timeout"));
        } else {
            ESP_LOGI(TAG, "  %s EP 0x%02X SET_CUR %" PRIu32 " Hz", what, ep, rate);
        }
    } else {
        ESP_LOGW(TAG, "  %s SET_CUR: %s", what, esp_err_to_name(err));
    }
    if (xfer && (err != ESP_OK || s_ctrl_done)) {
        usb_host_transfer_free(xfer);
    } else if (xfer) {
        ESP_LOGW(TAG, "  %s SET_CUR transfer still in flight", what);
    }
    if (dev) {
        usb_host_device_close(client, dev);
    }
    usb_host_client_deregister(client);
    if (s_rate_mux) {
        xSemaphoreGive(s_rate_mux);
    }
}

static void open_stream(uint8_t addr, uint8_t iface_num, bool is_mic)
{
    const char *what = is_mic ? "MIC (RX, device->host)" : "EARPIECE (TX, host->device)";
    ESP_LOGI(TAG, "==== UAC interface found: %s, usb addr %u, interface %u ====", what, addr, iface_num);

    /* Driver ring sized in blocks of 48 kHz stereo 16-bit (the likely
     * format); the exact format is not known until the alt settings are read.
     * A 24/32-bit format still fits at least two blocks. */
    const uint32_t blk = 48000 / 1000 * APP_BLOCK_MS * 2 * 2;
    const uint32_t nblk = is_mic ? APP_RX_RING_BLOCKS : APP_TX_RING_BLOCKS;
    const uac_host_device_config_t cfg = {
        .addr = addr,
        .iface_num = iface_num,
        .buffer_size = blk * nblk,
        .buffer_threshold = blk,
        .callback = uac_device_cb,
        .callback_arg = NULL,
    };
    uint8_t ep = 0;
    prepare_uac_descriptors(addr, iface_num, is_mic, &ep);
    uac_host_device_handle_t h = NULL;
#if APP_USB_DEBUG
    /* The driver logs the volume range at debug level during open. */
    esp_log_level_set("uac-host", ESP_LOG_DEBUG);
#endif
    esp_err_t err = uac_host_device_open(&cfg, &h);
#if APP_USB_DEBUG
    esp_log_level_set("uac-host", ESP_LOG_INFO);
#endif
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "  open failed: %s", esp_err_to_name(err));
        return;
    }

    uac_host_dev_info_t info;
    if (uac_host_get_device_info(h, &info) == ESP_OK) {
        char man[UAC_STR_DESC_MAX_LENGTH + 1], prod[UAC_STR_DESC_MAX_LENGTH + 1], ser[UAC_STR_DESC_MAX_LENGTH + 1];
        wstr_to_ascii(info.iManufacturer, man, sizeof(man));
        wstr_to_ascii(info.iProduct, prod, sizeof(prod));
        wstr_to_ascii(info.iSerialNumber, ser, sizeof(ser));
        ESP_LOGI(TAG, "  device: VID:PID %04x:%04x, manufacturer \"%s\", product \"%s\", serial \"%s\"",
                 info.VID, info.PID, man, prod, ser);
        ESP_LOGI(TAG, "  %u alternate setting(s) with audio:", info.iface_alt_num);
        for (uint8_t alt = 1; alt <= info.iface_alt_num; alt++) {
            uac_host_dev_alt_param_t p;
            if (uac_host_get_device_alt_param(h, alt, &p) == ESP_OK) {
                log_alt(alt, &p);
            }
        }
    } else {
        ESP_LOGW(TAG, "  could not read device info");
        info.iface_alt_num = 0;
    }

    /* Prefer the other direction's rate if it is already running. */
    uint32_t prefer = 0;
    if (usb_audio_lock(portMAX_DELAY)) {
        const ua_stream_t *other = is_mic ? &s_state.spk : &s_state.mic;
        prefer = other->active ? other->rate : 0;
        usb_audio_unlock();
    }

    ua_stream_t fmt = {0};
    if (!pick_format(h, info.iface_alt_num, is_mic, prefer, &fmt)) {
        ESP_LOGE(TAG, "  no usable format (need PCM, 1-2 ch, 16/24/32-bit, rate multiple of 100 Hz)");
        uac_host_device_close(h);
        return;
    }
    ESP_LOGI(TAG, "  chosen: %" PRIu32 " Hz, %u ch, %u-bit (%u-byte subframe)%s",
             fmt.rate, fmt.channels, fmt.bits, fmt.subframe,
             (fmt.rate % 8000 == 0) ? "" : "  WARNING: not a multiple of 8 kHz, mode B unavailable");

    const uac_host_stream_config_t stm = {
        .channels = fmt.channels,
        .bit_resolution = fmt.bits,
        .sample_freq = fmt.rate,
        .flags = 0,
    };
    err = uac_host_device_start(h, &stm);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "  stream start failed: %s", esp_err_to_name(err));
        uac_host_device_close(h);
        return;
    }

    /* Controls only work once the stream is active. */
    uint8_t want = is_mic ? APP_MIC_VOLUME_PCT : APP_SPK_VOLUME_PCT;
    esp_err_t rv = uac_host_device_set_volume(h, want);
    esp_err_t rm = uac_host_device_set_mute(h, false);
    ESP_LOGI(TAG, "  set volume %u%%: %s, unmute: %s", want, esp_err_to_name(rv), esp_err_to_name(rm));
    log_controls(h, is_mic ? "mic" : "earpiece");
    force_sample_rate(addr, ep, fmt.rate, is_mic ? "mic" : "earpiece");
    if (is_mic) {
        s_mic_usb_addr = addr;
        s_mic_ep = ep;
        s_mic_rate = fmt.rate;
        s_mic_kicks = 0;
        s_mic_gave_up = false;
    }

    fmt.handle = h;
    fmt.active = true;
    if (usb_audio_lock(portMAX_DELAY)) {
        if (is_mic) {
            s_state.mic = fmt;
        } else {
            s_state.spk = fmt;
        }
        s_state.generation++;
        publish_handset_locked();
        usb_audio_unlock();
    }
    ESP_LOGI(TAG, "==== %s READY ====", is_mic ? "MIC" : "EARPIECE");
}

static void close_stream(uac_host_device_handle_t h)
{
    bool found = false;
    const char *what = "unknown interface";
    /* Take the lock so the engine is not mid read/write on this handle. */
    if (usb_audio_lock(portMAX_DELAY)) {
        if (s_state.mic.handle == h) {
            memset(&s_state.mic, 0, sizeof(s_state.mic));
            s_mic_ep = 0;
            s_mic_rate = 0;
            what = "MIC";
            found = true;
        } else if (s_state.spk.handle == h) {
            memset(&s_state.spk, 0, sizeof(s_state.spk));
            what = "EARPIECE";
            found = true;
        }
        s_state.generation++;
        publish_handset_locked();
        usb_audio_unlock();
    }
    ESP_LOGW(TAG, "%s disconnected, closing", what);
    esp_err_t err = uac_host_device_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "  close returned %s", esp_err_to_name(err));
    }
    if (found) {
        ESP_LOGI(TAG, "waiting for handset (plug it into the native USB port)");
    }
}

/* ---------------------------------------------------------------------------
 * Tasks
 * ------------------------------------------------------------------------- */

#if APP_USB_DEBUG
/* Bring-up probe: raw DWC OTG host port register (HPRT, base 0x60080000 + 0x440).
 * Polled every 2 s, logged only when the value changes. */
static void port_probe_task(void *arg)
{
    (void)arg;
    uint32_t last = UINT32_MAX;
    while (1) {
        uint32_t h = REG_READ(0x60080440);
        if (h == last) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        last = h;
        ESP_LOGI(TAG, "HPRT=0x%08" PRIx32 " conn=%u enabled=%u power=%u linestate D+=%u D-=%u speed=%u",
                 h, (unsigned)(h & 1), (unsigned)((h >> 2) & 1), (unsigned)((h >> 12) & 1),
                 (unsigned)((h >> 10) & 1), (unsigned)((h >> 11) & 1), (unsigned)((h >> 17) & 3));
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}
#endif

static void usb_lib_task(void *arg)
{
    const usb_host_config_t host_cfg = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LOWMED,
        /* 200-line (800 B) FIFO split by hand: the AB17X earpiece isoc OUT
         * endpoint has MPS 384, too big for the default bias presets.
         * RX 88 lines = 344 B IN MPS (mic), PTX 96 = 384 B (earpiece),
         * NPTX 16 = 64 B (control). Bigger earpiece MPS: prepare_uac_descriptors(). */
        .fifo_settings_custom = {
            .nptx_fifo_lines = FIFO_NPTX_LINES,
            .ptx_fifo_lines = FIFO_PTX_LINES,
            .rx_fifo_lines = FIFO_RX_LINES,
        },
    };
#if APP_USB_DEBUG
    /* Bring-up: show root port connect/enumeration activity */
    esp_log_level_set("HUB", ESP_LOG_DEBUG);
    esp_log_level_set("ENUM", ESP_LOG_DEBUG);
    esp_log_level_set("USBH", ESP_LOG_DEBUG);
    esp_log_level_set("USB HOST", ESP_LOG_DEBUG);
#endif
    ESP_ERROR_CHECK(usb_host_install(&host_cfg));
    ESP_LOGI(TAG, "USB host installed (native port, GPIO 19/20)");
#if APP_USB_DEBUG
    xTaskCreate(port_probe_task, "port_probe", 3072, NULL, 2, NULL);
#endif
    xTaskNotifyGive((TaskHandle_t)arg);
    while (1) {
        uint32_t flags = 0;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_ALL_FREE) {
            ESP_LOGD(TAG, "USB host: all devices freed");
        }
    }
}

static void control_task(void *arg)
{
    (void)arg;
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    const uac_host_driver_config_t uac_cfg = {
        .create_background_task = true,
        .task_priority = 5,
        .stack_size = 4096,
        .core_id = 0,
        .callback = uac_driver_cb,
        .callback_arg = NULL,
    };
    ESP_ERROR_CHECK(uac_host_install(&uac_cfg));
    ESP_LOGI(TAG, "UAC class driver installed, waiting for handset (plug it into the native USB port)");

    evt_t e;
    while (1) {
        if (xQueueReceive(s_evt_q, &e, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (e.kind == EVT_DRIVER) {
            switch (e.drv.event) {
            case UAC_HOST_DRIVER_EVENT_RX_CONNECTED:
                open_stream(e.drv.addr, e.drv.iface_num, true);
                break;
            case UAC_HOST_DRIVER_EVENT_TX_CONNECTED:
                open_stream(e.drv.addr, e.drv.iface_num, false);
                break;
            default:
                break;
            }
        } else {
            switch (e.dev.event) {
            case UAC_HOST_DRIVER_EVENT_DISCONNECTED:
                close_stream(e.dev.handle);
                break;
            case UAC_HOST_DEVICE_EVENT_TRANSFER_ERROR:
                ESP_LOGW(TAG, "USB transfer error on %s", e.dev.handle == s_state.mic.handle ? "MIC" : "EARPIECE");
                break;
            default:
                break;
            }
        }
    }
}

void usb_audio_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_rate_mux = xSemaphoreCreateMutex();
    s_evt_q = xQueueCreate(16, sizeof(evt_t));
    assert(s_lock && s_rate_mux && s_evt_q);

    TaskHandle_t ctrl = NULL;
    /* PSRAM stack: enumeration and stream open do not touch the flash.
     * The isochronous DMA buffers stay internal inside the USB host. */
    if (app_task_create(control_task, "uac_ctrl", 6144, NULL, 4, &ctrl, 0, APP_TASK_PSRAM) != pdPASS) {
        ESP_LOGE(TAG, "UAC control task failed (out of PSRAM)");
        return;
    }
    xTaskCreatePinnedToCore(usb_lib_task, "usb_lib", 4096, (void *)ctrl, 10, NULL, 0);
}

void usb_audio_mic_heard(void)
{
    s_mic_kicks = 0;
    s_mic_gave_up = false;
}

void usb_audio_mic_kick(void)
{
    if (s_mic_gave_up || !s_mic_ep) {
        return;
    }
    uac_host_device_handle_t h = NULL;
    if (!usb_audio_lock(pdMS_TO_TICKS(50))) {
        return;
    }
    h = s_state.mic.active ? s_state.mic.handle : NULL;
    usb_audio_unlock();
    if (!h) {
        return;
    }
    s_mic_kicks++;
    if (s_mic_kicks > 4) {
        s_mic_gave_up = true;
        ESP_LOGW(TAG, "mic still silent after 4 restarts");
        return;
    }
    ESP_LOGW(TAG, "mic silent, restarting IN stream (try %d), EP 0x%02X", s_mic_kicks, s_mic_ep);
    uac_host_device_suspend(h);
    esp_err_t err = uac_host_device_resume(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "  mic resume: %s", esp_err_to_name(err));
    }
    force_sample_rate(s_mic_usb_addr, s_mic_ep, s_mic_rate, "mic");
}

bool usb_audio_handset_connected(void)
{
    return atomic_load(&s_handset_up);
}
