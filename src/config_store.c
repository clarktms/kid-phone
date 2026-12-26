#include "config_store.h"

#include <stdatomic.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "esp_memory_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "app_config.h"
#include "app_task.h"
#include "call_allow.h"
#include "ringtone.h"
#include "pins.h"
#include "prompts.h"

/* Optional developer override (gitignored). The build works without it. */
#if __has_include("secrets.h")
#include "secrets.h"
#endif

static const char *TAG = "config";
static const char *NS = "kidphone";

static app_cfg_t s_cfg;
static SemaphoreHandle_t s_lock;
static SemaphoreHandle_t s_persist;
static TaskHandle_t s_flush;
static _Atomic bool s_policy_dirty;
static uint32_t s_gen;

/* Call policy. RAM is what the SIP task reads. NVS is written from the HTTP
 * task or from s_flush, never from the SIP task (its stack is in PSRAM).
 * Provisioning also runs with a PSRAM stack: its NVS writes go through nvsio. */
typedef esp_err_t (*cfg_nvs_fn)(void *arg);
static SemaphoreHandle_t s_nvs_mu;
static SemaphoreHandle_t s_nvs_done;
static TaskHandle_t s_nvs_task;
static cfg_nvs_fn s_nvs_fn;
static void *s_nvs_arg;
static esp_err_t s_nvs_ret;

static bool caller_stack_internal(void)
{
    volatile char marker[4];
    return esp_ptr_internal((void *)&marker[0]);
}

static void nvs_worker(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        s_nvs_ret = s_nvs_fn(s_nvs_arg);
        xSemaphoreGive(s_nvs_done);
    }
}

/* Run an NVS writer on an internal stack when the caller stack is in PSRAM. */
static esp_err_t nvs_call(cfg_nvs_fn fn, void *arg)
{
    if (caller_stack_internal()) {
        return fn(arg);
    }
    if (!s_nvs_task || !s_nvs_mu || !s_nvs_done) {
        ESP_LOGE(TAG, "NVS helper is not running");
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_nvs_mu, portMAX_DELAY);
    s_nvs_fn = fn;
    s_nvs_arg = arg;
    xTaskNotifyGive(s_nvs_task);
    xSemaphoreTake(s_nvs_done, portMAX_DELAY);
    const esp_err_t r = s_nvs_ret;
    xSemaphoreGive(s_nvs_mu);
    return r;
}

static bool s_grownup;
static bool s_out_any;
static bool s_in_any;
static uint8_t s_approve; /* 0 = derive from the older mode keys */
static bool s_allow_911;
static bool s_allow_in_approved;
static bool s_allow_out_approved;
static uint8_t s_mdial;
static uint8_t s_mdial_btn;
static cfg_extra_t s_extra[CFG_MAX_EXTRA];
static cfg_blocked_t s_blocked[CFG_MAX_BLOCKED];
static void policy_flush_task(void *arg);

/* Saved WiFi networks, oldest first, packed from index 0. */
static cfg_wifi_t s_wifi[CFG_MAX_WIFI];
static int s_nwifi;

/* Stored schedule (NVS blob "c<i>_sch"). Fixed layout, versioned so a later
 * firmware can extend it; a blob with an unknown version or size is ignored
 * (the contact is then always available). */
#define SCHED_BLOB_VERSION 1
typedef struct __attribute__((packed)) {
    uint8_t version;
    uint8_t enabled;
    uint8_t nwin;
    char tz[48];
    char tz_name[40];
    struct __attribute__((packed)) {
        uint8_t days;
        uint16_t start_min;
        uint16_t end_min;
    } win[CFG_MAX_WINDOWS];
} sched_blob_t;
_Static_assert(sizeof(sched_blob_t) == 111, "schedule blob layout changed: bump SCHED_BLOB_VERSION");

/* Stored pins (NVS blob "pins"), same rules: a blob with an unknown version
 * or size, or one that fails pins_validate, is ignored and the phone uses
 * the 0.4.x wiring (pins_defaults). Up to 32 slots fit this version, so a
 * later firmware with a larger CFG_MAX_CONTACTS still reads it. */
#define PINS_BLOB_VERSION 1
#define PINS_BLOB_SLOTS   32
typedef struct __attribute__((packed)) {
    uint8_t version;
    uint8_t count;
    int8_t button[PINS_BLOB_SLOTS];
    int8_t lamp[PINS_BLOB_SLOTS];
} pins_blob_t;
_Static_assert(sizeof(pins_blob_t) == 66, "pins blob layout changed: bump PINS_BLOB_VERSION");
_Static_assert(CFG_MAX_CONTACTS <= PINS_BLOB_SLOTS, "pins blob too small for CFG_MAX_CONTACTS");

static void lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_lock);
}

static void get_str(nvs_handle_t h, const char *key, char *out, size_t len)
{
    size_t n = len;
    if (nvs_get_str(h, key, out, &n) != ESP_OK) {
        out[0] = '\0';
    }
}

static void sched_from_blob(const sched_blob_t *b, cfg_schedule_t *out)
{
    memset(out, 0, sizeof(*out));
    out->enabled = b->enabled != 0;
    memcpy(out->tz, b->tz, sizeof(out->tz));
    out->tz[sizeof(out->tz) - 1] = '\0';
    memcpy(out->tz_name, b->tz_name, sizeof(out->tz_name));
    out->tz_name[sizeof(out->tz_name) - 1] = '\0';
    out->nwin = b->nwin > CFG_MAX_WINDOWS ? CFG_MAX_WINDOWS : b->nwin;
    for (int i = 0; i < out->nwin; i++) {
        out->win[i].days = b->win[i].days & 0x7f;
        out->win[i].start_min = b->win[i].start_min % 1440;
        out->win[i].end_min = b->win[i].end_min % 1440;
    }
}

static void sched_to_blob(const cfg_schedule_t *in, sched_blob_t *b)
{
    memset(b, 0, sizeof(*b));
    b->version = SCHED_BLOB_VERSION;
    b->enabled = in->enabled;
    strlcpy(b->tz, in->tz, sizeof(b->tz));
    strlcpy(b->tz_name, in->tz_name, sizeof(b->tz_name));
    b->nwin = in->nwin > CFG_MAX_WINDOWS ? CFG_MAX_WINDOWS : in->nwin;
    for (int i = 0; i < b->nwin; i++) {
        b->win[i].days = in->win[i].days;
        b->win[i].start_min = in->win[i].start_min;
        b->win[i].end_min = in->win[i].end_min;
    }
}

static void load_sched(nvs_handle_t h, int idx, cfg_schedule_t *out)
{
    char k[12];
    snprintf(k, sizeof(k), "c%d_sch", idx);
    sched_blob_t b;
    size_t n = sizeof(b);
    memset(out, 0, sizeof(*out));
    if (nvs_get_blob(h, k, &b, &n) == ESP_OK && n == sizeof(b) && b.version == SCHED_BLOB_VERSION) {
        sched_from_blob(&b, out);
    }
}

static void load_pins(nvs_handle_t h, cfg_pins_t *out)
{
    pins_defaults(out);
    pins_blob_t b;
    size_t n = sizeof(b);
    if (nvs_get_blob(h, "pins", &b, &n) != ESP_OK) {
        return; /* never saved: the 0.4.x wiring */
    }
    cfg_pins_t p;
    memset(&p, 0, sizeof(p));
    if (n != sizeof(b) || b.version != PINS_BLOB_VERSION || b.count > CFG_MAX_CONTACTS) {
        ESP_LOGW(TAG, "saved pins unreadable (version %u, %u bytes): using the default wiring", b.version,
                 (unsigned)n);
        return;
    }
    p.count = b.count;
    memcpy(p.button, b.button, sizeof(p.button));
    memcpy(p.lamp, b.lamp, sizeof(p.lamp));
    char why[96];
    if (pins_validate(&p, why, sizeof(why))) {
        ESP_LOGW(TAG, "saved pins not usable (%s): using the default wiring", why);
        return;
    }
    *out = p;
}

/* Erase one key, missing is fine. */
static esp_err_t erase_key(nvs_handle_t h, const char *key)
{
    esp_err_t err = nvs_erase_key(h, key);
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

/*
 * Write names, numbers and schedules of all slots (caller holds the lock).
 * A key whose value is empty (no name, no number, schedule off with no
 * times) is erased instead of written: it loads back the same (missing =
 * empty), also in firmware before 0.5.0, and CFG_MAX_CONTACTS slots of
 * empty keys would fill the small NVS partition.
 */
static esp_err_t save_contacts_locked(nvs_handle_t h)
{
    esp_err_t err = ESP_OK;
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        const cfg_contact_t *c = &s_cfg.contacts[i];
        char k[12];
        snprintf(k, sizeof(k), "c%d_name", i);
        err |= c->name[0] ? nvs_set_str(h, k, c->name) : erase_key(h, k);
        snprintf(k, sizeof(k), "c%d_num", i);
        err |= c->number[0] ? nvs_set_str(h, k, c->number) : erase_key(h, k);
        snprintf(k, sizeof(k), "c%d_sch", i);
        if (c->sched.enabled || c->sched.nwin || c->sched.tz[0]) {
            sched_blob_t b;
            sched_to_blob(&c->sched, &b);
            err |= nvs_set_blob(h, k, &b, sizeof(b));
        } else {
            err |= erase_key(h, k);
        }
        /* Secrets: mode and email only while the mode is not off. */
        const bool sec = c->secret != CFG_SECRET_OFF && c->email[0];
        snprintf(k, sizeof(k), "c%d_sec", i);
        err |= sec ? nvs_set_u8(h, k, c->secret) : erase_key(h, k);
        snprintf(k, sizeof(k), "c%d_mail", i);
        err |= sec ? nvs_set_str(h, k, c->email) : erase_key(h, k);
        /* 0 is a real choice (classic). Only Default is erased. */
        snprintf(k, sizeof(k), "c%d_rt", i);
        err |= (c->ring == RING_TONE_FOLLOW || !ring_tone_valid(c->ring)) ? erase_key(h, k) : nvs_set_u8(h, k, c->ring);
    }
    return err;
}

