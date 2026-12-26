/*
 * Toddler phone: the button places a real phone call over SIP.
 *
 * ESP32-S3 is USB host (native port, GPIO 19/20) to a USB-C telephone
 * handset, and a SIP client over WiFi to a Twilio SIP Domain. Setup needs no
 * toolchain: WiFi over Improv Serial (browser flasher), then Twilio from the
 * phone's own web page (http://kidphone.local/). Up to CFG_MAX_CONTACTS contact
 * buttons, each with an optional LED, on pins the parent picks on the setup
 * page (pins.h; with none saved, buttons on GPIO 4-7 and lights on 15-18):
 *   idle, press i             call contact i (a spoken prompt, then a short
 *                             busy tone, if it is bedtime, the slot is empty
 *                             or the contact is outside their available hours)
 *   in a call, press any      hang up (CANCEL while ringing, BYE when answered).
 *                             Once the call is connected, the hang-up waits
 *                             for the release. Holding any button 2 s toggles
 *                             the loudspeaker and does not hang up.
 *   incoming, no hook switch  press any button to answer
 * A hook switch (NVS hook_gpio, switch to GND, internal pull-up) changes that:
 *   on hook                   buttons do nothing; the earpiece is silent
 *   lift while it rings       answer
 *   hang up                   end the call (or decline a ring)
 *   off hook, then a button   call, as above
 * With no hook switch saved, buttons behave as before.
 *   while a prompt plays, and APP_PRESS_COOLDOWN_MS after a call ends or
 *   fails, presses are ignored (button mashing)
 * A contact button acts once, on the press edge. Holding it does nothing
 * more and never repeats; the next action needs a release and a new press.
 * Secret messages (secret.h) change that per button, as the parent picks:
 *   long press                idle: a press shorter than APP_SECRET_HOLD_MS
 *                             calls on the release; holding it that long
 *                             starts a secret for that contact
 *   dedicated                 idle: a press starts a secret (no number)
 *   while recording           a press of the same button stops it
 * In a call every button still hangs up. Before the call is connected that
 * is the press itself. Once connected, a short press hangs up on the release
 * and a 2 s hold toggles the loudspeaker instead.
 * Emergency override (off unless the parent sets a count, config_emergency_taps):
 *   the same button pressed that many times, each press within
 *   APP_EMERGENCY_GAP_MS of the last, calls that person even at bedtime or
 *   outside their hours: the emergency tone first, then the call. A run of
 *   presses hears its "can't call" prompt once, and the call a run starts
 *   is not hung up by the rest of that run.
 * The board's BOOT button (APP_BOOT_GPIO, out of a child's reach):
 *   idle, short press         cycle the stage 1 audio test modes A-D
 *                             (they return to idle after APP_TEST_MODE_MS)
 *   hold 10 s                 factory reset (erase config, reboot into setup);
 *                             the status LED warns from APP_BUTTON_LONG_MS on
 * The setup page can also factory reset (POST /api/factory_reset).
 * Console is UART0 (the board's COM port), shared with Improv Serial.
 */
#include <stdatomic.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"
#include "approve_call.h"
#include "boot_diag.h"
#include "hwtest.h"
#include "log_buf.h"
#include "health.h"
#include "hook.h"
#include "manual_dial.h"
#include "audio_engine.h"
#include "call_allow.h"
#include "config_store.h"
#include "improv.h"
#include "contact_leds.h"
#include "modes.h"
#include "pins.h"
#include "prompts.h"
#include "ring_store.h"
#include "ringer.h"
#include "rtp.h"
#include "schedule.h"
#include "secret.h"
#include "setup_server.h"
#include "sip.h"
#include "twilio_provision.h"
#include "status_led.h"
#include "usb_audio.h"
#include "wifi.h"

static const char *TAG = "main";

/* Test mode chosen with BOOT short presses while idle, or -1 for the normal
 * idle sound (silence, see app_mode_get). s_test_since_ms is when the current
 * test mode started; it returns to idle after APP_TEST_MODE_MS. */
static _Atomic int s_test_mode = -1;
static _Atomic int64_t s_test_since_ms;

/* Hook switch: -1 none, 0 off-hook (handset lifted), 1 on-hook. The button
 * task writes it; app_mode_get reads it. */
static _Atomic int s_hook_on = -1;
/* 0 = hook applies, 1 = a test call was asked for and has not started,
 * 2 = that call is up and the hook must not end it. */
static _Atomic int s_hook_exempt = 0;
static _Atomic uint32_t s_hook_exempt_seq = 0;

/* Busy tone until then: after a failed call (APP_BUSY_TONE_MS) or a button
 * that cannot call (APP_SHORT_BUSY_MS), counted from the end of the prompt
 * that explains it. */
static _Atomic int64_t s_busy_until_ms;

/* Contact button presses are ignored until then (APP_PRESS_COOLDOWN_MS after a call
 * ends or fails). */
static _Atomic int64_t s_cooldown_until_ms;

/* Emergency tone until then (APP_EMERGENCY_TONE_MS once the override is
 * reached); the button task places the call when it ends. */
static _Atomic int64_t s_em_tone_until_ms;
/* Last override since boot, for the setup page: slot (-1 = none) and when. */
static _Atomic int s_em_last_slot = -1;
static _Atomic int64_t s_em_last_ms;

/* Manual dial mode. The button task owns s_md; other tasks read s_md_on. */
static md_state_t s_md;
static _Atomic int s_md_on;
static _Atomic int64_t s_md_beep_until_ms;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

bool app_emergency_last(int *slot, int64_t *ago_ms)
{
    const int s = atomic_load(&s_em_last_slot);
    if (s < 0) {
        return false;
    }
    *slot = s;
    *ago_ms = now_ms() - atomic_load(&s_em_last_ms);
    return true;
}

