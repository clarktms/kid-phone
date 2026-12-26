/*
 * Runtime configuration in NVS (namespace "kidphone").
 *
 *   w0_ssid..w4_ssid,          up to CFG_MAX_WIFI saved WiFi networks, in the order
 *   w0_pass..w4_pass           they were added (slots kept packed from w0; an empty
 *                              password = open network). Improv Serial and the setup
 *                              page add them. Older firmware kept one network in
 *                              wifi_ssid / wifi_pass: config_store_init moves it into
 *                              the list once and erases those two keys.
 *   sip_domain, sip_user,      Twilio SIP Domain and credential (provisioning writes them)
 *   sip_pass
 *   caller_id                  the Twilio number calls come from (E.164)
 *   tw_sid                     Twilio Account SID (not a secret; prefills the page)
 *   c0_name..c23_name,         up to CFG_MAX_CONTACTS contacts (E.164 numbers);
 *   c0_num..c23_num            button i calls contact i, an empty number = unused slot.
 *                              Slots 0-3 use the same keys as firmware before 0.5.0;
 *                              an empty slot has no keys at all (missing = empty)
 *   c0_sch..c23_sch            blob, availability schedule per contact (see
 *                              sched_blob_t in config_store.c); missing = always available
 *   pins                       blob, which GPIO is each button and light (see
 *                              pins_blob_t in config_store.c); missing = the 0.4.x
 *                              wiring (APP_BUTTON_GPIOS / APP_CONTACT_LED_GPIOS)
 *   provisioned                u8, 1 once Twilio setup finished
 *   tw_key_sid, tw_key_sec     restricted Twilio API key (SK... and its secret)
 *                              that can only set this phone's allowlist and
 *                              redeploy a copy of the live build, so a number
 *                              change needs no Auth Token. Never copied into a
 *                              settings backup, the log, or a web response.
 *   tw_svc, tw_env             Serverless service and environment SIDs that key updates.
 *                              Kept with the key; not copied into a settings backup.
 *   tw_prog                    u8, APP_TW_PROGRAM_VERSION of the call program the last
 *                              full setup deployed (missing = 0, older firmware)
 *   max_call_min               u16, longest call in minutes (missing = APP_CALL_MAX_MIN_DEFAULT)
 *   bed_on                     u8, 1 = bedtime on (missing = off, so older configs load unchanged)
 *   bed_start, bed_end         u16, bedtime window in minutes of the day, home time
 *                              (missing = APP_BEDTIME_START_DEFAULT / APP_BEDTIME_END_DEFAULT)
 *   home_tz, home_tz_name      the home time zone (where the child is): POSIX TZ rule and the
 *                              IANA name the page picked it from (missing = not set yet)
 *   c0_sec..c23_sec            u8, secret message mode of slot i (CFG_SECRET_*); missing = off
 *   c0_mail..c23_mail          where slot i's secrets are emailed; only kept while its mode
 *                              is not off (missing = none)
 *   smtp_host, smtp_port,      the parent's mail server for secrets: host, u16 port, u8
 *   smtp_sec                   security (SMTP_TLS = 0, SMTP_STARTTLS = 1, see smtp.h)
 *   smtp_user, smtp_pass       login (an email address, also the From address) and app
 *                              password; the password is never sent back to the page
 *   smtp_from                  display name on the email ("Kid Phone" if missing)
 *   kid_name                   the child's name, used in the subject (missing = none)
 *   sec_max_s                  u16, longest secret in seconds (missing = APP_SECRET_MAX_S_DEFAULT)
 *   sec_cap_hr                 u8, secrets allowed per hour (missing = APP_SECRET_CAP_DEFAULT)
 *   sec_bed                    u8, 1 = secrets allowed at bedtime (missing = no)
 *   lang                       u8, spoken-prompt language. Missing or 0 = English. Older
 *                              firmware stored 1 = Catalan and 2 = Spanish; those load as
 *                              English. A save erases the key.
 *   emerg_taps                 u8, quick presses of one button that call past bedtime and the
 *                              schedule (APP_EMERGENCY_TAPS_LO..HI); missing = off (0 is erased)
 *   hook_gpio                  u8, hook-switch GPIO (internal pull-up, other side to GND).
 *                              Missing or 0 = no hook switch (a phone from before 0.8.0)
 *   hook_nc                    u8, 1 = NC wiring (on-hook reads high). Missing = NO wiring
 *                              (on-hook reads low, the usual COM-to-NO-to-GND)
 *   dial_3v3                   u8, 1 = XH6 dial common is on 3.3 V (LEDs reversed).
 *                              Missing = common on GND (active-high LEDs, pull-up buttons)
 *   wifi_pwr                   u8, transmit-power choice: 0 full (driver default),
 *                              1 medium (~11 dBm), 2 low (~5 dBm). Missing = low.
 *   ring_bclk, ring_ws,        u8, MAX98357A I2S ringer pins. All three missing or 0 = no
 *   ring_dout                  ringer. A partial set is ignored.
 *   ring_tone                  u8, phone ringtone (ringtone.h ids). Missing = classic
 *                              double ring, the sound from before 0.8.2. Erased when classic.
 *   ring_vol                   u8, speaker volume 0..100. Missing = RING_VOL_DEFAULT (24),
 *   ring_lp                    u8, 0 = low-power ringer off. Missing = on (the 3V3 workaround).
 *                              the loudness from before 0.8.2. 0 is stored (silent).
 *   c0_rt .. c23_rt            u8, that button's ringtone. Missing = default, which plays
 *                              ring_tone. An explicit classic is stored as 0, so it is not
 *                              the same as missing.
 *   boot_why                   str, short token for the next boot's "last restart" line
 *                              (ota, offline, factory). Read once and erased.
 *   pmode, outany, inany,      call policy: kid/grownup, outgoing any, incoming any
 *   approve, extras, blocked   approve 1..4, extra allow list, rejected incoming
 *   allow_911                  u8, 1 = 911 calls on. Missing = off.
 *   allow_in_ap, allow_out_ap  u8, Kid mode may use Calls allowed extras
 *                              for inbound / outbound. Missing = off.
 *   mdial                      u8, manual dial trigger: 0 off, 1 dedicated
 *                              button, 2 long-press, 3 hook flash / hold-lift.
 *                              Missing = off, so existing phones stay speed-dial only.
 *   mdial_btn                  u8, 0-based button slot for triggers 1 and 2.
 *                              Missing = 9 (Button 10, digit 0).
 * Every secret key is optional: a phone set up before 0.6.0 has none, and
 * missing keys mean the feature is off. Empty values are erased, not written
 * (24 slots of empty keys would fill the small NVS partition).
 *
 * The Twilio Auth Token is never stored. An optional src/secrets.h (developer
 * override) seeds empty NVS at boot so a bench board keeps working.
 * All getters copy out of a RAM cache under a mutex; any task may call them.
 * NVS writers used by provisioning run on an internal-RAM helper when the
 * caller stack is in PSRAM, so a flash write cannot fault that stack.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "app_config.h"

/* One contact per button, and every assignable GPIO can be a button. */
#define CFG_MAX_CONTACTS APP_NUM_ASSIGNABLE
#define CFG_MAX_WINDOWS  4
#define CFG_MAX_WIFI     5

