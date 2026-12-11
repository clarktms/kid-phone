#include "settings_backup.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "mbedtls/platform_util.h"

#include "app_config.h"
#include "config_store.h"
#include "pins.h"
#include "prompts.h"
#include "ringtone.h"
#include "schedule.h"
#include "wifi.h"

static const char *TAG = "backup";

#define BACKUP_SCHEMA 1

static void note(char *err, size_t n, const char *msg)
{
    if (err && n) {
        snprintf(err, n, "%s", msg);
    }
}

static bool too_long(const char *s, size_t cap)
{
    return !s || strlen(s) >= cap;
}

static const cJSON *field(const cJSON *j, const char *key)
{
    return j ? cJSON_GetObjectItem(j, key) : NULL;
}

static bool take_str(const cJSON *j, const char *key, char *dst, size_t cap, bool *present, char *err, size_t err_n,
                     const char *label)
{
    const cJSON *v = field(j, key);
    if (!v) {
        if (present) {
            *present = false;
        }
        return true;
    }
    if (present) {
        *present = true;
    }
    if (!cJSON_IsString(v) || too_long(v->valuestring, cap)) {
        snprintf(err, err_n, "%s is missing or too long.", label);
        return false;
    }
    memcpy(dst, v->valuestring, strlen(v->valuestring) + 1);
    return true;
}

static bool take_int(const cJSON *j, const char *key, int *dst, bool *present, int lo, int hi, char *err, size_t err_n,
                     const char *label)
{
    const cJSON *v = field(j, key);
    if (!v) {
        if (present) {
            *present = false;
        }
        return true;
    }
    if (present) {
        *present = true;
    }
    if (!cJSON_IsNumber(v) || v->valueint < lo || v->valueint > hi) {
        snprintf(err, err_n, "%s is out of range.", label);
        return false;
    }
    *dst = v->valueint;
    return true;
}

static bool take_bool(const cJSON *j, const char *key, bool *dst, bool *present, char *err, size_t err_n, const char *label)
{
    const cJSON *v = field(j, key);
    if (!v) {
        if (present) {
            *present = false;
        }
        return true;
    }
    if (present) {
        *present = true;
    }
    if (cJSON_IsBool(v)) {
        *dst = cJSON_IsTrue(v);
        return true;
    }
    if (cJSON_IsNumber(v)) {
        *dst = v->valueint != 0;
        return true;
    }
    snprintf(err, err_n, "%s is not yes or no.", label);
    return false;
}

static cJSON *contact_json(const cfg_contact_t *c, int slot)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "slot", slot);
    cJSON_AddStringToObject(o, "name", c->name);
    cJSON_AddStringToObject(o, "number", c->number);
    cJSON_AddNumberToObject(o, "ring", c->ring);
    cJSON_AddNumberToObject(o, "secret", c->secret);
    cJSON_AddStringToObject(o, "email", c->email);
    cJSON *s = cJSON_AddObjectToObject(o, "schedule");
    cJSON_AddBoolToObject(s, "enabled", c->sched.enabled);
    cJSON_AddStringToObject(s, "tz", c->sched.tz);
    cJSON_AddStringToObject(s, "tz_name", c->sched.tz_name);
    cJSON *w = cJSON_AddArrayToObject(s, "windows");
    for (int i = 0; i < c->sched.nwin && i < CFG_MAX_WINDOWS; i++) {
        cJSON *one = cJSON_CreateObject();
        cJSON_AddNumberToObject(one, "days", c->sched.win[i].days);
        cJSON_AddNumberToObject(one, "start", c->sched.win[i].start_min);
        cJSON_AddNumberToObject(one, "end", c->sched.win[i].end_min);
        cJSON_AddItemToArray(w, one);
    }
    return o;
}