app_mode_t app_mode_get(void)
{
    call_state_t cs = sip_call_state();
    if (cs == CALL_INCOMING) {
        /* Earpiece rings when it is off the hook, or when there is no hook
         * and no speaker. Otherwise the speaker (if any) rings and the
         * handset stays quiet. */
        const int hook = atomic_load(&s_hook_on);
        const bool ear = hook == 0 || (hook < 0 && !ringer_is_configured());
        return ear ? MODE_RINGBACK : MODE_D_SILENCE;
    }
    if (cs == CALL_RINGING && !rtp_media_received()) {
        return MODE_RINGBACK; /* Twilio sends 180 with no media: ring locally */
    }
    if (cs != CALL_IDLE) {
        return MODE_CALL;
    }
    /* Handset down: silence, including a prompt that was still playing. */
    if (atomic_load(&s_hook_on) == 1) {
        return MODE_D_SILENCE;
    }
    /* Before the prompt: the tone cuts off a "can't call" prompt still
     * playing (the audio task drops it). */
    if (now_ms() < atomic_load(&s_em_tone_until_ms)) {
        return MODE_EMERGENCY;
    }
    if (prompt_active()) {
        return MODE_PROMPT;
    }
    if (now_ms() < atomic_load(&s_md_beep_until_ms)) {
        return MODE_BEEP;
    }
    const int sm = secret_audio_mode();
    if (sm >= 0) {
        return (app_mode_t)sm;
    }
    int t = atomic_load(&s_test_mode);
    if (t >= 0) {
        return (app_mode_t)t;
    }
    /* Off-hook with a hook switch: dial tone when the phone can call, even
     * if APP_IDLE_DIAL_TONE is 0 (that flag is for a phone with no hook). */
    if (atomic_load(&s_hook_on) == 0) {
        if (!wifi_is_connected()) {
            return MODE_NO_WIFI;
        }
        if (now_ms() < atomic_load(&s_busy_until_ms)) {
            return MODE_BUSY;
        }
        if (!config_is_provisioned()) {
            return MODE_SETUP_NEEDED;
        }
        if (atomic_load(&s_md_on)) {
            return MODE_MANUAL_DIAL;
        }
        return MODE_C_DIAL_TONE;
    }
#if APP_IDLE_DIAL_TONE
    /* No hook switch: the handset tells the status. Dial tone only when ready. */
    if (!wifi_is_connected()) {
        return MODE_NO_WIFI;
    }
    if (now_ms() < atomic_load(&s_busy_until_ms)) {
        return MODE_BUSY;
    }
    if (!config_is_provisioned()) {
        return MODE_SETUP_NEEDED;
    }
    if (atomic_load(&s_md_on)) {
        return MODE_MANUAL_DIAL;
    }
    return MODE_C_DIAL_TONE;
#else
    if (atomic_load(&s_md_on) && now_ms() >= atomic_load(&s_busy_until_ms)) {
        return MODE_MANUAL_DIAL;
    }
    /* No hook switch: silent. Only the busy tone that follows a press or a
     * failed call; the contact lights show the status. */
    if (now_ms() < atomic_load(&s_busy_until_ms)) {
        return MODE_BUSY;
    }
    return MODE_D_SILENCE;
#endif
}

bool app_manual_dial_active(void)
{
    return atomic_load(&s_md_on) != 0;
}

void app_hook_exempt_this_call(void)
{
    /* Held until this attempt records a result. DNS for the first INVITE
     * often takes longer than a couple of seconds, and the call state stays
     * idle until that lookup finishes. */
    atomic_store(&s_hook_exempt_seq, sip_result_seq());
    atomic_store(&s_hook_exempt, 1);
}

const char *app_mode_name(app_mode_t m)
{
    switch (m) {
    case MODE_A_WIDEBAND_LOOPBACK: return "wideband loopback (mic -> earpiece)";
    case MODE_B_TELEPHONE_LOOPBACK: return "telephone loopback (8 kHz + G.711 mu-law)";
    case MODE_C_DIAL_TONE: return "US dial tone (350 + 440 Hz)";
    case MODE_D_SILENCE: return "silence";
    case MODE_CALL: return "call (mic -> RTP, RTP -> earpiece)";
    case MODE_RINGBACK: return "US ringback (440 + 480 Hz, 2 s on / 4 s off)";
    case MODE_SETUP_NEEDED: return "setup needed (reorder, 480 + 620 Hz, 250/250 ms)";
    case MODE_BUSY: return "busy (480 + 620 Hz, 500/500 ms)";
    case MODE_NO_WIFI: return "no WiFi (slow beep)";
    case MODE_PROMPT: return "spoken prompt";
    case MODE_BEEP: return "secret message beep";
    case MODE_SECRET: return "secret message recording (mic -> PSRAM)";
    case MODE_EMERGENCY: return "emergency tone (C5 E5 G5 C6, twice)";
    case MODE_MANUAL_DIAL: return "manual dial (stutter 350 + 440 Hz)";
    default: return "?";
    }
}

const char *app_mode_short(app_mode_t m)
{
    static const char *k[] = {"A", "B", "C", "D", "CALL", "RING", "SETUP", "BUSY", "NOWIFI", "PROMPT", "BEEP", "SECRET", "EMERG", "DIAL"};
    _Static_assert(sizeof(k) / sizeof(k[0]) == MODE_COUNT, "mode names out of sync");
    return (unsigned)m < MODE_COUNT ? k[m] : "?";
}

const char *app_mode_label(app_mode_t m)
{
    /* MODE_D_SILENCE is also the normal idle earpiece (on-hook, or no hook
     * and APP_IDLE_DIAL_TONE is 0). "D" is only the BOOT test mode. */
    if (m == MODE_D_SILENCE && atomic_load(&s_test_mode) != (int)MODE_D_SILENCE) {
        return "idle";
    }
    return app_mode_short(m);
}

/* BOOT short press while idle: auto -> A -> B -> C -> D -> auto. */
static void cycle_test_mode(void)
{
    int t = atomic_load(&s_test_mode) + 1;
    if (t >= MODE_TEST_COUNT) {
        t = -1;
    }
    atomic_store(&s_test_mode, t);
    if (t < 0) {
        ESP_LOGI(TAG, "BOOT: test mode off, idle sound = %s", app_mode_name(app_mode_get()));
    } else {
        atomic_store(&s_test_since_ms, now_ms());
        ESP_LOGI(TAG, "BOOT: test mode %s, %s", app_mode_short((app_mode_t)t), app_mode_name((app_mode_t)t));
    }
}

/* A test mode left running returns to the normal idle sound. */
static void test_mode_tick(void)
{
    const int t = atomic_load(&s_test_mode);
    if (t >= 0 && now_ms() - atomic_load(&s_test_since_ms) >= APP_TEST_MODE_MS) {
        atomic_store(&s_test_mode, -1);
        ESP_LOGI(TAG, "test mode %s ended, back to idle", app_mode_short((app_mode_t)t));
    }
}

/* Tell the child what happened: a spoken prompt, then (busy_ms > 0) the
 * busy tone for busy_ms, then the normal idle sound (silence, or the status
 * tone with APP_IDLE_DIAL_TONE). */
static void feedback(prompt_id_t p, int busy_ms)
{
    atomic_store(&s_test_mode, -1);
    atomic_store(&s_busy_until_ms, busy_ms > 0 ? now_ms() + prompt_duration_ms(p) + busy_ms : 0);
    prompt_play(p);
}

/* What the phone says after a call attempt, from sip.c's classification
 * (sip_result_t kind). "" = the call went fine: nothing to say. */
