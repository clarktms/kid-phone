/*
 * Manual (non-speed-dial) outbound dialing for the 10-button Kid Phone.
 *
 * The grownup picks a trigger on the setup page. Off keeps speed-dial only.
 * Digit collection, number completion, hook-flash timing, and the trigger
 * state machine live here so the host test can compile them without ESP-IDF.
 *
 * Button slots are 0-based in firmware (slot 0 = Button 1 on the setup page).
 * On the 10-button dial, slots 0..8 are digits 1..9 and slot 9 is digit 0.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MD_TRIG_OFF    0 /* speed dial only (default, existing phones) */
#define MD_TRIG_BUTTON 1 /* dedicated outside-line button */
#define MD_TRIG_HOLD   2 /* long-press a button; short press stays speed dial */
#define MD_TRIG_HOOK   3 /* hook flash, or hold a button while lifting */

#define MD_HOLD_MS         2000
#define MD_FLASH_MIN_MS    80
#define MD_FLASH_MAX_MS    800
#define MD_INTERDIGIT_MS   3500
#define MD_IDLE_MS         10000
#define MD_MAX_DIGITS      15
#define MD_DEFAULT_SLOT    9 /* Button 10 / digit 0 */

typedef struct {
    uint8_t trigger; /* MD_TRIG_* */
    uint8_t slot;    /* 0-based trigger button for BUTTON and HOLD */
} md_cfg_t;

typedef enum {
    MD_ACT_NONE = 0,
    MD_ACT_ENTER,   /* entered manual dial mode */
    MD_ACT_DIGIT,   /* collected a digit; digit is in *digit_out */
    MD_ACT_PLACE,   /* a complete number is ready; canonical form in out */
    MD_ACT_CANCEL,  /* left dial mode without placing a call */
    MD_ACT_BAD,     /* timeout or hang-up path with digits that do not parse */
} md_action_t;

typedef struct {
    md_cfg_t cfg;
    bool active;
    char digits[MD_MAX_DIGITS + 1];
    int ndigits;
    int64_t last_ms;       /* last enter or digit */
    bool flash_watch;      /* off-hook went on-hook; waiting to see a flash */
    int64_t flash_down_ms; /* when that on-hook started */
    int swallow_slot;      /* ignore this slot until it is released; -1 = none */
} md_state_t;

void md_cfg_defaults(md_cfg_t *cfg);
bool md_cfg_valid(const md_cfg_t *cfg, int nslots);

void md_reset(md_state_t *s, const md_cfg_t *cfg);
bool md_active(const md_state_t *s);
const char *md_digits(const md_state_t *s);

/* '1'..'9' for slots 0..8, '0' for slot 9, 0 otherwise. */
char md_digit_for_slot(int slot);

/* Canonical target for the digits collected so far. complete_now is true
 * when the collector should place immediately: 911, a 10-digit US number,
 * or 1 plus 10 US digits. Other lengths wait for the inter-digit timeout
 * and then succeed only when call_target_parse accepts them. */
bool md_normalize(const char *digits, char *out, size_t out_len, bool *complete_now);

void md_enter(md_state_t *s, int64_t now_ms, int swallow_slot);
void md_cancel(md_state_t *s);

/* Press of a contact button while collecting. The dedicated outside-line
 * press that entered dial mode is swallowed until release. */
md_action_t md_on_press(md_state_t *s, int slot, int64_t now_ms, char *digit_out, char *num_out, size_t num_len);

void md_on_release(md_state_t *s, int slot);

/* Long-press of the HOLD trigger. Returns MD_ACT_ENTER when the hold is
 * long enough and dial mode was idle. */
md_action_t md_on_hold(md_state_t *s, int slot, int held_ms, int64_t now_ms);

/* Hook edge. on_hook true = handset down. button_held is true when any
 * contact button is pressed at the moment of a lift. in_call is true when
 * a SIP call is already up (flash then does not enter dial mode). */
md_action_t md_on_hook(md_state_t *s, bool on_hook, bool button_held, bool in_call, int64_t now_ms);

/* Inter-digit timeout, or idle timeout with no digits. PLACE / BAD / CANCEL. */
md_action_t md_tick(md_state_t *s, int64_t now_ms, char *num_out, size_t num_len);