/* One saved WiFi network. ssid is raw bytes (UTF-8, 1..32), pass is empty
 * (open network) or the WPA passphrase. */
typedef struct {
    char ssid[33];
    char pass[65];
} cfg_wifi_t;

/* A saved network without its password, for the setup page. */
typedef struct {
    char ssid[33];
    bool secured; /* a password is saved */
} cfg_wifi_info_t;

/* One availability window in the contact's own time zone. It starts on each
 * day set in `days` (bit 0 = Sunday .. bit 6 = Saturday) at start_min and
 * lasts until end_min; end_min <= start_min wraps past midnight into the next
 * day (22:00-01:00), and end_min == start_min means 24 hours. */
typedef struct {
    uint8_t days;
    uint16_t start_min; /* 0..1439 */
    uint16_t end_min;   /* 0..1439 */
} cfg_window_t;

typedef struct {
    bool enabled;       /* false: always available */
    char tz[48];        /* POSIX TZ rule, e.g. "EST5EDT,M3.2.0,M11.1.0" */
    char tz_name[40];   /* IANA name the page picked it from, for display only */
    uint8_t nwin;
    cfg_window_t win[CFG_MAX_WINDOWS];
} cfg_schedule_t;

/* Bedtime: one nightly window in the home time zone, every day. Inside it
 * the lights are off and a press says it is sleep time instead of calling.
 * end_min < start_min wraps past midnight (19:30-07:00); start_min ==
 * end_min is refused (schedule_bedtime_validate). */
typedef struct {
    bool enabled;       /* false (default): no bedtime */
    uint16_t start_min; /* 0..1439, home time */
    uint16_t end_min;   /* 0..1439, home time */
    char tz[48];        /* home time zone, POSIX TZ rule; "" = not set yet */
    char tz_name[40];   /* IANA name the page picked it from, for display only */
} cfg_bedtime_t;

