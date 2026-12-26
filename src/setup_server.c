#include "setup_server.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_http_server.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include "mdns.h"

#include "app_config.h"
#include "approve_call.h"
#include "audio_engine.h"
#include "boot_diag.h"
#include "call_allow.h"
#include "config_store.h"
#include "health.h"
#include "hook.h"
#include "hwtest.h"
#include "log_buf.h"
#include "manual_dial.h"
#include "modes.h"
#include "ota_update.h"
#include "pins.h"
#include "prompts.h"
#include "ring_store.h"
#include "ringer.h"
#include "ringtone.h"
#include "schedule.h"
#include "secret.h"
#include "settings_backup.h"
#include "sip.h"
#include "smtp.h"
#include "twilio_provision.h"
#include "usb_audio.h"
#include "wav.h"
#include "wifi.h"

static const char *TAG = "setup";

extern const char page_start[] asm("_binary_setup_page_html_start");
extern const char page_end[] asm("_binary_setup_page_html_end");
extern const char log_page_start[] asm("_binary_log_page_html_start");
extern const char log_page_end[] asm("_binary_log_page_html_end");
extern const char hwtest_page_start[] asm("_binary_hwtest_page_html_start");
extern const char hwtest_page_end[] asm("_binary_hwtest_page_html_end");

/* ---------------------------------------------------------------------------
 * Request guards
 * ------------------------------------------------------------------------- */

/* Host must be our mDNS name or a dotted IPv4 literal (optionally :port). */
static bool host_ok(httpd_req_t *req)
{
    char host[64];
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) {
        return true; /* HTTP/1.0 client without Host: nothing to rebind */
    }
    char *colon = strchr(host, ':');
    if (colon) {
        *colon = '\0';
    }
    if (strcasecmp(host, APP_HOSTNAME ".local") == 0 || strcasecmp(host, APP_HOSTNAME) == 0) {
        return true;
    }
    for (const char *p = host; *p; p++) {
        if (!isdigit((unsigned char)*p) && *p != '.') {
            return false;
        }
    }
    return host[0] != '\0';
}

static esp_err_t send_json(httpd_req_t *req, const char *status, cJSON *obj)
{
    char *s = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, s ? s : "{}");
    cJSON_free(s);
    return err;
}

static esp_err_t send_msg(httpd_req_t *req, const char *status, bool ok, const char *msg)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    if (msg) {
        cJSON_AddStringToObject(o, ok ? "message" : "error", msg);
    }
    return send_json(req, status, o);
}

/* Guards for POST: Host check, JSON content type. */
static bool post_ok(httpd_req_t *req)
{
    if (!host_ok(req)) {
        send_msg(req, "403 Forbidden", false, "bad host");
        return false;
    }
    char ct[48] = "";
    httpd_req_get_hdr_value_str(req, "Content-Type", ct, sizeof(ct));
    if (strncasecmp(ct, "application/json", 16) != 0) {
        send_msg(req, "415 Unsupported Media Type", false, "send application/json");
        return false;
    }
    return true;
}

/* Read the whole body (max APP_HTTP_MAX_BODY). Caller frees (and wipes). */
static char *read_body(httpd_req_t *req)
{
    if (req->content_len == 0 || req->content_len > APP_HTTP_MAX_BODY) {
        return NULL;
    }
    /* Prefer PSRAM so a POST does not split the internal heap. */
    char *b = heap_caps_calloc(1, (size_t)req->content_len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) {
        b = calloc(1, req->content_len + 1);
    }
    if (!b) {
        return NULL;
    }
    size_t got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, b + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            free(b);
            return NULL;
        }
        got += (size_t)r;
    }
    return b;
}

/* ---------------------------------------------------------------------------
 * Handlers
 * ------------------------------------------------------------------------- */

static esp_err_t h_page(httpd_req_t *req)
{
    if (!host_ok(req)) {
        return send_msg(req, "403 Forbidden", false, "bad host");
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    return httpd_resp_send(req, page_start, page_end - page_start - 1);
}

static void add_hhmm(cJSON *o, const char *key, unsigned minute)
{
    char hm[16];
    minute %= 1440u;
    snprintf(hm, sizeof(hm), "%02u:%02u", minute / 60u, minute % 60u);
    cJSON_AddStringToObject(o, key, hm);
}

/* Bedtime settings plus the live state (asleep now or not). */
static void bedtime_json(cJSON *o, const cfg_bedtime_t *b)
{
    cJSON_AddBoolToObject(o, "enabled", b->enabled);
    add_hhmm(o, "start", b->start_min);
    add_hhmm(o, "end", b->end_min);
    cJSON_AddStringToObject(o, "tz", b->tz);
    cJSON_AddStringToObject(o, "tz_name", b->tz_name);
    bedtime_state_t bs;
    schedule_bedtime_eval(b, &bs);
    cJSON_AddBoolToObject(o, "scheduled", bs.scheduled);
    cJSON_AddBoolToObject(o, "active", bs.active);
}

static cJSON *contact_json(const cfg_contact_t *ct)
{
    static const char *days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    cJSON *ci = cJSON_CreateObject();
    cJSON_AddStringToObject(ci, "name", ct->name);
    cJSON_AddStringToObject(ci, "number", ct->number);
    const cfg_schedule_t *sc = &ct->sched;
    cJSON *js = cJSON_AddObjectToObject(ci, "schedule");
    cJSON_AddBoolToObject(js, "enabled", sc->enabled);
    cJSON_AddStringToObject(js, "tz", sc->tz);
    cJSON_AddStringToObject(js, "tz_name", sc->tz_name);
    cJSON *wins = cJSON_AddArrayToObject(js, "windows");
    for (int w = 0; w < sc->nwin && w < CFG_MAX_WINDOWS; w++) {
        cJSON *jw = cJSON_CreateObject();
        cJSON_AddNumberToObject(jw, "days", sc->win[w].days);
        cJSON_AddNumberToObject(jw, "start", sc->win[w].start_min);
        cJSON_AddNumberToObject(jw, "end", sc->win[w].end_min);
        cJSON_AddItemToArray(wins, jw);
    }
    static const char *modes[] = {"off", "hold", "dedicated"};
    cJSON_AddStringToObject(ci, "secret", ct->secret <= CFG_SECRET_DEDICATED ? modes[ct->secret] : "off");
    cJSON_AddStringToObject(ci, "email", ct->email);
    if (ct->ring == RING_TONE_FOLLOW || !ring_tone_valid(ct->ring)) {
        cJSON_AddStringToObject(ci, "ringtone", "default");
    } else {
        cJSON_AddNumberToObject(ci, "ringtone", ct->ring);
    }
    sched_state_t st;
    schedule_eval(sc, &st);
    cJSON_AddBoolToObject(ci, "available", ct->number[0] && st.available);
    cJSON_AddBoolToObject(ci, "scheduled", st.scheduled);
    if (st.has_next) {
        cJSON *n = cJSON_AddObjectToObject(ci, "next");
        cJSON_AddStringToObject(n, "day", days[st.next_wday]);
        add_hhmm(n, "time", (unsigned)st.next_minute);
    }
    return ci;
}

/* WiFi state plus the saved networks (SSIDs only, never a password). */
static void wifi_json(cJSON *w)
{
    char ssid[33], ip[16] = "";
    int rssi = 0;
    bool up = wifi_current(ssid, sizeof(ssid), &rssi);
    cJSON_AddBoolToObject(w, "connected", up);
    cJSON_AddStringToObject(w, "state", wifi_state_name());
    cJSON_AddStringToObject(w, "ssid", ssid);
    if (up) {
        cJSON_AddNumberToObject(w, "rssi", rssi);
    }
    if (wifi_get_ip(ip, sizeof(ip))) {
        cJSON_AddStringToObject(w, "ip", ip);
    }
    cfg_wifi_info_t nets[CFG_MAX_WIFI];
    int n = config_wifi_list(nets, CFG_MAX_WIFI);
    cJSON_AddNumberToObject(w, "max", CFG_MAX_WIFI);
    const uint32_t now = wifi_uptime_s();
    cJSON_AddNumberToObject(w, "uptime_s", now);
    cJSON *arr = cJSON_AddArrayToObject(w, "saved");
    for (int i = 0; i < n; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "ssid", nets[i].ssid);
        cJSON_AddBoolToObject(e, "secured", nets[i].secured);
        cJSON_AddBoolToObject(e, "connected", up && strcmp(nets[i].ssid, ssid) == 0);
        wifi_net_info_t ni;
        bool scanned = false;
        wifi_net_info(nets[i].ssid, &ni, &scanned);
        if (scanned) {
            cJSON_AddBoolToObject(e, "in_last_scan", ni.in_scan);
        }
        if (ni.ever_seen) {
            cJSON_AddNumberToObject(e, "last_rssi", ni.rssi);
            cJSON_AddNumberToObject(e, "last_seen_ago_s", now - ni.seen_s);
        }
        if (ni.tried) {
            char txt[64];
            wifi_result_text(ni.result, ni.reason, txt, sizeof(txt));
            cJSON_AddStringToObject(e, "last_result", wifi_result_key(ni.result));
            cJSON_AddStringToObject(e, "last_text", txt);
            cJSON_AddNumberToObject(e, "last_reason", ni.reason);
            cJSON_AddNumberToObject(e, "last_try_ago_s", now - ni.try_s);
        }
        cJSON_AddItemToArray(arr, e);
    }
    wifi_attempt_t att[8];
    int na = wifi_attempts(att, 8);
    cJSON *aa = cJSON_AddArrayToObject(w, "attempts");
    for (int i = 0; i < na; i++) {
        char txt[64];
        wifi_result_text(att[i].result, att[i].reason, txt, sizeof(txt));
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "ssid", att[i].ssid);
        if (att[i].seen) {
            cJSON_AddNumberToObject(e, "rssi", att[i].rssi);
        }
        cJSON_AddStringToObject(e, "result", wifi_result_key(att[i].result));
        cJSON_AddStringToObject(e, "text", txt);
        cJSON_AddNumberToObject(e, "reason", att[i].reason);
        cJSON_AddNumberToObject(e, "at_s", att[i].at_s);
        cJSON_AddNumberToObject(e, "ago_s", now - att[i].at_s);
        if (att[i].improv) {
            cJSON_AddBoolToObject(e, "improv", true);
        }
        cJSON_AddItemToArray(aa, e);
    }
}

/* Button and light pins: {max, assignable: [gpio...], buttons: [{button,
 * lamp}]}, lamp -1 = no light. */
static void pins_json(cJSON *o, const cfg_pins_t *p)
{
    int all[APP_NUM_ASSIGNABLE];
    const int n = pins_assignable(all, APP_NUM_ASSIGNABLE);
    cJSON_AddNumberToObject(o, "max", CFG_MAX_CONTACTS);
    cJSON_AddItemToObject(o, "assignable", cJSON_CreateIntArray(all, n));
    cJSON *arr = cJSON_AddArrayToObject(o, "buttons");
    for (int i = 0; i < p->count && i < CFG_MAX_CONTACTS; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddNumberToObject(e, "button", p->button[i]);
        cJSON_AddNumberToObject(e, "lamp", p->lamp[i]);
        cJSON_AddItemToArray(arr, e);
    }
}

/* Secret message settings (never the password, only whether one is saved)
 * and the last secret / test email. */
static void secret_json(cJSON *o, const cfg_secret_t *s)
{
    cJSON_AddBoolToObject(o, "configured", s->host[0] && s->user[0] && s->pass[0]);
    cJSON_AddStringToObject(o, "smtp_host", s->host);
    cJSON_AddNumberToObject(o, "smtp_port", s->port);
    cJSON_AddStringToObject(o, "smtp_security", s->security ? "starttls" : "tls");
    cJSON_AddStringToObject(o, "smtp_user", s->user);
    cJSON_AddBoolToObject(o, "has_password", s->pass[0] != '\0');
    cJSON_AddStringToObject(o, "from_name", s->from_name);
    cJSON_AddStringToObject(o, "kid_name", s->kid_name);
    cJSON_AddNumberToObject(o, "max_seconds", s->max_s);
    cJSON_AddNumberToObject(o, "max_seconds_lo", APP_SECRET_MAX_S_LO);
    cJSON_AddNumberToObject(o, "max_seconds_hi", APP_SECRET_MAX_S_HI);
    cJSON_AddNumberToObject(o, "hourly_cap", s->cap_hr);
    cJSON_AddNumberToObject(o, "hourly_cap_lo", APP_SECRET_CAP_LO);
    cJSON_AddNumberToObject(o, "hourly_cap_hi", APP_SECRET_CAP_HI);
    cJSON_AddBoolToObject(o, "bedtime_ok", s->bed_ok);
    secret_status_json(o);
}