char *settings_backup_json(bool with_passwords)
{
    app_cfg_t *c = calloc(1, sizeof(*c));
    cfg_wifi_t *wifi = calloc(CFG_MAX_WIFI, sizeof(*wifi));
    if (!c || !wifi) {
        free(c);
        free(wifi);
        return NULL;
    }
    config_get(c);
    const int nw = config_wifi_get(wifi, CFG_MAX_WIFI);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "schema", BACKUP_SCHEMA);
    cJSON_AddStringToObject(root, "firmware", esp_app_get_description()->version);
    cJSON_AddBoolToObject(root, "passwords", with_passwords);
    cJSON_AddStringToObject(root, "note", "Uploaded ringtone audio is not included.");
    cJSON *wl = cJSON_AddArrayToObject(root, "wifi");
    for (int i = 0; i < nw; i++) {
        cJSON *n = cJSON_CreateObject();
        cJSON_AddStringToObject(n, "ssid", wifi[i].ssid);
        cJSON_AddBoolToObject(n, "secured", wifi[i].pass[0] != '\0');
        if (with_passwords) {
            cJSON_AddStringToObject(n, "pass", wifi[i].pass);
        }
        cJSON_AddItemToArray(wl, n);
    }
    cJSON *t = cJSON_AddObjectToObject(root, "twilio");
    cJSON_AddBoolToObject(t, "provisioned", c->provisioned);
    cJSON_AddStringToObject(t, "account_sid", c->account_sid);
    cJSON_AddStringToObject(t, "sip_domain", c->sip_domain);
    cJSON_AddStringToObject(t, "sip_user", c->sip_user);
    if (with_passwords) {
        cJSON_AddStringToObject(t, "sip_pass", c->sip_pass);
    }
    cJSON_AddStringToObject(t, "caller_id", c->caller_id);
    cJSON_AddNumberToObject(t, "call_program", c->call_program);
    cJSON_AddBoolToObject(t, "dedicated", c->tw_dedicated);
    cJSON_AddBoolToObject(t, "stir_allow_c", c->stir_allow_c);
    cJSON_AddStringToObject(t, "key_sid", c->key_sid);
    if (with_passwords) {
        cJSON_AddStringToObject(t, "key_secret", c->key_secret);
    }
    cJSON_AddStringToObject(t, "svc_sid", c->svc_sid);
    cJSON_AddStringToObject(t, "env_sid", c->env_sid);
    cJSON *cs = cJSON_AddArrayToObject(root, "contacts");
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        cJSON_AddItemToArray(cs, contact_json(&c->contacts[i], i + 1));
    }
    cJSON *pins = cJSON_AddObjectToObject(root, "pins");
    cJSON_AddNumberToObject(pins, "count", c->pins.count);
    cJSON *buttons = cJSON_AddArrayToObject(pins, "buttons");
    cJSON *lamps = cJSON_AddArrayToObject(pins, "lamps");
    for (int i = 0; i < c->pins.count && i < CFG_MAX_CONTACTS; i++) {
        cJSON_AddItemToArray(buttons, cJSON_CreateNumber(c->pins.button[i]));
        cJSON_AddItemToArray(lamps, cJSON_CreateNumber(c->pins.lamp[i]));
    }
    cJSON *hook = cJSON_AddObjectToObject(root, "hook");
    cJSON_AddNumberToObject(hook, "gpio", c->hook_gpio);
    cJSON_AddBoolToObject(hook, "nc", c->hook_nc);
    cJSON_AddBoolToObject(root, "dial_common_3v3", c->dial_common_3v3);
    cJSON_AddBoolToObject(root, "mic_test_tone", c->mic_test_tone);
    cJSON_AddNumberToObject(root, "mic_boost_db", c->mic_boost_db);
    cJSON_AddStringToObject(root, "wifi_power", config_wifi_tx_power_name(c->wifi_tx_power));
    cJSON *rg = cJSON_AddObjectToObject(root, "ringer");
    cJSON_AddNumberToObject(rg, "bclk", c->ring_bclk);
    cJSON_AddNumberToObject(rg, "ws", c->ring_ws);
    cJSON_AddNumberToObject(rg, "dout", c->ring_dout);
    cJSON *tone = cJSON_AddObjectToObject(root, "ringtone");
    cJSON_AddNumberToObject(tone, "tone", c->ring_tone);
    cJSON_AddNumberToObject(tone, "volume", c->ring_vol);
    cJSON_AddBoolToObject(tone, "low_power", c->ring_low);
    cJSON_AddNumberToObject(root, "call_minutes", c->max_call_min);
    cJSON_AddStringToObject(root, "lang", prompt_lang_code((prompt_lang_t)c->lang));
    cJSON_AddNumberToObject(root, "emergency_taps", c->emerg_taps);
    cJSON *bed = cJSON_AddObjectToObject(root, "bedtime");
    cJSON_AddBoolToObject(bed, "enabled", c->bedtime.enabled);
    cJSON_AddNumberToObject(bed, "start", c->bedtime.start_min);
    cJSON_AddNumberToObject(bed, "end", c->bedtime.end_min);
    cJSON_AddStringToObject(bed, "tz", c->bedtime.tz);
    cJSON_AddStringToObject(bed, "tz_name", c->bedtime.tz_name);
    cJSON *sec = cJSON_AddObjectToObject(root, "secret");
    cJSON_AddStringToObject(sec, "host", c->secret.host);
    cJSON_AddNumberToObject(sec, "port", c->secret.port);
    cJSON_AddNumberToObject(sec, "security", c->secret.security);
    cJSON_AddStringToObject(sec, "user", c->secret.user);
    if (with_passwords) {
        cJSON_AddStringToObject(sec, "pass", c->secret.pass);
    }
    cJSON_AddStringToObject(sec, "from_name", c->secret.from_name);
    cJSON_AddStringToObject(sec, "kid_name", c->secret.kid_name);
    cJSON_AddNumberToObject(sec, "max_seconds", c->secret.max_s);
    cJSON_AddNumberToObject(sec, "hourly_cap", c->secret.cap_hr);
    cJSON_AddBoolToObject(sec, "bedtime_ok", c->secret.bed_ok);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    config_wipe(c);
    free(c);
    mbedtls_platform_zeroize(wifi, CFG_MAX_WIFI * sizeof(*wifi));
    free(wifi);
    if (!out) {
        ESP_LOGE(TAG, "could not build the settings file");
    }
    return out;
}