bool config_any_contact(const cfg_contact_t *contacts)
{
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        if (contacts[i].number[0]) {
            return true;
        }
    }
    return false;
}

bool config_any_dedicated(const cfg_contact_t *contacts)
{
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        if (contacts[i].secret == CFG_SECRET_DEDICATED) {
            return true;
        }
    }
    return false;
}

static void secret_defaults(cfg_secret_t *s)
{
    memset(s, 0, sizeof(*s));
    s->port = APP_SMTP_PORT_TLS;
    s->security = 0; /* SMTP_TLS */
    s->max_s = APP_SECRET_MAX_S_DEFAULT;
    s->cap_hr = APP_SECRET_CAP_DEFAULT;
}

/* Secret settings: every key optional (firmware before 0.6.0 wrote none). */
static void load_secret(nvs_handle_t h, cfg_secret_t *s)
{
    secret_defaults(s);
    get_str(h, "smtp_host", s->host, sizeof(s->host));
    uint16_t v16 = 0;
    if (nvs_get_u16(h, "smtp_port", &v16) == ESP_OK && v16) {
        s->port = v16;
    }
    uint8_t v8 = 0;
    if (nvs_get_u8(h, "smtp_sec", &v8) == ESP_OK && v8 <= 1) {
        s->security = v8;
    }
    get_str(h, "smtp_user", s->user, sizeof(s->user));
    get_str(h, "smtp_pass", s->pass, sizeof(s->pass));
    get_str(h, "smtp_from", s->from_name, sizeof(s->from_name));
    get_str(h, "kid_name", s->kid_name, sizeof(s->kid_name));
    if (nvs_get_u16(h, "sec_max_s", &v16) == ESP_OK && v16 >= APP_SECRET_MAX_S_LO && v16 <= APP_SECRET_MAX_S_HI) {
        s->max_s = v16;
    }
    if (nvs_get_u8(h, "sec_cap_hr", &v8) == ESP_OK && v8 >= APP_SECRET_CAP_LO && v8 <= APP_SECRET_CAP_HI) {
        s->cap_hr = v8;
    }
    v8 = 0;
    nvs_get_u8(h, "sec_bed", &v8);
    s->bed_ok = v8 == 1;
}

static void load(void)
{
    memset(&s_cfg, 0, sizeof(s_cfg));
    memset(s_extra, 0, sizeof(s_extra));
    memset(s_blocked, 0, sizeof(s_blocked));
    s_grownup = false;
    s_out_any = false;
    s_in_any = false;
    s_approve = 0;
    s_allow_911 = false;
    s_allow_in_approved = false;
    s_allow_out_approved = false;
    s_mdial = 0;
    s_mdial_btn = 9;
    mbedtls_platform_zeroize(s_wifi, sizeof(s_wifi));
    s_nwifi = 0;
    s_cfg.max_call_min = APP_CALL_MAX_MIN_DEFAULT;
    s_cfg.bedtime.start_min = APP_BEDTIME_START_DEFAULT;
    s_cfg.bedtime.end_min = APP_BEDTIME_END_DEFAULT;
    s_cfg.ring_tone = RING_TONE_CLASSIC;
    s_cfg.ring_vol = RING_VOL_DEFAULT;
    s_cfg.ring_low = true;
    s_cfg.mic_boost_db = 9;
    s_cfg.wifi_tx_power = 2;
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        s_cfg.contacts[i].ring = RING_TONE_FOLLOW;
    }
    pins_defaults(&s_cfg.pins);
    secret_defaults(&s_cfg.secret);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return; /* namespace does not exist yet: empty config */
    }
    /* WiFi slots w0..w4; an empty or missing SSID is skipped, so a gap left
     * by an interrupted write cannot hide the slots after it. */
    s_nwifi = 0;
    for (int i = 0; i < CFG_MAX_WIFI; i++) {
        char k[12];
        cfg_wifi_t *w = &s_wifi[s_nwifi];
        snprintf(k, sizeof(k), "w%d_ssid", i);
        get_str(h, k, w->ssid, sizeof(w->ssid));
        snprintf(k, sizeof(k), "w%d_pass", i);
        get_str(h, k, w->pass, sizeof(w->pass));
        if (w->ssid[0]) {
            s_nwifi++;
        } else {
            mbedtls_platform_zeroize(w, sizeof(*w));
        }
    }
    get_str(h, "sip_domain", s_cfg.sip_domain, sizeof(s_cfg.sip_domain));
    get_str(h, "sip_user", s_cfg.sip_user, sizeof(s_cfg.sip_user));
    get_str(h, "sip_pass", s_cfg.sip_pass, sizeof(s_cfg.sip_pass));
    get_str(h, "caller_id", s_cfg.caller_id, sizeof(s_cfg.caller_id));
    get_str(h, "tw_sid", s_cfg.account_sid, sizeof(s_cfg.account_sid));
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        char k[12];
        snprintf(k, sizeof(k), "c%d_name", i);
        get_str(h, k, s_cfg.contacts[i].name, sizeof(s_cfg.contacts[i].name));
        snprintf(k, sizeof(k), "c%d_num", i);
        get_str(h, k, s_cfg.contacts[i].number, sizeof(s_cfg.contacts[i].number));
        load_sched(h, i, &s_cfg.contacts[i].sched);
        uint8_t sec = CFG_SECRET_OFF;
        snprintf(k, sizeof(k), "c%d_sec", i);
        nvs_get_u8(h, k, &sec);
        snprintf(k, sizeof(k), "c%d_mail", i);
        get_str(h, k, s_cfg.contacts[i].email, sizeof(s_cfg.contacts[i].email));
        /* A mode with no email, or one this firmware does not know, is off. */
        s_cfg.contacts[i].secret = sec <= CFG_SECRET_DEDICATED && s_cfg.contacts[i].email[0] ? sec : CFG_SECRET_OFF;
        if (s_cfg.contacts[i].secret == CFG_SECRET_OFF) {
            s_cfg.contacts[i].email[0] = '\0';
        }
        uint8_t rt = RING_TONE_FOLLOW;
        snprintf(k, sizeof(k), "c%d_rt", i);
        if (nvs_get_u8(h, k, &rt) == ESP_OK && rt != RING_TONE_FOLLOW && ring_tone_valid(rt)) {
            s_cfg.contacts[i].ring = rt;
        }
    }
    get_str(h, "tw_key_sid", s_cfg.key_sid, sizeof(s_cfg.key_sid));
    get_str(h, "tw_key_sec", s_cfg.key_secret, sizeof(s_cfg.key_secret));
    get_str(h, "tw_svc", s_cfg.svc_sid, sizeof(s_cfg.svc_sid));
    get_str(h, "tw_env", s_cfg.env_sid, sizeof(s_cfg.env_sid));
    nvs_get_u8(h, "tw_prog", &s_cfg.call_program);
    s_cfg.stir_allow_c = true; /* landlines with no A/B attestation still ring until told otherwise */
    uint8_t policy = 0;
    if (nvs_get_u8(h, "stir_c", &policy) == ESP_OK) {
        s_cfg.stir_allow_c = policy != 0;
    }
    policy = 0;
    if (nvs_get_u8(h, "tw_ded", &policy) == ESP_OK) {
        s_cfg.tw_dedicated = policy == 1;
    }
    uint16_t mc = 0;
    if (nvs_get_u16(h, "max_call_min", &mc) == ESP_OK && mc >= APP_CALL_MAX_MIN_LO && mc <= APP_CALL_MAX_MIN_HI) {
        s_cfg.max_call_min = mc;
    }
    /* Bedtime: every key optional (firmware before 0.4.0 wrote none). */
    uint8_t bon = 0;
    nvs_get_u8(h, "bed_on", &bon);
    s_cfg.bedtime.enabled = bon == 1;
    uint16_t bm = 0;
    if (nvs_get_u16(h, "bed_start", &bm) == ESP_OK && bm < 1440) {
        s_cfg.bedtime.start_min = bm;
    }
    if (nvs_get_u16(h, "bed_end", &bm) == ESP_OK && bm < 1440) {
        s_cfg.bedtime.end_min = bm;
    }
    get_str(h, "home_tz", s_cfg.bedtime.tz, sizeof(s_cfg.bedtime.tz));
    get_str(h, "home_tz_name", s_cfg.bedtime.tz_name, sizeof(s_cfg.bedtime.tz_name));
    load_pins(h, &s_cfg.pins);
    load_secret(h, &s_cfg.secret);
    /* Missing (every phone before 0.7.0), unknown, or a retired Catalan (1)
     * or Spanish (2) value all load as English. The old key is left in NVS
     * until the next language save, which erases it. */
    s_cfg.lang = PROMPT_LANG_EN;
    /* Missing (every phone before 0.7.3) or out of range = off. */
    uint8_t et = 0;
    if (nvs_get_u8(h, "emerg_taps", &et) == ESP_OK && et >= APP_EMERGENCY_TAPS_LO && et <= APP_EMERGENCY_TAPS_HI) {
        s_cfg.emerg_taps = et;
    }
    /* Hook and ringer: missing (every phone before 0.8.0) = not fitted.
     * A pin that is not assignable is ignored, same as a bad pins blob. */
    uint8_t hg = 0;
    if (nvs_get_u8(h, "hook_gpio", &hg) == ESP_OK && pins_is_assignable(hg)) {
        s_cfg.hook_gpio = hg;
    }
    uint8_t hn = 0;
    nvs_get_u8(h, "hook_nc", &hn);
    s_cfg.hook_nc = s_cfg.hook_gpio && hn == 1;
    /* Missing = dial common still on GND. */
    uint8_t d3 = 0;
    nvs_get_u8(h, "dial_3v3", &d3);
    s_cfg.dial_common_3v3 = d3 == 1;
    uint8_t mt = 0;
    nvs_get_u8(h, "mic_tone", &mt);
    s_cfg.mic_test_tone = mt == 1;
    /* A saved choice, including 0 and the old +6 default, wins. +9 is only
     * for a phone that has never stored mic_db. */
    uint8_t mb = 9;
    if (nvs_get_u8(h, "mic_db", &mb) != ESP_OK || (mb != 0 && mb != 3 && mb != 6 && mb != 9 && mb != 12)) {
        mb = 9;
    }
    s_cfg.mic_boost_db = mb;
    /* A saved choice, including Full, wins. Low is only for a phone that
     * has never stored wifi_pwr. */
    uint8_t wp = 2;
    if (nvs_get_u8(h, "wifi_pwr", &wp) != ESP_OK || wp > 2) {
        wp = 2;
    }
    s_cfg.wifi_tx_power = wp;
    uint8_t rb = 0, rw = 0, rd = 0;
    nvs_get_u8(h, "ring_bclk", &rb);
    nvs_get_u8(h, "ring_ws", &rw);
    nvs_get_u8(h, "ring_dout", &rd);
    if (pins_is_assignable(rb) && pins_is_assignable(rw) && pins_is_assignable(rd) && rb != rw && rb != rd &&
        rw != rd) {
        s_cfg.ring_bclk = rb;
        s_cfg.ring_ws = rw;
        s_cfg.ring_dout = rd;
    }
    uint8_t rtone = 0;
    if (nvs_get_u8(h, "ring_tone", &rtone) == ESP_OK && ring_tone_valid(rtone)) {
        s_cfg.ring_tone = rtone;
    }
    uint8_t rvol = 0;
    if (nvs_get_u8(h, "ring_vol", &rvol) == ESP_OK && rvol <= RING_VOL_MAX) {
        s_cfg.ring_vol = rvol;
    }
    uint8_t rlow = 1;
    if (nvs_get_u8(h, "ring_lp", &rlow) == ESP_OK && rlow == 0) {
        s_cfg.ring_low = false;
    }
    uint8_t p = 0;
    nvs_get_u8(h, "provisioned", &p);
    /* Only trust the flag if the SIP account and a contact are really there. */
    s_cfg.provisioned = p == 1 && s_cfg.sip_domain[0] && s_cfg.sip_user[0] && s_cfg.sip_pass[0] &&
                        config_any_contact(s_cfg.contacts);
    uint8_t mode = 0;
    if (nvs_get_u8(h, "pmode", &mode) == ESP_OK) {
        s_grownup = mode == 1;
    }
    mode = 0;
    if (nvs_get_u8(h, "outany", &mode) == ESP_OK) {
        s_out_any = mode == 1;
    }
    mode = 0;
    if (nvs_get_u8(h, "inany", &mode) == ESP_OK) {
        s_in_any = mode == 1;
    }
    mode = 0;
    if (nvs_get_u8(h, "approve", &mode) == ESP_OK && mode >= 1 && mode <= 4) {
        s_approve = mode;
    }
    mode = 0;
    if (nvs_get_u8(h, "allow_911", &mode) == ESP_OK) {
        s_allow_911 = mode == 1;
    }
    mode = 0;
    if (nvs_get_u8(h, "allow_in_ap", &mode) == ESP_OK) {
        s_allow_in_approved = mode == 1;
    }
    mode = 0;
    if (nvs_get_u8(h, "allow_out_ap", &mode) == ESP_OK) {
        s_allow_out_approved = mode == 1;
    }
    mode = 0;
    if (nvs_get_u8(h, "mdial", &mode) == ESP_OK && mode <= 3) {
        s_mdial = mode;
    }
    mode = 9;
    if (nvs_get_u8(h, "mdial_btn", &mode) == ESP_OK && mode < CFG_MAX_CONTACTS) {
        s_mdial_btn = mode;
    }
    size_t nb = sizeof(s_extra);
    if (nvs_get_blob(h, "extras", s_extra, &nb) != ESP_OK || nb != sizeof(s_extra)) {
        memset(s_extra, 0, sizeof(s_extra));
    }
    nb = sizeof(s_blocked);
    if (nvs_get_blob(h, "blocked", s_blocked, &nb) != ESP_OK || nb != sizeof(s_blocked)) {
        memset(s_blocked, 0, sizeof(s_blocked));
    }
    nvs_close(h);
}