static esp_err_t h_status(httpd_req_t *req)
{
    if (!host_ok(req)) {
        return send_msg(req, "403 Forbidden", false, "bad host");
    }
    /* Setup state before the contacts: a run saves the contacts before it
     * reports done, so "done" here always comes with the new contacts. */
    cJSON *setup = cJSON_CreateObject();
    twilio_provision_status_json(setup);
    /* Several KB with CFG_MAX_CONTACTS slots: heap, not the server stack. */
    app_cfg_t *c = malloc(sizeof(app_cfg_t));
    if (!c) {
        cJSON_Delete(setup);
        return send_msg(req, "503 Service Unavailable", false, "The phone is busy. Try again.");
    }
    config_get(c);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "firmware", esp_app_get_description()->version);
    const esp_partition_t *running = esp_ota_get_running_partition();
    cJSON_AddStringToObject(o, "firmware_slot", running ? running->label : "");
    cJSON *boot = cJSON_AddObjectToObject(o, "boot");
    cJSON_AddStringToObject(boot, "code", health_boot_code());
    cJSON_AddStringToObject(boot, "text", health_boot_text());
    cJSON_AddStringToObject(boot, "detail", boot_diag_detail());
    cJSON_AddNumberToObject(boot, "count", boot_diag_count());
    cJSON_AddNumberToObject(boot, "prev_uptime_s", boot_diag_prev_uptime_s());

    wifi_json(cJSON_AddObjectToObject(o, "wifi"));

    /* Numbers are the parent's own data on their own network; secrets never. */
    cJSON *t = cJSON_AddObjectToObject(o, "twilio");
    cJSON_AddBoolToObject(t, "provisioned", c->provisioned);
    cJSON_AddStringToObject(t, "caller_id", c->caller_id);
    cJSON_AddStringToObject(t, "sip_domain", c->sip_domain);
    cJSON_AddStringToObject(t, "account_sid", c->account_sid);
    cJSON_AddStringToObject(t, "sip_user", c->sip_user);
    char want_user[33];
    twilio_sip_username(want_user, sizeof(want_user));
    /* Set up by older firmware (shared "handset1" login): a full setup run
     * moves it to its own login. */
    cJSON_AddBoolToObject(t, "login_current", strcmp(c->sip_user, want_user) == 0);
    /* Set up before the current call program (twilio/voice.js and its voice
     * clip): only a full setup run installs the new one. */
    cJSON_AddBoolToObject(t, "program_current", c->call_program >= APP_TW_PROGRAM_VERSION);
    /* Only whether the restricted numbers key exists; never the key itself. */
    const bool numbers_key = c->key_sid[0] && c->key_secret[0] && c->svc_sid[0] && c->env_sid[0];
    cJSON_AddBoolToObject(t, "numbers_key", numbers_key);
    /* Contact-list sync with Twilio: synced, syncing, or failed. */
    const cJSON *setup_state = cJSON_GetObjectItem(setup, "state");
    const char *sst = cJSON_IsString(setup_state) ? setup_state->valuestring : "idle";
    const char *sync = "none";
    if (c->provisioned) {
        if (strcmp(sst, "running") == 0) {
            sync = "syncing";
        } else if (strcmp(sst, "failed") == 0 || !numbers_key) {
            sync = "failed";
        } else {
            sync = "synced";
        }
    }
    cJSON_AddStringToObject(t, "sync", sync);
    if (strcmp(sync, "failed") == 0) {
        const cJSON *setup_err = cJSON_GetObjectItem(setup, "error");
        if (cJSON_IsString(setup_err) && setup_err->valuestring[0]) {
            cJSON_AddStringToObject(t, "sync_error", setup_err->valuestring);
        } else if (!numbers_key) {
            cJSON_AddStringToObject(t, "sync_error",
                                    "This phone has no limited Twilio key. Press Run setup again once.");
        } else {
            cJSON_AddStringToObject(t, "sync_error", "Twilio was not updated.");
        }
        const cJSON *needs = cJSON_GetObjectItem(setup, "needs_token");
        cJSON_AddBoolToObject(t, "sync_needs_setup", cJSON_IsTrue(needs) || !numbers_key);
    }
    const char *reg = "off";
    switch (sip_reg_state()) {
    case SIP_REG_TRYING: reg = "trying"; break;
    case SIP_REG_OK: reg = "ok"; break;
    case SIP_REG_FAILED: reg = "failed"; break;
    case SIP_REG_OFF: break;
    }
    cJSON_AddStringToObject(t, "registered", reg);
    cJSON_AddBoolToObject(t, "dedicated", c->tw_dedicated);
    cJSON_AddBoolToObject(t, "stir_allow_c", c->stir_allow_c);
    /* One slot per wired button (and any slot further on that still has a
     * number or a secret mode, which config_set_pins never leaves behind). */
    int nslots = c->pins.count;
    for (int i = nslots; i < CFG_MAX_CONTACTS; i++) {
        if (c->contacts[i].number[0] || c->contacts[i].secret != CFG_SECRET_OFF) {
            nslots = i + 1;
        }
    }
    cJSON *contacts = cJSON_AddArrayToObject(t, "contacts");
    for (int i = 0; i < nslots; i++) {
        cJSON_AddItemToArray(contacts, contact_json(&c->contacts[i]));
    }
    cJSON *set = cJSON_AddObjectToObject(o, "settings");
    cJSON_AddNumberToObject(set, "max_call_minutes", c->max_call_min);
    cJSON_AddNumberToObject(set, "max_call_minutes_lo", APP_CALL_MAX_MIN_LO);
    cJSON_AddNumberToObject(set, "max_call_minutes_hi", APP_CALL_MAX_MIN_HI);
    cJSON_AddStringToObject(set, "lang", prompt_lang_code((prompt_lang_t)c->lang));
    cJSON_AddNumberToObject(set, "emergency_taps", c->emerg_taps);
    cJSON_AddNumberToObject(set, "emergency_taps_lo", APP_EMERGENCY_TAPS_LO);
    cJSON_AddNumberToObject(set, "emergency_taps_hi", APP_EMERGENCY_TAPS_HI);
    cJSON_AddNumberToObject(set, "emergency_gap_ms", APP_EMERGENCY_GAP_MS);
    int em_slot;
    int64_t em_ago;
    if (app_emergency_last(&em_slot, &em_ago)) {
        cJSON *em = cJSON_AddObjectToObject(set, "emergency_last");
        cJSON_AddNumberToObject(em, "slot", em_slot);
        cJSON_AddNumberToObject(em, "ago_s", (double)(em_ago / 1000));
    }
    bool grownup = false, out_any = false, in_any = false;
    config_call_policy_get(&grownup, &out_any, &in_any);
    cJSON *calling = cJSON_AddObjectToObject(o, "calling");
    cJSON_AddBoolToObject(calling, "grownup", grownup);
    cJSON_AddBoolToObject(calling, "out_any", out_any);
    cJSON_AddBoolToObject(calling, "in_any", in_any);
    cJSON_AddNumberToObject(calling, "approve", config_approve_level());
    cJSON_AddBoolToObject(calling, "allow_911", config_allow_911());
    cJSON_AddBoolToObject(calling, "allow_in_approved", config_allow_in_approved());
    cJSON_AddBoolToObject(calling, "allow_out_approved", config_allow_out_approved());
    uint8_t md_trig = 0, md_slot = MD_DEFAULT_SLOT;
    config_manual_dial_get(&md_trig, &md_slot);
    cJSON_AddNumberToObject(calling, "manual_dial", md_trig);
    cJSON_AddNumberToObject(calling, "manual_dial_slot", md_slot);
    cJSON_AddBoolToObject(calling, "prompt", config_add_by_prompt());
    if (approve_call_busy()) {
        cJSON_AddStringToObject(calling, "asking", approve_call_number());
    }
    cfg_extra_t extras[CFG_MAX_EXTRA];
    const int nextra = config_extra_list(extras, CFG_MAX_EXTRA);
    cJSON *xa = cJSON_AddArrayToObject(calling, "extra");
    for (int i = 0; i < nextra; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "name", extras[i].name);
        cJSON_AddStringToObject(e, "number", extras[i].number);
        cJSON_AddItemToArray(xa, e);
    }
    cfg_blocked_t blocked[CFG_MAX_BLOCKED];
    const int nblocked = config_blocked_list(blocked, CFG_MAX_BLOCKED);
    cJSON *ba = cJSON_AddArrayToObject(calling, "blocked");
    for (int i = 0; i < nblocked; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "number", blocked[i].number);
        cJSON_AddNumberToObject(e, "count", blocked[i].count);
        cJSON_AddNumberToObject(e, "last", blocked[i].last_unix);
        cJSON_AddItemToArray(ba, e);
    }
    bedtime_json(cJSON_AddObjectToObject(o, "bedtime"), &c->bedtime);
    pins_json(cJSON_AddObjectToObject(o, "pins"), &c->pins);
    cJSON *hw = cJSON_AddObjectToObject(o, "hardware");
    cJSON *hk = cJSON_AddObjectToObject(hw, "hook");
    cJSON_AddNumberToObject(hk, "gpio", c->hook_gpio);
    cJSON_AddBoolToObject(hk, "nc", c->hook_nc);
    cJSON *rg = cJSON_AddObjectToObject(hw, "ringer");
    cJSON_AddNumberToObject(rg, "bclk", c->ring_bclk);
    cJSON_AddNumberToObject(rg, "ws", c->ring_ws);
    cJSON_AddNumberToObject(rg, "dout", c->ring_dout);
    cJSON_AddNumberToObject(rg, "tone", c->ring_tone);
    cJSON_AddNumberToObject(rg, "volume", c->ring_vol);
    cJSON_AddBoolToObject(rg, "low_power", c->ring_low);
    cJSON_AddBoolToObject(rg, "earpiece", ringer_earpiece());
    cJSON_AddNumberToObject(rg, "volume_default", RING_VOL_DEFAULT);
    cJSON_AddNumberToObject(rg, "max_seconds", RING_WAV_MAX_SECONDS);
    cJSON_AddNumberToObject(rg, "max_bytes", RING_FILE_MAX);
    cJSON *builtins = cJSON_AddArrayToObject(rg, "builtins");
    for (int i = 0; i < ring_builtin_count(); i++) {
        cJSON *t = cJSON_CreateObject();
        cJSON_AddNumberToObject(t, "id", i);
        cJSON_AddStringToObject(t, "name", ring_tone_name(i));
        cJSON_AddItemToArray(builtins, t);
    }
    cJSON *custom = cJSON_AddArrayToObject(rg, "custom");
    for (int i = 0; i < RING_CUSTOM_SLOTS; i++) {
        ring_slot_info_t info;
        ring_store_info(i, &info);
        cJSON *t = cJSON_CreateObject();
        cJSON_AddNumberToObject(t, "slot", i + 1);
        cJSON_AddNumberToObject(t, "id", ring_custom_id(i));
        cJSON_AddStringToObject(t, "name", info.name);
        const double seconds = info.rate ? (double)info.samples / (double)info.rate : 0;
        cJSON_AddNumberToObject(t, "seconds", seconds);
        cJSON_AddBoolToObject(t, "empty", info.kind == 0);
        cJSON_AddItemToArray(custom, t);
    }
    cfg_pins_t pre;
    pins_preset_case10(&pre);
    const bool preset10 = c->pins.count == pre.count && memcmp(c->pins.button, pre.button, sizeof(pre.button)) == 0 &&
                          memcmp(c->pins.lamp, pre.lamp, sizeof(pre.lamp)) == 0 &&
                          c->hook_gpio == APP_PRESET_10_HOOK_GPIO && !c->hook_nc &&
                          c->ring_bclk == APP_PRESET_10_I2S_BCLK && c->ring_ws == APP_PRESET_10_I2S_WS &&
                          c->ring_dout == APP_PRESET_10_I2S_DOUT;
    cJSON_AddBoolToObject(hw, "preset10", preset10);
    cJSON_AddBoolToObject(hw, "dial_common_3v3", c->dial_common_3v3);
    cJSON_AddBoolToObject(hw, "mic_test_tone", c->mic_test_tone);
    cJSON_AddNumberToObject(hw, "mic_boost_db", c->mic_boost_db);
    cJSON_AddStringToObject(hw, "wifi_power", config_wifi_tx_power_name(c->wifi_tx_power));
    secret_json(cJSON_AddObjectToObject(o, "secret"), &c->secret);
    config_wipe(c);
    free(c);
    cJSON_AddBoolToObject(o, "time_synced", schedule_time_synced());

    cJSON_AddBoolToObject(o, "handset", usb_audio_handset_connected());

    cJSON *call = cJSON_AddObjectToObject(o, "call");
    cJSON_AddStringToObject(call, "state", sip_call_state_name(sip_call_state()));
    sip_result_t r;
    sip_last_result(&r);
    cJSON *last = cJSON_AddObjectToObject(call, "last");
    cJSON_AddNumberToObject(last, "seq", r.seq);
    cJSON_AddBoolToObject(last, "failed", r.failed);
    cJSON_AddNumberToObject(last, "code", r.code);
    cJSON_AddBoolToObject(last, "answered", r.answered);
    cJSON_AddBoolToObject(last, "remote_hangup", r.remote_hangup);
    cJSON_AddNumberToObject(last, "talk_ms", r.talk_ms);
    cJSON_AddNumberToObject(last, "contact", r.contact);
    cJSON_AddStringToObject(last, "reason", r.reason);
    cJSON_AddStringToObject(last, "kind", r.kind);
    cJSON_AddStringToObject(last, "message", r.message);
    cJSON_AddNumberToObject(call, "contact", sip_call_contact_index());

    cJSON_AddItemToObject(o, "setup", setup);
    return send_json(req, "200 OK", o);
}

/* E.164 ("+15551234567", spaces and dashes allowed) or another kid phone
 * ("kidphone-" and 6 hex digits). Empty is not a number. */
static bool normalize_number(const char *in, char *out, size_t len)
{
    const call_target_kind_t k = call_target_parse(in, out, len);
    if (k == CALL_TARGET_EMERGENCY) {
        return config_allow_911();
    }
    return k == CALL_TARGET_PSTN || k == CALL_TARGET_PEER;
}

/* True when the stored target is this phone's own SIP name. */
static bool number_is_self(const char *number)
{
    char self[33];
    twilio_sip_username(self, sizeof(self));
    return call_target_is_self(number, self);
}

static void trim_copy(const char *in, char *out, size_t len)
{
    while (*in && isspace((unsigned char)*in)) {
        in++;
    }
    strlcpy(out, in, len);
    size_t n = strlen(out);
    while (n && isspace((unsigned char)out[n - 1])) {
        out[--n] = '\0';
    }
}

static const char *json_str(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(v) ? v->valuestring : "";
}

/* "HH:MM" or a number of minutes. */
static int json_minutes(const cJSON *v)
{
    if (cJSON_IsNumber(v)) {
        return v->valueint;
    }
    if (cJSON_IsString(v)) {
        int h, m;
        if (sscanf(v->valuestring, "%d:%d", &h, &m) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60) {
            return h * 60 + m;
        }
    }
    return -1;
}

/* Plain email address: one "@", a dot after it, no spaces, quotes, angle
 * brackets or control characters (it goes into SMTP commands and headers). */
static bool email_ok(const char *e)
{
    const size_t n = strlen(e);
    const char *at = strchr(e, '@');
    if (n < 6 || n > 63 || !at || at == e || strchr(at + 1, '@') || !strchr(at + 1, '.') || e[n - 1] == '.') {
        return false;
    }
    for (const char *p = e; *p; p++) {
        if ((unsigned char)*p <= ' ' || (unsigned char)*p >= 0x7f || strchr("<>()[]\\,;:\"", *p)) {
            return false;
        }
    }
    return true;
}

/*
 * contacts: [{name, number, schedule: {enabled, tz, tz_name, windows: [{days,
 * start, end}]}, secret, email}, ...], up to CFG_MAX_CONTACTS slots in button
 * order. Slots not given, or with an empty number and secret "off", are
 * unused; a number or a secret mode on a slot with no button pin (pins.h) is
 * refused. secret: "off" (or missing), "hold" (long press records, needs a
 * number) or "dedicated" (no number); either needs an email. Returns NULL if
 * fine, else a message for the parent.
 */