static bool parse_schedule(const cJSON *s, cfg_schedule_t *out, char *err, size_t err_n)
{
    if (!s) {
        return true;
    }
    if (!cJSON_IsObject(s)) {
        note(err, err_n, "A contact's hours are not readable.");
        return false;
    }
    if (!take_bool(s, "enabled", &out->enabled, NULL, err, err_n, "A contact's hours") ||
        !take_str(s, "tz", out->tz, sizeof(out->tz), NULL, err, err_n, "A contact's time zone") ||
        !take_str(s, "tz_name", out->tz_name, sizeof(out->tz_name), NULL, err, err_n, "A contact's time zone")) {
        return false;
    }
    const cJSON *wins = field(s, "windows");
    if (!wins) {
        return true;
    }
    if (!cJSON_IsArray(wins) || cJSON_GetArraySize(wins) > CFG_MAX_WINDOWS) {
        note(err, err_n, "A contact has too many hours.");
        return false;
    }
    out->nwin = 0;
    const cJSON *w;
    cJSON_ArrayForEach(w, wins) {
        int days = 0, start = 0, end = 0;
        if (!take_int(w, "days", &days, NULL, 0, 127, err, err_n, "Days") ||
            !take_int(w, "start", &start, NULL, 0, 1439, err, err_n, "A start time") ||
            !take_int(w, "end", &end, NULL, 0, 1439, err, err_n, "An end time")) {
            return false;
        }
        out->win[out->nwin].days = (uint8_t)days;
        out->win[out->nwin].start_min = (uint16_t)start;
        out->win[out->nwin].end_min = (uint16_t)end;
        out->nwin++;
    }
    return true;
}

static bool parse_contacts(const cJSON *arr, cfg_contact_t *out, char *err, size_t err_n)
{
    memset(out, 0, sizeof(cfg_contact_t) * CFG_MAX_CONTACTS);
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        out[i].ring = RING_TONE_FOLLOW;
    }
    if (!cJSON_IsArray(arr)) {
        note(err, err_n, "The people in this file are not a list.");
        return false;
    }
    int index = 0;
    const cJSON *item;
    cJSON_ArrayForEach(item, arr) {
        int slot = index + 1;
        bool slot_set = false;
        if (!cJSON_IsObject(item) || !take_int(item, "slot", &slot, &slot_set, 1, CFG_MAX_CONTACTS, err, err_n, "A button number")) {
            return false;
        }
        if (!slot_set) {
            slot = index + 1;
        }
        if (index >= CFG_MAX_CONTACTS) {
            note(err, err_n, "This file has too many people.");
            return false;
        }
        cfg_contact_t *c = &out[slot - 1];
        if (c->number[0] || c->name[0] || c->email[0] || c->secret) {
            note(err, err_n, "Two entries use the same button.");
            return false;
        }
        int ring = RING_TONE_FOLLOW, secret = CFG_SECRET_OFF;
        if (!take_str(item, "name", c->name, sizeof(c->name), NULL, err, err_n, "A name") ||
            !take_str(item, "number", c->number, sizeof(c->number), NULL, err, err_n, "A number") ||
            !take_str(item, "email", c->email, sizeof(c->email), NULL, err, err_n, "An email") ||
            !take_int(item, "ring", &ring, NULL, 0, 255, err, err_n, "A ringtone") ||
            !take_int(item, "secret", &secret, NULL, 0, CFG_SECRET_DEDICATED, err, err_n, "A secret setting") ||
            !parse_schedule(field(item, "schedule"), &c->sched, err, err_n)) {
            return false;
        }
        if (ring != RING_TONE_FOLLOW && !ring_tone_valid(ring)) {
            note(err, err_n, "A ringtone in this file is not one this phone knows.");
            return false;
        }
        if (secret != CFG_SECRET_OFF && !c->email[0]) {
            note(err, err_n, "A secret button in this file has no email.");
            return false;
        }
        c->ring = (uint8_t)ring;
        c->secret = (uint8_t)secret;
        index++;
    }
    return true;
}