static prompt_id_t prompt_for_result(const sip_result_t *r)
{
    static const struct {
        const char *kind;
        prompt_id_t prompt;
    } map[] = {
        {"timeup", PROMPT_TIME_UP},       {"busy", PROMPT_NO_ANSWER},       {"noanswer", PROMPT_NO_ANSWER},
        {"network", PROMPT_NO_WIFI},      {"setup", PROMPT_NOT_READY},      {"login", PROMPT_CANT_CALL},
        {"domain", PROMPT_CANT_CALL},     {"unreachable", PROMPT_CANT_CALL}, {"other", PROMPT_CANT_CALL},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcmp(r->kind, map[i].kind) == 0) {
            return map[i].prompt;
        }
    }
    return PROMPT_NONE;
}

/* Called from the button task: a new call result (button or setup page
 * call) starts the press cooldown and the prompt. A failed call is followed
 * by the busy tone as before. */
static void check_call_result(uint32_t *seen)
{
    uint32_t seq = sip_result_seq();
    if (seq == *seen) {
        return;
    }
    *seen = seq;
    sip_result_t r;
    sip_last_result(&r);
    atomic_store(&s_cooldown_until_ms, now_ms() + APP_PRESS_COOLDOWN_MS);
    prompt_id_t p = prompt_for_result(&r);
    bool busy = r.failed || strcmp(r.kind, "unreachable") == 0;
    if (p != PROMPT_NONE || busy) {
        ESP_LOGI(TAG, "call result \"%s\": prompt %s%s", r.kind, prompt_name(p), busy ? ", then busy tone" : "");
        feedback(p, busy ? APP_BUSY_TONE_MS : 0);
    }
}

/* Presses ignored while a prompt plays and during the cooldown (calls and
 * secrets alike). */
static bool press_blocked(int idx)
{
    if (prompt_active()) {
        ESP_LOGI(TAG, "BUTTON %d: ignored, prompt playing", idx);
        return true;
    }
    if (now_ms() < atomic_load(&s_cooldown_until_ms)) {
        ESP_LOGI(TAG, "BUTTON %d: ignored, cooldown after the last call or secret", idx);
        return true;
    }
    return false;
}

/*
 * Runs of presses (button task only). Every contact press edge outside a
 * secret goes through run_press() first. A press of the same button within
 * APP_EMERGENCY_GAP_MS of the one before continues the run; anything else
 * starts a new one. A run:
 *   - hears why it cannot call once (bedtime, outside their hours, ...);
 *     the rest of its presses are counted quietly, so a child pressing on
 *     never piles up prompts;
 *   - with the override on, reaching config_emergency_taps() presses calls
 *     past bedtime and the schedule (emergency_fire);
 *   - with the override on, a call it started (emergency or normal) is not
 *     hung up by the rest of the run, on any button: the child was told to
 *     keep pressing. A pause longer than the gap, then a press, hangs up.
 */
typedef enum {
    RUN_COUNTING = 0,
    RUN_CALLING, /* this run started a call: its later presses are ignored while it lasts */
    RUN_SPENT,   /* reached the count but could not call (no WiFi, not set up): quiet */
} run_state_t;

typedef struct {
    int slot;        /* button of the run, -1 = none */
    int count;       /* presses so far */
    int64_t last_ms; /* the last press of the run */
    int64_t call_ms; /* when the run asked for its call (RUN_CALLING) */
    bool told;       /* the run already heard its "can't call" prompt */
    run_state_t state;
} press_run_t;

static press_run_t s_run = {.slot = -1};
/* Slot to call once the emergency tone ends, -1 = none. */
static int s_em_call = -1;

/* Starts a call for the current run's slot: the run's presses that follow
 * are then ignored while the call lasts (override on only). */
static void run_calling(int idx)
{
    if (config_emergency_taps() > 0 && s_run.slot == idx) {
        s_run.state = RUN_CALLING;
        s_run.call_ms = now_ms();
    }
}

/* True if this press is part of a run that already started a call or is
 * spent, and must do nothing. Otherwise it is counted (or starts a run). */
static bool run_press(int idx)
{
    const int64_t now = now_ms();
    const bool quick = s_run.slot >= 0 && now - s_run.last_ms <= APP_EMERGENCY_GAP_MS;
    if (s_em_call >= 0) {
        s_run.last_ms = now; /* the tone is playing: nothing interrupts it */
        return true;
    }
    if (quick && s_run.state == RUN_CALLING) {
        /* The SIP task takes a moment to leave IDLE after the request. */
        const bool live = sip_call_state() != CALL_IDLE || now - s_run.call_ms < 1000;
        if (live) {
            s_run.last_ms = now;
            ESP_LOGI(TAG, "BUTTON %d: ignored, the call this run started is going", idx);
            return true;
        }
    }
    if (quick && s_run.state == RUN_SPENT && idx == s_run.slot) {
        s_run.last_ms = now;
        return true;
    }
    if (quick && idx == s_run.slot && s_run.state == RUN_COUNTING) {
        s_run.count++;
    } else {
        s_run = (press_run_t){.slot = idx, .count = 1};
    }
    s_run.last_ms = now;
    return false;
}

/* The run reached the override count. Only bedtime and the contact's hours
 * are overridden: with nothing to override this returns false and the press
 * goes the usual way (a call, or ignored during the cooldown). No WiFi or
 * Twilio not set up still fail with their prompt, once. */
static bool emergency_fire(int idx)
{
    cfg_contact_t c;
    if (!config_get_contact(idx, &c)) {
        return false; /* empty slot or secret button: nobody to call */
    }
    cfg_bedtime_t bed;
    bedtime_state_t bst;
    config_get_bedtime(&bed);
    schedule_bedtime_eval(&bed, &bst);
    sched_state_t st;
    schedule_eval(&c.sched, &st);
    if (!bst.active && st.available) {
        return false;
    }
    if (!wifi_is_connected() || !config_is_provisioned()) {
        ESP_LOGW(TAG, "BUTTON %d: emergency override after %d presses, but the phone cannot call", idx, s_run.count);
        s_run.state = RUN_SPENT;
        feedback(wifi_is_connected() ? PROMPT_NOT_READY : PROMPT_NO_WIFI, 0);
        return true;
    }
    ESP_LOGW(TAG, "BUTTON %d: EMERGENCY override after %d quick presses (%s): tone, then call %s", idx, s_run.count,
             bst.active ? "bedtime" : "outside their hours", c.name);
    atomic_store(&s_test_mode, -1);
    atomic_store(&s_busy_until_ms, 0);
    atomic_store(&s_em_tone_until_ms, now_ms() + APP_EMERGENCY_TONE_MS);
    atomic_store(&s_em_last_ms, now_ms());
    atomic_store(&s_em_last_slot, idx);
    s_em_call = idx;
    run_calling(idx);
    return true;
}