static const char *parse_contacts(const cJSON *arr, cfg_contact_t *out, char *err, size_t err_len)
{
    memset(out, 0, sizeof(cfg_contact_t) * CFG_MAX_CONTACTS);
    for (int k = 0; k < CFG_MAX_CONTACTS; k++) {
        out[k].ring = RING_TONE_FOLLOW;
    }
    if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) > CFG_MAX_CONTACTS) {
        return "Bad contact list.";
    }
    cfg_pins_t pins;
    config_get_pins(&pins);
    const int nbuttons = pins.count;
    int i = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        cfg_contact_t *ct = &out[i];
        const char *num = json_str(it, "number");
        trim_copy(json_str(it, "name"), ct->name, sizeof(ct->name));
        char trimmed[32];
        trim_copy(num, trimmed, sizeof(trimmed));
        if (trimmed[0] && !normalize_number(trimmed, ct->number, sizeof(ct->number))) {
            snprintf(err, err_len,
                     "Button %d: write a 10-digit US number, like 405 555 1234, a number starting with +, "
                     "or another phone's name, like kidphone-a1b2c3%s.", i + 1,
                     config_allow_911() ? ", or 911" : "");
            return err;
        }
        if (ct->number[0] && number_is_self(ct->number)) {
            snprintf(err, err_len, "Button %d is this phone. Put the other phone's name there.", i + 1);
            return err;
        }
        if (ct->number[0] && i >= nbuttons) {
            snprintf(err, err_len,
                     "Button %d has no pin on the phone. Add it under Buttons and lights first, or leave it empty.",
                     i + 1);
            return err;
        }
        const char *mode = json_str(it, "secret");
        if (!mode[0] || strcmp(mode, "off") == 0) {
            ct->secret = CFG_SECRET_OFF;
        } else if (strcmp(mode, "hold") == 0) {
            ct->secret = CFG_SECRET_HOLD;
        } else if (strcmp(mode, "dedicated") == 0) {
            ct->secret = CFG_SECRET_DEDICATED;
        } else {
            snprintf(err, err_len, "Button %d: unknown secret message setting.", i + 1);
            return err;
        }
        if (ct->secret != CFG_SECRET_OFF) {
            char em[128]; /* longer than ct->email, so a long address is refused, not cut */
            trim_copy(json_str(it, "email"), em, sizeof(em));
            if (!email_ok(em)) {
                snprintf(err, err_len, "Button %d: %s", i + 1,
                         em[0] ? "that email address doesn't look right."
                               : "add the email address the secret messages go to.");
                return err;
            }
            strlcpy(ct->email, em, sizeof(ct->email));
            if (i >= nbuttons) {
                snprintf(err, err_len,
                         "Button %d has no pin on the phone. Add it under Buttons and lights first, or turn its "
                         "secret messages off.", i + 1);
                return err;
            }
        }
        if (ct->secret == CFG_SECRET_HOLD && !ct->number[0]) {
            snprintf(err, err_len,
                     "Button %d: with Long press, a short press still calls, so it needs a phone number. Pick "
                     "Secret button only for a button that never calls.", i + 1);
            return err;
        }
        if (ct->secret == CFG_SECRET_DEDICATED && ct->number[0]) {
            snprintf(err, err_len,
                     "Button %d is a secret button only, so it doesn't call anyone. Clear its phone number, or "
                     "pick Long press.", i + 1);
            return err;
        }
        if (ct->number[0] && !ct->name[0]) {
            snprintf(ct->name, sizeof(ct->name), "Contact %d", i + 1);
        }
        const cJSON *rt = cJSON_GetObjectItem(it, "ringtone");
        if (!rt || cJSON_IsNull(rt) || (cJSON_IsString(rt) && strcmp(rt->valuestring, "default") == 0)) {
            ct->ring = RING_TONE_FOLLOW;
        } else if (cJSON_IsNumber(rt) && ring_tone_valid(rt->valueint)) {
            ct->ring = (uint8_t)rt->valueint;
        } else {
            snprintf(err, err_len, "Button %d: that ringtone is not on this phone.", i + 1);
            return err;
        }
        const cJSON *js = cJSON_GetObjectItem(it, "schedule");
        cfg_schedule_t *sc = &ct->sched;
        if (cJSON_IsObject(js)) {
            sc->enabled = cJSON_IsTrue(cJSON_GetObjectItem(js, "enabled"));
            strlcpy(sc->tz, json_str(js, "tz"), sizeof(sc->tz));
            strlcpy(sc->tz_name, json_str(js, "tz_name"), sizeof(sc->tz_name));
            const cJSON *wins = cJSON_GetObjectItem(js, "windows");
            const cJSON *w;
            cJSON_ArrayForEach(w, wins) {
                if (sc->nwin == CFG_MAX_WINDOWS) {
                    break;
                }
                const cJSON *d = cJSON_GetObjectItem(w, "days");
                int start = json_minutes(cJSON_GetObjectItem(w, "start"));
                int end = json_minutes(cJSON_GetObjectItem(w, "end"));
                if (!cJSON_IsNumber(d) || start < 0 || start >= 1440 || end < 0 || end >= 1440) {
                    snprintf(err, err_len, "Button %d: a time is not valid.", i + 1);
                    return err;
                }
                sc->win[sc->nwin++] = (cfg_window_t){
                    .days = (uint8_t)(d->valueint & 0x7f), .start_min = (uint16_t)start, .end_min = (uint16_t)end};
            }
        }
        const char *why = ct->number[0] ? schedule_validate(sc) : NULL;
        if (why) {
            snprintf(err, err_len, "%s: %s.", ct->name, why);
            return err;
        }
        if (!ct->number[0]) {
            memset(sc, 0, sizeof(*sc)); /* nobody to call: no hours to keep */
        }
        i++;
    }
    if (!config_any_contact(out) && !config_any_dedicated(out)) {
        return "Add at least one person to call, with their phone number, or a secret button.";
    }
    return NULL;
}

/* Same set of numbers (order and duplicates ignored)? */
static bool same_numbers(const cfg_contact_t *a, const cfg_contact_t *b)
{
    for (int pass = 0; pass < 2; pass++) {
        const cfg_contact_t *x = pass ? b : a, *y = pass ? a : b;
        for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
            if (!x[i].number[0]) {
                continue;
            }
            bool found = false;
            for (int j = 0; j < CFG_MAX_CONTACTS && !found; j++) {
                found = strcmp(x[i].number, y[j].number) == 0;
            }
            if (!found) {
                return false;
            }
        }
    }
    return true;
}

static cJSON *read_json(httpd_req_t *req)
{
    char *body = read_body(req);
    if (!body) {
        return NULL;
    }
    size_t body_len = strlen(body);
    cJSON *j = cJSON_ParseWithLength(body, body_len);
    mbedtls_platform_zeroize(body, body_len);
    free(body);
    return j;
}

/*
 * POST /api/provision {account_sid, auth_token, contacts: [...], full}
 * (older pages send contact_name / contact_number instead of contacts).
 * If the phone is already set up with its own login on the same account and
 * full is not true, only the numbers are pushed to Twilio (quick path);
 * otherwise the full setup runs. account_sid may be left out once stored.
 * Answers 202 {ok, message, run}: progress is in /api/status setup.
 */
static esp_err_t h_provision(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    if (!wifi_is_connected()) {
        return send_msg(req, "409 Conflict", false, "The phone is not on WiFi.");
    }
    if (twilio_provision_running()) {
        return send_msg(req, "409 Conflict", false, "Setup is already running.");
    }
    /* Contacts and config are several KB each: heap, not the server stack. */
    cfg_contact_t *ct = calloc(CFG_MAX_CONTACTS, sizeof(cfg_contact_t));
    app_cfg_t *c = malloc(sizeof(app_cfg_t));
    const bool mem = ct && c;
    cJSON *j = mem ? read_json(req) : NULL;
    if (!j) {
        free(ct);
        free(c);
        return mem ? send_msg(req, "400 Bad Request", false, "Missing, too large or bad request.")
                   : send_msg(req, "503 Service Unavailable", false, "The phone is busy. Try again.");
    }

    char sid[40], token[80], errbuf[200];
    trim_copy(json_str(j, "account_sid"), sid, sizeof(sid));
    trim_copy(json_str(j, "auth_token"), token, sizeof(token));
    const bool force_full = cJSON_IsTrue(cJSON_GetObjectItem(j, "full"));
    const bool dedicated = cJSON_IsTrue(cJSON_GetObjectItem(j, "dedicated"));
    const cJSON *stir = cJSON_GetObjectItem(j, "stir_allow_c");
    const bool stir_sent = cJSON_IsBool(stir);
    const bool stir_value = stir_sent && cJSON_IsTrue(stir);
    const char *err = NULL;
    const cJSON *arr = cJSON_GetObjectItem(j, "contacts");
    if (arr) {
        err = parse_contacts(arr, ct, errbuf, sizeof(errbuf));
    } else {
        trim_copy(json_str(j, "contact_name"), ct[0].name, sizeof(ct[0].name));
        if (!normalize_number(json_str(j, "contact_number"), ct[0].number, sizeof(ct[0].number))) {
            err = "Write a 10-digit US number, like 405 555 1234, a number starting with +, "
                  "or another phone's name, like kidphone-a1b2c3.";
        } else if (number_is_self(ct[0].number)) {
            err = "That name is this phone. Put the other phone's name there.";
        } else if (!ct[0].name[0]) {
            strlcpy(ct[0].name, "Contact", sizeof(ct[0].name));
        }
    }
    /* Wipe the token inside the parsed tree before freeing it. */
    cJSON *tok = cJSON_GetObjectItem(j, "auth_token");
    if (cJSON_IsString(tok)) {
        mbedtls_platform_zeroize(tok->valuestring, strlen(tok->valuestring));
    }
    cJSON_Delete(j);

    config_get(c);
    if (!sid[0]) {
        strlcpy(sid, c->account_sid, sizeof(sid));
    }
    bool sid_ok = strlen(sid) == 34 && sid[0] == 'A' && sid[1] == 'C';
    for (int i = 2; sid_ok && i < 34; i++) {
        sid_ok = isxdigit((unsigned char)sid[i]) != 0;
    }
    size_t tl = strlen(token);
    if (!err && !config_any_contact(ct)) {
        err = "Add at least one person to call, with their phone number.";
    } else if (!err && !sid_ok) {
        err = "The Account SID should start with AC and be 34 characters long.";
    } else if (!err && (tl < 16 || tl > 64)) {
        err = "The Auth Token looks wrong. Click Show next to Auth Token in the Twilio Console and copy it again.";
    }

    /* Quick path only when the phone already has a working setup with its
     * own login and this is the same account. */
    char want_user[33];
    twilio_sip_username(want_user, sizeof(want_user));
    bool quick = !force_full && c->provisioned && strcmp(c->sip_user, want_user) == 0 &&
                 strcmp(c->account_sid, sid) == 0;
    const bool stir_allow_c = stir_sent ? stir_value : c->stir_allow_c;
    config_wipe(c);
    free(c);

    bool started = !err && twilio_provision_start(sid, token, ct, quick, dedicated, stir_allow_c);
    mbedtls_platform_zeroize(token, sizeof(token));
    free(ct);
    if (err) {
        return send_msg(req, "400 Bad Request", false, err);
    }
    if (!started) {
        char why[200];
        twilio_provision_last_error(why, sizeof(why));
        return send_msg(req, "409 Conflict", false, why[0] ? why : "Setup could not start (already running?).");
    }
    ESP_LOGI(TAG, "%s started from the web page", quick ? "number update" : "setup");
    /* The run id lets the page tell this run's outcome from older ones. */
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddStringToObject(o, "message", "Setup started.");
    cJSON_AddNumberToObject(o, "run", twilio_provision_run_id());
    return send_json(req, "202 Accepted", o);
}

/*
 * POST /api/contacts {contacts: [...]}: names, schedules and secret message
 * modes, no Twilio token. Numbers may move between buttons freely. A phone
 * not connected to Twilio can save secret buttons only (no numbers). A changed set of numbers has to
 * reach the Twilio Function's ALLOWED list: with the stored restricted key
 * the update starts right away (202 {updating: true, run}, progress in
 * /api/status setup); without a key it answers 409 with needs_token, and the
 * page then sends the same contacts to /api/provision with the Auth Token.
 */
static esp_err_t h_contacts(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    if (twilio_provision_running()) {
        return send_msg(req, "409 Conflict", false, "Setup is running. Try again when it has finished.");
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "Missing, too large or bad request.");
    }
    /* Contacts and config are several KB each: heap, not the server stack. */
    cfg_contact_t *ct = calloc(CFG_MAX_CONTACTS, sizeof(cfg_contact_t));
    app_cfg_t *c = malloc(sizeof(app_cfg_t));
    if (!ct || !c) {
        free(ct);
        free(c);
        cJSON_Delete(j);
        return send_msg(req, "503 Service Unavailable", false, "The phone is busy. Try again.");
    }
    char errbuf[200];
    const char *err = parse_contacts(cJSON_GetObjectItem(j, "contacts"), ct, errbuf, sizeof(errbuf));
    cJSON_Delete(j);
    if (err) {
        free(ct);
        free(c);
        return send_msg(req, "400 Bad Request", false, err);
    }
    config_get(c);
    bool provisioned = c->provisioned;
    bool same = same_numbers(ct, c->contacts);
    config_wipe(c);
    free(c);
    /* Once connected, Twilio setup always keeps at least one number. */
    if (provisioned && !config_any_contact(ct)) {
        free(ct);
        return send_msg(req, "400 Bad Request", false,
                        "Keep at least one person to call while the phone is connected to Twilio.");
    }
    if (provisioned && !same && config_has_twilio_key()) {
        bool started = wifi_is_connected() && twilio_provision_start_with_key(ct);
        free(ct);
        if (!wifi_is_connected()) {
            return send_msg(req, "409 Conflict", false, "The phone is not on WiFi.");
        }
        if (!started) {
            char why[200];
            twilio_provision_last_error(why, sizeof(why));
            return send_msg(req, "409 Conflict", false, why[0] ? why : "The update could not start. Try again.");
        }
        ESP_LOGI(TAG, "number update with the stored key started from the web page");
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "ok", true);
        cJSON_AddBoolToObject(o, "updating", true);
        cJSON_AddNumberToObject(o, "run", twilio_provision_run_id());
        cJSON_AddStringToObject(o, "message", "Telling Twilio about the new numbers...");
        return send_json(req, "202 Accepted", o);
    }
    /* Not connected to Twilio and no numbers at all (secret buttons only):
     * nothing for Twilio to allow, save right away. */
    const bool secrets_only = !provisioned && !config_any_contact(ct);
    if (!secrets_only && (!provisioned || !same)) {
        free(ct);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "ok", false);
        cJSON_AddBoolToObject(o, "needs_token", true);
        cJSON_AddStringToObject(o, "error", provisioned
                                                ? "The phone numbers changed, so Twilio has to be told. Enter your "
                                                  "Auth Token below."
                                                : "Connect to Twilio first.");
        return send_json(req, "409 Conflict", o);
    }
    esp_err_t saved = config_set_contacts(ct);
    free(ct);
    if (saved != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false, "Could not save. Try again.");
    }
    ESP_LOGI(TAG, "contacts and schedules saved from the web page");
    return send_msg(req, "200 OK", true, "Saved.");
}

/* POST /api/settings {max_call_minutes, lang, emergency_taps}: phone-only
 * settings, no Twilio. Any field may be left out; all are checked before any
 * is saved. emergency_taps 0 or null = off. */
static esp_err_t h_settings(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "Missing, too large or bad request.");
    }
    const cJSON *v = cJSON_GetObjectItem(j, "max_call_minutes");
    const cJSON *l = cJSON_GetObjectItem(j, "lang");
    const cJSON *e = cJSON_GetObjectItem(j, "emergency_taps");
    bool num = cJSON_IsNumber(v);
    double m = num ? v->valuedouble : 0;
    prompt_lang_t lang = cJSON_IsString(l) ? prompt_lang_from_code(l->valuestring) : PROMPT_LANG_COUNT;
    const bool e_ok = cJSON_IsNull(e) || cJSON_IsNumber(e);
    const double et = cJSON_IsNumber(e) ? e->valuedouble : 0;
    cJSON_Delete(j);
    if (!v && !l && !e) {
        return send_msg(req, "400 Bad Request", false, "Nothing to save.");
    }
    if (v && (!num || m != (double)(int)m || m < APP_CALL_MAX_MIN_LO || m > APP_CALL_MAX_MIN_HI)) {
        char e[80];
        snprintf(e, sizeof(e), "Pick a call length from %d to %d minutes.", APP_CALL_MAX_MIN_LO, APP_CALL_MAX_MIN_HI);
        return send_msg(req, "400 Bad Request", false, e);
    }
    if (l && lang == PROMPT_LANG_COUNT) {
        return send_msg(req, "400 Bad Request", false, "The phone speaks English.");
    }
    if (l) {
        lang = PROMPT_LANG_EN;
    }
    if (e && (!e_ok || et != (double)(int)et ||
              (et != 0 && (et < APP_EMERGENCY_TAPS_LO || et > APP_EMERGENCY_TAPS_HI)))) {
        char msg[96];
        snprintf(msg, sizeof(msg), "Leave it empty to turn it off, or pick %d to %d presses.", APP_EMERGENCY_TAPS_LO,
                 APP_EMERGENCY_TAPS_HI);
        return send_msg(req, "400 Bad Request", false, msg);
    }
    if (v) {
        if (config_set_max_call_minutes((unsigned)m) != ESP_OK) {
            return send_msg(req, "500 Internal Server Error", false, "Could not save. Try again.");
        }
        ESP_LOGI(TAG, "max call length set to %d min from the web page", (int)m);
    }
    if (l) {
        if (config_set_lang((uint8_t)lang) != ESP_OK) {
            return send_msg(req, "500 Internal Server Error", false, "Could not save. Try again.");
        }
        prompt_set_lang(lang);
        ESP_LOGI(TAG, "prompt language set to English from the web page");
    }
    if (e) {
        if (config_set_emergency_taps((unsigned)et) != ESP_OK) {
            return send_msg(req, "500 Internal Server Error", false, "Could not save. Try again.");
        }
        ESP_LOGI(TAG, "emergency override set to %d presses (0 = off) from the web page", (int)et);
    }
    return send_msg(req, "200 OK", true, "Saved.");
}