static bool pin_used(const cfg_pins_t *p, int gpio)
{
    if (gpio <= 0) {
        return false;
    }
    for (int i = 0; i < p->count && i < CFG_MAX_CONTACTS; i++) {
        if (p->button[i] == gpio || p->lamp[i] == gpio) {
            return true;
        }
    }
    return false;
}

static bool hardware_ok(const cfg_pins_t *pins, int hook, int bclk, int ws, int dout, char *err, size_t err_n)
{
    if (pins_validate(pins, err, err_n)) {
        return false;
    }
    if (hook && (!pins_is_assignable(hook) || pin_used(pins, hook))) {
        note(err, err_n, "The hook pin in this file cannot be used.");
        return false;
    }
    if ((bclk || ws || dout) && !(bclk && ws && dout)) {
        note(err, err_n, "The ringer needs all three pins, or none.");
        return false;
    }
    if (bclk && (!pins_is_assignable(bclk) || !pins_is_assignable(ws) || !pins_is_assignable(dout) || bclk == ws ||
                 bclk == dout || ws == dout || bclk == hook || ws == hook || dout == hook || pin_used(pins, bclk) ||
                 pin_used(pins, ws) || pin_used(pins, dout))) {
        note(err, err_n, "The ringer pins in this file cannot be used.");
        return false;
    }
    return true;
}

static const cfg_wifi_t *find_wifi(const cfg_wifi_t *list, int n, const char *ssid)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(list[i].ssid, ssid) == 0) {
            return &list[i];
        }
    }
    return NULL;
}