/* The tone has ended: place the emergency call (unless something else, a
 * test call from the setup page, got there first). */
static void emergency_poll(void)
{
    if (s_em_call < 0 || now_ms() < atomic_load(&s_em_tone_until_ms)) {
        return;
    }
    const int idx = s_em_call;
    s_em_call = -1;
    if (sip_call_state() != CALL_IDLE || secret_active()) {
        ESP_LOGW(TAG, "BUTTON %d: emergency call not placed, the phone is busy", idx);
        return;
    }
    s_run.call_ms = now_ms();
    sip_call_contact(idx);
}

/* A refusal: the prompt once per run, then quiet (see press_run_t). */
static void refuse(int idx, prompt_id_t p, int busy_ms)
{
    if (s_run.slot == idx) {
        s_run.told = true;
    }
    feedback(p, busy_ms);
}

static void on_press_idle(int idx)
{
    const bool run = s_run.slot == idx && s_run.state == RUN_COUNTING;
    const int need = config_emergency_taps();
    if (need > 0 && run && s_run.count >= need && emergency_fire(idx)) {
        return;
    }
    if (run && s_run.told) {
        ESP_LOGI(TAG, "BUTTON %d: press %d of a run, already told why not", idx, s_run.count);
        return;
    }
    if (press_blocked(idx)) {
        return;
    }
    cfg_contact_t early;
    const bool have_early = config_get_contact(idx, &early);
    const bool call_911 = have_early && config_allow_911() && call_is_911(early.number);
    /* Bedtime first: whatever else is wrong, the child only needs to hear
     * that it is sleep time. Off until the clock has synced. Grownup mode
     * is a normal phone and does not use bedtime or contact hours. 911,
     * when turned on, is allowed in every mode, including bedtime. */
    if (!call_911 && !config_is_grownup()) {
        cfg_bedtime_t bed;
        bedtime_state_t bst;
        config_get_bedtime(&bed);
        schedule_bedtime_eval(&bed, &bst);
        if (bst.active) {
            ESP_LOGI(TAG, "BUTTON %d: bedtime, busy tone", idx);
            refuse(idx, PROMPT_SLEEP_TIME, APP_SHORT_BUSY_MS);
            return;
        }
    }
    if (!wifi_is_connected()) {
        ESP_LOGW(TAG, "BUTTON %d: no WiFi yet, cannot call", idx);
        refuse(idx, PROMPT_NO_WIFI, 0);
        return;
    }
    if (!config_is_provisioned()) {
        ESP_LOGW(TAG, "BUTTON %d: not set up yet, open http://%s.local/", idx, APP_HOSTNAME);
        refuse(idx, PROMPT_NOT_READY, 0);
        return;
    }
    cfg_contact_t c;
    if (!config_get_contact(idx, &c)) {
        ESP_LOGW(TAG, "BUTTON %d: no contact in this slot, busy tone", idx);
        refuse(idx, PROMPT_NOT_READY, APP_SHORT_BUSY_MS);
        return;
    }
    if (!call_911 && !config_is_grownup()) {
        sched_state_t st;
        schedule_eval(&c.sched, &st);
        if (!st.available) {
            ESP_LOGI(TAG, "BUTTON %d: %s is outside their available hours, busy tone", idx, c.name);
            refuse(idx, PROMPT_UNAVAILABLE, APP_SHORT_BUSY_MS);
            return;
        }
        if (st.scheduled && !schedule_time_synced()) {
            ESP_LOGW(TAG, "BUTTON %d: clock not synced, calling without checking the schedule", idx);
        }
    }
    ESP_LOGI(TAG, "BUTTON %d: call %s", idx, c.name);
    atomic_store(&s_test_mode, -1); /* back to the normal idle sound after the call */
    atomic_store(&s_busy_until_ms, 0);
    run_calling(idx);
    sip_call_contact(idx);
}

static void md_publish(void)
{
    atomic_store(&s_md_on, md_active(&s_md) ? 1 : 0);
}

static void md_reload_cfg(void)
{
    uint8_t trigger = 0, slot = MD_DEFAULT_SLOT;
    config_manual_dial_get(&trigger, &slot);
    md_cfg_t cfg = {.trigger = trigger, .slot = slot};
    if (!md_cfg_valid(&cfg, CFG_MAX_CONTACTS)) {
        md_cfg_defaults(&cfg);
    }
    if (md_active(&s_md) && (s_md.cfg.trigger != cfg.trigger || s_md.cfg.slot != cfg.slot)) {
        md_cancel(&s_md);
    }
    s_md.cfg = cfg;
    md_publish();
}

static void md_enter_now(int swallow_slot)
{
    md_enter(&s_md, now_ms(), swallow_slot);
    atomic_store(&s_test_mode, -1);
    atomic_store(&s_busy_until_ms, 0);
    atomic_store(&s_md_beep_until_ms, now_ms() + APP_SECRET_BEEP_MS);
    contact_leds_confirm(2);
    md_publish();
    ESP_LOGI(TAG, "manual dial mode");
}

/* Place a typed number. Kid mode uses the same outbound allowlist as the
 * setup-page Call box: a button contact, or Calls allowed when the outbound
 * approved-list checkbox is on, plus 911 when that opt-in is on. Bedtime
 * still applies except for 911. Twilio still sees the phone's published
 * A_<hex> list (contacts, extras when a Kid checkbox is on, 911 when on). */
static void md_place(const char *num)
{
    md_cancel(&s_md);
    md_publish();
    if (!num || !num[0]) {
        feedback(PROMPT_CANT_CALL, APP_SHORT_BUSY_MS);
        return;
    }
    const bool call_911 = config_allow_911() && call_is_911(num);
    if (!call_911 && !config_is_grownup() && schedule_bedtime_active()) {
        ESP_LOGI(TAG, "manual dial: bedtime");
        feedback(PROMPT_SLEEP_TIME, APP_SHORT_BUSY_MS);
        return;
    }
    if (!wifi_is_connected()) {
        feedback(PROMPT_NO_WIFI, 0);
        return;
    }
    if (!config_is_provisioned()) {
        feedback(PROMPT_NOT_READY, 0);
        return;
    }
    if (!config_call_out_ok(num)) {
        ESP_LOGI(TAG, "manual dial: number is not allowed");
        feedback(PROMPT_CANT_CALL, APP_SHORT_BUSY_MS);
        return;
    }
    if (config_add_by_prompt() && !config_call_listed(num) && !call_is_911(num)) {
        if (!approve_call_begin(num)) {
            feedback(PROMPT_CANT_CALL, APP_SHORT_BUSY_MS);
        }
        return;
    }
    ESP_LOGI(TAG, "manual dial: calling");
    atomic_store(&s_test_mode, -1);
    atomic_store(&s_busy_until_ms, 0);
    sip_call_target(num);
}