static size_t copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strnlen(src, cap - 1) : 0;
    memcpy(dst, src ? src : "", n);
    dst[n] = '\0';
    return n;
}

/* ---------------------------------------------------------------------------
 * WiFi networks
 * ------------------------------------------------------------------------- */

static int wifi_find_locked(const char *ssid)
{
    for (int i = 0; i < s_nwifi; i++) {
        if (strcmp(s_wifi[i].ssid, ssid) == 0) {
            return i;
        }
    }
    return -1;
}

/* Write slots 0..s_nwifi-1 and erase the rest (caller holds the lock). */
static esp_err_t wifi_save_locked(nvs_handle_t h)
{
    esp_err_t err = ESP_OK;
    for (int i = 0; i < CFG_MAX_WIFI; i++) {
        char ks[12], kp[12];
        snprintf(ks, sizeof(ks), "w%d_ssid", i);
        snprintf(kp, sizeof(kp), "w%d_pass", i);
        if (i < s_nwifi) {
            err |= nvs_set_str(h, ks, s_wifi[i].ssid);
            err |= nvs_set_str(h, kp, s_wifi[i].pass);
        } else {
            esp_err_t e = nvs_erase_key(h, ks);
            err |= e == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : e;
            e = nvs_erase_key(h, kp);
            err |= e == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : e;
        }
    }
    return err;
}

static void wifi_drop_locked(int idx)
{
    memmove(&s_wifi[idx], &s_wifi[idx + 1], sizeof(s_wifi[0]) * (size_t)(s_nwifi - idx - 1));
    s_nwifi--;
    mbedtls_platform_zeroize(&s_wifi[s_nwifi], sizeof(s_wifi[0]));
}

/* Add or update in RAM (caller holds the lock and saves). */
static esp_err_t wifi_add_locked(const char *ssid, const char *pass, const char *evict_except, bool *updated)
{
    int idx = wifi_find_locked(ssid);
    if (updated) {
        *updated = idx >= 0;
    }
    if (idx < 0) {
        if (s_nwifi == CFG_MAX_WIFI) {
            if (!evict_except) {
                return ESP_ERR_NO_MEM;
            }
            int victim = 0;
            while (victim < s_nwifi && strcmp(s_wifi[victim].ssid, evict_except) == 0) {
                victim++;
            }
            ESP_LOGW(TAG, "WiFi list full: forgetting the oldest network \"%s\"", s_wifi[victim].ssid);
            wifi_drop_locked(victim);
        }
        idx = s_nwifi++;
        copy_str(s_wifi[idx].ssid, sizeof(s_wifi[idx].ssid), ssid);
    }
    mbedtls_platform_zeroize(s_wifi[idx].pass, sizeof(s_wifi[idx].pass));
    copy_str(s_wifi[idx].pass, sizeof(s_wifi[idx].pass), pass);
    return ESP_OK;
}

/*
 * Firmware before multi-network support kept one network in wifi_ssid /
 * wifi_pass. Move it into the list (unless it is there already), commit,
 * and only then erase the old keys, so a power cut at any point leaves the
 * network in at least one place and the next boot finishes the job.
 */
static void migrate_legacy_wifi(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    cfg_wifi_t old = {0};
    get_str(h, "wifi_ssid", old.ssid, sizeof(old.ssid));
    get_str(h, "wifi_pass", old.pass, sizeof(old.pass));
    size_t n = 0;
    bool any_key = nvs_get_str(h, "wifi_ssid", NULL, &n) == ESP_OK || nvs_get_str(h, "wifi_pass", NULL, &n) == ESP_OK;
    if (!any_key) {
        nvs_close(h);
        return;
    }
    esp_err_t err = ESP_OK;
    lock();
    if (old.ssid[0] && wifi_find_locked(old.ssid) < 0) {
        /* The network the older firmware was using is the newest one. */
        err = wifi_add_locked(old.ssid, old.pass, "", NULL);
        if (err == ESP_OK) {
            err = wifi_save_locked(h);
        }
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        s_gen++;
        ESP_LOGI(TAG, "moved the saved WiFi network into the network list (%s)", esp_err_to_name(err));
    }
    unlock();
    if (err == ESP_OK) {
        esp_err_t e1 = nvs_erase_key(h, "wifi_ssid");
        esp_err_t e2 = nvs_erase_key(h, "wifi_pass");
        if ((e1 == ESP_OK || e1 == ESP_ERR_NVS_NOT_FOUND) && (e2 == ESP_OK || e2 == ESP_ERR_NVS_NOT_FOUND)) {
            nvs_commit(h);
        }
    }
    nvs_close(h);
    mbedtls_platform_zeroize(&old, sizeof(old));
}