/* POST /api/prompt/sample {}: play one prompt ("They didn't answer the
 * phone.") on the handset. Only while idle with the
 * handset plugged in: a prompt would end a secret recording's audio. */
static esp_err_t h_prompt_sample(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    if (!usb_audio_handset_connected()) {
        return send_msg(req, "409 Conflict", false, "Plug in the handset first.");
    }
    if (sip_call_state() != CALL_IDLE || secret_active()) {
        return send_msg(req, "409 Conflict", false, "The phone is busy. Try again when it is idle.");
    }
    ESP_LOGI(TAG, "sample prompt from the web page");
    prompt_play(PROMPT_NO_ANSWER);
    return send_msg(req, "200 OK", true, "Playing on the handset.");
}

/*
 * POST /api/bedtime {enabled, start, end, tz, tz_name}: the nightly bedtime
 * window ("HH:MM" or minutes, home time) and the home time zone. Device
 * only, no Twilio and no Auth Token.
 */
static esp_err_t h_bedtime(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "Missing, too large or bad request.");
    }
    cfg_bedtime_t b = {0};
    b.enabled = cJSON_IsTrue(cJSON_GetObjectItem(j, "enabled"));
    const int start = json_minutes(cJSON_GetObjectItem(j, "start"));
    const int end = json_minutes(cJSON_GetObjectItem(j, "end"));
    trim_copy(json_str(j, "tz"), b.tz, sizeof(b.tz));
    trim_copy(json_str(j, "tz_name"), b.tz_name, sizeof(b.tz_name));
    cJSON_Delete(j);
    if (start < 0 || start >= 1440 || end < 0 || end >= 1440) {
        return send_msg(req, "400 Bad Request", false, "Fill in both bedtime times.");
    }
    b.start_min = (uint16_t)start;
    b.end_min = (uint16_t)end;
    const char *why = schedule_bedtime_validate(&b);
    if (why) {
        char e[80];
        snprintf(e, sizeof(e), "Bedtime: %s.", why);
        return send_msg(req, "400 Bad Request", false, e);
    }
    if (config_set_bedtime(&b) != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false, "Could not save. Try again.");
    }
    ESP_LOGI(TAG, "bedtime %s (%02d:%02d to %02d:%02d) from the web page", b.enabled ? "on" : "off", start / 60,
             start % 60, end / 60, end % 60);
    return send_msg(req, "200 OK", true, "Saved.");
}

static int json_int(const cJSON *j, const char *k, int lo, int hi);

/* buttons: [{button, lamp}, ...] into p. A pin outside 0..63 is stored as -2
 * so pins_validate names it instead of truncating it into a real GPIO. */
static bool buttons_from_json(const cJSON *arr, cfg_pins_t *p, char *err, size_t err_len)
{
    memset(p, 0, sizeof(*p));
    memset(p->button, -1, sizeof(p->button));
    memset(p->lamp, -1, sizeof(p->lamp));
    if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) < 1 || cJSON_GetArraySize(arr) > CFG_MAX_CONTACTS) {
        snprintf(err, err_len, "Send 1 to %d buttons, each with a pin.", CFG_MAX_CONTACTS);
        return false;
    }
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        const cJSON *b = cJSON_GetObjectItem(it, "button");
        const cJSON *l = cJSON_GetObjectItem(it, "lamp");
        if (!cJSON_IsNumber(b) || (l && !cJSON_IsNull(l) && !cJSON_IsNumber(l))) {
            snprintf(err, err_len, "Send 1 to %d buttons, each with a pin.", CFG_MAX_CONTACTS);
            return false;
        }
        const int bv = b->valueint, lv = cJSON_IsNumber(l) ? l->valueint : -1;
        p->button[p->count] = (int8_t)(bv >= 0 && bv < 64 ? bv : -2);
        p->lamp[p->count] = (int8_t)(lv >= -1 && lv < 64 ? lv : -2);
        p->count++;
    }
    return true;
}

/* Optional hook and ringer objects. Missing fields keep *hook / *bclk. */
static bool layout_hw_from_json(const cJSON *j, uint8_t *hook, bool *nc, uint8_t *bclk, uint8_t *ws, uint8_t *dout,
                                bool *wrote, char *err, size_t err_len)
{
    const cJSON *h = cJSON_GetObjectItem(j, "hook");
    if (cJSON_IsObject(h)) {
        const int g = json_int(h, "gpio", 0, 48);
        if (g < 0) {
            snprintf(err, err_len, "That hook pin cannot be used.");
            return false;
        }
        *hook = (uint8_t)g;
        if (cJSON_IsBool(cJSON_GetObjectItem(h, "nc"))) {
            *nc = cJSON_IsTrue(cJSON_GetObjectItem(h, "nc"));
        }
        *wrote = true;
    }
    const cJSON *r = cJSON_GetObjectItem(j, "ringer");
    if (cJSON_IsObject(r)) {
        const int b = json_int(r, "bclk", 0, 48);
        const int w = json_int(r, "ws", 0, 48);
        const int d = json_int(r, "dout", 0, 48);
        if (b < 0 || w < 0 || d < 0) {
            snprintf(err, err_len, "The speaker pins are not numbers.");
            return false;
        }
        *bclk = (uint8_t)b;
        *ws = (uint8_t)w;
        *dout = (uint8_t)d;
        *wrote = true;
    }
    return true;
}

/* False after the error response is already sent. */
static bool save_pins_or_conflict(httpd_req_t *req, const cfg_pins_t *p)
{
    int slot = -1;
    const esp_err_t e = config_set_pins(p, &slot);
    if (e == ESP_ERR_INVALID_STATE) {
        char errbuf[180];
        snprintf(errbuf, sizeof(errbuf),
                 "Button %d still calls someone. Clear their number under Who the phone calls and press Save, "
                 "then remove the button.", slot + 1);
        send_msg(req, "409 Conflict", false, errbuf);
        return false;
    }
    if (e != ESP_OK) {
        send_msg(req, "500 Internal Server Error", false, "Could not save. Try again.");
        return false;
    }
    return true;
}

/*
 * POST /api/pins {buttons: [{button, lamp}, ...], hook?: {gpio, nc},
 * ringer?: {bclk, ws, dout}}: which GPIO is button i and its light
 * (lamp -1 or null = no light). When hook or ringer is present they are
 * saved in the same step, so a pin can move from a button to the speaker.
 * 400 names a pin that does not exist, is unsafe, or is used twice.
 * Removing a button whose slot still has a number is refused (409).
 * Applied live within about 100 ms, no restart. Device only, no token.
 */
static esp_err_t h_pins(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    if (twilio_provision_running()) {
        return send_msg(req, "409 Conflict", false, "Setup is running. Try again when it has finished.");
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "Missing, too large or bad request.");
    }
    cfg_pins_t p;
    char errbuf[200];
    if (!buttons_from_json(cJSON_GetObjectItem(j, "buttons"), &p, errbuf, sizeof(errbuf))) {
        cJSON_Delete(j);
        return send_msg(req, "400 Bad Request", false, errbuf);
    }
    uint8_t hook = 0, bclk = 0, ws = 0, dout = 0;
    bool nc = false, write_hw = false;
    config_get_hook(&hook, &nc);
    config_get_ringer(&bclk, &ws, &dout);
    if (!layout_hw_from_json(j, &hook, &nc, &bclk, &ws, &dout, &write_hw, errbuf, sizeof(errbuf))) {
        cJSON_Delete(j);
        return send_msg(req, "400 Bad Request", false, errbuf);
    }
    cJSON_Delete(j);
    if (pins_layout_check(&p, hook, bclk, ws, dout, errbuf, sizeof(errbuf))) {
        return send_msg(req, "400 Bad Request", false, errbuf);
    }
    if (!save_pins_or_conflict(req, &p)) {
        return ESP_OK;
    }
    if (write_hw && config_set_hook_ringer(hook, nc, bclk, ws, dout) != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false,
                        "The buttons were saved, but the hook and speaker were not. Try again.");
    }
    ESP_LOGI(TAG, "pins saved from the web page: %u button%s", p.count, p.count == 1 ? "" : "s");
    return send_msg(req, "200 OK", true,
                    write_hw ? "Saved. The buttons, lights, hook, and speaker use these pins now."
                             : "Saved. The buttons and lights work on their new pins now.");
}

/* POST /api/call {contact: i}: test call, same rules as button i, except
 * bedtime: this is the parent testing, so it calls during bedtime too. */
static esp_err_t h_call(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    int idx = 0;
    cJSON *j = req->content_len ? read_json(req) : NULL;
    if (j) {
        const cJSON *v = cJSON_GetObjectItem(j, "contact");
        if (cJSON_IsNumber(v)) {
            idx = v->valueint;
        }
        cJSON_Delete(j);
    }
    cfg_pins_t pins;
    config_get_pins(&pins);
    if (idx < 0 || idx >= CFG_MAX_CONTACTS || idx >= pins.count) {
        return send_msg(req, "400 Bad Request", false, "No such button.");
    }
    if (!wifi_is_connected() || !config_is_provisioned() || twilio_provision_running()) {
        return send_msg(req, "409 Conflict", false, "The phone is not ready to call yet.");
    }
    if (sip_call_state() != CALL_IDLE) {
        return send_msg(req, "409 Conflict", false, "A call is already in progress.");
    }
    if (secret_active()) {
        return send_msg(req, "409 Conflict", false, "The phone is recording a secret message right now.");
    }
    cfg_contact_t ct;
    if (!config_get_contact(idx, &ct)) {
        return send_msg(req, "409 Conflict", false, "Nobody is set up on this button.");
    }
    if (!config_is_grownup()) {
        sched_state_t st;
        schedule_eval(&ct.sched, &st);
        if (!st.available) {
            return send_msg(req, "409 Conflict", false,
                            "They are outside their available hours, so the phone would say they can't talk right now.");
        }
    }
    ESP_LOGI(TAG, "test call to contact %d from the web page", idx);
    app_hook_exempt_this_call();
    sip_call_contact(idx);
    return send_msg(req, "202 Accepted", true, "Calling.");
}

/* Tell Twilio the lists and M_<hex> when this phone has the limited key.
 * The new choice is already in NVS. Without a key, the phone keeps it and
 * asks for Run setup again (that is what uploads the program that reads M_). */
static esp_err_t reply_twilio_lists(httpd_req_t *req, const char *saved)
{
    if (!config_is_provisioned() || !config_has_twilio_key()) {
        return send_msg(req, "200 OK", true,
                        config_is_provisioned() ? "Saved on this phone. Press Run setup again once so Twilio uses it."
                                                : saved);
    }
    if (!wifi_is_connected()) {
        return send_msg(req, "200 OK", true, "Saved on this phone. It is not on Wi-Fi, so Twilio was not updated.");
    }
    if (twilio_provision_running()) {
        return send_msg(req, "200 OK", true, "Saved on this phone. Twilio is busy; save again in a moment.");
    }
    cfg_contact_t *ct = calloc(CFG_MAX_CONTACTS, sizeof(*ct));
    app_cfg_t *c = malloc(sizeof(*c));
    if (!ct || !c) {
        free(ct);
        free(c);
        return send_msg(req, "200 OK", true, "Saved on this phone. Twilio was not updated.");
    }
    config_get(c);
    memcpy(ct, c->contacts, sizeof(c->contacts));
    config_wipe(c);
    free(c);
    const bool started = twilio_provision_start_with_key(ct);
    free(ct);
    if (!started) {
        char why[200];
        twilio_provision_last_error(why, sizeof(why));
        if (why[0]) {
            char msg[240];
            snprintf(msg, sizeof(msg), "Saved on this phone. %s", why);
            return send_msg(req, "200 OK", true, msg);
        }
        return send_msg(req, "200 OK", true, "Saved on this phone. Twilio was not updated. Try again.");
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "updating", true);
    cJSON_AddNumberToObject(o, "run", twilio_provision_run_id());
    cJSON_AddStringToObject(o, "message", "Telling Twilio...");
    return send_json(req, "202 Accepted", o);
}