static void md_try_enter(int swallow_slot)
{
    if (press_blocked(-1)) {
        return;
    }
    if (sip_call_state() != CALL_IDLE || secret_active() || approve_call_busy()) {
        return;
    }
    md_enter_now(swallow_slot);
}

/* Start a secret message on slot idx (a dedicated button's press, or a
 * long-press button held long enough). Bedtime first, as for calls, unless
 * the parent allows secrets then. */
static void on_secret_idle(int idx)
{
    if (press_blocked(idx)) {
        return;
    }
    cfg_secret_opts_t o;
    config_secret_opts(&o);
    if (!o.bed_ok) {
        cfg_bedtime_t bed;
        bedtime_state_t bst;
        config_get_bedtime(&bed);
        schedule_bedtime_eval(&bed, &bst);
        if (bst.active) {
            ESP_LOGI(TAG, "BUTTON %d: secret at bedtime, busy tone", idx);
            feedback(PROMPT_SLEEP_TIME, APP_SHORT_BUSY_MS);
            return;
        }
    }
    atomic_store(&s_test_mode, -1);
    atomic_store(&s_busy_until_ms, 0);
    const secret_begin_t r = secret_begin(idx);
    switch (r) {
    case SECRET_STARTED:
        ESP_LOGI(TAG, "BUTTON %d: secret message", idx);
        break;
    case SECRET_NO_WIFI:
        ESP_LOGW(TAG, "BUTTON %d: no WiFi, no secret", idx);
        feedback(PROMPT_NO_WIFI, 0);
        break;
    case SECRET_NOT_SET_UP:
        ESP_LOGW(TAG, "BUTTON %d: secret messages not set up (email), open http://%s.local/", idx, APP_HOSTNAME);
        feedback(PROMPT_NOT_READY, APP_SHORT_BUSY_MS);
        break;
    default:
        /* Over the hourly cap, one still waiting to be sent, no handset, no
         * memory: the busy tone only. */
        ESP_LOGI(TAG, "BUTTON %d: no secret now (%d), busy tone", idx, (int)r);
        feedback(PROMPT_NONE, APP_SHORT_BUSY_MS);
        break;
    }
}

/* Stop any call and erase the config (NVS namespace plus the WiFi driver's
 * own copy). The caller reboots. */
static void factory_reset_erase(const char *source)
{
    ESP_LOGW(TAG, "FACTORY RESET (%s)", source);
    sip_call_hangup();
    config_factory_reset();
    if (ring_store_erase_all() != ESP_OK) {
        ESP_LOGW(TAG, "custom ringtones were not erased");
    }
    esp_wifi_restore(); /* the WiFi driver keeps its own copy in NVS */
}

void app_factory_reset(const char *source)
{
    factory_reset_erase(source);
    vTaskDelay(pdMS_TO_TICKS(300));
    health_restart("factory");
}

/* Debounced input, polled every APP_BUTTON_POLL_MS. pins_button_sense()
 * returns 0 for pressed, including a dial button with the 3.3 V common.
 * Returns +1 on the press edge, -1 on the release edge, 0 otherwise. The
 * level must be stable for APP_BUTTON_DEBOUNCE_MS before it counts. */
typedef struct {
    int gpio;
    int stable;   /* debounced level, 1 = released */
    int last_raw;
    int same_ms;
    int held_ms;  /* since the press edge; kept after release = press length */
} button_t;

static int button_debounce(button_t *b)
{
    int raw = pins_button_sense(b->gpio);
    if (raw == b->last_raw) {
        if (b->same_ms < APP_BUTTON_DEBOUNCE_MS) {
            b->same_ms += APP_BUTTON_POLL_MS;
        }
    } else {
        b->same_ms = 0;
        b->last_raw = raw;
    }
    int edge = 0;
    if (b->same_ms >= APP_BUTTON_DEBOUNCE_MS && raw != b->stable) {
        b->stable = raw;
        edge = raw == 0 ? 1 : -1;
        if (edge == 1) {
            b->held_ms = 0;
        }
    }
    if (b->stable == 0) {
        b->held_ms += APP_BUTTON_POLL_MS;
    }
    return edge;
}

/*
 * Contact buttons. Secret mode off (the default, and every phone before
 * 0.6.0): one action per press, on the press edge. Idle: call that contact
 * (subject to the prompt / cooldown / schedule rules). Before a call is
 * connected: hang up. Once connected, a short press hangs up on the release.
 * Holding any contact button for APP_SPEAKER_HOLD_MS toggles the loudspeaker
 * and the release does not also hang up. A held button never repeats: the
 * next action needs a release and a new press.
 *
 * Secret mode dedicated: idle, a press starts a secret. Long press: idle,
 * the press only arms the button; released before APP_SECRET_HOLD_MS it
 * calls, held that long it starts a secret (and the release then does
 * nothing). A press while a secret is going goes to secret_press() (stops
 * the recording on its own button, ignored on the others). Outside a secret
 * every press edge is counted in a run first (run_press), which may swallow it.
 */