static bool wifi_args_ok(const char *ssid, const char *pass)
{
    size_t sl = ssid ? strlen(ssid) : 0;
    size_t pl = pass ? strlen(pass) : 0;
    return sl >= 1 && sl <= 32 && pl <= 64;
}

int config_wifi_count(void)
{
    lock();
    int n = s_nwifi;
    unlock();
    return n;
}

int config_wifi_get(cfg_wifi_t *out, int max)
{
    lock();
    int n = s_nwifi < max ? s_nwifi : max;
    memcpy(out, s_wifi, sizeof(s_wifi[0]) * (size_t)n);
    unlock();
    return n;
}

int config_wifi_list(cfg_wifi_info_t *out, int max)
{
    lock();
    int n = s_nwifi < max ? s_nwifi : max;
    for (int i = 0; i < n; i++) {
        strlcpy(out[i].ssid, s_wifi[i].ssid, sizeof(out[i].ssid));
        out[i].secured = s_wifi[i].pass[0] != '\0';
    }
    unlock();
    return n;
}

bool config_wifi_has(const char *ssid)
{
    lock();
    bool r = wifi_find_locked(ssid) >= 0;
    unlock();
    return r;
}

esp_err_t config_wifi_add(const char *ssid, const char *pass, const char *evict_except, bool *updated)
{
    if (!wifi_args_ok(ssid, pass)) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    lock();
    err = wifi_add_locked(ssid, pass ? pass : "", evict_except, updated);
    if (err == ESP_OK) {
        err = wifi_save_locked(h);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        s_gen++;
    }
    int n = s_nwifi;
    unlock();
    nvs_close(h);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "WiFi network \"%s\" saved (%d of %d)", ssid, n, CFG_MAX_WIFI);
    } else if (err != ESP_ERR_NO_MEM) {
        ESP_LOGE(TAG, "saving WiFi network failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t config_wifi_remove(const char *ssid)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    lock();
    int idx = wifi_find_locked(ssid);
    if (idx < 0) {
        err = ESP_ERR_NOT_FOUND;
    } else if (s_nwifi <= 1) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        wifi_drop_locked(idx);
        err = wifi_save_locked(h);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        s_gen++;
    }
    unlock();
    nvs_close(h);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "WiFi network \"%s\" removed", ssid);
    }
    return err;
}

esp_err_t config_replace_wifi(const cfg_wifi_t *list, int n)
{
    if (!list || n < 1 || n > CFG_MAX_WIFI) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < n; i++) {
        if (!wifi_args_ok(list[i].ssid, list[i].pass)) {
            return ESP_ERR_INVALID_ARG;
        }
        for (int j = 0; j < i; j++) {
            if (strcmp(list[i].ssid, list[j].ssid) == 0) {
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    lock();
    mbedtls_platform_zeroize(s_wifi, sizeof(s_wifi));
    memcpy(s_wifi, list, sizeof(s_wifi[0]) * (size_t)n);
    s_nwifi = n;
    err = wifi_save_locked(h);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "replacing WiFi list failed: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "WiFi list replaced (%d network%s)", n, n == 1 ? "" : "s");
    return ESP_OK;
}

/* secrets.h.example placeholders are not real values. */
static bool __attribute__((unused)) is_placeholder(const char *v)
{
    return !v[0] || strstr(v, "your-") || strstr(v, "yourname.") || strcmp(v, "sip-credential-password") == 0;
}

/* Seed empty NVS from secrets.h (bench boards). After a factory reset this
 * runs again on the next boot, so a board built with secrets.h comes back
 * configured; build without secrets.h to test the real setup flow. */
static void seed_from_secrets(void)
{
#ifdef WIFI_SSID
    if (config_wifi_count() == 0 && !is_placeholder(WIFI_SSID)) {
        ESP_LOGI(TAG, "seeding WiFi credentials from secrets.h");
        config_wifi_add(WIFI_SSID, WIFI_PASS, NULL, NULL);
    }
#endif
#if defined(SIP_DOMAIN) && defined(SIP_USER) && defined(SIP_PASSWORD) && defined(TEST_DEST_NUMBER)
    if (!s_cfg.provisioned && !is_placeholder(SIP_DOMAIN) && !is_placeholder(SIP_PASSWORD)) {
        ESP_LOGI(TAG, "seeding SIP account and contact 0 from secrets.h");
        cfg_contact_t c = {0};
        copy_str(c.name, sizeof(c.name), "Test");
        copy_str(c.number, sizeof(c.number), TEST_DEST_NUMBER);
#ifdef CALLER_ID
        const char *cid = CALLER_ID;
#else
        const char *cid = "";
#endif
        static cfg_contact_t all[CFG_MAX_CONTACTS]; /* several KB: not on the main task stack */
        all[0] = c;
        config_set_twilio("", SIP_DOMAIN, SIP_USER, SIP_PASSWORD, cid, all);
    }
#endif
}

void config_store_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    assert(s_lock);
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    lock();
    load();
    unlock();
    migrate_legacy_wifi();
    seed_from_secrets();

    const int nw = config_wifi_count();
    ESP_LOGI(TAG, "config: wifi %d network%s%s, twilio %s, numbers key %s", nw, nw == 1 ? "" : "s",
             nw ? "" : " (NOT SET)",
             s_cfg.provisioned ? "provisioned" : "NOT SET UP", config_has_twilio_key() ? "yes" : "no");
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        const char *n = s_cfg.contacts[i].number;
        size_t nl = strlen(n);
        if (nl) {
            ESP_LOGI(TAG, "contact %d: ...%s, schedule %s", i, nl > 4 ? n + nl - 4 : n,
                     s_cfg.contacts[i].sched.enabled ? "on" : "off (always available)");
        }
    }
    ESP_LOGI(TAG, "pins: %u button%s", s_cfg.pins.count, s_cfg.pins.count == 1 ? "" : "s");
    int nsec = 0;
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        nsec += s_cfg.contacts[i].secret != CFG_SECRET_OFF;
    }
    ESP_LOGI(TAG, "secret messages: email %s, %d button%s", s_cfg.secret.host[0] && s_cfg.secret.user[0] &&
             s_cfg.secret.pass[0] ? "set up" : "not set up", nsec, nsec == 1 ? "" : "s");
    if (s_cfg.bedtime.enabled) {
        ESP_LOGI(TAG, "bedtime: %02u:%02u to %02u:%02u, home time zone \"%s\"", s_cfg.bedtime.start_min / 60u,
                 s_cfg.bedtime.start_min % 60u, s_cfg.bedtime.end_min / 60u, s_cfg.bedtime.end_min % 60u,
                 s_cfg.bedtime.tz);
    } else {
        ESP_LOGI(TAG, "bedtime: off");
    }
    s_persist = xSemaphoreCreateMutex();
    assert(s_persist);
    if (xTaskCreate(policy_flush_task, "cfgflush", 3072, NULL, 2, &s_flush) != pdPASS) {
        ESP_LOGE(TAG, "call-policy flush task failed");
        s_flush = NULL;
    }
    s_nvs_mu = xSemaphoreCreateMutex();
    s_nvs_done = xSemaphoreCreateBinary();
    assert(s_nvs_mu && s_nvs_done);
    if (app_task_create(nvs_worker, "nvsio", APP_NVS_STACK, NULL, 5, &s_nvs_task, 0, APP_TASK_INTERNAL) != pdPASS) {
        ESP_LOGE(TAG, "NVS helper task failed (out of internal RAM)");
        s_nvs_task = NULL;
    }
    char code[4];
    config_call_policy_code(code);
    ESP_LOGI(TAG, "calls: %s", s_grownup ? code : "kid");
}

void config_get(app_cfg_t *out)
{
    lock();
    *out = s_cfg;
    unlock();
}

void config_wipe(app_cfg_t *c)
{
    mbedtls_platform_zeroize(c, sizeof(*c));
}

bool config_has_wifi(void)
{
    return config_wifi_count() > 0;
}

bool config_is_provisioned(void)
{
    lock();
    bool r = s_cfg.provisioned;
    unlock();
    return r;
}

uint32_t config_generation(void)
{
    lock();
    uint32_t g = s_gen;
    unlock();
    return g;
}

bool config_get_contact(int idx, cfg_contact_t *out)
{
    if (idx < 0 || idx >= CFG_MAX_CONTACTS) {
        return false;
    }
    lock();
    *out = s_cfg.contacts[idx];
    unlock();
    return out->number[0] != '\0';
}

typedef struct {
    const char *account_sid;
    const char *sip_domain;
    const char *sip_user;
    const char *sip_pass;
    const char *caller_id;
    const cfg_contact_t *contacts;
} set_twilio_args_t;