/* POST /api/calling {op, ...}. policy, e911, ain, aout, mdial, allow, remove, approve, dismiss, dial. */
static esp_err_t h_calling(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "Missing, too large or bad request.");
    }
    const cJSON *opv = cJSON_GetObjectItem(j, "op");
    char op[16] = "";
    if (cJSON_IsString(opv)) {
        strlcpy(op, opv->valuestring, sizeof(op));
    }
    const cJSON *namev = cJSON_GetObjectItem(j, "name");
    const cJSON *numv = cJSON_GetObjectItem(j, "number");
    char name[24] = "";
    char number[32] = "";
    if (cJSON_IsString(namev)) {
        strlcpy(name, namev->valuestring, sizeof(name));
    }
    if (cJSON_IsString(numv)) {
        strlcpy(number, numv->valuestring, sizeof(number));
    }
    const bool grown = cJSON_IsTrue(cJSON_GetObjectItem(j, "grownup"));
    const bool out_any = cJSON_IsTrue(cJSON_GetObjectItem(j, "out_any"));
    const bool in_any = cJSON_IsTrue(cJSON_GetObjectItem(j, "in_any"));
    const cJSON *levelv = cJSON_GetObjectItem(j, "approve");
    const int approve = cJSON_IsNumber(levelv) ? levelv->valueint : 0;
    const cJSON *digitv = cJSON_GetObjectItem(j, "digit");
    const char choice = (cJSON_IsString(digitv) && digitv->valuestring[0]) ? digitv->valuestring[0] : 0;
    const bool e911_on = cJSON_IsTrue(cJSON_GetObjectItem(j, "on"));
    const cJSON *trigv = cJSON_GetObjectItem(j, "trigger");
    const cJSON *slotv = cJSON_GetObjectItem(j, "slot");
    const int md_trig = cJSON_IsNumber(trigv) ? trigv->valueint : -1;
    const int md_slot = cJSON_IsNumber(slotv) ? slotv->valueint : MD_DEFAULT_SLOT;
    cJSON_Delete(j);

    if (strcmp(op, "dial") == 0) {
        if (!config_is_grownup() && !(config_allow_911() && call_is_911(number)) &&
            !(config_allow_out_approved() && config_call_out_ok(number))) {
            return send_msg(req, "409 Conflict", false, "That number is not allowed in Kid mode.");
        }
        if (!wifi_is_connected() || !config_is_provisioned() || twilio_provision_running()) {
            return send_msg(req, "409 Conflict", false, "The phone is not ready to call yet.");
        }
        if (sip_call_state() != CALL_IDLE) {
            return send_msg(req, "409 Conflict", false, "A call is already in progress.");
        }
        if (secret_active()) {
            return send_msg(req, "409 Conflict", false, "The phone is recording a secret message right now.");
        }
        if (!config_call_out_ok(number)) {
            return send_msg(req, "409 Conflict", false, "That number is not allowed.");
        }
        if (config_add_by_prompt() && !config_call_listed(number) && !call_is_911(number)) {
            char canon[20];
            if (call_target_parse(number, canon, sizeof(canon)) == CALL_TARGET_BAD || !approve_call_begin(canon)) {
                return send_msg(req, "409 Conflict", false, "The phone could not ask about that number.");
            }
            app_hook_exempt_this_call();
            return send_msg(req, "202 Accepted", true,
                            "The handset is asking. Press 1 to add the number, or 2 to just call.");
        }
        ESP_LOGI(TAG, "dial from the web page");
        app_hook_exempt_this_call();
        sip_call_target(number);
        return send_msg(req, "202 Accepted", true, "Calling.");
    }
    if (strcmp(op, "choice") == 0) {
        if (!approve_call_pending() || (choice != '1' && choice != '2')) {
            return send_msg(req, "409 Conflict", false, "The phone is not waiting for 1 or 2.");
        }
        approve_call_digit(choice);
        return send_msg(req, "200 OK", true, choice == '1' ? "Adding the number, then calling." : "Calling without adding the number.");
    }

    esp_err_t err = ESP_OK;
    const char *bad = NULL;
    bool tell_twilio = true;
    if (strcmp(op, "policy") == 0) {
        if (approve >= 1 && approve <= 4) {
            err = config_set_approve_level(approve);
            if (err == ESP_OK && approve == 4) {
                err = config_set_phone_mode(true, true, true);
                if (err == ESP_OK) {
                    err = config_set_approve_level(4);
                }
            } else if (err == ESP_OK && approve != 1) {
                bool g = false, oa = false, ia = false;
                config_call_policy_get(&g, &oa, &ia);
                err = config_set_phone_mode(true, false, in_any);
                /* config_set_phone_mode clears the prompt flag. Put the level back. */
                if (err == ESP_OK) {
                    err = config_set_approve_level(approve);
                }
            } else if (err == ESP_OK) {
                err = config_set_phone_mode(false, out_any, in_any);
                if (err == ESP_OK) {
                    err = config_set_approve_level(1);
                }
            }
        } else {
            err = config_set_phone_mode(grown, out_any, in_any);
        }
    } else if (strcmp(op, "e911") == 0) {
        err = config_set_allow_911(e911_on);
    } else if (strcmp(op, "ain") == 0) {
        err = config_set_allow_in_approved(e911_on);
    } else if (strcmp(op, "aout") == 0) {
        err = config_set_allow_out_approved(e911_on);
    } else if (strcmp(op, "mdial") == 0) {
        tell_twilio = false;
        cfg_pins_t pins;
        config_get_pins(&pins);
        md_cfg_t cfg = {.trigger = (uint8_t)md_trig, .slot = (uint8_t)md_slot};
        if (md_trig < 0 || md_slot < 0 || !md_cfg_valid(&cfg, pins.count)) {
            err = ESP_ERR_INVALID_ARG;
            bad = "Pick Off, a button trigger, or the hook, and a button that this phone has.";
        } else if (cfg.trigger == MD_TRIG_HOOK) {
            uint8_t hook = 0;
            bool nc = false;
            config_get_hook(&hook, &nc);
            if (!hook) {
                err = ESP_ERR_INVALID_ARG;
                bad = "Hook flash needs a hook switch. Save one on the Hardware tab first.";
            }
        } else if (cfg.trigger == MD_TRIG_HOLD || cfg.trigger == MD_TRIG_BUTTON) {
            const uint8_t secret = config_slot_secret(cfg.slot, NULL, 0);
            if (cfg.trigger == MD_TRIG_HOLD && secret != CFG_SECRET_OFF) {
                err = ESP_ERR_INVALID_ARG;
                bad = "That button already uses a hold or a press for secret messages. Pick another button, or turn secrets off on it.";
            } else if (cfg.trigger == MD_TRIG_BUTTON && secret == CFG_SECRET_DEDICATED) {
                err = ESP_ERR_INVALID_ARG;
                bad = "That button is a dedicated secret button. Pick another button for the outside line.";
            }
        }
        if (err == ESP_OK) {
            err = config_set_manual_dial(cfg.trigger, cfg.slot);
        }
    } else if (strcmp(op, "allow") == 0 || strcmp(op, "approve") == 0) {
        err = config_extra_add(name, number);
        if (err == ESP_OK && strcmp(op, "approve") == 0) {
            config_blocked_dismiss(number);
        }
        if (err == ESP_ERR_INVALID_ARG) {
            bad = "That is not a phone number or a kid-phone name.";
        } else if (err == ESP_ERR_NO_MEM) {
            bad = "The approved list is full (8). Remove one first.";
        }
    } else if (strcmp(op, "remove") == 0) {
        err = config_extra_remove(number);
        if (err == ESP_ERR_NOT_FOUND) {
            err = ESP_OK;
        } else if (err == ESP_ERR_INVALID_ARG) {
            bad = "That is not a phone number.";
        }
    } else if (strcmp(op, "dismiss") == 0) {
        err = config_blocked_dismiss(number);
        if (err == ESP_ERR_NOT_FOUND) {
            err = ESP_OK;
        }
        tell_twilio = false;
    } else {
        err = ESP_ERR_INVALID_ARG;
        bad = "Unknown request.";
    }
    if (err != ESP_OK) {
        return send_msg(req, "400 Bad Request", false, bad ? bad : "Could not save that.");
    }
    if (!tell_twilio) {
        return send_msg(req, "200 OK", true, strcmp(op, "mdial") == 0 ? "Saved." : "Removed.");
    }
    return reply_twilio_lists(req, "Saved on this phone.");
}

/* smtp_security from the page: "tls" (or missing) = SMTP_TLS, "starttls" =
 * SMTP_STARTTLS, anything else -1. */
static int json_security(const cJSON *j)
{
    const char *v = json_str(j, "smtp_security");
    return strcmp(v, "starttls") == 0 ? SMTP_STARTTLS : strcmp(v, "tls") == 0 || !v[0] ? SMTP_TLS : -1;
}

static int json_int(const cJSON *j, const char *k, int lo, int hi);

/* POST /api/hardware: the hook switch and the optional ringer, or the
 * 10-button case wiring (buttons, lights, hook and ringer together).
 * {"preset":"case10"} or {"hook":{"gpio":N,"nc":false},"ringer":{"bclk":,"ws":,"dout":}}.
 * A gpio of 0 turns that part off. The ringer is all three pins or none. */
static esp_err_t h_hardware(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    if (twilio_provision_running()) {
        return send_msg(req, "409 Conflict", false, "Setup is running. Try again when it has finished.");
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "Missing, too large or bad request.");
    }
    const cJSON *preset = cJSON_GetObjectItem(j, "preset");
    if (cJSON_IsString(preset) && strcmp(preset->valuestring, "case10") == 0) {
        cJSON_Delete(j);
        cfg_pins_t p;
        pins_preset_case10(&p);
        int slot = -1;
        char errbuf[200];
        const esp_err_t e = config_set_pins(&p, &slot);
        if (e == ESP_ERR_INVALID_STATE) {
            snprintf(errbuf, sizeof(errbuf),
                     "Button %d still calls someone. Clear their number under Who the phone calls and press Save, "
                     "then use the 10-button wiring.", slot + 1);
            return send_msg(req, "409 Conflict", false, errbuf);
        }
        if (e != ESP_OK) {
            return send_msg(req, "500 Internal Server Error", false, "Could not save. Try again.");
        }
        if (config_set_hook_ringer(APP_PRESET_10_HOOK_GPIO, false, APP_PRESET_10_I2S_BCLK, APP_PRESET_10_I2S_WS,
                                   APP_PRESET_10_I2S_DOUT) != ESP_OK) {
            return send_msg(req, "500 Internal Server Error", false, "The buttons were saved, but not the hook and ringer. Try again.");
        }
        ESP_LOGI(TAG, "10-button case wiring saved");
        return send_msg(req, "200 OK", true,
                        "Saved. Buttons 0-9, their lights, the hook switch and the ringer are on the case pins.");
    }

    uint8_t hook = 0, bclk = 0, ws = 0, dout = 0;
    bool nc = false;
    config_get_hook(&hook, &nc);
    config_get_ringer(&bclk, &ws, &dout);
    bool touch = false;
    bool dial_seen = false;
    bool dial_3v3 = config_dial_common_3v3();
    bool tone_seen = false;
    bool mic_tone = config_mic_test_tone();
    bool boost_seen = false;
    int mic_boost = config_mic_boost_db();
    bool pwr_seen = false;
    int wifi_pwr = config_wifi_tx_power();
    const cJSON *h = cJSON_GetObjectItem(j, "hook");
    if (cJSON_IsObject(h)) {
        touch = true;
        const int g = json_int(h, "gpio", 0, 48);
        if (g < 0) {
            cJSON_Delete(j);
            return send_msg(req, "400 Bad Request", false, "That hook pin cannot be used. Choose one from the list, or 0 for none.");
        }
        hook = (uint8_t)g;
        nc = cJSON_IsTrue(cJSON_GetObjectItem(h, "nc"));
    }
    const cJSON *r = cJSON_GetObjectItem(j, "ringer");
    if (cJSON_IsObject(r)) {
        touch = true;
        const int b = json_int(r, "bclk", 0, 48);
        const int w = json_int(r, "ws", 0, 48);
        const int d = json_int(r, "dout", 0, 48);
        if (b < 0 || w < 0 || d < 0) {
            cJSON_Delete(j);
            return send_msg(req, "400 Bad Request", false, "The ringer pins are not numbers.");
        }
        bclk = (uint8_t)b;
        ws = (uint8_t)w;
        dout = (uint8_t)d;
    }
    const cJSON *d3 = cJSON_GetObjectItem(j, "dial_common_3v3");
    if (cJSON_IsBool(d3)) {
        touch = true;
        dial_seen = true;
        dial_3v3 = cJSON_IsTrue(d3);
    }
    const cJSON *mt = cJSON_GetObjectItem(j, "mic_test_tone");
    if (cJSON_IsBool(mt)) {
        touch = true;
        tone_seen = true;
        mic_tone = cJSON_IsTrue(mt);
    }
    const cJSON *mb = cJSON_GetObjectItem(j, "mic_boost_db");
    if (cJSON_IsNumber(mb)) {
        touch = true;
        boost_seen = true;
        mic_boost = mb->valueint;
    }
    const cJSON *wp = cJSON_GetObjectItem(j, "wifi_power");
    if (cJSON_IsString(wp)) {
        touch = true;
        pwr_seen = true;
        wifi_pwr = config_wifi_tx_power_from_name(wp->valuestring);
    }
    cfg_pins_t pins;
    config_get_pins(&pins);
    bool write_pins = false;
    const cJSON *buttons = cJSON_GetObjectItem(j, "buttons");
    if (buttons) {
        char errbuf[200];
        if (!buttons_from_json(buttons, &pins, errbuf, sizeof(errbuf))) {
            cJSON_Delete(j);
            return send_msg(req, "400 Bad Request", false, errbuf);
        }
        touch = true;
        write_pins = true;
    }
    cJSON_Delete(j);
    if (!touch) {
        return send_msg(req, "400 Bad Request", false, "Nothing to save.");
    }
    if (boost_seen && mic_boost != 0 && mic_boost != 3 && mic_boost != 6 && mic_boost != 9 && mic_boost != 12) {
        return send_msg(req, "400 Bad Request", false, "Mic boost is 0, +3, +6, +9, or +12 dB.");
    }
    if (pwr_seen && wifi_pwr < 0) {
        return send_msg(req, "400 Bad Request", false, "Wi-Fi power is Full, Medium, or Low.");
    }
    char errbuf[200];
    if (pins_layout_check(&pins, hook, bclk, ws, dout, errbuf, sizeof(errbuf))) {
        return send_msg(req, "400 Bad Request", false, errbuf);
    }
    if (write_pins) {
        if (!save_pins_or_conflict(req, &pins)) {
            return ESP_OK;
        }
    }
    if (config_set_hook_ringer(hook, nc, bclk, ws, dout) != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false, "Could not save. Try again.");
    }
    if (dial_seen && config_set_dial_common_3v3(dial_3v3) != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false,
                        "The hook and ringer were saved, but the dial option was not. Try again.");
    }
    if (tone_seen && config_set_mic_test_tone(mic_tone) != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false,
                        "The hook and ringer were saved, but the test tone was not. Try again.");
    }
    if (boost_seen && config_set_mic_boost_db((uint8_t)mic_boost) != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false,
                        "The hook and ringer were saved, but the mic boost was not. Try again.");
    }
    if (pwr_seen && config_set_wifi_tx_power((uint8_t)wifi_pwr) != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false,
                        "The hook and ringer were saved, but the Wi-Fi power was not. Try again.");
    }
    if (pwr_seen) {
        wifi_apply_tx_power();
    }
    ESP_LOGI(TAG, "hook GPIO %u (%s), ringer BCLK %u LRC %u DIN %u, dial common %s, mic test tone %s, mic boost %d dB, wifi power %s",
             hook, hook ? (nc ? "NC" : "NO") : "off", bclk, ws, dout, dial_3v3 ? "3.3 V" : "GND",
             mic_tone ? "on" : "off", mic_boost, config_wifi_tx_power_name((uint8_t)wifi_pwr));
    return send_msg(req, "200 OK", true,
                    write_pins ? "Saved. The buttons, lights, hook, and speaker use these pins now."
                               : "Saved. The hook switch and speaker work on these pins now.");
}

/* A whole number in lo..hi, or -1. */
static int json_int(const cJSON *j, const char *k, int lo, int hi)
{
    const cJSON *v = cJSON_GetObjectItem(j, k);
    if (!cJSON_IsNumber(v) || v->valuedouble != (double)(int)v->valuedouble || v->valueint < lo || v->valueint > hi) {
        return -1;
    }
    return v->valueint;
}

/*
 * POST /api/secret {smtp_host, smtp_port, smtp_security ("tls" | "starttls"),
 * smtp_user, smtp_pass, from_name, kid_name, max_seconds, hourly_cap,
 * bedtime_ok}: the secret message email account and limits. smtp_pass left
 * out or empty keeps the saved password; clear_password: true erases it.
 * Device only, no Twilio. The password is never sent back (/api/status has
 * has_password only).
 */