static void contact_button_poll(int idx, button_t *b, uint8_t mode, bool *armed)
{
    /* A connected-call press. Armed on the way down. Eaten if it was held
     * long enough to toggle the speaker; otherwise the release hangs up. */
    static bool spk_arm[CFG_MAX_CONTACTS];
    static bool spk_ate[CFG_MAX_CONTACTS];
    const int edge = button_debounce(b);
    /* The button-test page is open: count the click, do not call. */
    if (hwtest_active()) {
        if (edge == 1) {
            hwtest_note_press(idx);
        }
        return;
    }
    /* Handset down: the buttons do nothing, including emergency and secrets.
     * Debounce still runs so a button held under the handset is not a press
     * the moment it is lifted. */
    if (atomic_load(&s_hook_on) == 1) {
        *armed = false;
        spk_arm[idx] = false;
        spk_ate[idx] = false;
        md_on_release(&s_md, idx);
        return;
    }
    /* A press while the handset is asking about a new number hangs up:
     * the number is not added and the call is not placed. */
    if (edge == 1 && approve_call_busy()) {
        ESP_LOGI(TAG, "BUTTON %d: cancel the approval prompt", idx);
        approve_call_cancel();
        *armed = false;
        if (md_active(&s_md)) {
            md_cancel(&s_md);
            md_publish();
        }
        return;
    }
    if (sip_call_state() != CALL_IDLE && md_active(&s_md)) {
        md_cancel(&s_md);
        md_publish();
    }
    if (md_active(&s_md)) {
        *armed = false;
        if (edge == -1) {
            md_on_release(&s_md, idx);
            return;
        }
        if (edge != 1) {
            return;
        }
        char digit = 0;
        char num[20];
        const md_action_t act = md_on_press(&s_md, idx, now_ms(), &digit, num, sizeof(num));
        md_publish();
        if (act == MD_ACT_DIGIT) {
            ESP_LOGI(TAG, "BUTTON %d: dial digit %c (%s)", idx, digit, md_digits(&s_md));
            contact_leds_confirm(1);
        } else if (act == MD_ACT_PLACE) {
            ESP_LOGI(TAG, "BUTTON %d: dial complete", idx);
            md_place(num);
        }
        return;
    }
    /* Dedicated outside-line button: a press enters dial mode instead of
     * calling that slot's contact. In dial mode the same slot is a digit. */
    if (s_md.cfg.trigger == MD_TRIG_BUTTON && idx == (int)s_md.cfg.slot && sip_call_state() == CALL_IDLE &&
        !secret_active()) {
        *armed = false;
        if (edge == 1) {
            md_try_enter(idx);
        }
        return;
    }
    /* Long-press trigger: short press still speed-dials, on the release.
     * Holding MD_HOLD_MS enters dial mode. Secret long-press on this slot
     * is refused on the setup page so the two holds cannot collide. */
    if (s_md.cfg.trigger == MD_TRIG_HOLD && idx == (int)s_md.cfg.slot && sip_call_state() == CALL_IDLE &&
        !secret_active()) {
        static bool md_armed[CFG_MAX_CONTACTS];
        if (edge == -1) {
            if (md_armed[idx]) {
                md_armed[idx] = false;
                on_press_idle(idx);
            }
            md_on_release(&s_md, idx);
            return;
        }
        if (edge == 1) {
            md_armed[idx] = true;
            return;
        }
        if (md_armed[idx] && b->stable == 0 && b->held_ms >= APP_MANUAL_DIAL_HOLD_MS) {
            md_armed[idx] = false;
            s_run.slot = -1;
            md_try_enter(idx);
        }
        return;
    }
    if (edge == -1) {
        if (spk_arm[idx]) {
            const bool hang = !spk_ate[idx] && sip_call_state() == CALL_IN_CALL;
            spk_arm[idx] = false;
            spk_ate[idx] = false;
            if (hang) {
                ESP_LOGI(TAG, "BUTTON %d: hang up (state %s)", idx, sip_call_state_name(sip_call_state()));
                sip_call_hangup();
            }
        }
        if (*armed) {
            *armed = false;
            if (sip_call_state() == CALL_IDLE && !secret_active()) {
                on_press_idle(idx); /* long-press button, short press: call */
            }
        }
        return;
    }
    if (edge != 1) {
        if (spk_arm[idx] && !spk_ate[idx] && b->stable == 0 && b->held_ms >= APP_SPEAKER_HOLD_MS &&
            sip_call_state() == CALL_IN_CALL) {
            spk_ate[idx] = true;
            if (speaker_toggle()) {
                contact_leds_confirm(speaker_on() ? 2 : 1);
            }
        }
        if (*armed && b->stable == 0 && b->held_ms >= APP_SECRET_HOLD_MS) {
            *armed = false;
            s_run.slot = -1; /* a hold is not a quick press: the run is over */
            if (sip_call_state() == CALL_IDLE && !secret_active()) {
                on_secret_idle(idx);
            }
        }
        return;
    }
    *armed = false;
    if (secret_active()) {
        s_run.slot = -1;
    } else if (run_press(idx)) {
        return; /* part of a run that started a call, or is spent */
    }
    if (sip_call_state() == CALL_IN_CALL) {
        /* Hang up on the release, unless the hold toggles the speaker. */
        spk_arm[idx] = true;
        spk_ate[idx] = false;
        return;
    }
    if (sip_call_state() == CALL_INCOMING) {
        /* No hook, or already off-hook: a button answers. It must not hang
         * up, or a mash during the ring would decline the call. */
        ESP_LOGI(TAG, "BUTTON %d: answer", idx);
        sip_call_answer();
    } else if (sip_call_state() != CALL_IDLE) {
        ESP_LOGI(TAG, "BUTTON %d: hang up (state %s)", idx, sip_call_state_name(sip_call_state()));
        sip_call_hangup();
    } else if (secret_active()) {
        secret_press(idx);
    } else if (mode == CFG_SECRET_DEDICATED) {
        on_secret_idle(idx);
    } else if (mode == CFG_SECRET_HOLD) {
        *armed = true; /* decided on the release or at the hold time */
    } else {
        on_press_idle(idx);
    }
}

/*
 * BOOT button (GPIO 0): parent-only, on the board. A short press (released
 * before APP_BUTTON_LONG_MS) while idle cycles the test modes. From
 * APP_BUTTON_LONG_MS on the status LED warns; at APP_FACTORY_RESET_MS the
 * config is erased, and the reboot waits for the release (a strapping pin
 * held low through a reset could start the ROM downloader).
 */
static void boot_button_poll(button_t *b)
{
    int edge = button_debounce(b);
    if (edge == -1) {
        status_led_reset_warning(false);
        if (b->held_ms < APP_BUTTON_LONG_MS && sip_call_state() == CALL_IDLE) {
            cycle_test_mode();
        }
        return;
    }
    if (b->stable != 0) {
        return;
    }
    status_led_reset_warning(b->held_ms >= APP_BUTTON_LONG_MS);
    if (b->held_ms < APP_FACTORY_RESET_MS) {
        return;
    }
    factory_reset_erase("BOOT button held");
    int waited = 0, released_ms = 0;
    while (released_ms < APP_BUTTON_DEBOUNCE_MS && waited < APP_BOOT_RELEASE_WAIT_MS) {
        health_feed();
        released_ms = gpio_get_level(b->gpio) ? released_ms + APP_BUTTON_POLL_MS : 0;
        waited += APP_BUTTON_POLL_MS;
        vTaskDelay(pdMS_TO_TICKS(APP_BUTTON_POLL_MS));
    }
    vTaskDelay(pdMS_TO_TICKS(300));
    health_restart("factory");
}

/* Contact buttons from the pins pins_apply() made live; slots whose button
 * pin changed (bit i of changed) start over. At boot they start released, as
 * before 0.5.0. A pin changed live starts from the level it reads now, so a
 * new pin that reads low (a button already held, a wiring mistake) needs a
 * release and a new press before it calls. */