static esp_err_t config_set_twilio_nvs(void *v)
{
    const set_twilio_args_t *a = v;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    lock();
    copy_str(s_cfg.account_sid, sizeof(s_cfg.account_sid), a->account_sid);
    copy_str(s_cfg.sip_domain, sizeof(s_cfg.sip_domain), a->sip_domain);
    copy_str(s_cfg.sip_user, sizeof(s_cfg.sip_user), a->sip_user);
    copy_str(s_cfg.sip_pass, sizeof(s_cfg.sip_pass), a->sip_pass);
    copy_str(s_cfg.caller_id, sizeof(s_cfg.caller_id), a->caller_id);
    memcpy(s_cfg.contacts, a->contacts, sizeof(s_cfg.contacts));
    err |= nvs_set_str(h, "tw_sid", s_cfg.account_sid);
    err |= nvs_set_str(h, "sip_domain", s_cfg.sip_domain);
    err |= nvs_set_str(h, "sip_user", s_cfg.sip_user);
    err |= nvs_set_str(h, "sip_pass", s_cfg.sip_pass);
    err |= nvs_set_str(h, "caller_id", s_cfg.caller_id);
    err |= save_contacts_locked(h);
    err |= nvs_set_u8(h, "provisioned", 1);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    s_cfg.provisioned = err == ESP_OK && config_any_contact(s_cfg.contacts);
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving Twilio config failed");
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t config_set_twilio(const char *account_sid, const char *sip_domain, const char *sip_user,
                            const char *sip_pass, const char *caller_id, const cfg_contact_t *contacts)
{
    set_twilio_args_t a = {account_sid, sip_domain, sip_user, sip_pass, caller_id, contacts};
    return nvs_call(config_set_twilio_nvs, &a);
}

typedef struct {
    const char *sip_user;
    const char *sip_pass;
} set_sip_login_args_t;

static esp_err_t config_set_sip_login_nvs(void *v)
{
    const set_sip_login_args_t *a = v;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    lock();
    copy_str(s_cfg.sip_user, sizeof(s_cfg.sip_user), a->sip_user);
    copy_str(s_cfg.sip_pass, sizeof(s_cfg.sip_pass), a->sip_pass);
    err |= nvs_set_str(h, "sip_user", s_cfg.sip_user);
    err |= nvs_set_str(h, "sip_pass", s_cfg.sip_pass);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving SIP login failed");
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t config_set_sip_login(const char *sip_user, const char *sip_pass)
{
    set_sip_login_args_t a = {sip_user, sip_pass};
    return nvs_call(config_set_sip_login_nvs, &a);
}

static esp_err_t config_set_contacts_nvs(void *v)
{
    const cfg_contact_t *contacts = v;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    lock();
    memcpy(s_cfg.contacts, contacts, sizeof(s_cfg.contacts));
    err = save_contacts_locked(h);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    s_cfg.provisioned = s_cfg.provisioned && config_any_contact(s_cfg.contacts);
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving contacts failed");
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t config_set_contacts(const cfg_contact_t *contacts)
{
    return nvs_call(config_set_contacts_nvs, (void *)contacts);
}

/* Set (non-empty) or erase (empty) one string key. */
static esp_err_t put_str(nvs_handle_t h, const char *key, const char *val)
{
    return val && val[0] ? nvs_set_str(h, key, val) : erase_key(h, key);
}

esp_err_t config_set_account(const char *account_sid, const char *sip_domain, const char *sip_user,
                             const char *sip_pass, const char *caller_id, bool provisioned)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    lock();
    copy_str(s_cfg.account_sid, sizeof(s_cfg.account_sid), account_sid);
    copy_str(s_cfg.sip_domain, sizeof(s_cfg.sip_domain), sip_domain);
    copy_str(s_cfg.sip_user, sizeof(s_cfg.sip_user), sip_user);
    if (sip_pass) {
        copy_str(s_cfg.sip_pass, sizeof(s_cfg.sip_pass), sip_pass);
    }
    copy_str(s_cfg.caller_id, sizeof(s_cfg.caller_id), caller_id);
    err |= put_str(h, "tw_sid", s_cfg.account_sid);
    err |= put_str(h, "sip_domain", s_cfg.sip_domain);
    err |= put_str(h, "sip_user", s_cfg.sip_user);
    if (sip_pass) {
        err |= put_str(h, "sip_pass", s_cfg.sip_pass);
    }
    err |= put_str(h, "caller_id", s_cfg.caller_id);
    err |= nvs_set_u8(h, "provisioned", provisioned ? 1 : 0);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    if (err == ESP_OK) {
        s_cfg.provisioned = provisioned;
    }
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving Twilio identity failed");
        return ESP_FAIL;
    }
    return ESP_OK;
}

typedef struct {
    const char *key_sid;
    const char *key_secret;
    const char *svc_sid;
    const char *env_sid;
} set_twilio_key_args_t;

static esp_err_t config_set_twilio_key_nvs(void *v)
{
    const set_twilio_key_args_t *a = v;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    lock();
    copy_str(s_cfg.key_sid, sizeof(s_cfg.key_sid), a->key_sid);
    copy_str(s_cfg.key_secret, sizeof(s_cfg.key_secret), a->key_secret);
    copy_str(s_cfg.svc_sid, sizeof(s_cfg.svc_sid), a->svc_sid);
    copy_str(s_cfg.env_sid, sizeof(s_cfg.env_sid), a->env_sid);
    err |= put_str(h, "tw_key_sid", s_cfg.key_sid);
    err |= put_str(h, "tw_key_sec", s_cfg.key_secret);
    err |= put_str(h, "tw_svc", s_cfg.svc_sid);
    err |= put_str(h, "tw_env", s_cfg.env_sid);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving the Twilio key failed");
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t config_set_twilio_key(const char *key_sid, const char *key_secret, const char *svc_sid,
                                const char *env_sid)
{
    set_twilio_key_args_t a = {key_sid, key_secret, svc_sid, env_sid};
    return nvs_call(config_set_twilio_key_nvs, &a);
}

static esp_err_t config_set_call_program_nvs(void *v)
{
    const uint8_t version = *(const uint8_t *)v;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    lock();
    err = nvs_set_u8(h, "tw_prog", version);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    if (err == ESP_OK) {
        s_cfg.call_program = version;
    }
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving the call program version failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t config_set_call_program(uint8_t version)
{
    return nvs_call(config_set_call_program_nvs, &version);
}

typedef struct {
    bool dedicated;
    bool stir_allow_c;
} set_call_policy_args_t;

static esp_err_t config_set_call_policy_nvs(void *v)
{
    const set_call_policy_args_t *a = v;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    lock();
    err = nvs_set_u8(h, "tw_ded", a->dedicated ? 1 : 0);
    err |= nvs_set_u8(h, "stir_c", a->stir_allow_c ? 1 : 0);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    if (err == ESP_OK) {
        s_cfg.tw_dedicated = a->dedicated;
        s_cfg.stir_allow_c = a->stir_allow_c;
    }
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving the call policy failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t config_set_call_policy(bool dedicated, bool stir_allow_c)
{
    set_call_policy_args_t a = {dedicated, stir_allow_c};
    return nvs_call(config_set_call_policy_nvs, &a);
}

uint16_t config_max_call_minutes(void)
{
    lock();
    uint16_t m = s_cfg.max_call_min;
    unlock();
    return m;
}

esp_err_t config_set_max_call_minutes(unsigned minutes)
{
    if (minutes < APP_CALL_MAX_MIN_LO || minutes > APP_CALL_MAX_MIN_HI) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    lock();
    err = nvs_set_u16(h, "max_call_min", (uint16_t)minutes);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    if (err == ESP_OK) {
        s_cfg.max_call_min = (uint16_t)minutes;
    }
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving the call length failed: %s", esp_err_to_name(err));
    }
    return err;
}

uint8_t config_lang(void)
{
    return PROMPT_LANG_EN;
}

esp_err_t config_set_lang(uint8_t lang)
{
    /* English, and the retired Catalan/Spanish numbers, all store English. */
    if (lang != PROMPT_LANG_EN && lang != PROMPT_LANG_CA && lang != PROMPT_LANG_ES) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    lock();
    err = erase_key(h, "lang");
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    if (err == ESP_OK) {
        s_cfg.lang = PROMPT_LANG_EN;
    }
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving the language failed: %s", esp_err_to_name(err));
    }
    return err;
}

uint8_t config_emergency_taps(void)
{
    lock();
    uint8_t t = s_cfg.emerg_taps;
    unlock();
    return t;
}

esp_err_t config_set_emergency_taps(unsigned taps)
{
    if (taps != 0 && (taps < APP_EMERGENCY_TAPS_LO || taps > APP_EMERGENCY_TAPS_HI)) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    lock();
    err = taps == 0 ? erase_key(h, "emerg_taps") : nvs_set_u8(h, "emerg_taps", (uint8_t)taps);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    if (err == ESP_OK) {
        s_cfg.emerg_taps = (uint8_t)taps;
    }
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving the emergency presses failed: %s", esp_err_to_name(err));
    }
    return err;
}

void config_get_bedtime(cfg_bedtime_t *out)
{
    lock();
    *out = s_cfg.bedtime;
    unlock();
}

esp_err_t config_set_bedtime(const cfg_bedtime_t *b)
{
    if (b->start_min >= 1440 || b->end_min >= 1440) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    cfg_bedtime_t nb = {.enabled = b->enabled, .start_min = b->start_min, .end_min = b->end_min};
    copy_str(nb.tz, sizeof(nb.tz), b->tz);
    copy_str(nb.tz_name, sizeof(nb.tz_name), b->tz_name);
    lock();
    err |= nvs_set_u8(h, "bed_on", nb.enabled ? 1 : 0);
    err |= nvs_set_u16(h, "bed_start", nb.start_min);
    err |= nvs_set_u16(h, "bed_end", nb.end_min);
    err |= put_str(h, "home_tz", nb.tz);
    err |= put_str(h, "home_tz_name", nb.tz_name);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    if (err == ESP_OK) {
        s_cfg.bedtime = nb;
    }
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving bedtime failed: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    return ESP_OK;
}

void config_get_pins(cfg_pins_t *out)
{
    lock();
    *out = s_cfg.pins;
    unlock();
}

esp_err_t config_set_pins(const cfg_pins_t *pins, int *slot)
{
    if (pins->count < 1 || pins->count > CFG_MAX_CONTACTS) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    pins_blob_t b;
    memset(&b, -1, sizeof(b));
    b.version = PINS_BLOB_VERSION;
    b.count = pins->count;
    memcpy(b.button, pins->button, sizeof(pins->button));
    memcpy(b.lamp, pins->lamp, sizeof(pins->lamp));
    lock();
    /* A slot that loses its button must not still call someone or keep a
     * secret mode (checked under the lock, against the contacts as saved
     * right now). */
    for (int i = pins->count; i < CFG_MAX_CONTACTS; i++) {
        if (s_cfg.contacts[i].number[0] || s_cfg.contacts[i].secret != CFG_SECRET_OFF) {
            if (slot) {
                *slot = i;
            }
            unlock();
            nvs_close(h);
            return ESP_ERR_INVALID_STATE;
        }
    }
    err = nvs_set_blob(h, "pins", &b, sizeof(b));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    if (err == ESP_OK) {
        s_cfg.pins = *pins;
    }
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving pins failed: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    return ESP_OK;
}

void config_get_secret(cfg_secret_t *out)
{
    lock();
    *out = s_cfg.secret;
    unlock();
}

void config_secret_opts(cfg_secret_opts_t *out)
{
    lock();
    const cfg_secret_t *s = &s_cfg.secret;
    out->configured = s->host[0] && s->user[0] && s->pass[0];
    out->bed_ok = s->bed_ok;
    out->cap_hr = s->cap_hr;
    out->max_s = s->max_s;
    unlock();
}

esp_err_t config_set_secret(const cfg_secret_t *in, bool keep_pass)
{
    if (in->max_s < APP_SECRET_MAX_S_LO || in->max_s > APP_SECRET_MAX_S_HI || in->cap_hr < APP_SECRET_CAP_LO ||
        in->cap_hr > APP_SECRET_CAP_HI || in->security > 1 || !in->port) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    cfg_secret_t ns = *in;
    lock();
    if (keep_pass) {
        memcpy(ns.pass, s_cfg.secret.pass, sizeof(ns.pass));
    }
    err |= put_str(h, "smtp_host", ns.host);
    err |= nvs_set_u16(h, "smtp_port", ns.port);
    err |= nvs_set_u8(h, "smtp_sec", ns.security);
    err |= put_str(h, "smtp_user", ns.user);
    if (!keep_pass) {
        err |= put_str(h, "smtp_pass", ns.pass);
    }
    err |= put_str(h, "smtp_from", ns.from_name);
    err |= put_str(h, "kid_name", ns.kid_name);
    err |= nvs_set_u16(h, "sec_max_s", ns.max_s);
    err |= nvs_set_u8(h, "sec_cap_hr", ns.cap_hr);
    err |= ns.bed_ok ? nvs_set_u8(h, "sec_bed", 1) : erase_key(h, "sec_bed");
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    if (err == ESP_OK) {
        s_cfg.secret = ns;
    }
    s_gen++;
    unlock();
    nvs_close(h);
    mbedtls_platform_zeroize(&ns, sizeof(ns));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving the secret message settings failed: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t put_gpio(nvs_handle_t h, const char *key, uint8_t gpio)
{
    return gpio ? nvs_set_u8(h, key, gpio) : erase_key(h, key);
}

void config_get_hook(uint8_t *gpio, bool *nc)
{
    lock();
    if (gpio) {
        *gpio = s_cfg.hook_gpio;
    }
    if (nc) {
        *nc = s_cfg.hook_nc;
    }
    unlock();
}

void config_get_ringer(uint8_t *bclk, uint8_t *ws, uint8_t *dout)
{
    lock();
    if (bclk) {
        *bclk = s_cfg.ring_bclk;
    }
    if (ws) {
        *ws = s_cfg.ring_ws;
    }
    if (dout) {
        *dout = s_cfg.ring_dout;
    }
    unlock();
}

esp_err_t config_set_hook_ringer(uint8_t hook_gpio, bool hook_nc, uint8_t bclk, uint8_t ws, uint8_t dout)
{
    const bool hook_ok = hook_gpio == 0 || pins_is_assignable(hook_gpio);
    const bool ring_off = bclk == 0 && ws == 0 && dout == 0;
    const bool ring_ok = ring_off || (pins_is_assignable(bclk) && pins_is_assignable(ws) && pins_is_assignable(dout) &&
                                      bclk != ws && bclk != dout && ws != dout);
    if (!hook_ok || !ring_ok) {
        return ESP_ERR_INVALID_ARG;
    }
    if (hook_gpio && (hook_gpio == bclk || hook_gpio == ws || hook_gpio == dout)) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = put_gpio(h, "hook_gpio", hook_gpio);
    err |= hook_gpio && hook_nc ? nvs_set_u8(h, "hook_nc", 1) : erase_key(h, "hook_nc");
    err |= put_gpio(h, "ring_bclk", bclk);
    err |= put_gpio(h, "ring_ws", ws);
    err |= put_gpio(h, "ring_dout", dout);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    lock();
    if (err == ESP_OK) {
        s_cfg.hook_gpio = hook_gpio;
        s_cfg.hook_nc = hook_gpio && hook_nc;
        s_cfg.ring_bclk = bclk;
        s_cfg.ring_ws = ws;
        s_cfg.ring_dout = dout;
    }
    s_gen++;
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving the hook switch / ringer failed: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    return ESP_OK;
}

bool config_dial_common_3v3(void)
{
    lock();
    const bool on = s_cfg.dial_common_3v3;
    unlock();
    return on;
}

esp_err_t config_set_dial_common_3v3(bool on)
{
    lock();
    const bool cur = s_cfg.dial_common_3v3;
    unlock();
    if (cur == on) {
        return ESP_OK;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = on ? nvs_set_u8(h, "dial_3v3", 1) : erase_key(h, "dial_3v3");
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    lock();
    if (err == ESP_OK) {
        s_cfg.dial_common_3v3 = on;
        s_gen++;
    }
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving dial common failed: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    return ESP_OK;
}

bool config_mic_test_tone(void)
{
    lock();
    const bool on = s_cfg.mic_test_tone;
    unlock();
    return on;
}

esp_err_t config_set_mic_test_tone(bool on)
{
    lock();
    const bool cur = s_cfg.mic_test_tone;
    unlock();
    if (cur == on) {
        return ESP_OK;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = on ? nvs_set_u8(h, "mic_tone", 1) : erase_key(h, "mic_tone");
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    lock();
    if (err == ESP_OK) {
        s_cfg.mic_test_tone = on;
        s_gen++;
    }
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving the mic test tone failed: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    return ESP_OK;
}

static bool mic_boost_ok(uint8_t db)
{
    return db == 0 || db == 3 || db == 6 || db == 9 || db == 12;
}

uint8_t config_mic_boost_db(void)
{
    lock();
    const uint8_t db = s_cfg.mic_boost_db;
    unlock();
    return mic_boost_ok(db) ? db : 9;
}

esp_err_t config_set_mic_boost_db(uint8_t db)
{
    if (!mic_boost_ok(db)) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    const uint8_t cur = s_cfg.mic_boost_db;
    unlock();
    if (cur == db) {
        return ESP_OK;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u8(h, "mic_db", db);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    lock();
    if (err == ESP_OK) {
        s_cfg.mic_boost_db = db;
        s_gen++;
    }
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving the mic boost failed: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    return ESP_OK;
}

const char *config_wifi_tx_power_name(uint8_t mode)
{
    switch (mode) {
    case 1:
        return "medium";
    case 2:
        return "low";
    default:
        return "full";
    }
}

int config_wifi_tx_power_from_name(const char *name)
{
    if (!name) {
        return -1;
    }
    if (strcmp(name, "full") == 0) {
        return 0;
    }
    if (strcmp(name, "medium") == 0) {
        return 1;
    }
    if (strcmp(name, "low") == 0) {
        return 2;
    }
    return -1;
}

uint8_t config_wifi_tx_power(void)
{
    lock();
    const uint8_t mode = s_cfg.wifi_tx_power;
    unlock();
    return mode <= 2 ? mode : 2;
}

esp_err_t config_set_wifi_tx_power(uint8_t mode)
{
    if (mode > 2) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    const uint8_t cur = s_cfg.wifi_tx_power;
    unlock();
    if (cur == mode) {
        return ESP_OK;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u8(h, "wifi_pwr", mode);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    lock();
    if (err == ESP_OK) {
        s_cfg.wifi_tx_power = mode;
        s_gen++;
    }
    unlock();
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving the Wi-Fi power failed: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t config_set_ring(uint8_t tone, uint8_t volume)
{
    if (!ring_tone_valid(tone) || volume > RING_VOL_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = tone == RING_TONE_CLASSIC ? erase_key(h, "ring_tone") : nvs_set_u8(h, "ring_tone", tone);
    err |= volume == RING_VOL_DEFAULT ? erase_key(h, "ring_vol") : nvs_set_u8(h, "ring_vol", volume);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    lock();
    if (err == ESP_OK) {
        s_cfg.ring_tone = tone;
        s_cfg.ring_vol = volume;
    }
    s_gen++;
    unlock();
    nvs_close(h);
    return err == ESP_OK ? ESP_OK : ESP_FAIL;
}

esp_err_t config_set_ring_volume(uint8_t volume)
{
    if (volume > RING_VOL_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    const uint8_t cur = s_cfg.ring_vol;
    unlock();
    if (cur == volume) {
        return ESP_OK;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = volume == RING_VOL_DEFAULT ? erase_key(h, "ring_vol") : nvs_set_u8(h, "ring_vol", volume);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    lock();
    if (err == ESP_OK) {
        s_cfg.ring_vol = volume;
    }
    unlock();
    nvs_close(h);
    return err == ESP_OK ? ESP_OK : ESP_FAIL;
}

esp_err_t config_set_ring_low_power(bool on)
{
    lock();
    const bool cur = s_cfg.ring_low;
    unlock();
    if (cur == on) {
        return ESP_OK;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = on ? erase_key(h, "ring_lp") : nvs_set_u8(h, "ring_lp", 0);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    lock();
    if (err == ESP_OK) {
        s_cfg.ring_low = on;
    }
    unlock();
    nvs_close(h);
    return err == ESP_OK ? ESP_OK : ESP_FAIL;
}

uint8_t config_ring_volume(void)
{
    lock();
    const uint8_t v = s_cfg.ring_vol;
    unlock();
    return v <= RING_VOL_MAX ? v : RING_VOL_DEFAULT;
}

bool config_ring_low_power(void)
{
    lock();
    const bool on = s_cfg.ring_low;
    unlock();
    return on;
}

int config_ring_for_contact(int contact)
{
    lock();
    int contact_tone = RING_TONE_FOLLOW;
    if (contact >= 0 && contact < CFG_MAX_CONTACTS) {
        contact_tone = s_cfg.contacts[contact].ring;
    }
    const int id = ring_resolve(contact_tone, s_cfg.ring_tone);
    unlock();
    return id;
}

uint8_t config_slot_secret(int idx, char *email, size_t len)
{
    if (idx < 0 || idx >= CFG_MAX_CONTACTS) {
        if (email && len) {
            email[0] = '\0';
        }
        return CFG_SECRET_OFF;
    }
    lock();
    const uint8_t m = s_cfg.contacts[idx].secret;
    if (email && len) {
        strlcpy(email, s_cfg.contacts[idx].email, len);
    }
    unlock();
    return m;
}

bool config_has_twilio_key(void)
{
    lock();
    bool r = s_cfg.key_sid[0] && s_cfg.key_secret[0] && s_cfg.svc_sid[0] && s_cfg.env_sid[0];
    unlock();
    return r;
}

esp_err_t config_factory_reset(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_erase_all(h);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    lock();
    s_grownup = false;
    s_out_any = false;
    s_in_any = false;
    s_approve = 0;
    s_allow_911 = false;
    s_allow_in_approved = false;
    s_allow_out_approved = false;
    s_mdial = 0;
    s_mdial_btn = 9;
    memset(s_extra, 0, sizeof(s_extra));
    memset(s_blocked, 0, sizeof(s_blocked));
    mbedtls_platform_zeroize(&s_cfg, sizeof(s_cfg));
    mbedtls_platform_zeroize(s_wifi, sizeof(s_wifi));
    s_nwifi = 0;
    s_cfg.max_call_min = APP_CALL_MAX_MIN_DEFAULT;
    s_cfg.bedtime.start_min = APP_BEDTIME_START_DEFAULT;
    s_cfg.bedtime.end_min = APP_BEDTIME_END_DEFAULT;
    s_cfg.ring_tone = RING_TONE_CLASSIC;
    s_cfg.ring_vol = RING_VOL_DEFAULT;
    s_cfg.ring_low = true;
    s_cfg.mic_boost_db = 9;
    s_cfg.wifi_tx_power = 2;
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        s_cfg.contacts[i].ring = RING_TONE_FOLLOW;
    }
    pins_defaults(&s_cfg.pins);
    secret_defaults(&s_cfg.secret);
    s_gen++;
    unlock();
    ESP_LOGW(TAG, "factory reset: config erased (%s)", esp_err_to_name(err));
    return err;
}

void config_set_boot_why(const char *why)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (why && why[0]) {
        nvs_set_str(h, "boot_why", why);
    } else {
        erase_key(h, "boot_why");
    }
    nvs_commit(h);
    nvs_close(h);
}

void config_take_boot_why(char *out, size_t len)
{
    if (!out || len == 0) {
        return;
    }
    out[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    size_t n = len;
    if (nvs_get_str(h, "boot_why", out, &n) != ESP_OK) {
        out[0] = '\0';
    }
    erase_key(h, "boot_why");
    nvs_commit(h);
    nvs_close(h);
}

/* ---------------------------------------------------------------------------
 * Call policy (kid / grownup, extra allow list, rejected incoming calls)
 * ------------------------------------------------------------------------- */

static bool canon_number(const char *in, char *out, size_t n)
{
    const call_target_kind_t kind = call_target_parse(in ? in : "", out, n);
    return kind == CALL_TARGET_PSTN || kind == CALL_TARGET_PEER || kind == CALL_TARGET_EMERGENCY;
}

static int find_extra_locked(const char *number)
{
    for (int i = 0; i < CFG_MAX_EXTRA; i++) {
        if (s_extra[i].number[0] && strcmp(s_extra[i].number, number) == 0) {
            return i;
        }
    }
    return -1;
}

static int find_blocked_locked(const char *number)
{
    for (int i = 0; i < CFG_MAX_BLOCKED; i++) {
        if (s_blocked[i].number[0] && strcmp(s_blocked[i].number, number) == 0) {
            return i;
        }
    }
    return -1;
}

static void persist_policy(void)
{
    if (!s_persist) {
        return;
    }
    xSemaphoreTake(s_persist, portMAX_DELAY);
    cfg_extra_t extra[CFG_MAX_EXTRA];
    cfg_blocked_t blocked[CFG_MAX_BLOCKED];
    uint8_t grown, out_any, in_any, approve, allow_911, allow_in, allow_out;
    lock();
    memcpy(extra, s_extra, sizeof(extra));
    memcpy(blocked, s_blocked, sizeof(blocked));
    grown = s_grownup ? 1 : 0;
    out_any = s_out_any ? 1 : 0;
    in_any = s_in_any ? 1 : 0;
    approve = s_approve;
    allow_911 = s_allow_911 ? 1 : 0;
    allow_in = s_allow_in_approved ? 1 : 0;
    allow_out = s_allow_out_approved ? 1 : 0;
    atomic_store(&s_policy_dirty, false);
    unlock();
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        esp_err_t err = nvs_set_u8(h, "pmode", grown);
        err |= nvs_set_u8(h, "outany", out_any);
        err |= nvs_set_u8(h, "inany", in_any);
        err |= nvs_set_u8(h, "approve", approve);
        err |= allow_911 ? nvs_set_u8(h, "allow_911", 1) : erase_key(h, "allow_911");
        err |= allow_in ? nvs_set_u8(h, "allow_in_ap", 1) : erase_key(h, "allow_in_ap");
        err |= allow_out ? nvs_set_u8(h, "allow_out_ap", 1) : erase_key(h, "allow_out_ap");
        err |= nvs_set_blob(h, "extras", extra, sizeof(extra));
        err |= nvs_set_blob(h, "blocked", blocked, sizeof(blocked));
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "call policy was not saved: %s", esp_err_to_name(err));
        }
    }
    xSemaphoreGive(s_persist);
}

static void mark_policy_dirty(void)
{
    atomic_store(&s_policy_dirty, true);
    if (s_flush) {
        xTaskNotifyGive(s_flush);
    }
}

static void policy_flush_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        do {
            persist_policy();
        } while (atomic_load(&s_policy_dirty));
    }
}

bool config_is_grownup(void)
{
    lock();
    const bool r = s_grownup;
    unlock();
    return r;
}

bool config_out_any(void)
{
    lock();
    const bool r = s_grownup && s_out_any;
    unlock();
    return r;
}

bool config_in_any(void)
{
    lock();
    const bool r = s_grownup && s_in_any;
    unlock();
    return r;
}

void config_call_policy_get(bool *grownup, bool *out_any, bool *in_any)
{
    lock();
    if (grownup) {
        *grownup = s_grownup;
    }
    if (out_any) {
        *out_any = s_out_any;
    }
    if (in_any) {
        *in_any = s_in_any;
    }
    unlock();
}

void config_call_policy_code(char out[4])
{
    lock();
    /* Level 3 still asks before an unlisted call, but Twilio has to allow
     * that outgoing call. Incoming stays on the saved choice. */
    const bool out_any = s_out_any || s_approve == 3;
    call_policy_code(s_grownup, out_any, s_in_any, out);
    unlock();
}

esp_err_t config_set_phone_mode(bool grownup, bool out_any, bool in_any)
{
    lock();
    s_grownup = grownup;
    s_out_any = out_any;
    s_in_any = in_any;
    s_approve = !grownup ? 1 : (out_any && in_any ? 4 : (out_any ? 0 : 2));
    s_gen++;
    unlock();
    persist_policy();
    char code[4];
    config_call_policy_code(code);
    ESP_LOGI(TAG, "calls set to %s", code);
    return ESP_OK;
}

int config_extra_list(cfg_extra_t *out, int max)
{
    if (!out || max <= 0) {
        return 0;
    }
    lock();
    int n = 0;
    for (int i = 0; i < CFG_MAX_EXTRA && n < max; i++) {
        if (s_extra[i].number[0]) {
            out[n++] = s_extra[i];
        }
    }
    unlock();
    return n;
}

esp_err_t config_extra_add(const char *name, const char *number)
{
    char canon[20];
    if (!canon_number(number, canon, sizeof(canon))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (call_is_911(canon) && !config_allow_911()) {
        return ESP_ERR_INVALID_ARG;
    }
    char label[24];
    memset(label, 0, sizeof(label));
    const char *src = name && name[0] ? name : "Caller";
    size_t i = 0;
    while (src[i] && i + 1 < sizeof(label)) {
        label[i] = src[i];
        i++;
    }
    label[i] = '\0';
    lock();
    int slot = find_extra_locked(canon);
    if (slot < 0) {
        for (int e = 0; e < CFG_MAX_EXTRA; e++) {
            if (!s_extra[e].number[0]) {
                slot = e;
                break;
            }
        }
    }
    if (slot < 0) {
        unlock();
        return ESP_ERR_NO_MEM;
    }
    memset(&s_extra[slot], 0, sizeof(s_extra[slot]));
    memcpy(s_extra[slot].name, label, sizeof(label));
    strlcpy(s_extra[slot].number, canon, sizeof(s_extra[slot].number));
    s_gen++;
    unlock();
    persist_policy();
    return ESP_OK;
}

esp_err_t config_extra_remove(const char *number)
{
    char canon[20];
    if (!canon_number(number, canon, sizeof(canon))) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    const int slot = find_extra_locked(canon);
    if (slot >= 0) {
        memset(&s_extra[slot], 0, sizeof(s_extra[slot]));
        s_gen++;
    }
    unlock();
    if (slot >= 0) {
        persist_policy();
    }
    return slot >= 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

int config_blocked_list(cfg_blocked_t *out, int max)
{
    if (!out || max <= 0) {
        return 0;
    }
    lock();
    int n = 0;
    for (int i = 0; i < CFG_MAX_BLOCKED && n < max; i++) {
        if (s_blocked[i].number[0]) {
            out[n++] = s_blocked[i];
        }
    }
    unlock();
    return n;
}

void config_blocked_note(const char *number)
{
    char canon[20];
    if (!canon_number(number, canon, sizeof(canon))) {
        return;
    }
    uint32_t now = 0;
    const time_t t = time(NULL);
    if (t > 1700000000) {
        now = (uint32_t)t;
    }
    lock();
    int slot = find_blocked_locked(canon);
    if (slot < 0) {
        for (int i = 0; i < CFG_MAX_BLOCKED; i++) {
            if (!s_blocked[i].number[0]) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < CFG_MAX_BLOCKED; i++) {
            if (s_blocked[i].last_unix < s_blocked[slot].last_unix) {
                slot = i;
            }
        }
        memset(&s_blocked[slot], 0, sizeof(s_blocked[slot]));
    }
    if (!s_blocked[slot].number[0]) {
        strlcpy(s_blocked[slot].number, canon, sizeof(s_blocked[slot].number));
    }
    if (s_blocked[slot].count < 65535) {
        s_blocked[slot].count++;
    }
    s_blocked[slot].last_unix = now;
    unlock();
    mark_policy_dirty();
}

esp_err_t config_blocked_dismiss(const char *number)
{
    char canon[20];
    if (!canon_number(number, canon, sizeof(canon))) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    const int slot = find_blocked_locked(canon);
    if (slot >= 0) {
        memset(&s_blocked[slot], 0, sizeof(s_blocked[slot]));
    }
    unlock();
    if (slot >= 0) {
        persist_policy();
    }
    return slot >= 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static void copy_lists_locked(char (*contacts)[20], int *nc, char (*extras)[20], int *ne)
{
    *nc = 0;
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        if (s_cfg.contacts[i].number[0]) {
            memcpy(contacts[*nc], s_cfg.contacts[i].number, 20);
            (*nc)++;
        }
    }
    *ne = 0;
    for (int i = 0; i < CFG_MAX_EXTRA; i++) {
        if (s_extra[i].number[0]) {
            memcpy(extras[*ne], s_extra[i].number, 20);
            (*ne)++;
        }
    }
}

bool config_call_out_ok(const char *target)
{
    char contacts[CFG_MAX_CONTACTS][20];
    char extras[CFG_MAX_EXTRA][20];
    int nc = 0, ne = 0;
    lock();
    const bool grown = s_grownup;
    const bool any = s_out_any;
    const int level = s_approve ? s_approve : (grown ? 2 : 1);
    const bool allow_911 = s_allow_911;
    const bool out_approved = s_allow_out_approved;
    copy_lists_locked(contacts, &nc, extras, &ne);
    unlock();
    return call_approve_out_ok(level, grown, any, target, contacts, nc, extras, ne, allow_911, out_approved);
}

bool config_call_listed(const char *target)
{
    char contacts[CFG_MAX_CONTACTS][20];
    char extras[CFG_MAX_EXTRA][20];
    int nc = 0, ne = 0;
    lock();
    copy_lists_locked(contacts, &nc, extras, &ne);
    unlock();
    return call_allow_match(target, contacts, nc) >= 0 || call_allow_match(target, extras, ne) >= 0;
}

int config_approve_level(void)
{
    lock();
    int level = s_approve;
    if (level < 1 || level > 4) {
        level = s_grownup ? 2 : 1;
    }
    if (s_grownup && s_out_any && s_in_any) {
        level = 4;
    }
    unlock();
    return level;
}

bool config_add_by_prompt(void)
{
    return config_approve_level() == 3 && config_is_grownup();
}

esp_err_t config_set_approve_level(int level)
{
    if (level < 1 || level > 4) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    s_approve = (uint8_t)level;
    if (level == 1) {
        s_grownup = false;
    } else if (level == 4) {
        s_grownup = true;
        s_out_any = true;
        s_in_any = true;
    } else {
        s_grownup = true;
        s_out_any = false;
    }
    s_gen++;
    unlock();
    persist_policy();
    char code[4];
    config_call_policy_code(code);
    ESP_LOGI(TAG, "approval level %d, calls %s", level, code);
    return ESP_OK;
}

bool config_allow_911(void)
{
    lock();
    const bool r = s_allow_911;
    unlock();
    return r;
}

esp_err_t config_set_allow_911(bool on)
{
    lock();
    s_allow_911 = on;
    s_gen++;
    unlock();
    persist_policy();
    ESP_LOGI(TAG, "911 calls %s", on ? "on" : "off");
    return ESP_OK;
}

bool config_allow_in_approved(void)
{
    lock();
    const bool r = s_allow_in_approved;
    unlock();
    return r;
}

bool config_allow_out_approved(void)
{
    lock();
    const bool r = s_allow_out_approved;
    unlock();
    return r;
}

esp_err_t config_set_allow_in_approved(bool on)
{
    lock();
    s_allow_in_approved = on;
    s_gen++;
    unlock();
    persist_policy();
    ESP_LOGI(TAG, "kid inbound approved list %s", on ? "on" : "off");
    return ESP_OK;
}

esp_err_t config_set_allow_out_approved(bool on)
{
    lock();
    s_allow_out_approved = on;
    s_gen++;
    unlock();
    persist_policy();
    ESP_LOGI(TAG, "kid outbound approved list %s", on ? "on" : "off");
    return ESP_OK;
}

void config_manual_dial_get(uint8_t *trigger, uint8_t *slot)
{
    lock();
    if (trigger) {
        *trigger = s_mdial;
    }
    if (slot) {
        *slot = s_mdial_btn;
    }
    unlock();
}

static esp_err_t nvs_write_manual_dial(void *arg)
{
    (void)arg;
    uint8_t trigger, slot;
    lock();
    trigger = s_mdial;
    slot = s_mdial_btn;
    unlock();
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = trigger ? nvs_set_u8(h, "mdial", trigger) : erase_key(h, "mdial");
    err |= slot != 9 ? nvs_set_u8(h, "mdial_btn", slot) : erase_key(h, "mdial_btn");
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t config_set_manual_dial(uint8_t trigger, uint8_t slot)
{
    if (trigger > 3 || slot >= CFG_MAX_CONTACTS) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    s_mdial = trigger;
    s_mdial_btn = slot;
    s_gen++;
    unlock();
    const esp_err_t err = nvs_call(nvs_write_manual_dial, NULL);
    ESP_LOGI(TAG, "manual dial trigger %u slot %u", trigger, slot);
    return err;
}

bool config_call_in_ok(const char *caller)
{
    char contacts[CFG_MAX_CONTACTS][20];
    char extras[CFG_MAX_EXTRA][20];
    int nc = 0, ne = 0;
    lock();
    const bool grown = s_grownup;
    const bool any = s_in_any;
    const bool in_approved = s_allow_in_approved;
    copy_lists_locked(contacts, &nc, extras, &ne);
    unlock();
    return call_policy_in_ok(grown, any, caller, contacts, nc, extras, ne, in_approved);
}