static esp_err_t h_secret(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "Missing, too large or bad request.");
    }
    cfg_secret_t *s = calloc(1, sizeof(cfg_secret_t));
    if (!s) {
        cJSON_Delete(j);
        return send_msg(req, "503 Service Unavailable", false, "The phone is busy. Try again.");
    }
    char host[96], user[128], pass[96];
    trim_copy(json_str(j, "smtp_host"), host, sizeof(host));
    trim_copy(json_str(j, "smtp_user"), user, sizeof(user));
    /* App passwords are shown in groups ("abcd efgh ijkl mnop"): spaces out. */
    size_t pl = 0;
    for (const char *p = json_str(j, "smtp_pass"); *p && pl + 1 < sizeof(pass); p++) {
        if (*p != ' ') {
            pass[pl++] = *p;
        }
    }
    pass[pl] = '\0';
    const bool clear_pass = cJSON_IsTrue(cJSON_GetObjectItem(j, "clear_password"));
    trim_copy(json_str(j, "from_name"), s->from_name, sizeof(s->from_name));
    trim_copy(json_str(j, "kid_name"), s->kid_name, sizeof(s->kid_name));
    const int port = json_int(j, "smtp_port", 1, 65535);
    const int sec = json_security(j);
    const int max_s = json_int(j, "max_seconds", APP_SECRET_MAX_S_LO, APP_SECRET_MAX_S_HI);
    const int cap = json_int(j, "hourly_cap", APP_SECRET_CAP_LO, APP_SECRET_CAP_HI);
    s->bed_ok = cJSON_IsTrue(cJSON_GetObjectItem(j, "bedtime_ok"));
    cJSON *pw = cJSON_GetObjectItem(j, "smtp_pass");
    if (cJSON_IsString(pw)) {
        mbedtls_platform_zeroize(pw->valuestring, strlen(pw->valuestring));
    }
    cJSON_Delete(j);

    char e[120];
    const char *err = NULL;
    bool host_valid = host[0] && strlen(host) < sizeof(s->host);
    for (const char *p = host; host_valid && *p; p++) {
        host_valid = isalnum((unsigned char)*p) || *p == '.' || *p == '-';
    }
    if (host[0] && !host_valid) {
        err = "The mail server name doesn't look right (like smtp.gmail.com).";
    } else if (port < 0) {
        err = "Pick a port from 1 to 65535 (465 or 587 for most providers).";
    } else if (sec < 0) {
        err = "Bad security setting.";
    } else if (user[0] && !email_ok(user)) {
        err = "The login should be your full email address.";
    } else if (pl > 64) {
        err = "That password is too long (64 characters at most).";
    } else if (max_s < 0) {
        snprintf(e, sizeof(e), "Pick a longest secret from %d to %d seconds.", APP_SECRET_MAX_S_LO, APP_SECRET_MAX_S_HI);
        err = e;
    } else if (cap < 0) {
        snprintf(e, sizeof(e), "Pick %d to %d secrets per hour.", APP_SECRET_CAP_LO, APP_SECRET_CAP_HI);
        err = e;
    }
    if (err) {
        mbedtls_platform_zeroize(pass, sizeof(pass));
        free(s);
        return send_msg(req, "400 Bad Request", false, err);
    }
    strlcpy(s->host, host, sizeof(s->host));
    strlcpy(s->user, user, sizeof(s->user));
    strlcpy(s->pass, pass, sizeof(s->pass));
    mbedtls_platform_zeroize(pass, sizeof(pass));
    s->port = (uint16_t)port;
    s->security = (uint8_t)sec;
    s->max_s = (uint16_t)max_s;
    s->cap_hr = (uint8_t)cap;
    const esp_err_t r = config_set_secret(s, !s->pass[0] && !clear_pass);
    mbedtls_platform_zeroize(s, sizeof(*s));
    free(s);
    if (r != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false, "Could not save. Try again.");
    }
    ESP_LOGI(TAG, "secret message settings saved from the web page");
    return send_msg(req, "200 OK", true, "Saved.");
}

/* POST /api/secret/test {}: email the login's own address with the saved
 * settings. 202, the outcome is in /api/status secret.test. */
static esp_err_t h_secret_test(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    char err[120];
    if (!secret_test(err, sizeof(err))) {
        return send_msg(req, "409 Conflict", false, err);
    }
    ESP_LOGI(TAG, "test email from the web page");
    return send_msg(req, "202 Accepted", true, "Sending a test email...");
}

static esp_err_t h_hangup(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    if (approve_call_busy()) {
        approve_call_cancel();
    }
    sip_call_hangup();
    return send_msg(req, "200 OK", true, NULL);
}

/* ---------------------------------------------------------------------------
 * WiFi networks
 * ------------------------------------------------------------------------- */

/* GET /api/wifi: what the phone is on, its signal, and the saved list. */
static esp_err_t h_wifi(httpd_req_t *req)
{
    if (!host_ok(req)) {
        return send_msg(req, "403 Forbidden", false, "bad host");
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    wifi_json(o);
    return send_json(req, "200 OK", o);
}

/* 1 to 4 bars from the signal. */
static int signal_bars(int rssi)
{
    return rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : 1;
}

/*
 * POST /api/wifi/scan {}: nearby networks, one entry per SSID (its
 * strongest access point), strongest first, hidden ones left out. The radio
 * is 2.4 GHz only. Refused during a call: the scan hops channels and would
 * pause the audio. The connection itself stays up.
 */
static esp_err_t h_wifi_scan(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    if (sip_call_state() != CALL_IDLE) {
        return send_msg(req, "409 Conflict", false, "The phone is in a call. Scan again when the call has ended.");
    }
    static wifi_ap_record_t recs[24]; /* the server runs one handler at a time */
    int n = wifi_scan(recs, 24);
    if (n < 0) {
        return send_msg(req, "503 Service Unavailable", false, "The phone could not scan right now. Try again.");
    }
    char cur[33];
    bool up = wifi_current(cur, sizeof(cur), NULL);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON *arr = cJSON_AddArrayToObject(o, "networks");
    for (int i = 0; i < n; i++) {
        const char *ss = (const char *)recs[i].ssid;
        if (!ss[0]) {
            continue;
        }
        bool dup = false;
        for (int j = 0; j < i && !dup; j++) {
            dup = strcmp((const char *)recs[j].ssid, ss) == 0;
        }
        if (dup) {
            continue; /* sorted strongest first: keep the first */
        }
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "ssid", ss);
        cJSON_AddNumberToObject(e, "rssi", recs[i].rssi);
        cJSON_AddNumberToObject(e, "bars", signal_bars(recs[i].rssi));
        cJSON_AddBoolToObject(e, "secured", recs[i].authmode != WIFI_AUTH_OPEN);
        cJSON_AddBoolToObject(e, "saved", config_wifi_has(ss));
        cJSON_AddBoolToObject(e, "connected", up && strcmp(ss, cur) == 0);
        cJSON_AddItemToArray(arr, e);
    }
    return send_json(req, "200 OK", o);
}

/*
 * POST /api/wifi/add {ssid, password}: save a network (same SSID = new
 * password). Does not touch the current connection: the phone uses it the
 * next time it (re)connects, or right away if it is offline.
 */
static esp_err_t h_wifi_add(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "Missing, too large or bad request.");
    }
    char ssid[64], pass[80];
    strlcpy(ssid, json_str(j, "ssid"), sizeof(ssid)); /* not trimmed: spaces can be part of a name */
    strlcpy(pass, json_str(j, "password"), sizeof(pass));
    const size_t sl = strlen(json_str(j, "ssid")), pl = strlen(json_str(j, "password"));
    cJSON *pw = cJSON_GetObjectItem(j, "password");
    if (cJSON_IsString(pw)) {
        mbedtls_platform_zeroize(pw->valuestring, strlen(pw->valuestring));
    }
    cJSON_Delete(j);

    const char *err = NULL;
    if (sl < 1 || sl > 32) {
        err = sl ? "That network name is too long (32 bytes at most)." : "Type the network name.";
    } else if (pl != 0 && (pl < 8 || pl > 63)) {
        err = "A WiFi password has 8 to 63 characters. Leave it empty for an open network.";
    }
    bool updated = false;
    esp_err_t e = ESP_FAIL;
    if (!err) {
        e = config_wifi_add(ssid, pass, NULL, &updated);
    }
    mbedtls_platform_zeroize(pass, sizeof(pass));
    if (err) {
        return send_msg(req, "400 Bad Request", false, err);
    }
    if (e == ESP_ERR_NO_MEM) {
        char m[120];
        snprintf(m, sizeof(m), "The phone keeps %d networks at most. Remove one first.", CFG_MAX_WIFI);
        return send_msg(req, "409 Conflict", false, m);
    }
    if (e != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false, "Could not save. Try again.");
    }
    ESP_LOGI(TAG, "WiFi network %s from the web page", updated ? "password changed" : "added");
    wifi_history_new_password(ssid);
    wifi_networks_changed();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "updated", updated);
    cJSON_AddStringToObject(o, "message", updated ? "Password updated." : "Saved.");
    return send_json(req, "200 OK", o);
}

/*
 * POST /api/wifi/remove {ssid, confirm}: forget a network. Removing the one
 * the phone is on needs confirm: true (409 needs_confirm otherwise); the
 * phone then leaves it and joins the strongest other saved network. The
 * last saved network is never removed.
 */
static esp_err_t h_wifi_remove(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "Missing, too large or bad request.");
    }
    char ssid[33];
    strlcpy(ssid, json_str(j, "ssid"), sizeof(ssid));
    const bool confirm = cJSON_IsTrue(cJSON_GetObjectItem(j, "confirm"));
    cJSON_Delete(j);
    if (!ssid[0] || !config_wifi_has(ssid)) {
        return send_msg(req, "404 Not Found", false, "That network is not saved on the phone.");
    }
    if (config_wifi_count() <= 1) {
        return send_msg(req, "409 Conflict", false,
                        "This is the only saved network. Without it the phone could not get back on WiFi and "
                        "this page would be unreachable. Add another network first, or use Factory reset to "
                        "start over.");
    }
    char cur[33];
    if (wifi_current(cur, sizeof(cur), NULL) && strcmp(cur, ssid) == 0 && !confirm) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "ok", false);
        cJSON_AddBoolToObject(o, "needs_confirm", true);
        cJSON_AddStringToObject(o, "error",
                                "The phone is on this network right now. Removing it disconnects the phone, which "
                                "then joins the strongest other saved network. This page stops working unless "
                                "your computer can reach the phone there.");
        return send_json(req, "409 Conflict", o);
    }
    esp_err_t e = config_wifi_remove(ssid);
    if (e == ESP_ERR_INVALID_STATE) {
        return send_msg(req, "409 Conflict", false, "This is the only saved network.");
    }
    if (e != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false, "Could not remove it. Try again.");
    }
    ESP_LOGI(TAG, "WiFi network removed from the web page");
    esp_err_t r = send_msg(req, "200 OK", true, "Removed.");
    wifi_networks_changed(); /* after the reply: leaving the current network waits a moment more */
    return r;
}

/* Runs the reset after the reply has had time to leave the socket. */
static void factory_reset_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(500));
    app_factory_reset("setup page");
}

/*
 * POST /api/factory_reset {confirm: "RESET"}: erase everything (WiFi,
 * Twilio, numbers key, contacts, call length, bedtime, pins, secret
 * messages) and reboot into setup. The confirmation word is checked here
 * too, not only on the page.
 */
static esp_err_t h_factory_reset(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "Missing, too large or bad request.");
    }
    char word[16];
    trim_copy(json_str(j, "confirm"), word, sizeof(word));
    cJSON_Delete(j);
    if (strcmp(word, "RESET") != 0) {
        return send_msg(req, "400 Bad Request", false, "Type RESET in capital letters to confirm.");
    }
    if (twilio_provision_running()) {
        return send_msg(req, "409 Conflict", false, "Setup is running. Try again when it has finished.");
    }
    static bool s_started;
    if (s_started || xTaskCreate(factory_reset_task, "freset", 4096, NULL, 5, NULL) != pdPASS) {
        return send_msg(req, s_started ? "409 Conflict" : "500 Internal Server Error", false,
                        s_started ? "The phone is already erasing." : "Could not start. Try again.");
    }
    s_started = true;
    ESP_LOGW(TAG, "factory reset requested from the web page");
    return send_msg(req, "202 Accepted", true, "Erasing. The phone restarts in a few seconds.");
}

/* ---------------------------------------------------------------------------
 * Ringtone
 * ------------------------------------------------------------------------- */

static bool host_only(httpd_req_t *req)
{
    if (!host_ok(req)) {
        send_msg(req, "403 Forbidden", false, "bad host");
        return false;
    }
    return true;
}

static int query_slot(httpd_req_t *req)
{
    char q[160];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK) {
        return -1;
    }
    char slot[8];
    if (httpd_query_key_value(q, "slot", slot, sizeof(slot)) != ESP_OK) {
        return -1;
    }
    if (slot[0] < '1' || slot[0] > '0' + RING_CUSTOM_SLOTS || slot[1] != '\0') {
        return -1;
    }
    return slot[0] - '1';
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* httpd_query_key_value does not undo %XX. */
static void url_decode(char *s)
{
    char *w = s;
    const char *r = s;
    while (*r) {
        if (r[0] == '%' && hex_nibble(r[1]) >= 0 && hex_nibble(r[2]) >= 0) {
            *w++ = (char)((hex_nibble(r[1]) << 4) | hex_nibble(r[2]));
            r += 3;
            continue;
        }
        *w++ = *r++;
    }
    *w = '\0';
}

static void query_name(httpd_req_t *req, int slot, char *out, size_t out_len)
{
    snprintf(out, out_len, "Sound %d", slot + 1);
    char q[160];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK) {
        return;
    }
    char raw[48];
    if (httpd_query_key_value(q, "name", raw, sizeof(raw)) != ESP_OK || !raw[0]) {
        return;
    }
    url_decode(raw);
    size_t j = 0;
    for (size_t i = 0; raw[i] && j + 1 < out_len && j < 23; i++) {
        const unsigned char c = (unsigned char)raw[i];
        if (c >= 32 && c < 127) {
            out[j++] = (char)c;
        }
    }
    out[j] = '\0';
    if (!out[0]) {
        snprintf(out, out_len, "Sound %d", slot + 1);
    }
}

static bool call_is_idle(httpd_req_t *req)
{
    if (sip_call_state() == CALL_IDLE) {
        return true;
    }
    send_msg(req, "409 Conflict", false, "Hang up the call first.");
    return false;
}

static esp_err_t h_ringer(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "The ringtone settings were not readable.");
    }
    const int tone = json_int(j, "tone", 0, 255);
    const int volume = json_int(j, "volume", 0, RING_VOL_MAX);
    cJSON_Delete(j);
    if (tone < 0 || volume < 0 || !ring_tone_valid(tone)) {
        return send_msg(req, "400 Bad Request", false, "Pick a ringtone and a volume from 0 to 100.");
    }
    if (config_set_ring((uint8_t)tone, (uint8_t)volume) != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false, "Could not save the ringtone. Try again.");
    }
    return send_msg(req, "200 OK", true, "Saved.");
}

/* POST /api/ringer/volume {volume}: the slider. Saved, and the next block
 * of audio uses it. Does not restart I2S. */
static esp_err_t h_ringer_volume(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "The volume was not readable.");
    }
    const int volume = json_int(j, "volume", 0, RING_VOL_MAX);
    cJSON_Delete(j);
    if (volume < 0) {
        return send_msg(req, "400 Bad Request", false, "Volume is a number from 0 to 100.");
    }
    if (config_set_ring_volume((uint8_t)volume) != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false, "Could not save the volume. Try again.");
    }
    ESP_LOGI(TAG, "ringer volume %d", volume);
    return send_msg(req, "200 OK", true, "Volume updated.");
}