/* Secret message mode of a slot (NVS c<i>_sec). */
#define CFG_SECRET_OFF       0 /* the button only calls (acts on press, as before 0.6.0) */
#define CFG_SECRET_HOLD      1 /* short press calls (on release), a long press records a secret */
#define CFG_SECRET_DEDICATED 2 /* a press records a secret; no number, never calls */

typedef struct {
    char name[32];
    char number[20]; /* E.164, "+" and up to 15 digits; "" = no number (unused, or a dedicated secret button) */
    cfg_schedule_t sched;
    uint8_t secret;  /* CFG_SECRET_*; not off only with an email */
    char email[64];  /* where this slot's secrets go; "" with secret off */
    uint8_t ring;    /* ringtone id, or RING_TONE_FOLLOW (255) = the phone ringtone */
} cfg_contact_t;

/* Secret messages, phone-wide: the parent's own mail account and the limits.
 * configured = host, user and password all set (config_secret_opts). */
typedef struct {
    char host[64];
    uint16_t port;
    uint8_t security;   /* SMTP_TLS (0, implicit TLS) or SMTP_STARTTLS (1), see smtp.h */
    char user[96];      /* login, an email address; also the From address */
    char pass[72];      /* app password; never leaves the phone */
    char from_name[48]; /* display name on the email, "" = APP_SECRET_FROM_DEFAULT */
    char kid_name[32];  /* in the subject, "" = none */
    uint16_t max_s;     /* APP_SECRET_MAX_S_LO..APP_SECRET_MAX_S_HI */
    uint8_t cap_hr;     /* APP_SECRET_CAP_LO..APP_SECRET_CAP_HI */
    bool bed_ok;        /* secrets allowed during bedtime */
} cfg_secret_t;

/* The parts of cfg_secret_t the buttons and lights need, without the login. */
typedef struct {
    bool configured;
    bool bed_ok;
    uint8_t cap_hr;
    uint16_t max_s;
} cfg_secret_opts_t;

/* Which GPIO is each button and its light. Buttons fill slots 0..count-1
 * (slot i = button i = contact i); lamp[i] = -1 for a button with no light.
 * Every pin is in APP_ASSIGNABLE_GPIOS and used once (pins_validate). */
typedef struct {
    uint8_t count;                    /* 1..CFG_MAX_CONTACTS buttons */
    int8_t button[CFG_MAX_CONTACTS];  /* GPIO, -1 from count on */
    int8_t lamp[CFG_MAX_CONTACTS];    /* GPIO or -1 (no light) */
} cfg_pins_t;

typedef struct {
    char sip_domain[96];
    char sip_user[33];
    char sip_pass[65];
    char caller_id[20];
    char account_sid[40];
    cfg_contact_t contacts[CFG_MAX_CONTACTS];
    bool provisioned;
    /* Restricted "numbers" key. key_sid alone (no secret) = a key that no
     * longer works and should be deleted when the next token run replaces it. */
    char key_sid[40];
    char key_secret[40];
    char svc_sid[40];
    char env_sid[40];
    uint8_t call_program;  /* tw_prog: APP_TW_PROGRAM_VERSION last deployed, 0 = unknown */
    uint16_t max_call_min; /* APP_CALL_MAX_MIN_LO..APP_CALL_MAX_MIN_HI */
    cfg_bedtime_t bedtime;
    cfg_pins_t pins;
    cfg_secret_t secret;
    uint8_t lang;          /* always PROMPT_LANG_EN; retired NVS values load as English */
    uint8_t emerg_taps;    /* emergency override presses, 0 = off */
    uint8_t hook_gpio;     /* 0 = no hook switch */
    bool hook_nc;          /* NC wiring: on-hook reads high */
    bool dial_common_3v3;  /* dial_3v3: dial common on 3.3 V. Missing = off */
    bool mic_test_tone;    /* mic_tone: 1 kHz on the call instead of the mic. Missing = off */
    uint8_t mic_boost_db;  /* mic_db: fixed call-path gain, 0/3/6/9/12. Missing = 9 */
    uint8_t wifi_tx_power; /* wifi_pwr: 0 full, 1 medium, 2 low. Missing = low */
    uint8_t ring_bclk;     /* 0 = no I2S ringer (all three together) */
    uint8_t ring_ws;
    uint8_t ring_dout;
    uint8_t ring_tone;     /* phone ringtone; classic if missing */
    uint8_t ring_vol;      /* 0..100, RING_VOL_DEFAULT if missing */
    bool ring_low;         /* low-power ringer. Missing = on */
    bool tw_dedicated;     /* tw_ded: claim every voice number and clear VoiceApplicationSid */
    bool stir_allow_c;     /* stir_c: allow attestation C and missing attestation. Default on */
} app_cfg_t;

