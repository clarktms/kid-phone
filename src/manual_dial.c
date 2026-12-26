#include "manual_dial.h"

#include <string.h>

#include "call_allow.h"

void md_cfg_defaults(md_cfg_t *cfg)
{
    if (!cfg) {
        return;
    }
    cfg->trigger = MD_TRIG_OFF;
    cfg->slot = MD_DEFAULT_SLOT;
}

bool md_cfg_valid(const md_cfg_t *cfg, int nslots)
{
    if (!cfg) {
        return false;
    }
    if (cfg->trigger > MD_TRIG_HOOK) {
        return false;
    }
    if (cfg->trigger == MD_TRIG_BUTTON || cfg->trigger == MD_TRIG_HOLD) {
        if (nslots < 1 || cfg->slot >= (uint8_t)nslots) {
            return false;
        }
    }
    return true;
}

void md_reset(md_state_t *s, const md_cfg_t *cfg)
{
    if (!s) {
        return;
    }
    memset(s, 0, sizeof(*s));
    if (cfg) {
        s->cfg = *cfg;
    } else {
        md_cfg_defaults(&s->cfg);
    }
    s->swallow_slot = -1;
}

bool md_active(const md_state_t *s)
{
    return s && s->active;
}

const char *md_digits(const md_state_t *s)
{
    return s ? s->digits : "";
}

char md_digit_for_slot(int slot)
{
    if (slot >= 0 && slot <= 8) {
        return (char)('1' + slot);
    }
    if (slot == 9) {
        return '0';
    }
    return 0;
}

bool md_normalize(const char *digits, char *out, size_t out_len, bool *complete_now)
{
    if (complete_now) {
        *complete_now = false;
    }
    if (out_len) {
        out[0] = '\0';
    }
    if (!digits || !digits[0]) {
        return false;
    }
    const size_t n = strlen(digits);
    if (n == 3 && digits[0] == '9' && digits[1] == '1' && digits[2] == '1') {
        if (complete_now) {
            *complete_now = true;
        }
        if (out_len >= 4) {
            memcpy(out, "911", 4);
        }
        return true;
    }
    if (n == 10 && digits[0] >= '2' && digits[0] <= '9') {
        if (complete_now) {
            *complete_now = true;
        }
        if (out_len >= 13) {
            out[0] = '+';
            out[1] = '1';
            memcpy(out + 2, digits, 10);
            out[12] = '\0';
        }
        return out_len >= 13;
    }
    if (n == 11 && digits[0] == '1' && digits[1] >= '2' && digits[1] <= '9') {
        if (complete_now) {
            *complete_now = true;
        }
        if (out_len >= 13) {
            out[0] = '+';
            memcpy(out + 1, digits, 11);
            out[12] = '\0';
        }
        return out_len >= 13;
    }
    /* Timeout path: accept anything call_target_parse already knows, so a
     * stored 911 form or a full E.164 typed as digits can still go out. */
    char canon[20];
    const call_target_kind_t kind = call_target_parse(digits, canon, sizeof(canon));
    if (kind != CALL_TARGET_PSTN && kind != CALL_TARGET_EMERGENCY) {
        return false;
    }
    if (out_len) {
        size_t i = 0;
        for (; canon[i] && i + 1 < out_len; i++) {
            out[i] = canon[i];
        }
        out[i] = '\0';
    }
    return true;
}

void md_enter(md_state_t *s, int64_t now_ms, int swallow_slot)
{
    if (!s) {
        return;
    }
    s->active = true;
    s->digits[0] = '\0';
    s->ndigits = 0;
    s->last_ms = now_ms;
    s->flash_watch = false;
    s->swallow_slot = swallow_slot;
}

void md_cancel(md_state_t *s)
{
    if (!s) {
        return;
    }
    s->active = false;
    s->digits[0] = '\0';
    s->ndigits = 0;
    s->flash_watch = false;
    s->swallow_slot = -1;
}