bool settings_backup_apply(const char *json, size_t len, char *err, size_t err_n)
{
    note(err, err_n, "This file could not be read.");
    if (!json || !len || len > 48 * 1024) {
        note(err, err_n, "This file is empty or too large.");
        return false;
    }
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        note(err, err_n, "This file is not a settings backup.");
        return false;
    }
    const cJSON *schema = field(root, "schema");
    if (!cJSON_IsNumber(schema) || schema->valueint != BACKUP_SCHEMA) {
        cJSON_Delete(root);
        note(err, err_n, "This file is from a different version of the phone.");
        return false;
    }
    app_cfg_t *cur = calloc(1, sizeof(*cur));
    cfg_wifi_t *saved = calloc(CFG_MAX_WIFI, sizeof(*saved));
    cfg_wifi_t *neu = calloc(CFG_MAX_WIFI, sizeof(*neu));
    if (!cur || !saved || !neu) {
        free(cur);
        free(saved);
        free(neu);
        cJSON_Delete(root);
        note(err, err_n, "The phone is busy. Try again.");
        return false;
    }
    config_get(cur);
    const int nsaved = config_wifi_get(saved, CFG_MAX_WIFI);
    app_cfg_t *next = cur; /* overlay in place, then write the sections that arrived */
    bool do_wifi = false, do_contacts = false, do_pins = false, do_hook = false, do_ring = false;
    bool do_dial = false;
    bool do_tone = false;
    bool do_boost = false;
    bool do_tx = false;
    bool do_low = false;
    bool do_bed = false, do_secret = false, do_lang = false, do_min = false, do_em = false;
    bool do_account = false, do_key = false, do_policy = false, do_prog = false;
    bool sip_pass_set = false, key_secret_set = false, smtp_pass_set = false;
    int nnew = 0;
    bool ok = true;

    const cJSON *wl = field(root, "wifi");
    if (wl) {
        if (!cJSON_IsArray(wl) || cJSON_GetArraySize(wl) < 1 || cJSON_GetArraySize(wl) > CFG_MAX_WIFI) {
            note(err, err_n, "The Wi-Fi list must have between 1 and 5 networks.");
            ok = false;
        }
        const cJSON *item;
        cJSON_ArrayForEach(item, wl) {
            if (!ok) {
                break;
            }
            if (!take_str(item, "ssid", neu[nnew].ssid, sizeof(neu[nnew].ssid), NULL, err, err_n, "A Wi-Fi name") ||
                !neu[nnew].ssid[0]) {
                if (ok && neu[nnew].ssid[0] == '\0' && !field(item, "ssid")) {
                    note(err, err_n, "A Wi-Fi network has no name.");
                }
                ok = false;
                break;
            }
            bool has_pass = false, secured = false;
            if (!take_bool(item, "secured", &secured, NULL, err, err_n, "A Wi-Fi network") ||
                !take_str(item, "pass", neu[nnew].pass, sizeof(neu[nnew].pass), &has_pass, err, err_n, "A Wi-Fi password")) {
                ok = false;
                break;
            }
            if (!has_pass && secured) {
                const cfg_wifi_t *old = find_wifi(saved, nsaved, neu[nnew].ssid);
                if (!old || !old->pass[0]) {
                    snprintf(err, err_n, "This backup has no password for Wi-Fi \"%s\". Export again with Include passwords, or add that network on the phone first.",
                             neu[nnew].ssid);
                    ok = false;
                    break;
                }
                memcpy(neu[nnew].pass, old->pass, sizeof(neu[nnew].pass));
            }
            nnew++;
        }
        do_wifi = ok;
    }

    if (ok && field(root, "contacts")) {
        if (!parse_contacts(field(root, "contacts"), next->contacts, err, err_n)) {
            ok = false;
        } else {
            do_contacts = true;
        }
    }
    if (ok && field(root, "pins")) {
        const cJSON *p = field(root, "pins");
        int count = next->pins.count;
        if (!cJSON_IsObject(p) || !take_int(p, "count", &count, NULL, 1, CFG_MAX_CONTACTS, err, err_n, "The number of buttons")) {
            ok = false;
        } else {
            const cJSON *buttons = field(p, "buttons");
            const cJSON *lamps = field(p, "lamps");
            if (!cJSON_IsArray(buttons) || !cJSON_IsArray(lamps) || cJSON_GetArraySize(buttons) < count ||
                cJSON_GetArraySize(lamps) < count) {
                note(err, err_n, "The button pins in this file are incomplete.");
                ok = false;
            } else {
                cfg_pins_t pins = {0};
                pins.count = (uint8_t)count;
                for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
                    pins.button[i] = -1;
                    pins.lamp[i] = -1;
                }
                for (int i = 0; i < count && ok; i++) {
                    const cJSON *b = cJSON_GetArrayItem(buttons, i);
                    const cJSON *l = cJSON_GetArrayItem(lamps, i);
                    if (!cJSON_IsNumber(b) || !cJSON_IsNumber(l) || b->valueint < 0 || b->valueint > 48 || l->valueint < -1 ||
                        l->valueint > 48) {
                        note(err, err_n, "A pin in this file cannot be used.");
                        ok = false;
                    } else {
                        pins.button[i] = (int8_t)b->valueint;
                        pins.lamp[i] = (int8_t)l->valueint;
                    }
                }
                if (ok) {
                    next->pins = pins;
                    do_pins = true;
                }
            }
        }
    }
    if (ok && field(root, "hook")) {
        int gpio = next->hook_gpio;
        bool nc = next->hook_nc;
        if (!take_int(field(root, "hook"), "gpio", &gpio, NULL, 0, 48, err, err_n, "The hook pin") ||
            !take_bool(field(root, "hook"), "nc", &nc, NULL, err, err_n, "The hook wiring")) {
            ok = false;
        } else {
            next->hook_gpio = (uint8_t)gpio;
            next->hook_nc = nc;
            do_hook = true;
        }
    }
    if (ok && field(root, "dial_common_3v3")) {
        bool dial = next->dial_common_3v3;
        bool have = false;
        if (!take_bool(root, "dial_common_3v3", &dial, &have, err, err_n, "Dial common on 3.3 V")) {
            ok = false;
        } else if (have) {
            next->dial_common_3v3 = dial;
            do_dial = true;
        }
    }
    if (ok && field(root, "mic_test_tone")) {
        bool tone = next->mic_test_tone;
        bool have = false;
        if (!take_bool(root, "mic_test_tone", &tone, &have, err, err_n, "Send test tone instead of mic")) {
            ok = false;
        } else if (have) {
            next->mic_test_tone = tone;
            do_tone = true;
        }
    }
    if (ok && field(root, "mic_boost_db")) {
        int db = next->mic_boost_db;
        bool have = false;
        if (!take_int(root, "mic_boost_db", &db, &have, 0, 12, err, err_n, "Mic boost")) {
            ok = false;
        } else if (have && db != 0 && db != 3 && db != 6 && db != 9 && db != 12) {
            note(err, err_n, "Mic boost is 0, +3, +6, +9, or +12 dB.");
            ok = false;
        } else if (have) {
            next->mic_boost_db = (uint8_t)db;
            do_boost = true;
        }
    }
    if (ok && field(root, "wifi_power")) {
        char name[16];
        bool have = false;
        if (!take_str(root, "wifi_power", name, sizeof(name), &have, err, err_n, "Wi-Fi power")) {
            ok = false;
        } else if (have && config_wifi_tx_power_from_name(name) < 0) {
            note(err, err_n, "Wi-Fi power is Full, Medium, or Low.");
            ok = false;
        } else if (have) {
            next->wifi_tx_power = (uint8_t)config_wifi_tx_power_from_name(name);
            do_tx = true;
        }
    }
    if (ok && field(root, "ringer")) {
        int b = next->ring_bclk, w = next->ring_ws, d = next->ring_dout;
        const cJSON *r = field(root, "ringer");
        if (!take_int(r, "bclk", &b, NULL, 0, 48, err, err_n, "A ringer pin") ||
            !take_int(r, "ws", &w, NULL, 0, 48, err, err_n, "A ringer pin") ||
            !take_int(r, "dout", &d, NULL, 0, 48, err, err_n, "A ringer pin")) {
            ok = false;
        } else {
            next->ring_bclk = (uint8_t)b;
            next->ring_ws = (uint8_t)w;
            next->ring_dout = (uint8_t)d;
            do_hook = true;
        }
    }
    if (ok && field(root, "ringtone")) {
        int tone = next->ring_tone, vol = next->ring_vol;
        const cJSON *r = field(root, "ringtone");
        if (!take_int(r, "tone", &tone, NULL, 0, 255, err, err_n, "The ringtone") ||
            !take_int(r, "volume", &vol, NULL, 0, RING_VOL_MAX, err, err_n, "The volume")) {
            ok = false;
        } else if (!ring_tone_valid(tone)) {
            note(err, err_n, "The ringtone in this file is not one this phone knows.");
            ok = false;
        } else {
            next->ring_tone = (uint8_t)tone;
            next->ring_vol = (uint8_t)vol;
            do_ring = true;
            bool low = next->ring_low;
            bool have_low = false;
            if (!take_bool(r, "low_power", &low, &have_low, err, err_n, "Low-power ringer")) {
                ok = false;
            } else if (have_low) {
                next->ring_low = low;
                do_low = true;
            }
        }
    }
    if (ok && (do_pins || do_hook || field(root, "hook") || field(root, "ringer") || field(root, "pins"))) {
        if (!hardware_ok(&next->pins, next->hook_gpio, next->ring_bclk, next->ring_ws, next->ring_dout, err, err_n)) {
            ok = false;
        }
    }
    if (ok && field(root, "bedtime")) {
        const cJSON *b = field(root, "bedtime");
        int start = next->bedtime.start_min, end = next->bedtime.end_min;
        if (!take_bool(b, "enabled", &next->bedtime.enabled, NULL, err, err_n, "Bedtime") ||
            !take_int(b, "start", &start, NULL, 0, 1439, err, err_n, "Bedtime") ||
            !take_int(b, "end", &end, NULL, 0, 1439, err, err_n, "Bedtime") ||
            !take_str(b, "tz", next->bedtime.tz, sizeof(next->bedtime.tz), NULL, err, err_n, "The home time zone") ||
            !take_str(b, "tz_name", next->bedtime.tz_name, sizeof(next->bedtime.tz_name), NULL, err, err_n, "The home time zone")) {
            ok = false;
        } else {
            next->bedtime.start_min = (uint16_t)start;
            next->bedtime.end_min = (uint16_t)end;
            const char *why = schedule_bedtime_validate(&next->bedtime);
            if (why) {
                note(err, err_n, why);
                ok = false;
            } else {
                do_bed = true;
            }
        }
    }
    if (ok && field(root, "secret")) {
        const cJSON *s = field(root, "secret");
        char prev_user[sizeof(next->secret.user)];
        memcpy(prev_user, next->secret.user, sizeof(prev_user));
        int port = next->secret.port ? next->secret.port : 587;
        int security = next->secret.security, max_s = next->secret.max_s, cap = next->secret.cap_hr;
        if (!take_str(s, "host", next->secret.host, sizeof(next->secret.host), NULL, err, err_n, "The mail server") ||
            !take_int(s, "port", &port, NULL, 1, 65535, err, err_n, "The mail port") ||
            !take_int(s, "security", &security, NULL, 0, 1, err, err_n, "The mail security") ||
            !take_str(s, "user", next->secret.user, sizeof(next->secret.user), NULL, err, err_n, "The mail login") ||
            !take_str(s, "pass", next->secret.pass, sizeof(next->secret.pass), &smtp_pass_set, err, err_n, "The mail password") ||
            !take_str(s, "from_name", next->secret.from_name, sizeof(next->secret.from_name), NULL, err, err_n, "The sender name") ||
            !take_str(s, "kid_name", next->secret.kid_name, sizeof(next->secret.kid_name), NULL, err, err_n, "The child's name") ||
            !take_int(s, "max_seconds", &max_s, NULL, APP_SECRET_MAX_S_LO, APP_SECRET_MAX_S_HI, err, err_n, "The secret length") ||
            !take_int(s, "hourly_cap", &cap, NULL, APP_SECRET_CAP_LO, APP_SECRET_CAP_HI, err, err_n, "The secret limit") ||
            !take_bool(s, "bedtime_ok", &next->secret.bed_ok, NULL, err, err_n, "Secrets at bedtime")) {
            ok = false;
        } else if (!smtp_pass_set && next->secret.user[0] && strcmp(next->secret.user, prev_user) != 0) {
            note(err, err_n, "This backup changes the mail login and has no mail password. Export again with Include passwords.");
            ok = false;
        } else {
            next->secret.port = (uint16_t)port;
            next->secret.security = (uint8_t)security;
            next->secret.max_s = (uint16_t)max_s;
            next->secret.cap_hr = (uint8_t)cap;
            if (!smtp_pass_set && !next->secret.host[0]) {
                memset(next->secret.pass, 0, sizeof(next->secret.pass));
            }
            do_secret = true;
        }
    }
    if (ok && field(root, "call_minutes")) {
        int m = 0;
        if (!take_int(root, "call_minutes", &m, NULL, APP_CALL_MAX_MIN_LO, APP_CALL_MAX_MIN_HI, err, err_n, "The call length")) {
            ok = false;
        } else {
            next->max_call_min = (uint16_t)m;
            do_min = true;
        }
    }
    if (ok && field(root, "lang")) {
        const cJSON *l = field(root, "lang");
        if (!cJSON_IsString(l)) {
            note(err, err_n, "The language is not readable.");
            ok = false;
        } else {
            const prompt_lang_t lang = prompt_lang_from_code(l->valuestring);
            if (lang == PROMPT_LANG_COUNT) {
                note(err, err_n, "The language in this file is not one this phone speaks.");
                ok = false;
            } else {
                next->lang = (uint8_t)lang;
                do_lang = true;
            }
        }
    }
    if (ok && field(root, "emergency_taps")) {
        int taps = 0;
        bool present = false;
        if (!take_int(root, "emergency_taps", &taps, &present, 0, APP_EMERGENCY_TAPS_HI, err, err_n, "The emergency presses")) {
            ok = false;
        } else if (taps != 0 && taps < APP_EMERGENCY_TAPS_LO) {
            note(err, err_n, "The emergency presses are out of range.");
            ok = false;
        } else {
            next->emerg_taps = (uint8_t)taps;
            do_em = true;
        }
    }
    if (ok && field(root, "twilio")) {
        const cJSON *t = field(root, "twilio");
        char prev_user[33];
        char prev_key[40];
        memcpy(prev_user, next->sip_user, sizeof(prev_user));
        memcpy(prev_key, next->key_sid, sizeof(prev_key));
        int prog = next->call_program;
        if (!cJSON_IsObject(t) ||
            !take_str(t, "account_sid", next->account_sid, sizeof(next->account_sid), NULL, err, err_n, "The Account SID") ||
            !take_str(t, "sip_domain", next->sip_domain, sizeof(next->sip_domain), NULL, err, err_n, "The SIP domain") ||
            !take_str(t, "sip_user", next->sip_user, sizeof(next->sip_user), NULL, err, err_n, "The phone's name") ||
            !take_str(t, "sip_pass", next->sip_pass, sizeof(next->sip_pass), &sip_pass_set, err, err_n, "The SIP password") ||
            !take_str(t, "caller_id", next->caller_id, sizeof(next->caller_id), NULL, err, err_n, "The caller ID") ||
            !take_int(t, "call_program", &prog, NULL, 0, 255, err, err_n, "The call program") ||
            !take_bool(t, "dedicated", &next->tw_dedicated, NULL, err, err_n, "The dedicated-account choice") ||
            !take_bool(t, "stir_allow_c", &next->stir_allow_c, NULL, err, err_n, "The caller-ID choice") ||
            !take_str(t, "key_sid", next->key_sid, sizeof(next->key_sid), NULL, err, err_n, "The numbers key") ||
            !take_str(t, "key_secret", next->key_secret, sizeof(next->key_secret), &key_secret_set, err, err_n, "The numbers key") ||
            !take_str(t, "svc_sid", next->svc_sid, sizeof(next->svc_sid), NULL, err, err_n, "The service") ||
            !take_str(t, "env_sid", next->env_sid, sizeof(next->env_sid), NULL, err, err_n, "The environment") ||
            !take_bool(t, "provisioned", &next->provisioned, NULL, err, err_n, "Whether the phone is set up")) {
            ok = false;
        } else if (strcmp(prev_user, next->sip_user) != 0 && !sip_pass_set) {
            note(err, err_n, "This backup changes the phone's Twilio login and has no SIP password. Export again with Include passwords.");
            ok = false;
        } else if (next->provisioned && !next->sip_pass[0]) {
            note(err, err_n, "This backup says the phone is set up, and it has no SIP password. Export again with Include passwords.");
            ok = false;
        } else if (strcmp(prev_key, next->key_sid) != 0 && next->key_sid[0] && !key_secret_set) {
            note(err, err_n, "This backup changes the numbers key and has no key secret. Export again with Include passwords.");
            ok = false;
        } else {
            next->call_program = (uint8_t)prog;
            do_account = true;
            do_key = true;
            do_policy = true;
            do_prog = true;
        }
    }

    if (ok && (do_contacts || do_pins)) {
        for (int i = next->pins.count; i < CFG_MAX_CONTACTS; i++) {
            if (next->contacts[i].number[0] || next->contacts[i].secret != CFG_SECRET_OFF) {
                note(err, err_n, "Someone in this file is on a button the pin list does not have.");
                ok = false;
                break;
            }
        }
    }

    bool wifi_changed = false;
    if (ok && do_wifi) {
        wifi_changed = nnew != nsaved;
        for (int i = 0; ok && !wifi_changed && i < nnew; i++) {
            wifi_changed = strcmp(neu[i].ssid, saved[i].ssid) != 0 || strcmp(neu[i].pass, saved[i].pass) != 0;
        }
        if (wifi_changed && config_replace_wifi(neu, nnew) != ESP_OK) {
            note(err, err_n, "The Wi-Fi networks could not be saved. A name may be repeated or not valid.");
            ok = false;
            wifi_changed = false;
        }
    }
    if (ok && do_contacts && config_set_contacts(next->contacts) != ESP_OK) {
        note(err, err_n, "The people could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_pins && config_set_pins(&next->pins, NULL) != ESP_OK) {
        note(err, err_n, "The button pins could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_hook && config_set_hook_ringer(next->hook_gpio, next->hook_nc, next->ring_bclk, next->ring_ws, next->ring_dout) != ESP_OK) {
        note(err, err_n, "The hook and ringer could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_dial && config_set_dial_common_3v3(next->dial_common_3v3) != ESP_OK) {
        note(err, err_n, "The dial common option could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_tone && config_set_mic_test_tone(next->mic_test_tone) != ESP_OK) {
        note(err, err_n, "The mic test tone could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_boost && config_set_mic_boost_db(next->mic_boost_db) != ESP_OK) {
        note(err, err_n, "The mic boost could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_tx && config_set_wifi_tx_power(next->wifi_tx_power) != ESP_OK) {
        note(err, err_n, "The Wi-Fi power could not be saved. Try again.");
        ok = false;
    } else if (ok && do_tx) {
        wifi_apply_tx_power();
    }
    if (ok && do_ring && config_set_ring(next->ring_tone, next->ring_vol) != ESP_OK) {
        note(err, err_n, "The ringtone could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_low && config_set_ring_low_power(next->ring_low) != ESP_OK) {
        note(err, err_n, "Low-power ringer could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_bed && config_set_bedtime(&next->bedtime) != ESP_OK) {
        note(err, err_n, "Bedtime could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_secret && config_set_secret(&next->secret, !smtp_pass_set && next->secret.host[0]) != ESP_OK) {
        note(err, err_n, "Secret messages could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_min && config_set_max_call_minutes(next->max_call_min) != ESP_OK) {
        note(err, err_n, "The call length could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_lang && config_set_lang(next->lang) != ESP_OK) {
        note(err, err_n, "The language could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_em && config_set_emergency_taps(next->emerg_taps) != ESP_OK) {
        note(err, err_n, "The emergency presses could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_key && config_set_twilio_key(next->key_sid, next->key_secret, next->svc_sid, next->env_sid) != ESP_OK) {
        note(err, err_n, "The numbers key could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_policy && config_set_call_policy(next->tw_dedicated, next->stir_allow_c) != ESP_OK) {
        note(err, err_n, "The call choices could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_prog && config_set_call_program(next->call_program) != ESP_OK) {
        note(err, err_n, "The call program could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_account &&
        config_set_account(next->account_sid, next->sip_domain, next->sip_user, sip_pass_set ? next->sip_pass : NULL,
                           next->caller_id, next->provisioned) != ESP_OK) {
        note(err, err_n, "The Twilio settings could not be saved. Try again.");
        ok = false;
    }
    if (ok && do_lang) {
        prompt_set_lang((prompt_lang_t)next->lang);
    }
    if (ok && wifi_changed) {
        wifi_networks_changed();
    }
    if (ok) {
        note(err, err_n, "Settings restored. Uploaded sounds were not in the file.");
        ESP_LOGI(TAG, "settings restored");
    }
    config_wipe(cur);
    mbedtls_platform_zeroize(saved, CFG_MAX_WIFI * sizeof(*saved));
    mbedtls_platform_zeroize(neu, CFG_MAX_WIFI * sizeof(*neu));
    free(cur);
    free(saved);
    free(neu);
    cJSON_Delete(root);
    return ok;
}