static void load_buttons(button_t *btn, int *count, uint32_t changed, bool live)
{
    cfg_pins_t p;
    pins_applied(&p);
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        if (i >= p.count) {
            btn[i] = (button_t){.gpio = -1, .stable = 1, .last_raw = 1};
        } else if ((changed >> i) & 1) {
            const int level = live ? pins_button_sense(p.button[i]) : 1;
            btn[i] = (button_t){.gpio = p.button[i], .stable = level, .last_raw = level};
        }
    }
    *count = p.count;
}

static uint64_t hardware_keep(void)
{
    uint8_t hook = 0, bclk = 0, ws = 0, dout = 0;
    bool nc = false;
    config_get_hook(&hook, &nc);
    config_get_ringer(&bclk, &ws, &dout);
    uint64_t k = 0;
    if (hook) {
        k |= 1ULL << hook;
    }
    if (bclk && ws && dout) {
        k |= (1ULL << bclk) | (1ULL << ws) | (1ULL << dout);
    }
    return k;
}

/* Hook GPIO: input, internal pull-up, other side to GND. nc selects which
 * contact the resting handset closes. gpio 0 removes the switch. */
static bool s_hook_nc;
/* Last hook and speaker pins the button task saw. A contact save bumps the
 * config generation without changing these, and must not drop the amplifier. */
static uint8_t s_hook_gpio;
static uint8_t s_ring_bclk, s_ring_ws, s_ring_dout;

int hook_state(void)
{
    return atomic_load(&s_hook_on);
}

static void hook_configure(button_t *hook)
{
    uint8_t g = 0;
    bool nc = false;
    config_get_hook(&g, &nc);
    const int cur = g ? (int)g : -1;
    if (hook->gpio == cur && s_hook_nc == nc) {
        return;
    }
    if (hook->gpio >= 0 && hook->gpio != cur) {
        /* A pin that just became a button or a light stays as the pin
         * task left it. Only a pin that nothing else uses is released. */
        cfg_pins_t live;
        pins_applied(&live);
        bool used = false;
        for (int i = 0; i < live.count && !used; i++) {
            used = live.button[i] == hook->gpio || live.lamp[i] == hook->gpio;
        }
        if (!used) {
            gpio_reset_pin(hook->gpio);
            gpio_set_direction(hook->gpio, GPIO_MODE_DISABLE);
            gpio_pullup_dis(hook->gpio);
            gpio_pulldown_dis(hook->gpio);
        }
    }
    s_hook_nc = nc;
    if (!g) {
        hook->gpio = -1;
        atomic_store(&s_hook_on, -1);
        ESP_LOGI(TAG, "hook switch off");
        return;
    }
    const gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << g,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
    const int level = gpio_get_level(g) ? 1 : 0;
    *hook = (button_t){.gpio = (int)g, .stable = level, .last_raw = level};
    const bool on = hook_level_on_hook(level, nc);
    atomic_store(&s_hook_on, on ? 1 : 0);
    ESP_LOGI(TAG, "hook switch GPIO %u (%s), now %s", g, nc ? "NC" : "NO", on ? "on-hook" : "off-hook");
}

/* A lift (the off-hook edge) answers a ring. A handset that is already off
 * the hook when the INVITE arrives keeps ringing in the earpiece; a button
 * answers it. Setting the handset down ends a call the hook owns. The
 * on-hook check repeats every 200 ms in case that edge was missed. A test
 * call from the setup page is left alone until it finishes. */
static bool any_button_held(const button_t *btn, int nbtn)
{
    for (int i = 0; i < nbtn; i++) {
        if (btn[i].gpio >= 0 && btn[i].stable == 0) {
            return true;
        }
    }
    return false;
}

static void hook_enforce(button_t *hook, const button_t *btn, int nbtn)
{
    if (hook->gpio >= 0) {
        const int prev = hook->stable;
        (void)button_debounce(hook);
        if (hook->stable != prev) {
            const bool on = hook_level_on_hook(hook->stable, s_hook_nc);
            atomic_store(&s_hook_on, on ? 1 : 0);
            ESP_LOGI(TAG, "hook %s", on ? "on" : "off");
            if (hwtest_active()) {
                hwtest_note_hook_edge();
            } else if (!on && sip_call_state() == CALL_INCOMING) {
                ESP_LOGI(TAG, "hook off: answer");
                sip_call_answer();
                if (md_active(&s_md)) {
                    md_cancel(&s_md);
                    md_publish();
                }
            } else if (on && approve_call_busy()) {
                ESP_LOGI(TAG, "hook on during the approval prompt");
                approve_call_cancel();
            } else if (!hwtest_active()) {
                const bool held = !on && any_button_held(btn, nbtn);
                const bool in_call = sip_call_state() != CALL_IDLE;
                const md_action_t act = md_on_hook(&s_md, on, held, in_call, now_ms());
                if (act == MD_ACT_ENTER) {
                    if (press_blocked(-1) || sip_call_state() != CALL_IDLE || secret_active() || approve_call_busy()) {
                        md_cancel(&s_md);
                        md_publish();
                    } else {
                        atomic_store(&s_test_mode, -1);
                        atomic_store(&s_busy_until_ms, 0);
                        atomic_store(&s_md_beep_until_ms, now_ms() + APP_SECRET_BEEP_MS);
                        contact_leds_confirm(2);
                        md_publish();
                        ESP_LOGI(TAG, "manual dial mode (%s)", held ? "button held while lifting" : "hook flash");
                    }
                } else if (act == MD_ACT_CANCEL) {
                    md_publish();
                    ESP_LOGI(TAG, "manual dial cancelled, handset down");
                }
            }
        }
    }
    if (hwtest_active()) {
        return;
    }
    const int on = atomic_load(&s_hook_on);
    const call_state_t cs = sip_call_state();
    int exempt = atomic_load(&s_hook_exempt);
    if (exempt == 1 && cs != CALL_IDLE) {
        atomic_store(&s_hook_exempt, 2);
        exempt = 2;
    } else if (exempt == 1 && sip_result_seq() != atomic_load(&s_hook_exempt_seq)) {
        atomic_store(&s_hook_exempt, 0);
        exempt = 0;
    } else if (exempt == 2 && cs == CALL_IDLE) {
        atomic_store(&s_hook_exempt, 0);
        exempt = 0;
    }
    if (on < 0 || cs == CALL_IDLE) {
        return;
    }
    static int64_t cmd_ms;
    if (now_ms() - cmd_ms < 200) {
        return;
    }
    if (on && cs != CALL_INCOMING && !exempt) {
        cmd_ms = now_ms();
        ESP_LOGI(TAG, "hook on: hang up");
        sip_call_hangup();
    }
}