/* POST /api/ringer/low-power {on}: saved. On caps the speaker for a 3V3 amp. */
static esp_err_t h_ringer_low_power(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "That was not readable.");
    }
    cJSON *on = cJSON_GetObjectItem(j, "on");
    if (!cJSON_IsBool(on)) {
        cJSON_Delete(j);
        return send_msg(req, "400 Bad Request", false, "Tick or untick low-power ringer.");
    }
    const bool enable = cJSON_IsTrue(on);
    cJSON_Delete(j);
    if (config_set_ring_low_power(enable) != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false, "Could not save that. Try again.");
    }
    ESP_LOGI(TAG, "low-power ringer %s", enable ? "on" : "off");
    return send_msg(req, "200 OK", true,
                    enable ? "Low-power ringer is on. Peaks stay well under full scale."
                           : "Low-power ringer is off. Use this once the amplifier has 5 V.");
}

static esp_err_t h_ringer_preview(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    cJSON *j = read_json(req);
    if (!j) {
        ESP_LOGW(TAG, "preview request unreadable");
        return send_msg(req, "400 Bad Request", false, "The preview was not readable.");
    }
    const bool stop = cJSON_IsTrue(cJSON_GetObjectItem(j, "stop"));
    const int tone = json_int(j, "tone", 0, 255);
    const cJSON *vol_item = cJSON_GetObjectItem(j, "volume");
    const int volume = vol_item ? json_int(j, "volume", 0, RING_VOL_MAX) : -1;
    cJSON_Delete(j);
    if (stop) {
        ESP_LOGI(TAG, "preview stop requested");
        ringer_preview_stop();
        return send_msg(req, "200 OK", true, "Stopped.");
    }
    if (tone < 0 || !ring_tone_valid(tone)) {
        ESP_LOGW(TAG, "preview request rejected: tone %d", tone);
        return send_msg(req, "400 Bad Request", false, "That ringtone is not on this phone.");
    }
    if (vol_item && volume < 0) {
        return send_msg(req, "400 Bad Request", false, "Volume is a number from 0 to 100.");
    }
    if (volume >= 0 && config_set_ring_volume((uint8_t)volume) != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false, "Could not save the volume. Try again.");
    }
    if (volume >= 0) {
        ESP_LOGI(TAG, "preview request tone %d (%s), volume %d", tone, ring_tone_name(tone), volume);
    } else {
        ESP_LOGI(TAG, "preview request tone %d (%s)", tone, ring_tone_name(tone));
    }
    if (ring_tone_is_custom(tone)) {
        uint32_t n = 0;
        if (!ring_store_get(ring_custom_index(tone), NULL, 0, &n) || n == 0) {
            ESP_LOGW(TAG, "preview request rejected: empty custom tone %d", tone);
            return send_msg(req, "400 Bad Request", false, "That sound is empty. Upload one first.");
        }
    }
    const int rc = ringer_preview(tone);
    if (rc == -1) {
        ESP_LOGW(TAG, "preview refused: ringer is off or I2S did not start");
        return send_msg(req, "400 Bad Request", false, "Connect the ringer first (BCLK, LRC and DIN), then save those pins.");
    }
    if (rc == -2) {
        ESP_LOGW(TAG, "preview refused: a call is up");
        return send_msg(req, "409 Conflict", false, "The phone is on a call.");
    }
    if (ringer_earpiece() && ringer_is_configured()) {
        return send_msg(req, "200 OK", true, "Playing on the speaker and in the handset.");
    }
    if (ringer_earpiece()) {
        return send_msg(req, "200 OK", true, "Playing in the handset.");
    }
    return send_msg(req, "200 OK", true, "Playing on the speaker.");
}

/* POST /api/ringer/test {}: 1 kHz for 2 seconds, straight to I2S. */
static esp_err_t h_ringer_test(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    cJSON *j = read_json(req);
    if (!j) {
        ESP_LOGW(TAG, "test ringer request unreadable");
        return send_msg(req, "400 Bad Request", false, "The test was not readable.");
    }
    cJSON_Delete(j);
    ESP_LOGI(TAG, "test ringer request");
    const int rc = ringer_test();
    if (rc == -1) {
        ESP_LOGW(TAG, "test ringer refused: ringer is off or I2S did not start");
        return send_msg(req, "400 Bad Request", false,
                        "Connect the ringer first (BCLK, LRC and DIN), then save those pins.");
    }
    if (rc == -2) {
        ESP_LOGW(TAG, "test ringer refused: a call is up");
        return send_msg(req, "409 Conflict", false, "The phone is on a call.");
    }
    if (ringer_earpiece() && ringer_is_configured()) {
        return send_msg(req, "200 OK", true, "Playing a 1 kHz tone on the speaker and in the handset.");
    }
    if (ringer_earpiece()) {
        return send_msg(req, "200 OK", true, "Playing a 1 kHz tone in the handset.");
    }
    return send_msg(req, "200 OK", true, "Playing a 1 kHz tone for 2 seconds.");
}

/* POST /api/ringer/earpiece {on}: RAM only. Off again after a restart. */
static esp_err_t h_ringer_earpiece(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    cJSON *j = read_json(req);
    if (!j) {
        return send_msg(req, "400 Bad Request", false, "That was not readable.");
    }
    cJSON *on = cJSON_GetObjectItem(j, "on");
    if (!cJSON_IsBool(on)) {
        cJSON_Delete(j);
        return send_msg(req, "400 Bad Request", false, "Tick or untick the handset box.");
    }
    const bool enable = cJSON_IsTrue(on);
    cJSON_Delete(j);
    ringer_earpiece_set(enable);
    ESP_LOGI(TAG, "earpiece monitor %s", enable ? "on" : "off");
    return send_msg(req, "200 OK", true,
                    enable ? "Preview, Test ringer, and a real ring will also play in the handset."
                           : "The handset stays quiet for the ringer. A real ring stays on the speaker.");
}

static uint8_t *read_upload(httpd_req_t *req, char *err, size_t err_len)
{
    if (req->content_len == 0 || req->content_len > RING_UPLOAD_MAX) {
        snprintf(err, err_len, "That file is too big. Each sound can be up to 1 MB.");
        return NULL;
    }
    uint8_t *b = heap_caps_malloc(req->content_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) {
        snprintf(err, err_len, "The phone could not hold that file. Try a shorter one.");
        return NULL;
    }
    size_t got = 0;
    while (got < req->content_len) {
        const int r = httpd_req_recv(req, (char *)b + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            free(b);
            snprintf(err, err_len, "The upload stopped before the file arrived.");
            return NULL;
        }
        got += (size_t)r;
    }
    return b;
}

static esp_err_t h_ringtone_upload(httpd_req_t *req)
{
    if (!host_only(req) || !call_is_idle(req)) {
        return ESP_OK;
    }
    const int slot = query_slot(req);
    if (slot < 0) {
        return send_msg(req, "400 Bad Request", false, "Pick sound 1, 2, 3 or 4.");
    }
    char err[120];
    uint8_t *raw = read_upload(req, err, sizeof(err));
    if (!raw) {
        return send_msg(req, "400 Bad Request", false, err);
    }
    ringer_preview_stop();
    char name[24];
    query_name(req, slot, name, sizeof(name));
    const bool is_wav = req->content_len >= 12 && memcmp(raw, "RIFF", 4) == 0;
    esp_err_t saved = ESP_FAIL;
    bool truncated = false;
    unsigned saved_seconds = 0;
    if (is_wav) {
        int16_t *pcm = heap_caps_malloc(RING_WAV_MAX_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!pcm) {
            mbedtls_platform_zeroize(raw, req->content_len);
            free(raw);
            return send_msg(req, "500 Internal Server Error", false, "The phone could not hold that file. Try a shorter one.");
        }
        uint32_t nsamples = 0;
        const bool ok = ring_decode(raw, req->content_len, pcm, RING_WAV_MAX_SAMPLES, NULL, 0, &nsamples, &truncated, err,
                                    sizeof(err));
        mbedtls_platform_zeroize(raw, req->content_len);
        free(raw);
        if (!ok) {
            mbedtls_platform_zeroize(pcm, RING_WAV_MAX_SAMPLES * sizeof(int16_t));
            free(pcm);
            return send_msg(req, "400 Bad Request", false, err[0] ? err : "That file could not be used.");
        }
        saved = ring_store_write_pcm(slot, name, pcm, nsamples);
        saved_seconds = (unsigned)((nsamples + RING_RATE - 1u) / RING_RATE);
        mbedtls_platform_zeroize(pcm, RING_WAV_MAX_SAMPLES * sizeof(int16_t));
        free(pcm);
    } else {
        uint32_t src_n = 0;
        uint32_t rate = 0;
        const bool ok = ring_mp3_probe(raw, req->content_len, &src_n, &rate, err, sizeof(err));
        if (!ok) {
            mbedtls_platform_zeroize(raw, req->content_len);
            free(raw);
            return send_msg(req, "400 Bad Request", false, err[0] ? err : "That file could not be used.");
        }
        saved = ring_store_write_mp3(slot, name, raw, (uint32_t)req->content_len, src_n, rate);
        mbedtls_platform_zeroize(raw, req->content_len);
        free(raw);
    }
    if (saved != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false, "Could not store that sound. Try again.");
    }
    char msg[96];
    if (truncated) {
        snprintf(msg, sizeof(msg), "Saved the first %u seconds.", saved_seconds);
    } else {
        snprintf(msg, sizeof(msg), "Saved.");
    }
    return send_msg(req, "200 OK", true, msg);
}

static esp_err_t h_ringtone_delete(httpd_req_t *req)
{
    if (!host_only(req) || !call_is_idle(req)) {
        return ESP_OK;
    }
    const int slot = query_slot(req);
    if (slot < 0) {
        return send_msg(req, "400 Bad Request", false, "Pick sound 1, 2, 3 or 4.");
    }
    ringer_preview_stop();
    if (ring_store_clear(slot) != ESP_OK) {
        return send_msg(req, "500 Internal Server Error", false, "Could not remove that sound. Try again.");
    }
    return send_msg(req, "200 OK", true, "Removed.");
}

/* ---------------------------------------------------------------------------
 * Firmware update and settings backup
 * ------------------------------------------------------------------------- */

static void ota_reboot_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(800));
    health_restart("ota");
}

static esp_err_t h_firmware(httpd_req_t *req)
{
    if (!host_only(req) || !call_is_idle(req)) {
        return ESP_OK;
    }
    if (twilio_provision_running()) {
        return send_msg(req, "409 Conflict", false, "Setup is running. Try again when it has finished.");
    }
    if (secret_active()) {
        return send_msg(req, "409 Conflict", false, "A secret is being recorded. Try again when it has been sent.");
    }
    if (ota_remote_busy()) {
        return send_msg(req, "409 Conflict", false, "An update is already running.");
    }
    char err[192];
    err[0] = '\0';
    const esp_err_t e = ota_write_request(req, err, sizeof(err));
    if (e != ESP_OK) {
        const char *status = e == ESP_ERR_INVALID_STATE ? "409 Conflict" : "400 Bad Request";
        return send_msg(req, status, false, err[0] ? err : "The update did not start.");
    }
    const esp_err_t sent = send_msg(req, "200 OK", true, err);
    if (xTaskCreate(ota_reboot_task, "otareb", 3072, NULL, 5, NULL) != pdPASS) {
        vTaskDelay(pdMS_TO_TICKS(500));
        health_restart("ota");
    }
    return sent;
}

static void ota_check_json(httpd_req_t *req, const ota_check_t *c, const char *status)
{
    cJSON *o = cJSON_CreateObject();
    const bool ok = c->error[0] == '\0';
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddStringToObject(o, "current_version", c->current_version);
    cJSON_AddStringToObject(o, "latest_version", c->latest_version);
    cJSON_AddBoolToObject(o, "update_available", c->update_available);
    cJSON_AddStringToObject(o, "bin_url", c->bin_url);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", c->error);
    }
    send_json(req, status, o);
}

static esp_err_t h_ota_check(httpd_req_t *req)
{
    if (!host_only(req)) {
        return ESP_OK;
    }
    ota_check_t c;
    const esp_err_t e = ota_check_update(&c);
    if (e == ESP_OK) {
        ota_check_json(req, &c, "200 OK");
        return ESP_OK;
    }
    const char *status = (e == ESP_ERR_INVALID_STATE) ? "409 Conflict" : "503 Service Unavailable";
    if (!c.error[0]) {
        snprintf(c.error, sizeof(c.error), "Could not check for an update.");
    }
    ota_check_json(req, &c, status);
    return ESP_OK;
}

static esp_err_t h_ota_install(httpd_req_t *req)
{
    if (!post_ok(req) || !call_is_idle(req)) {
        return ESP_OK;
    }
    if (twilio_provision_running()) {
        return send_msg(req, "409 Conflict", false, "Setup is running. Try again when it has finished.");
    }
    if (secret_active()) {
        return send_msg(req, "409 Conflict", false, "A secret is being recorded. Try again when it has been sent.");
    }
    /* Drain the JSON body so a keep-alive client can send the next request. */
    if (req->content_len > 0) {
        char *body = read_body(req);
        free(body);
    }
    char err[160];
    err[0] = '\0';
    const esp_err_t e = ota_start_install(err, sizeof(err));
    if (e != ESP_OK) {
        const char *status = e == ESP_ERR_INVALID_STATE ? "409 Conflict" : "503 Service Unavailable";
        return send_msg(req, status, false, err[0] ? err : "The update did not start.");
    }
    return send_msg(req, "202 Accepted", true, "Installing. Leave this page open.");
}

static esp_err_t h_ota_status(httpd_req_t *req)
{
    if (!host_only(req)) {
        return ESP_OK;
    }
    ota_remote_status_t st;
    ota_remote_status(&st);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "state", ota_remote_state_name(st.state));
    cJSON_AddNumberToObject(o, "progress_pct", st.progress_pct);
    cJSON_AddNumberToObject(o, "bytes_written", (double)st.bytes_written);
    cJSON_AddNumberToObject(o, "total_bytes", (double)st.total_bytes);
    cJSON_AddStringToObject(o, "error", st.error);
    cJSON_AddStringToObject(o, "current_version", st.current_version);
    return send_json(req, "200 OK", o);
}

static bool backup_passwords(httpd_req_t *req)
{
    char query[64];
    char flag[8];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        return false;
    }
    if (httpd_query_key_value(query, "passwords", flag, sizeof(flag)) != ESP_OK) {
        return false;
    }
    return strcmp(flag, "1") == 0 || strcmp(flag, "true") == 0;
}

static esp_err_t h_backup_get(httpd_req_t *req)
{
    if (!host_only(req)) {
        return ESP_OK;
    }
    char *body = settings_backup_json(backup_passwords(req));
    if (!body) {
        return send_msg(req, "503 Service Unavailable", false, "The phone is busy. Try again.");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"kidphone-settings.json\"");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const esp_err_t err = httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
    mbedtls_platform_zeroize(body, strlen(body));
    cJSON_free(body);
    return err;
}