/* Init NVS flash, load the namespace, seed from secrets.h if present and
 * NVS is empty. Call first in app_main. */
void config_store_init(void);

/* Copy the whole config (WiFi networks are kept apart, see config_wifi_*).
 * Contains secrets: wipe the copy when done if it held the SIP password or
 * the key secret (config_wipe). It is several KB: keep it on the heap, not
 * on a task stack. */
void config_get(app_cfg_t *out);
void config_wipe(app_cfg_t *c);

/* True if at least one WiFi network is saved. */
bool config_has_wifi(void);
bool config_is_provisioned(void);

/* Who may call, besides the buttons. Kid mode (the default, and what a
 * missing value means) ignores these and keeps button-only calling, bedtime
 * and schedules. Grownup mode is a normal phone: each direction is either
 * any number, or only the buttons plus this extra list. */
#define CFG_MAX_EXTRA   8
#define CFG_MAX_BLOCKED 16
typedef struct {
    char name[24];
    char number[20];
} cfg_extra_t;
typedef struct __attribute__((packed)) {
    char number[20];
    uint16_t count;
    uint32_t last_unix; /* 0 when the clock was not set */
} cfg_blocked_t;

bool config_is_grownup(void);
bool config_out_any(void);
bool config_in_any(void);
/* The saved choices, including out_any and in_any while the phone is in kid mode. */
void config_call_policy_get(bool *grownup, bool *out_any, bool *in_any);
/* out_any and in_any matter only while grownup is true. */
esp_err_t config_set_phone_mode(bool grownup, bool out_any, bool in_any);
int config_extra_list(cfg_extra_t *out, int max);
/* number is stored in canonical form. An empty name is saved as "Caller".
 * The same number updates the name. ESP_ERR_NO_MEM when the list is full. */
esp_err_t config_extra_add(const char *name, const char *number);
esp_err_t config_extra_remove(const char *number);
int config_blocked_list(cfg_blocked_t *out, int max);
/* Incoming number the filter rejected. Deduped, capped at CFG_MAX_BLOCKED.
 * Safe from the SIP task: it updates RAM and the write to NVS happens on
 * another task (the SIP stack lives in PSRAM, and NVS uses the flash). */
void config_blocked_note(const char *number);
esp_err_t config_blocked_dismiss(const char *number);
/* Kid: a contact, or an extra when outbound approved-list is on. Grownup any:
 * any parsed number. Grownup list: a contact or an extra. */
bool config_call_out_ok(const char *target);
/* True when the number is a contact or on the extra approved list. */
bool config_call_listed(const char *target);
/* 1 Kid mode. 2 Advanced, approved numbers set on this page. 3 Advanced,
 * approved numbers set on this page, and the phone can add a number.
 * 4 Full phone: any incoming and outgoing number.
 * Missing key: kid stays 1, grownup with a saved outgoing list is 2,
 * grownup with outgoing-any stays outgoing-any (reported as level 2 with
 * out_any still set, so an old choice is not changed). Grownup with both
 * directions any is reported as 4. */
int config_approve_level(void);
bool config_add_by_prompt(void);
esp_err_t config_set_approve_level(int level);
bool config_call_in_ok(const char *caller);
/* M_<hex> value: "k", "gaa", "gal", "gla" or "gll". out is 4 bytes. */
void config_call_policy_code(char out[4]);
/* 911 calls. Missing = off. Works in every phone mode when on. */
bool config_allow_911(void);
esp_err_t config_set_allow_911(bool on);
/* Kid mode only. Missing = off, so an existing Kid phone stays button-only. */
bool config_allow_in_approved(void);
bool config_allow_out_approved(void);
esp_err_t config_set_allow_in_approved(bool on);
esp_err_t config_set_allow_out_approved(bool on);
/* Manual dial trigger and 0-based button slot. Missing = off. */
void config_manual_dial_get(uint8_t *trigger, uint8_t *slot);
esp_err_t config_set_manual_dial(uint8_t trigger, uint8_t slot);

/* Bumps on every saved change (contacts, schedules, Twilio, WiFi). */
uint32_t config_generation(void);