static void button_task(void *arg)
{
    (void)arg;
    health_subscribe();
    /* Slots up to CFG_MAX_CONTACTS: static, not on this small stack. */
    static button_t btn[CFG_MAX_CONTACTS];
    /* Secret mode per slot (config_slot_secret, reread on every config
     * change) and whether a long-press button is waiting for its release. */
    static uint8_t sec_mode[CFG_MAX_CONTACTS];
    static bool armed[CFG_MAX_CONTACTS];
    int nbtn = 0;
    load_buttons(btn, &nbtn, UINT32_MAX, false);
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        sec_mode[i] = config_slot_secret(i, NULL, 0);
    }
    md_reload_cfg();
    uint32_t pins_gen = config_generation();
    bool dial_3v3 = config_dial_common_3v3();
    int gen_poll = 0;
    button_t hook = {.gpio = -1, .stable = 1, .last_raw = 1};
    hook_configure(&hook);
    {
        bool nc = false;
        config_get_hook(&s_hook_gpio, &nc);
        config_get_ringer(&s_ring_bclk, &s_ring_ws, &s_ring_dout);
    }
    /* BOOT: input only, never driven. The board has its own pull-up; the
     * internal one is the same direction and harmless. */
    const gpio_config_t boot_cfg = {
        .pin_bit_mask = 1ULL << APP_BOOT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&boot_cfg));
    button_t boot = {.gpio = APP_BOOT_GPIO, .stable = 1, .last_raw = 1};
    uint32_t result_seen = sip_result_seq();
    while (1) {
        health_feed();
        test_mode_tick();
        check_call_result(&result_seen);
        /* Pins saved on the setup page: apply them live, every 100 ms at most. */
        if (++gen_poll >= 100 / APP_BUTTON_POLL_MS) {
            gen_poll = 0;
            const uint32_t g = config_generation();
            if (g != pins_gen) {
                pins_gen = g;
                md_reload_cfg();
                cfg_pins_t want, live;
                config_get_pins(&want);
                pins_applied(&live);
                const bool dial_now = config_dial_common_3v3();
                uint8_t hook_gpio = 0, bclk = 0, ws = 0, dout = 0;
                bool hook_nc = false;
                config_get_hook(&hook_gpio, &hook_nc);
                config_get_ringer(&bclk, &ws, &dout);
                const bool pins_changed = memcmp(&want, &live, sizeof(want)) != 0 || dial_now != dial_3v3;
                /* A contact or schedule save bumps the generation too. Drop
                 * the amplifier only when a pin it uses, or a pin about to
                 * be reconfigured, actually changed. */
                if (pins_changed || hook_gpio != s_hook_gpio || hook_nc != s_hook_nc || bclk != s_ring_bclk ||
                    ws != s_ring_ws || dout != s_ring_dout) {
                    ringer_release();
                    health_feed();
                }
                s_hook_gpio = hook_gpio;
                s_ring_bclk = bclk;
                s_ring_ws = ws;
                s_ring_dout = dout;
                if (pins_changed) {
                    ESP_LOGI(TAG, "pins changed on the setup page: applying");
                    uint32_t changed = pins_apply(&want, hardware_keep());
                    if (dial_now != dial_3v3) {
                        /* Pull direction changed: re-read every button. */
                        changed = UINT32_MAX;
                    }
                    dial_3v3 = dial_now;
                    load_buttons(btn, &nbtn, changed, true);
                    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
                        if ((changed >> i) & 1) {
                            armed[i] = false; /* that button starts over */
                        }
                    }
                }
                hook_configure(&hook);
                for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
                    const uint8_t m = config_slot_secret(i, NULL, 0);
                    if (m != sec_mode[i]) {
                        sec_mode[i] = m;
                        armed[i] = false; /* a mode change mid-press: that press does nothing */
                    }
                }
            }
        }
        hook_enforce(&hook, btn, nbtn);
        emergency_poll();
        if (md_active(&s_md)) {
            if (atomic_load(&s_hook_on) == 1 || sip_call_state() != CALL_IDLE || secret_active()) {
                md_cancel(&s_md);
                md_publish();
            } else {
                char num[20];
                const md_action_t act = md_tick(&s_md, now_ms(), num, sizeof(num));
                if (act == MD_ACT_PLACE) {
                    md_place(num);
                } else if (act == MD_ACT_BAD) {
                    md_publish();
                    ESP_LOGI(TAG, "manual dial: number incomplete or not valid");
                    feedback(PROMPT_CANT_CALL, APP_SHORT_BUSY_MS);
                } else if (act == MD_ACT_CANCEL) {
                    md_publish();
                    ESP_LOGI(TAG, "manual dial cancelled, no digits");
                }
            }
        }
        if (secret_poll()) {
            atomic_store(&s_cooldown_until_ms, now_ms() + APP_PRESS_COOLDOWN_MS);
        }
        for (int i = 0; i < nbtn; i++) {
            contact_button_poll(i, &btn[i], sec_mode[i], &armed[i]);
        }
        boot_button_poll(&boot);
        approve_call_poll();
        vTaskDelay(pdMS_TO_TICKS(APP_BUTTON_POLL_MS));
    }
}

void app_main(void)
{
    boot_diag_prepare();
    log_buf_install();
    ESP_LOGI(TAG, "kid_phone: button i calls contact i");
    ESP_LOGI(TAG, "Buttons (to GND): press = call / hang up, hold %d ms during a call = speaker "
                  "(secret message buttons: hold %d ms or press a dedicated one = record, press again = stop)",
             APP_SPEAKER_HOLD_MS, APP_SECRET_HOLD_MS);
    ESP_LOGI(TAG, "BOOT (GPIO %d): short press while idle = cycle test modes A-D, hold %d ms = factory reset",
             APP_BOOT_GPIO, APP_FACTORY_RESET_MS);

    config_store_init();
    twilio_provision_init();
    health_init();
    /* Prompt language before anything can speak or call (sip.c sends it). */
    prompt_set_lang((prompt_lang_t)config_lang());
    /* Buttons and lights as saved (or the default wiring), before any task
     * reads them. Later changes are applied by the button task. */
    cfg_pins_t pins;
    config_get_pins(&pins);
    pins_apply(&pins, hardware_keep());
    wifi_start();
    /* Before the setup page and the lights, which both ask it for state. */
    secret_start();
    improv_start();
    setup_server_start();
    status_led_start();
    schedule_start();
    contact_leds_start();
    ringer_start();
    sip_start();
    usb_audio_start();
    audio_engine_start();
    /* 4 KB: the secret steps (secret_begin, the queueing) run on it too. */
    xTaskCreatePinnedToCore(button_task, "button", 4096, NULL, 3, NULL, 0);
}