static char *read_large_body(httpd_req_t *req, size_t cap)
{
    if (req->content_len == 0 || (size_t)req->content_len > cap) {
        return NULL;
    }
    char *b = heap_caps_calloc(1, (size_t)req->content_len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) {
        b = calloc(1, (size_t)req->content_len + 1);
    }
    if (!b) {
        return NULL;
    }
    size_t got = 0;
    int timeouts = 0;
    while (got < (size_t)req->content_len) {
        const int r = httpd_req_recv(req, b + got, (size_t)req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts > 60) {
                free(b);
                return NULL;
            }
            continue;
        }
        timeouts = 0;
        if (r <= 0) {
            free(b);
            return NULL;
        }
        got += (size_t)r;
    }
    return b;
}

static esp_err_t h_backup_post(httpd_req_t *req)
{
    if (!host_only(req) || !call_is_idle(req)) {
        return ESP_OK;
    }
    if (twilio_provision_running()) {
        return send_msg(req, "409 Conflict", false, "Setup is running. Try again when it has finished.");
    }
    char *body = read_large_body(req, 48 * 1024);
    if (!body) {
        return send_msg(req, "400 Bad Request", false, "The file is empty, too large, or was not readable.");
    }
    char err[200];
    const bool ok = settings_backup_apply(body, (size_t)req->content_len, err, sizeof(err));
    mbedtls_platform_zeroize(body, strlen(body));
    free(body);
    return send_msg(req, ok ? "200 OK" : "400 Bad Request", ok, err);
}

/* ---------------------------------------------------------------------------
 * Log viewer and button / light test
 * ------------------------------------------------------------------------- */

static esp_err_t send_html(httpd_req_t *req, const char *start, const char *end)
{
    if (!host_ok(req)) {
        return send_msg(req, "403 Forbidden", false, "bad host");
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    return httpd_resp_send(req, start, end - start - 1);
}

static esp_err_t send_pcm_wav(httpd_req_t *req, const char *filename, const int16_t *pcm, size_t n, uint32_t rate)
{
    httpd_resp_set_type(req, "audio/wav");
    char disp[80];
    snprintf(disp, sizeof(disp), "attachment; filename=\"%s\"", filename);
    httpd_resp_set_hdr(req, "Content-Disposition", disp);
    uint8_t hdr[WAV_HEADER_BYTES];
    wav_header(hdr, rate, n);
    if (httpd_resp_send_chunk(req, (const char *)hdr, WAV_HEADER_BYTES) != ESP_OK) {
        httpd_resp_send_chunk(req, NULL, 0);
        return ESP_FAIL;
    }
    const uint8_t *p = (const uint8_t *)pcm;
    size_t left = n * sizeof(int16_t);
    while (left) {
        const size_t chunk = left > 4096 ? 4096 : left;
        if (httpd_resp_send_chunk(req, (const char *)p, chunk) != ESP_OK) {
            httpd_resp_send_chunk(req, NULL, 0);
            return ESP_FAIL;
        }
        p += chunk;
        left -= chunk;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t h_mic_wav(httpd_req_t *req)
{
    if (!host_ok(req)) {
        return send_msg(req, "403 Forbidden", false, "bad host");
    }
    const bool raw = strstr(req->uri, "raw") != NULL;
    const int16_t *pcm = NULL;
    size_t n = 0;
    uint32_t rate = 0;
    if (!audio_mic_wav_acquire(raw, &pcm, &n, &rate)) {
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_send(req, "No recording yet. Lift the handset and press Record 5 s of the mic, or place a call.",
                               HTTPD_RESP_USE_STRLEN);
    }
    const esp_err_t err = send_pcm_wav(req, raw ? "mic_raw.wav" : "mic_8k.wav", pcm, n, rate);
    audio_mic_wav_release();
    return err;
}

static esp_err_t h_mic_record(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    if (audio_mic_capture_begin()) {
        return send_msg(req, "200 OK", true, "Recording 5 seconds. Then download the two files below.");
    }
    return send_msg(req, "409 Conflict", false, "A recording is being downloaded, or there is no memory. Try again.");
}

static esp_err_t h_log_prev(httpd_req_t *req)
{
    if (!host_ok(req)) {
        return send_msg(req, "403 Forbidden", false, "bad host");
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "text", boot_diag_prev_log());
    cJSON_AddStringToObject(o, "detail", boot_diag_detail());
    return send_json(req, "200 OK", o);
}

static esp_err_t h_log_page(httpd_req_t *req)
{
    return send_html(req, log_page_start, log_page_end);
}

static esp_err_t h_hwtest_page(httpd_req_t *req)
{
    return send_html(req, hwtest_page_start, hwtest_page_end);
}

static esp_err_t h_log_get(httpd_req_t *req)
{
    if (!host_ok(req)) {
        return send_msg(req, "403 Forbidden", false, "bad host");
    }
    uint32_t since = 0;
    char query[48];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        char v[16];
        if (httpd_query_key_value(query, "since", v, sizeof(v)) == ESP_OK) {
            since = (uint32_t)strtoul(v, NULL, 10);
        }
    }
    char *text = heap_caps_malloc(LOG_BUF_BYTES + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!text) {
        return send_msg(req, "503 Service Unavailable", false, "out of memory");
    }
    uint32_t seq = 0;
    bool gap = false;
    log_buf_read(since, text, LOG_BUF_BYTES + 1, &seq, &gap);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "seq", seq);
    cJSON_AddBoolToObject(o, "gap", gap);
    cJSON_AddStringToObject(o, "text", text);
    heap_caps_free(text);
    return send_json(req, "200 OK", o);
}

static esp_err_t h_log_clear(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    log_buf_clear();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddNumberToObject(o, "seq", 0);
    return send_json(req, "200 OK", o);
}

static cJSON *hwtest_status(void)
{
    cfg_pins_t pins;
    pins_applied(&pins);
    uint8_t hook_gpio = 0;
    bool hook_nc = false;
    config_get_hook(&hook_gpio, &hook_nc);
    const int64_t ms = esp_timer_get_time() / 1000;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "active", hwtest_active());
    cJSON_AddBoolToObject(o, "chase", hwtest_chase_on());
    cJSON *hook = cJSON_AddObjectToObject(o, "hook");
    const bool saved = hook_gpio != 0;
    cJSON_AddBoolToObject(hook, "saved", saved);
    if (saved) {
        cJSON_AddNumberToObject(hook, "gpio", hook_gpio);
    } else {
        cJSON_AddNullToObject(hook, "gpio");
    }
    cJSON_AddBoolToObject(hook, "nc", hook_nc);
    cJSON_AddBoolToObject(hook, "on_hook", hook_state() == 1);
    cJSON_AddNumberToObject(hook, "count", hwtest_hook_count());
    uint8_t bclk = 0, ws = 0, dout = 0;
    config_get_ringer(&bclk, &ws, &dout);
    cJSON *spk = cJSON_AddObjectToObject(o, "speaker");
    cJSON_AddNumberToObject(spk, "bclk", bclk);
    cJSON_AddNumberToObject(spk, "ws", ws);
    cJSON_AddNumberToObject(spk, "dout", dout);
    cJSON *arr = cJSON_AddArrayToObject(o, "buttons");
    int show = pins.count < 10 ? 10 : pins.count;
    if (show > CFG_MAX_CONTACTS) {
        show = CFG_MAX_CONTACTS;
    }
    for (int i = 0; i < show; i++) {
        cJSON *b = cJSON_CreateObject();
        const bool wired = i < pins.count && pins.button[i] >= 0;
        cJSON_AddNumberToObject(b, "n", i + 1);
        cJSON_AddBoolToObject(b, "wired", wired);
        cJSON_AddNumberToObject(b, "count", hwtest_press_count(i));
        cJSON_AddBoolToObject(b, "down", wired && pins_button_sense(pins.button[i]) == 0);
        if (wired) {
            cJSON_AddNumberToObject(b, "gpio", pins.button[i]);
        } else {
            cJSON_AddNullToObject(b, "gpio");
        }
        if (wired && pins.lamp[i] >= 0) {
            cJSON_AddNumberToObject(b, "lamp", pins.lamp[i]);
            cJSON_AddBoolToObject(b, "lamp_on", hwtest_lamp_is_on(i, &pins, ms));
        } else {
            cJSON_AddNullToObject(b, "lamp");
            cJSON_AddBoolToObject(b, "lamp_on", false);
        }
        cJSON_AddItemToArray(arr, b);
    }
    return o;
}

static esp_err_t h_hwtest_get(httpd_req_t *req)
{
    if (!host_ok(req)) {
        return send_msg(req, "403 Forbidden", false, "bad host");
    }
    hwtest_touch();
    return send_json(req, "200 OK", hwtest_status());
}

static esp_err_t h_hwtest_post(httpd_req_t *req)
{
    if (!post_ok(req)) {
        return ESP_OK;
    }
    char *body = read_body(req);
    if (!body) {
        return send_msg(req, "400 Bad Request", false, "Send a JSON body.");
    }
    cJSON *root = cJSON_Parse(body);
    free(body);
    if (!root) {
        return send_msg(req, "400 Bad Request", false, "That was not JSON.");
    }
    const cJSON *opj = cJSON_GetObjectItemCaseSensitive(root, "op");
    const char *op = cJSON_IsString(opj) ? opj->valuestring : "";
    if (strcmp(op, "leave") == 0) {
        cJSON_Delete(root);
        hwtest_leave();
        return send_msg(req, "200 OK", true, "lights back to normal");
    }
    if (strcmp(op, "all") == 0) {
        hwtest_set_all(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "on")));
    } else if (strcmp(op, "chase") == 0) {
        hwtest_set_chase(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "on")));
    } else if (strcmp(op, "led") == 0) {
        const cJSON *idx = cJSON_GetObjectItemCaseSensitive(root, "index");
        if (!cJSON_IsNumber(idx)) {
            cJSON_Delete(root);
            return send_msg(req, "400 Bad Request", false, "Which light?");
        }
        hwtest_set_lamp((int)idx->valuedouble, cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "on")));
    } else {
        cJSON_Delete(root);
        return send_msg(req, "400 Bad Request", false, "Unknown test command.");
    }
    cJSON_Delete(root);
    return send_json(req, "200 OK", hwtest_status());
}

/* ---------------------------------------------------------------------------
 * Start
 * ------------------------------------------------------------------------- */

static void start_mdns(void)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS init failed: %s", esp_err_to_name(err));
        return;
    }
    mdns_hostname_set(APP_HOSTNAME);
    mdns_instance_name_set(APP_DEVICE_NAME);
    mdns_service_add(APP_DEVICE_NAME, "_http", "_tcp", APP_HTTP_PORT, NULL, 0);
}

void setup_server_start(void)
{
    ota_remote_init();
    start_mdns();

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = APP_HTTP_PORT;
    cfg.stack_size = APP_HTTP_STACK;
    cfg.max_open_sockets = 5;
    cfg.max_uri_handlers = 48; /* 43 registered */
    cfg.lru_purge_enable = true;
    cfg.core_id = 0;
    httpd_handle_t srv = NULL;
    esp_err_t err = httpd_start(&srv, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server start failed: %s", esp_err_to_name(err));
        return;
    }
    static const httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = h_page},
        {.uri = "/api/status", .method = HTTP_GET, .handler = h_status},
        {.uri = "/api/provision", .method = HTTP_POST, .handler = h_provision},
        {.uri = "/api/contacts", .method = HTTP_POST, .handler = h_contacts},
        {.uri = "/api/settings", .method = HTTP_POST, .handler = h_settings},
        {.uri = "/api/prompt/sample", .method = HTTP_POST, .handler = h_prompt_sample},
        {.uri = "/api/bedtime", .method = HTTP_POST, .handler = h_bedtime},
        {.uri = "/api/pins", .method = HTTP_POST, .handler = h_pins},
        {.uri = "/api/hardware", .method = HTTP_POST, .handler = h_hardware},
        {.uri = "/api/ringer", .method = HTTP_POST, .handler = h_ringer},
        {.uri = "/api/ringer/volume", .method = HTTP_POST, .handler = h_ringer_volume},
        {.uri = "/api/ringer/low-power", .method = HTTP_POST, .handler = h_ringer_low_power},
        {.uri = "/api/ringer/preview", .method = HTTP_POST, .handler = h_ringer_preview},
        {.uri = "/api/ringer/test", .method = HTTP_POST, .handler = h_ringer_test},
        {.uri = "/api/ringer/earpiece", .method = HTTP_POST, .handler = h_ringer_earpiece},
        {.uri = "/api/ringtone", .method = HTTP_POST, .handler = h_ringtone_upload},
        {.uri = "/api/ringtone", .method = HTTP_DELETE, .handler = h_ringtone_delete},
        {.uri = "/api/secret", .method = HTTP_POST, .handler = h_secret},
        {.uri = "/api/secret/test", .method = HTTP_POST, .handler = h_secret_test},
        {.uri = "/api/call", .method = HTTP_POST, .handler = h_call},
        {.uri = "/api/calling", .method = HTTP_POST, .handler = h_calling},
        {.uri = "/api/hangup", .method = HTTP_POST, .handler = h_hangup},
        {.uri = "/api/factory_reset", .method = HTTP_POST, .handler = h_factory_reset},
        {.uri = "/api/wifi", .method = HTTP_GET, .handler = h_wifi},
        {.uri = "/api/wifi/scan", .method = HTTP_POST, .handler = h_wifi_scan},
        {.uri = "/api/wifi/add", .method = HTTP_POST, .handler = h_wifi_add},
        {.uri = "/api/wifi/remove", .method = HTTP_POST, .handler = h_wifi_remove},
        {.uri = "/api/firmware", .method = HTTP_POST, .handler = h_firmware},
        {.uri = "/api/ota/check", .method = HTTP_GET, .handler = h_ota_check},
        {.uri = "/api/ota/install", .method = HTTP_POST, .handler = h_ota_install},
        {.uri = "/api/ota/status", .method = HTTP_GET, .handler = h_ota_status},
        {.uri = "/api/backup", .method = HTTP_GET, .handler = h_backup_get},
        {.uri = "/api/backup", .method = HTTP_POST, .handler = h_backup_post},
        {.uri = "/log", .method = HTTP_GET, .handler = h_log_page},
        {.uri = "/api/log", .method = HTTP_GET, .handler = h_log_get},
        {.uri = "/api/log/prev", .method = HTTP_GET, .handler = h_log_prev},
        {.uri = "/api/log/clear", .method = HTTP_POST, .handler = h_log_clear},
        {.uri = "/hwtest", .method = HTTP_GET, .handler = h_hwtest_page},
        {.uri = "/api/hwtest", .method = HTTP_GET, .handler = h_hwtest_get},
        {.uri = "/api/hwtest", .method = HTTP_POST, .handler = h_hwtest_post},
        {.uri = "/api/mic/record", .method = HTTP_POST, .handler = h_mic_record},
        {.uri = "/mic_raw.wav", .method = HTTP_GET, .handler = h_mic_wav},
        {.uri = "/mic_8k.wav", .method = HTTP_GET, .handler = h_mic_wav},
    };
    _Static_assert(sizeof(uris) / sizeof(uris[0]) <= 48, "raise max_uri_handlers");
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        esp_err_t e = httpd_register_uri_handler(srv, &uris[i]);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "register %s failed: %s", uris[i].uri, esp_err_to_name(e));
        }
    }
    ESP_LOGI(TAG, "setup page: http://%s.local/ (port %d)", APP_HOSTNAME, APP_HTTP_PORT);
}