static md_action_t maybe_place(md_state_t *s, char *num_out, size_t num_len)
{
    bool complete = false;
    if (!md_normalize(s->digits, num_out, num_len, &complete) || !complete) {
        return MD_ACT_DIGIT;
    }
    s->active = false;
    s->swallow_slot = -1;
    return MD_ACT_PLACE;
}

md_action_t md_on_press(md_state_t *s, int slot, int64_t now_ms, char *digit_out, char *num_out, size_t num_len)
{
    if (digit_out) {
        *digit_out = 0;
    }
    if (num_out && num_len) {
        num_out[0] = '\0';
    }
    if (!s || !s->active) {
        return MD_ACT_NONE;
    }
    if (s->swallow_slot == slot) {
        return MD_ACT_NONE;
    }
    const char d = md_digit_for_slot(slot);
    if (!d) {
        return MD_ACT_NONE;
    }
    if (s->ndigits >= MD_MAX_DIGITS) {
        return MD_ACT_NONE;
    }
    s->digits[s->ndigits++] = d;
    s->digits[s->ndigits] = '\0';
    s->last_ms = now_ms;
    if (digit_out) {
        *digit_out = d;
    }
    const md_action_t place = maybe_place(s, num_out, num_len);
    return place == MD_ACT_PLACE ? MD_ACT_PLACE : MD_ACT_DIGIT;
}

void md_on_release(md_state_t *s, int slot)
{
    if (s && s->swallow_slot == slot) {
        s->swallow_slot = -1;
    }
}

md_action_t md_on_hold(md_state_t *s, int slot, int held_ms, int64_t now_ms)
{
    if (!s || s->active || s->cfg.trigger != MD_TRIG_HOLD) {
        return MD_ACT_NONE;
    }
    if (slot != (int)s->cfg.slot || held_ms < MD_HOLD_MS) {
        return MD_ACT_NONE;
    }
    md_enter(s, now_ms, slot);
    return MD_ACT_ENTER;
}

md_action_t md_on_hook(md_state_t *s, bool on_hook, bool button_held, bool in_call, int64_t now_ms)
{
    if (!s) {
        return MD_ACT_NONE;
    }
    if (on_hook) {
        if (s->active) {
            md_cancel(s);
            return MD_ACT_CANCEL;
        }
        if (s->cfg.trigger == MD_TRIG_HOOK && !in_call) {
            s->flash_watch = true;
            s->flash_down_ms = now_ms;
        } else {
            s->flash_watch = false;
        }
        return MD_ACT_NONE;
    }
    /* Lift. */
    if (s->active) {
        s->flash_watch = false;
        return MD_ACT_NONE;
    }
    if (in_call || s->cfg.trigger != MD_TRIG_HOOK) {
        s->flash_watch = false;
        return MD_ACT_NONE;
    }
    if (button_held) {
        s->flash_watch = false;
        md_enter(s, now_ms, -1);
        return MD_ACT_ENTER;
    }
    if (s->flash_watch) {
        const int64_t held = now_ms - s->flash_down_ms;
        s->flash_watch = false;
        if (held >= MD_FLASH_MIN_MS && held <= MD_FLASH_MAX_MS) {
            md_enter(s, now_ms, -1);
            return MD_ACT_ENTER;
        }
    }
    return MD_ACT_NONE;
}

md_action_t md_tick(md_state_t *s, int64_t now_ms, char *num_out, size_t num_len)
{
    if (num_out && num_len) {
        num_out[0] = '\0';
    }
    if (!s || !s->active) {
        return MD_ACT_NONE;
    }
    const int64_t idle = now_ms - s->last_ms;
    if (s->ndigits == 0) {
        if (idle >= MD_IDLE_MS) {
            md_cancel(s);
            return MD_ACT_CANCEL;
        }
        return MD_ACT_NONE;
    }
    if (idle < MD_INTERDIGIT_MS) {
        return MD_ACT_NONE;
    }
    bool complete = false;
    if (md_normalize(s->digits, num_out, num_len, &complete)) {
        s->active = false;
        s->swallow_slot = -1;
        return MD_ACT_PLACE;
    }
    md_cancel(s);
    return MD_ACT_BAD;
}