/* Copy contact idx (name and number). Returns false if idx is empty. */
bool config_get_contact(int idx, cfg_contact_t *out);

/* Number of saved WiFi networks (0..CFG_MAX_WIFI). */
int config_wifi_count(void);

/* Copy the saved networks with their passwords, oldest first. Returns the
 * count. Wipe the copy when done (mbedtls_platform_zeroize). */
int config_wifi_get(cfg_wifi_t *out, int max);

/* The saved networks without passwords, oldest first. Returns the count. */
int config_wifi_list(cfg_wifi_info_t *out, int max);

/* True if this SSID is saved. */
bool config_wifi_has(const char *ssid);

/* Add a network, or change the password of a saved one with the same SSID
 * (it keeps its place). ssid must be 1..32 bytes, pass 0..64. A new SSID
 * with CFG_MAX_WIFI already saved: evict_except NULL answers ESP_ERR_NO_MEM;
 * otherwise the oldest saved network whose SSID is not evict_except is
 * dropped to make room (Improv: the browser installer must always work).
 * *updated (may be NULL) says whether the SSID was already saved. */
esp_err_t config_wifi_add(const char *ssid, const char *pass, const char *evict_except, bool *updated);

/* Forget a saved network. ESP_ERR_NOT_FOUND if it is not saved,
 * ESP_ERR_INVALID_STATE if it is the only one (the phone could never get
 * back on WiFi; a factory reset is the way to start over). */
esp_err_t config_wifi_remove(const char *ssid);

/* Replace the saved Wi-Fi list in one write. n is 1..CFG_MAX_WIFI. SSIDs
 * must be unique. The caller wipes the list (it holds passwords). */
esp_err_t config_replace_wifi(const cfg_wifi_t *list, int n);

/* Persist a finished Twilio setup (sets provisioned = 1). Exactly
 * CFG_MAX_CONTACTS slots from contacts[0] (empty number = unused slot). */
esp_err_t config_set_twilio(const char *account_sid, const char *sip_domain, const char *sip_user,
                            const char *sip_pass, const char *caller_id, const cfg_contact_t *contacts);

/* Save just the SIP login, the moment Twilio accepts a new password, so a
 * setup run that stops later cannot leave the phone with a stale password. */
esp_err_t config_set_sip_login(const char *sip_user, const char *sip_pass);

/* Update the Twilio identity without touching contacts. sip_pass NULL keeps
 * the saved password. */
esp_err_t config_set_account(const char *account_sid, const char *sip_domain, const char *sip_user,
                             const char *sip_pass, const char *caller_id, bool provisioned);

/* Save CFG_MAX_CONTACTS contact slots (names, numbers, schedules) without
 * touching the Twilio account. The caller makes sure the set of numbers
 * still matches what Twilio allows (ALLOWED). */
esp_err_t config_set_contacts(const cfg_contact_t *contacts);

/* Persist the restricted Twilio key and the service / environment it
 * updates. Empty strings clear a field (all empty = no key). */
esp_err_t config_set_twilio_key(const char *key_sid, const char *key_secret, const char *svc_sid,
                                const char *env_sid);

/* Record which call program (APP_TW_PROGRAM_VERSION) a full setup deployed. */
esp_err_t config_set_call_program(uint8_t version);

/* Remember whether this Twilio account is only for these phones, and whether
 * inbound PSTN with attestation C (or none) may ring. */
esp_err_t config_set_call_policy(bool dedicated, bool stir_allow_c);

/* True if a complete key (sid, secret, service, environment) is stored. */
bool config_has_twilio_key(void);

/* Longest call in minutes, and setting it (ESP_ERR_INVALID_ARG outside
 * APP_CALL_MAX_MIN_LO..APP_CALL_MAX_MIN_HI). */
uint16_t config_max_call_minutes(void);
esp_err_t config_set_max_call_minutes(unsigned minutes);

/* Spoken-prompt language. Always English. Setting accepts English and the
 * retired Catalan/Spanish values, stores English, and returns
 * ESP_ERR_INVALID_ARG for anything else. The caller also hands it to
 * prompt_set_lang(). */
uint8_t config_lang(void);
esp_err_t config_set_lang(uint8_t lang);

/* Presses of one button, each within APP_EMERGENCY_GAP_MS of the last, that
 * call that person even at bedtime or outside their hours (0 = off), and
 * setting it (ESP_ERR_INVALID_ARG unless 0 or APP_EMERGENCY_TAPS_LO..HI). */
uint8_t config_emergency_taps(void);
esp_err_t config_set_emergency_taps(unsigned taps);

/* Bedtime and the home time zone, and saving them (device only, no Twilio).
 * The caller validates first (schedule_bedtime_validate). */
void config_get_bedtime(cfg_bedtime_t *out);
esp_err_t config_set_bedtime(const cfg_bedtime_t *b);

/* The button and light pins (defaults if none saved), and saving them. The
 * caller validates first (pins_validate). ESP_ERR_INVALID_STATE (nothing
 * saved) if a slot that would lose its button still has a number (its
 * contact would be unreachable but still allowed in Twilio) or a secret
 * mode. *slot (may be NULL) is then that slot. */
void config_get_pins(cfg_pins_t *out);
esp_err_t config_set_pins(const cfg_pins_t *pins, int *slot);

/* True if at least one contact slot has a number. */
bool config_any_contact(const cfg_contact_t *contacts);

/* True if at least one slot is a dedicated secret button. */
bool config_any_dedicated(const cfg_contact_t *contacts);

/* Secret messages: the whole setting with the password (wipe the copy when
 * done, mbedtls_platform_zeroize), the parts without it, and saving it
 * (keep_pass: leave the stored password as it is and ignore s->pass). The
 * caller validates first. */
void config_get_secret(cfg_secret_t *out);
void config_secret_opts(cfg_secret_opts_t *out);
esp_err_t config_set_secret(const cfg_secret_t *s, bool keep_pass);

/* Secret mode of slot idx (CFG_SECRET_*), and its email into email (may be
 * NULL). Cheap: no whole-contact copy. */
uint8_t config_slot_secret(int idx, char *email, size_t len);

/* Hook switch and I2S ringer. gpio 0 = not fitted. The caller has already
 * checked the pins (assignable, not used by a button or a light, and the
 * three ringer pins all set or all clear). */
void config_get_hook(uint8_t *gpio, bool *nc);
void config_get_ringer(uint8_t *bclk, uint8_t *ws, uint8_t *dout);
esp_err_t config_set_hook_ringer(uint8_t hook_gpio, bool hook_nc, uint8_t bclk, uint8_t ws, uint8_t dout);

/* XH6 dial common moved to 3.3 V because the ten dial LEDs are soldered
 * backwards. Off (missing) leaves the original GND common. */
bool config_dial_common_3v3(void);
esp_err_t config_set_dial_common_3v3(bool on);

/* Send a 1 kHz tone instead of the mic on a call. Missing = off. */
bool config_mic_test_tone(void);
esp_err_t config_set_mic_test_tone(bool on);

/* Fixed digital gain on the call path, after the decimator. Missing = 6. */
uint8_t config_mic_boost_db(void);
esp_err_t config_set_mic_boost_db(uint8_t db);

/* Wi-Fi transmit power. 0 = full (the driver's own maximum), 1 = medium,
 * 2 = low. Missing or anything else is low. A saved value wins. */
uint8_t config_wifi_tx_power(void);
esp_err_t config_set_wifi_tx_power(uint8_t mode);
/* "full", "medium", or "low". An unknown mode reads as full. */
const char *config_wifi_tx_power_name(uint8_t mode);
/* 0, 1, 2, or -1 when name is not one of those three. */
int config_wifi_tx_power_from_name(const char *name);

/* Phone ringtone and volume. tone is a built-in or a custom id, not FOLLOW. */
esp_err_t config_set_ring(uint8_t tone, uint8_t volume);
/* Volume or the low-power flag alone. Does not restart the ringer, so a
 * slider move is in the next block of samples. */
esp_err_t config_set_ring_volume(uint8_t volume);
esp_err_t config_set_ring_low_power(bool on);
uint8_t config_ring_volume(void);
bool config_ring_low_power(void);
/* Button contact's ringtone, or the phone ringtone when that button is
 * Default. contact < 0 is the phone ringtone alone. */
int config_ring_for_contact(int contact);

/* Erase the whole namespace (all WiFi networks, Twilio, Twilio key, contacts, call length, bedtime,
 * pins, hook switch, ringer, secret messages).
 * Caller reboots. */
esp_err_t config_factory_reset(void);

/* Why the next boot was asked for ("ota", "offline", "factory"). A NULL or
 * empty string clears it. */
void config_set_boot_why(const char *why);

/* Copy the saved reason and erase it, so the following boot does not repeat
 * it. out is empty when none was saved. */
void config_take_boot_why(char *out, size_t len);
