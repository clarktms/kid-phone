/* Host checks for the pieces that do not need the phone.
 *   gcc -std=c11 -Wall -Wextra -Werror -I src -I components/g711/include \
 *       -o /tmp/kidphone_host_test test/host_test.c src/call_allow.c src/ringtone.c \
 *       src/ring_mp3.c src/pin_choice.c src/boot_fmt.c src/rtp_plc.c \
 *       src/fw_version.c src/manual_dial.c components/g711/g711.c -lm && /tmp/kidphone_host_test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_config.h"
#include "boot_fmt.h"
#include "call_allow.h"
#include "fw_version.h"
#include "manual_dial.h"
#include "pin_choice.h"
#include "g711.h"
#include "prompts.h"
#include "ringtone.h"
#include "ring_sine_mp3.h"
#include "rtp_plc.h"

static int g_fail;

static void expect(int cond, const char *what)
{
    if (!cond) {
        fprintf(stderr, "FAIL %s\n", what);
        g_fail++;
    }
}

static void test_targets(void)
{
    char out[32];
    expect(call_target_parse("", out, sizeof(out)) == CALL_TARGET_NONE, "empty");
    expect(call_target_parse("   ", out, sizeof(out)) == CALL_TARGET_NONE, "spaces");
    expect(call_target_parse("+1 555 123 4567", out, sizeof(out)) == CALL_TARGET_PSTN, "pstn kind");
    expect(strcmp(out, "+15551234567") == 0, "pstn canon");
    expect(call_target_parse("00442079460958", out, sizeof(out)) == CALL_TARGET_PSTN, "00 prefix");
    expect(strcmp(out, "+442079460958") == 0, "00 canon");
    expect(call_target_parse("5551234567", out, sizeof(out)) == CALL_TARGET_PSTN, "10-digit US");
    expect(strcmp(out, "+15551234567") == 0, "10-digit US canon");
    expect(call_target_parse("(405) 555-1234", out, sizeof(out)) == CALL_TARGET_PSTN, "punctuated 10-digit US");
    expect(strcmp(out, "+14055551234") == 0, "punctuated 10-digit canon");
    expect(call_target_parse("14055551234", out, sizeof(out)) == CALL_TARGET_PSTN, "11-digit US with leading 1");
    expect(strcmp(out, "+14055551234") == 0, "11-digit US canon");
    expect(call_target_parse("0555123456", out, sizeof(out)) == CALL_TARGET_BAD, "10-digit starting with 0 refused");
    expect(call_target_parse("+123", out, sizeof(out)) == CALL_TARGET_BAD, "too short");
    expect(call_target_parse("kidphone-A1B2C3", out, sizeof(out)) == CALL_TARGET_PEER, "peer kind");
    expect(strcmp(out, "kidphone-a1b2c3") == 0, "peer lower");
    expect(call_target_parse("kidphone-a1b2c", out, sizeof(out)) == CALL_TARGET_BAD, "peer short");
    expect(call_target_parse("kidphone-a1b2c3x", out, sizeof(out)) == CALL_TARGET_BAD, "peer long");
    expect(call_target_parse("<sip:kidphone-AbCdEf@x.sip.twilio.com>;tag=1", out, sizeof(out)) == CALL_TARGET_PEER,
           "peer from header");
    expect(strcmp(out, "kidphone-abcdef") == 0, "peer from header canon");
    expect(call_target_parse("sip:+1**********34@dom", out, sizeof(out)) == CALL_TARGET_BAD, "masked not a number");
    expect(call_target_parse("sip:+15551230000@dom", out, sizeof(out)) == CALL_TARGET_PSTN, "sip number");
    expect(strcmp(out, "+15551230000") == 0, "sip number canon");
    expect(call_target_parse("%2B15551230000", out, sizeof(out)) == CALL_TARGET_BAD, "bare percent");
    expect(call_target_parse("sip:%2B15551230000@dom", out, sizeof(out)) == CALL_TARGET_PSTN, "encoded plus");
    expect(strcmp(out, "+15551230000") == 0, "encoded plus canon");
    expect(call_target_parse("15551234567", out, sizeof(out)) == CALL_TARGET_PSTN, "bare 11-digit US");
    expect(strcmp(out, "+15551234567") == 0, "bare 11-digit US canon");
    expect(call_target_parse("911", out, sizeof(out)) == CALL_TARGET_EMERGENCY, "911 kind");
    expect(strcmp(out, "911") == 0, "911 canon");
    expect(call_target_parse("9-1-1", out, sizeof(out)) == CALL_TARGET_EMERGENCY, "dashed 911");
    expect(call_target_parse("+1911", out, sizeof(out)) == CALL_TARGET_EMERGENCY, "plus 1911");
    expect(call_is_911("911"), "is 911");
    expect(!call_is_911("+15551234567"), "number is not 911");
    expect(call_target_parse("\"Mom sip:kidphone-aabbcc\" <sip:+15551110000@dom>", out, sizeof(out)) == CALL_TARGET_PSTN,
           "display name ignored");
    expect(strcmp(out, "+15551110000") == 0, "bracket user wins");
    expect(call_sip_uri_user("\"Mom sip:kidphone-aabbcc\" <sip:kidphone-DDEEFF@dom>", out, sizeof(out)), "uri user");
    expect(strcmp(out, "kidphone-DDEEFF") == 0, "uri user raw");
    expect(!call_sip_uri_user("Mom sip:kidphone-aabbcc@dom", out, sizeof(out)), "no bare search");
    expect(call_target_is_self("kidphone-aabbcc", "kidphone-AABBCC"), "self");
    expect(!call_target_is_self("kidphone-aabbcc", "kidphone-ddeeff"), "not self");
    expect(!call_target_is_self("+15551230000", "kidphone-aabbcc"), "number is not self");
}

static void test_match(void)
{
    char nums[4][20] = {"", "+15551110000", "kidphone-abc123", "+442079460958"};
    expect(call_allow_match("+1 555 111 0000", nums, 4) == 1, "match number");
    expect(call_allow_match("5551110000", nums, 4) == 1, "match 10-digit US");
    expect(call_allow_match("(555) 111-0000", nums, 4) == 1, "match punctuated 10-digit US");
    expect(call_allow_match("sip:+442079460958@x", nums, 4) == 3, "match sip number");
    expect(call_allow_match("kidphone-ABC123", nums, 4) == 2, "match peer");
    expect(call_allow_match("+19998880000", nums, 4) == -1, "unknown number");
    expect(call_allow_match("kidphone-ffffff", nums, 4) == -1, "unknown peer");
    expect(call_allow_match("", nums, 4) == -1, "empty caller");

    char who[32];
    expect(call_allow_caller("kidphone-abc123", "sip:+15551110000@x", "<sip:+1999@x>", who, sizeof(who)), "caller");
    expect(strcmp(who, "kidphone-abc123") == 0, "x-header wins");
    expect(call_allow_caller(NULL, "\"Mom\" <sip:+15551110000@sip.twilio.com>", "<sip:+1999@x>", who, sizeof(who)),
           "pai");
    expect(strcmp(who, "+15551110000") == 0, "pai user");
    expect(call_allow_caller("", "", "<sip:+442079460958@dom>;tag=9", who, sizeof(who)), "from");
    expect(strcmp(who, "+442079460958") == 0, "from user");
    expect(!call_allow_caller("nope", "", "anonymous", who, sizeof(who)), "no caller");
}

static void test_merge(void)
{
    char out[128];
    expect(call_allow_merge("+15551110000,+15552220000", "+15551110000,+15552220000", "+15551110000", NULL, out,
                           sizeof(out)),
           "merge ok");
    expect(strcmp(out, "+15551110000") == 0, "dropped our old number");
    expect(call_allow_merge("+15551110000,kidphone-ddeeff", "", "kidphone-aabbcc", NULL, out, sizeof(out)), "merge add");
    expect(strcmp(out, "+15551110000,kidphone-ddeeff,kidphone-aabbcc") == 0, "union keeps the other phone");
    expect(call_allow_merge("+15551110000,+15553330000", "+15551110000", "", NULL, out, sizeof(out)), "drop one");
    expect(strcmp(out, "+15553330000") == 0, "other phone's number stays");
    /* The other phone's own A_ list still names a number we dropped. */
    expect(call_allow_merge("+15551110000,+15553330000", "+15551110000", "", "+15551110000", out, sizeof(out)),
           "kept by other phone");
    expect(strcmp(out, "+15551110000,+15553330000") == 0, "other A_ list wins");
    expect(call_allow_merge("", "", "", NULL, out, sizeof(out)) && out[0] == '\0', "empty merge");
    expect(!call_allow_merge("+15551110000,+15552220000", "", "", NULL, out, 8), "too small");
    expect(out[0] == '\0', "too small clears");
}

static void test_identity(void)
{
    expect(!call_invite_retransmit(true, false, 0), "inbound timer off");
    expect(call_invite_retransmit(false, false, 0), "outbound timer on");
    expect(!call_invite_retransmit(false, true, 0), "provisional stops timer");
    expect(!call_invite_retransmit(false, false, 180), "final stops timer");

    const uint8_t va[] = {54, 172, 60, 1};
    const uint8_t va_out[] = {54, 172, 60, 4};
    const uint8_t sp[] = {177, 71, 206, 195};
    const uint8_t sp_out[] = {177, 71, 206, 196};
    const uint8_t lan[] = {192, 168, 1, 20};
    expect(call_twilio_signaling_ip(va), "virginia edge");
    expect(!call_twilio_signaling_ip(va_out), "past the /30");
    expect(call_twilio_signaling_ip(sp), "sao paulo edge");
    expect(!call_twilio_signaling_ip(sp_out), "past sao paulo");
    expect(!call_twilio_signaling_ip(lan), "lan is not signaling");

    const uint8_t med[] = {168, 86, 191, 9};
    const uint8_t med2[] = {168, 86, 128, 1};
    const uint8_t med_out[] = {168, 86, 192, 1};
    const uint8_t offer[] = {168, 86, 140, 4};
    expect(call_twilio_media_ip(med) && call_twilio_media_ip(med2), "media range");
    expect(!call_twilio_media_ip(med_out), "past /18");
    expect(call_rtp_source_ok(offer, offer), "same address");
    expect(call_rtp_source_ok(offer, med), "sibling media");
    expect(!call_rtp_source_ok(offer, lan), "lan cannot retarget");
    expect(call_rtp_source_ok(lan, lan), "same address as the offer");

    expect(!call_inbound_listed(false, "+15551110000", "+15551110000"), "missing A_ fails closed");
    expect(call_inbound_listed(true, "+15551110000", "+1 555 111 0000"), "own list matches");
    expect(!call_inbound_listed(true, "", "+15551110000"), "empty own list rings nobody");
    expect(!call_inbound_listed(true, "+15551110000", "+15552220000"), "not on own list");

    expect(call_stir_accept("TN-Validation-Passed-A", false), "stir A");
    expect(call_stir_accept("TN-Validation-Passed-B", false), "stir B");
    expect(!call_stir_accept("TN-Validation-Passed-C", false), "stir C refused");
    expect(call_stir_accept("TN-Validation-Passed-C", true), "stir C allowed");
    expect(!call_stir_accept("TN-Validation-Failed-A", true), "stir failed");
    expect(!call_stir_accept("TN-Validation-Failed", true), "stir failed prefix");
    expect(!call_stir_accept("No-TN-Validation", false), "no attestation refused");
    expect(call_stir_accept("No-TN-Validation", true), "no attestation allowed");
    expect(!call_stir_accept("", false) && call_stir_accept(NULL, true), "missing follows the choice");
    expect(!call_stir_accept("something-else", true), "unknown stir refused");

    expect(call_voice_url_claimable("", "https://x.twil.io/voice"), "empty voice url");
    expect(call_voice_url_claimable("https://demo.twilio.com/welcome/voice/", "https://x.twil.io/voice"), "demo https");
    expect(call_voice_url_claimable("http://demo.twilio.com/docs/voice.xml", "https://x.twil.io/voice"), "demo http");
    expect(call_voice_url_claimable("https://x.twil.io/voice", "https://x.twil.io/voice"), "already ours");
    expect(!call_voice_url_claimable("https://handler.twilio.com/twiml/EH123", "https://x.twil.io/voice"),
           "other app left alone");
}

static void test_pin_choice(void)
{
    char err[160];
    static const int allow[] = APP_ASSIGNABLE_GPIOS;
    for (int i = 0; i < APP_NUM_ASSIGNABLE; i++) {
        expect(pin_choice_block(allow[i], err, sizeof(err)) == NULL, "assignable pin");
    }
    expect(pin_choice_block(0, err, sizeof(err)) && strstr(err, "strapping"), "gpio 0");
    expect(pin_choice_block(3, err, sizeof(err)) && strstr(err, "strapping"), "gpio 3");
    expect(pin_choice_block(45, err, sizeof(err)) && strstr(err, "strapping"), "gpio 45");
    expect(pin_choice_block(46, err, sizeof(err)) && strstr(err, "strapping"), "gpio 46");
    expect(pin_choice_block(19, err, sizeof(err)) && strstr(err, "USB"), "gpio 19");
    expect(pin_choice_block(20, err, sizeof(err)) && strstr(err, "USB"), "gpio 20");
    expect(pin_choice_block(26, err, sizeof(err)) && strstr(err, "flash"), "gpio 26");
    expect(pin_choice_block(32, err, sizeof(err)) && strstr(err, "flash"), "gpio 32");
    expect(pin_choice_block(33, err, sizeof(err)) && strstr(err, "PSRAM"), "gpio 33");
    expect(pin_choice_block(37, err, sizeof(err)) && strstr(err, "PSRAM"), "gpio 37");
    expect(pin_choice_block(43, err, sizeof(err)) && strstr(err, "serial"), "gpio 43");
    expect(pin_choice_block(44, err, sizeof(err)) && strstr(err, "serial"), "gpio 44");
    expect(pin_choice_block(48, err, sizeof(err)) && strstr(err, "status"), "gpio 48");
    expect(pin_choice_block(22, err, sizeof(err)) && strstr(err, "does not exist"), "gpio 22");
    expect(pin_choice_block(25, err, sizeof(err)) && strstr(err, "does not exist"), "gpio 25");
    expect(pin_choice_block(-1, err, sizeof(err)) && strstr(err, "does not exist"), "gpio -1");
    expect(pin_choice_block(99, err, sizeof(err)) && strstr(err, "does not exist"), "gpio 99");
}

static void test_hook(void)
{
    expect(hook_level_on_hook(0, false), "NO pressed is on hook");
    expect(!hook_level_on_hook(1, false), "NO released is off hook");
    expect(hook_level_on_hook(1, true), "NC pressed is on hook");
    expect(!hook_level_on_hook(0, true), "NC released is off hook");
}

/* The 10-button case uses every assignable pin: 10 buttons, 10 lights, the
 * hook switch, and the three I2S ringer pins. None of those jobs share a pin,
 * and every pin is one the board actually breaks out. */
static void test_preset(void)
{
    static const int allow[] = APP_ASSIGNABLE_GPIOS;
    static const int buttons[] = APP_PRESET_10_BUTTON_GPIOS;
    static const int lamps[] = APP_PRESET_10_LED_GPIOS;
    const int extra[] = {APP_PRESET_10_HOOK_GPIO, APP_PRESET_10_I2S_BCLK, APP_PRESET_10_I2S_WS, APP_PRESET_10_I2S_DOUT};
    expect((int)(sizeof(allow) / sizeof(allow[0])) == APP_NUM_ASSIGNABLE, "assignable count");
    expect((int)(sizeof(buttons) / sizeof(buttons[0])) == APP_PRESET_10_BUTTONS, "10 buttons");
    expect((int)(sizeof(lamps) / sizeof(lamps[0])) == APP_PRESET_10_BUTTONS, "10 lights");
    int all[32];
    int n = 0;
    for (int i = 0; i < APP_PRESET_10_BUTTONS; i++) {
        all[n++] = buttons[i];
        all[n++] = lamps[i];
    }
    for (int i = 0; i < 4; i++) {
        all[n++] = extra[i];
    }
    expect(n == APP_NUM_ASSIGNABLE, "preset uses the whole pin budget");
    for (int i = 0; i < n; i++) {
        int seen = 0;
        for (int j = 0; j < APP_NUM_ASSIGNABLE; j++) {
            seen += allow[j] == all[i];
        }
        if (seen != 1) {
            fprintf(stderr, "FAIL GPIO %d is not an assignable pin exactly once\n", all[i]);
            g_fail++;
        }
        for (int j = 0; j < i; j++) {
            if (all[j] == all[i]) {
                fprintf(stderr, "FAIL GPIO %d used twice in the 10-button preset\n", all[i]);
                g_fail++;
            }
        }
    }
    /* Hook and ringer are not eaten by a button or a light. */
    for (int e = 0; e < 4; e++) {
        for (int i = 0; i < APP_PRESET_10_BUTTONS; i++) {
            expect(buttons[i] != extra[e] && lamps[i] != extra[e], "hook/ringer pin free of buttons");
        }
    }
}

static void put16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)(v & 255);
    p[1] = (uint8_t)((v >> 8) & 255);
}

static void put32(uint8_t *p, unsigned v)
{
    put16(p, v);
    put16(p + 2, v >> 16);
}

static size_t make_wav(uint8_t *out, unsigned rate, int ch, int bits, const int16_t *samples, unsigned frames)
{
    const unsigned data_n = frames * (unsigned)ch * (unsigned)(bits / 8);
    memcpy(out, "RIFF", 4);
    put32(out + 4, 36 + data_n);
    memcpy(out + 8, "WAVEfmt ", 8);
    put32(out + 16, 16);
    put16(out + 20, 1);
    put16(out + 22, (unsigned)ch);
    put32(out + 24, rate);
    put32(out + 28, rate * (unsigned)ch * (unsigned)(bits / 8));
    put16(out + 32, (unsigned)ch * (unsigned)(bits / 8));
    put16(out + 34, (unsigned)bits);
    memcpy(out + 36, "data", 4);
    put32(out + 40, data_n);
    for (unsigned i = 0; i < frames * (unsigned)ch; i++) {
        if (bits == 16) {
            put16(out + 44 + i * 2, (unsigned)samples[i]);
        } else {
            out[44 + i] = (uint8_t)samples[i];
        }
    }
    return 44 + data_n;
}

typedef struct {
    const uint8_t *p;
    uint32_t n;
} mem_src_t;

static int mem_src_read_test(void *ctx, uint32_t offset, void *dst, uint32_t n)
{
    mem_src_t *m = ctx;
    if ((uint64_t)offset + n > m->n) {
        return -1;
    }
    memcpy(dst, m->p + offset, n);
    return (int)n;
}

static void test_policy(void)
{
    const char contacts[][20] = {"+15551110000", ""};
    const char extras[][20] = {"+15552220000"};
    expect(call_policy_out_ok(false, true, "+15551110000", contacts, 2, extras, 1, false, false), "kid calls a contact");
    expect(!call_policy_out_ok(false, true, "+15552220000", contacts, 2, extras, 1, false, false), "kid ignores any and extras");
    expect(!call_policy_out_ok(false, false, "555", contacts, 2, extras, 1, false, false), "kid rejects a bad number");
    expect(call_policy_out_ok(true, true, "+15559990000", contacts, 2, extras, 1, false, false), "grownup any");
    expect(!call_policy_out_ok(true, false, "+15559990000", contacts, 2, extras, 1, false, false), "grownup list rejects");
    expect(call_policy_out_ok(true, false, "+15552220000", contacts, 2, extras, 1, false, false), "grownup list allows an extra");
    expect(call_policy_out_ok(true, false, "+15551110000", contacts, 2, extras, 1, false, false), "grownup list allows a contact");
    expect(call_policy_out_ok(true, true, "+15559990000", contacts, 2, extras, 1, false, false), "full phone outgoing any");
    expect(call_policy_in_ok(true, true, "+15550000000", contacts, 2, extras, 1, false), "full phone incoming any");
    expect(!call_policy_out_ok(false, false, "911", contacts, 2, extras, 1, false, false), "911 off in kid");
    expect(call_policy_out_ok(false, false, "911", contacts, 2, extras, 1, true, false), "911 on in kid");
    expect(call_policy_out_ok(true, false, "911", contacts, 2, extras, 1, true, false), "911 on in advanced list");
    expect(call_approve_out_ok(3, true, false, "911", contacts, 2, extras, 1, true, false), "911 on in advanced prompt");
    expect(call_approve_out_ok(4, true, true, "911", contacts, 2, extras, 1, true, false), "911 on in full phone");
    expect(!call_approve_out_ok(4, true, true, "911", contacts, 2, extras, 1, false, false), "911 off in full phone");
    expect(!call_approve_needs_prompt(3, false, "911"), "911 never prompts");
    expect(call_approve_out_ok(4, true, true, "+15559990000", contacts, 2, extras, 1, false, false), "level 4 outgoing any");
    expect(call_policy_in_ok(false, true, "+15551110000", contacts, 2, extras, 1, false), "kid incoming contact");
    expect(!call_policy_in_ok(false, true, "+15552220000", contacts, 2, extras, 1, false), "kid incoming ignores extras");
    expect(call_policy_in_ok(true, true, "+15550000000", contacts, 2, extras, 1, false), "grownup incoming any");
    expect(call_policy_in_ok(true, true, "", contacts, 2, extras, 1, false), "grownup incoming any with no caller id");
    expect(!call_policy_in_ok(true, false, "+15550000000", contacts, 2, extras, 1, false), "grownup incoming list rejects");
    expect(call_policy_in_ok(true, false, "+1 555 222 0000", contacts, 2, extras, 1, false), "grownup incoming list extra");
    char code[4];
    call_policy_code(false, true, true, code);
    expect(strcmp(code, "k") == 0, "kid code");
    call_policy_code(true, true, true, code);
    expect(strcmp(code, "gaa") == 0, "grownup both any");
    call_policy_code(true, true, false, code);
    expect(strcmp(code, "gal") == 0, "grownup out any in list");
    call_policy_code(true, false, true, code);
    expect(strcmp(code, "gla") == 0, "grownup out list in any");
    call_policy_code(true, false, false, code);
    expect(strcmp(code, "gll") == 0, "grownup both lists");
    expect(!call_approve_needs_prompt(1, false, "+15559990000"), "kid never prompts");
    expect(!call_approve_needs_prompt(2, false, "+15559990000"), "page list never prompts");
    expect(!call_approve_needs_prompt(3, true, "+15559990000"), "listed number skips the prompt");
    expect(call_approve_needs_prompt(3, false, "+15559990000"), "level 3 prompts for a new number");
    expect(!call_approve_needs_prompt(3, false, "555"), "bad number is not prompted");
    expect(!call_approve_out_ok(2, true, false, "+15559990000", contacts, 2, extras, 1, false, false), "level 2 rejects unlisted");
    expect(call_approve_out_ok(2, true, true, "+15559990000", contacts, 2, extras, 1, false, false), "saved outgoing-any still calls");
    expect(call_approve_out_ok(3, true, false, "+15552220000", contacts, 2, extras, 1, false, false), "level 3 still calls a listed extra");
    expect(call_approve_out_ok(3, true, false, "+15559990000", contacts, 2, extras, 1, false, false), "level 3 allows the prompt path");
    expect(!call_approve_out_ok(3, true, false, "555", contacts, 2, extras, 1, false, false), "level 3 still rejects a bad number");
    expect(!call_approve_out_ok(1, false, false, "+15552220000", contacts, 2, extras, 1, false, false), "kid still rejects extras");
    expect(call_policy_in_ok(false, false, "+15551110000", contacts, 2, extras, 1, false), "kid inbound off still rings a contact");
    expect(!call_policy_in_ok(false, false, "+15552220000", contacts, 2, extras, 1, false), "kid both approved off blocks an extra inbound");
    expect(!call_policy_out_ok(false, false, "+15552220000", contacts, 2, extras, 1, false, false), "kid both approved off blocks an extra outbound");
    expect(call_policy_in_ok(false, false, "+15552220000", contacts, 2, extras, 1, true), "kid inbound approved rings an extra");
    expect(!call_policy_out_ok(false, false, "+15552220000", contacts, 2, extras, 1, false, false), "kid inbound approved does not allow the extra outbound");
    expect(!call_policy_in_ok(false, false, "+15552220000", contacts, 2, extras, 1, false), "kid outbound approved does not ring an extra");
    expect(call_policy_out_ok(false, false, "+15552220000", contacts, 2, extras, 1, false, true), "kid outbound approved calls an extra");
    expect(call_policy_in_ok(false, false, "+15552220000", contacts, 2, extras, 1, true), "kid both approved rings an extra");
    expect(call_policy_out_ok(false, false, "+15552220000", contacts, 2, extras, 1, false, true), "kid both approved calls an extra");
    expect(!call_policy_in_ok(false, false, "+15559990000", contacts, 2, extras, 1, true), "kid inbound approved still blocks an unlisted caller");
    expect(!call_policy_out_ok(false, false, "+15559990000", contacts, 2, extras, 1, false, true), "kid outbound approved still blocks an unlisted number");
    expect(call_policy_out_ok(false, false, "5552220000", contacts, 2, extras, 1, false, true), "kid outbound approved accepts a 10-digit extra");
    expect(call_policy_out_ok(true, false, "5552220000", contacts, 2, extras, 1, false, false), "advanced list accepts a 10-digit extra");
    expect(call_policy_out_ok(true, true, "4055551234", contacts, 2, extras, 1, false, false), "full phone accepts a 10-digit number");
    expect(call_policy_in_ok(true, false, "5552220000", contacts, 2, extras, 1, false), "advanced list matches a 10-digit extra");
    expect(!call_policy_twilio_extras(false, false, false), "kid with both checkboxes off leaves extras off Twilio");
    expect(call_policy_twilio_extras(false, true, false), "kid inbound approved publishes extras");
    expect(call_policy_twilio_extras(false, false, true), "kid outbound approved publishes extras");
    expect(call_policy_twilio_extras(false, true, true), "kid both approved publishes extras");
    expect(call_policy_twilio_extras(true, false, false), "grownup still publishes extras");
    char allowed[8][20];
    int n = call_allowed_collect(contacts, 2, extras, 1, allowed, 8);
    expect(n == 2, "allowed list keeps the speed dial and the extra");
    expect(strcmp(allowed[0], "+15551110000") == 0, "speed dial stays first");
    expect(strcmp(allowed[1], "+15552220000") == 0, "extra stays after the speed dial");
    n = call_allowed_collect(contacts, 2, extras, 0, allowed, 8);
    expect(n == 1 && strcmp(allowed[0], "+15551110000") == 0, "speed dial stays when extras are empty");
    const char kid_contacts[][20] = {"+15551110000", "+15553330000"};
    n = call_allowed_collect(kid_contacts, 2, extras, 1, allowed, 8);
    expect(n == 3, "kid speed dials stay listed with extras");
    expect(strcmp(allowed[0], "+15551110000") == 0 && strcmp(allowed[1], "+15553330000") == 0, "both kid speed dials retained");
}

static void test_ringtones(void)
{
    expect(ring_layout_ok(), "two OTA apps, NVS unmoved, four 1 MB sounds still fit");
    expect(RING_FILE_MAX >= 1024u * 1024u, "each sound can be at least 1 MB");
    expect(RING_WAV_MAX_SECONDS >= 30, "a WAV can be at least 30 seconds");
    expect(RING_APP0_OFFSET + RING_APP_SIZE <= RING_OLD_PART_OFFSET, "the USB-written app ends before the old ringtone bytes");
    expect(RING_PART_OFFSET == 0xB60000u && RING_PART_OFFSET + RING_PART_SIZE == RING_FLASH_END,
           "ringtones sit at the end of the 16 MB flash");
    expect(RING_OLD_PART_OFFSET >= RING_APP1_OFFSET && RING_OLD_PART_OFFSET < RING_APP1_OFFSET + RING_APP_SIZE,
           "app1 covers the old ringtone address, so first boot copies them");
    expect(ring_out_samples(800, 16000) == 800, "16 kHz length is unchanged");
    expect(ring_out_samples(44100, 44100) == 16000, "one second at 44.1 kHz is 16000 samples");
    expect(ring_builtin_count() == RING_TONE_COUNT && RING_TONE_COUNT == 7, "seven built-in tones");
    for (int i = 0; i < RING_TONE_COUNT; i++) {
        expect(ring_tone_name(i) && ring_tone_name(i)[0], "built-in has a name");
        for (int j = 0; j < i; j++) {
            expect(strcmp(ring_tone_name(i), ring_tone_name(j)) != 0, "built-in names differ");
        }
    }
    expect(ring_custom_id(0) == RING_TONE_CUSTOM, "first upload id");
    expect(ring_custom_index(RING_TONE_CUSTOM + 3) == 3, "last upload index");
    expect(ring_custom_index(RING_TONE_CLASSIC) < 0, "classic is not an upload");
    expect(!ring_tone_valid(RING_TONE_FOLLOW), "default is not itself a sound");

    /* Default follows the phone. An explicit classic does not. */
    expect(ring_resolve(RING_TONE_FOLLOW, RING_TONE_UK) == RING_TONE_UK, "default uses the phone ringtone");
    expect(ring_resolve(RING_TONE_CLASSIC, RING_TONE_UK) == RING_TONE_CLASSIC, "classic on a button is classic");
    expect(ring_resolve(RING_TONE_BOUNCE, RING_TONE_MARIMBA) == RING_TONE_BOUNCE, "button sound wins");
    expect(ring_resolve(RING_TONE_CUSTOM, RING_TONE_CLASSIC) == RING_TONE_CUSTOM, "upload on a button");
    expect(ring_resolve(RING_TONE_FOLLOW, RING_TONE_CUSTOM + 2) == RING_TONE_CUSTOM + 2, "default can be an upload");
    expect(ring_resolve(999, RING_TONE_SUNNY) == RING_TONE_SUNNY, "unknown button id uses the phone");
    expect(ring_resolve(RING_TONE_FOLLOW, 999) == RING_TONE_CLASSIC, "unknown phone id is classic");

    expect(ring_apply_volume(1000, RING_VOL_DEFAULT) == 1000, "default volume is the old level");
    expect(ring_apply_volume(1000, 0) == 0, "volume 0 is silent");
    expect(ring_apply_volume(1000, 48) == 2000, "volume scales");
    expect(ring_apply_volume(1000, 100) == 2000, "the slider stops at twice the old level");
    expect(ring_volume_steps(100, false) == RING_VOL_GAIN_CAP, "gain cap without low-power");
    expect(ring_volume_steps(80, true) == RING_VOL_LOW_CAP, "low-power ignores the top of the slider");
    expect(ring_volume_steps(8, true) == 8, "low-power still follows a quiet slider");
    expect(ring_apply_gain(32767, RING_VOL_LOW_CAP) > 20000, "unity still reaches a hot sample");
    expect(ring_limit_sample(1000, true) == 1000, "quiet samples pass the low-power limiter");
    expect(ring_limit_sample(32767, true) <= RING_LIMIT_CEIL_LP, "full scale stays under the low-power ceiling");
    expect(ring_limit_sample(32767, true) > 7000, "the limiter still makes a tone");
    expect(ring_limit_sample(-32767, true) >= -RING_LIMIT_CEIL_LP, "the limiter is symmetric");
    expect(ring_fade_in(1000, 0, 100) == 0, "fade starts at silence");
    expect(ring_fade_in(1000, 50, 100) == 500, "fade is halfway");
    expect(ring_fade_in(1000, 100, 100) == 1000, "fade is done");
    ring_hpf_t hpf;
    ring_hpf_reset(&hpf);
    expect(ring_hpf(&hpf, 0) == 0, "silence stays silence");
    int32_t dc = 0;
    for (int i = 0; i < RING_RATE / 2; i++) {
        dc = ring_hpf(&hpf, 8000);
    }
    expect(dc > -400 && dc < 400, "the high-pass removes a DC offset");

    ring_gen_t g;
    ring_gen_begin(&g, RING_TONE_CLASSIC);
    int nonzero = 0, off = 0;
    for (int i = 0; i < 400; i++) {
        const int16_t s = ring_gen_sample(&g);
        if (i >= 100 && i < 164 && s != 0) {
            nonzero++;
        }
    }
    expect(nonzero > 0, "classic rings during the on burst");
    ring_gen_begin(&g, RING_TONE_CLASSIC);
    for (int i = 0; i < RING_RATE * 2 + 200; i++) {
        const int16_t s = ring_gen_sample(&g);
        if (i >= RING_RATE * 2 + 100) {
            off += s != 0;
        }
    }
    expect(off == 0, "classic is silent in the 4 s gap");

    ring_gen_begin(&g, RING_TONE_UK);
    int gap = 0, burst = 0, tail = 0;
    for (int i = 0; i < RING_RATE * 2; i++) {
        const int16_t s = ring_gen_sample(&g);
        if (i >= 6500 && i < 6600) {
            gap += s != 0;
        }
        if (i >= 9700 && i < 9800) {
            burst += s != 0;
        }
        if (i >= 16100 && i < 16200) {
            tail += s != 0;
        }
    }
    expect(gap == 0 && burst > 0 && tail == 0, "UK double ring cadence");

    ring_gen_begin(&g, RING_TONE_BEEPS);
    int beep = 0, beep_gap = 0;
    for (int i = 0; i < 2000; i++) {
        const int16_t s = ring_gen_sample(&g);
        if (i == 100) {
            beep = s != 0;
        }
        if (i == 1400) {
            beep_gap = s == 0;
        }
    }
    expect(beep && beep_gap, "soft beeps are bursts, not a held tone");

    int16_t a[256], b[256];
    ring_gen_begin(&g, RING_TONE_BOUNCE);
    for (int i = 0; i < 256; i++) {
        a[i] = ring_gen_sample(&g);
    }
    ring_gen_begin(&g, RING_TONE_SUNNY);
    for (int i = 0; i < 256; i++) {
        b[i] = ring_gen_sample(&g);
    }
    expect(memcmp(a, b, sizeof(a)) != 0, "jingles are not copies of each other");
    int heard = 0;
    for (int i = 0; i < 256; i++) {
        heard += a[i] != 0;
    }
    expect(heard > 0, "a jingle is audible");

    int16_t samples[800];
    for (int i = 0; i < 800; i++) {
        samples[i] = 1000;
    }
    uint8_t wav[44 + 800 * 2];
    const size_t n = make_wav(wav, 16000, 1, 16, samples, 800);
    int16_t out[800];
    uint32_t got = 0;
    bool trunc = true;
    char err[80];
    expect(ring_decode(wav, n, out, 800, NULL, 0, &got, &trunc, err, sizeof(err)), "wav decodes");
    expect(got == 800 && !trunc && out[400] == 1000, "16 kHz WAV is kept");

    expect(ring_decode(wav, n, out, 50, NULL, 0, &got, &trunc, err, sizeof(err)) && trunc && got == 50, "long audio is cut");
    expect(!ring_decode((const uint8_t *)"hello", 5, out, 50, NULL, 0, &got, &trunc, err, sizeof(err)), "rejects other files");

    uint8_t id3[64];
    memset(id3, 0, sizeof(id3));
    memcpy(id3, "ID3", 3);
    int16_t scratch[64];
    expect(!ring_decode(id3, sizeof(id3), out, 50, scratch, 64, &got, &trunc, err, sizeof(err)), "a broken MP3 is refused");

    uint32_t src_n = 0, rate = 0;
    expect(ring_mp3_probe(k_mp3, k_mp3_len, &src_n, &rate, err, sizeof(err)), "a real MP3 probes");
    expect(rate == 44100 && src_n > 44100 / 8 && src_n < 44100, "the MP3 is a short 44.1 kHz clip");
    const uint32_t out_n = ring_out_samples(src_n, rate);
    expect(out_n > RING_RATE / 8 && out_n < RING_RATE, "decoded length is under a second");

    ring_mp3_play_t *play = ring_mp3_play_new();
    mem_src_t mem = {k_mp3, k_mp3_len};
    expect(play && ring_mp3_play_start(play, mem_src_read_test, &mem, k_mp3_len, src_n, rate), "playback starts");
    int16_t *decoded = calloc(out_n + 200, sizeof(int16_t));
    expect(decoded && ring_mp3_play_pull(play, decoded, out_n + 200), "playback loops past the end");
    int energy = 0;
    if (decoded && out_n > 400) {
        for (uint32_t i = 800; i < 1000 && i < out_n; i++) {
            energy += decoded[i] != 0;
        }
    }
    expect(energy > 50, "the MP3 is audible after the encoder gap");
    ring_mp3_play_t *again = ring_mp3_play_new();
    mem_src_t mem2 = {k_mp3, k_mp3_len};
    int16_t head[200];
    expect(again && ring_mp3_play_start(again, mem_src_read_test, &mem2, k_mp3_len, src_n, rate) &&
               ring_mp3_play_pull(again, head, 200),
           "a second pass starts cleanly");
    expect(decoded && memcmp(decoded + out_n, head, 200 * sizeof(int16_t)) == 0, "the loop restarts from the beginning");
    ring_mp3_play_free(play);
    ring_mp3_play_free(again);
    free(decoded);

    uint8_t *wrapped = calloc(1, 16u + k_mp3_len);
    expect(wrapped != NULL, "id3 buffer");
    if (wrapped) {
        memcpy(wrapped, "ID3", 3);
        wrapped[3] = 3;
        wrapped[9] = 6; /* 6 bytes of padding, then the file */
        memcpy(wrapped + 16, k_mp3, k_mp3_len);
    }
    uint32_t src2 = 0, rate2 = 0;
    expect(wrapped && ring_mp3_probe(wrapped, 16u + k_mp3_len, &src2, &rate2, err, sizeof(err)) && src2 == src_n && rate2 == rate,
           "an ID3 tag is skipped");
    free(wrapped);
    expect(!ring_mp3_probe((const uint8_t *)"not-audio", 9, &src2, &rate2, err, sizeof(err)), "random bytes are not an MP3");
}

static uint32_t mean_abs_ulaw(const uint8_t *ulaw, size_t n)
{
    uint32_t sum = 0;
    for (size_t i = 0; i < n; i++) {
        int16_t pcm = g711_ulaw_decode(ulaw[i]);
        sum += (uint32_t)(pcm < 0 ? -pcm : pcm);
    }
    return n ? sum / (uint32_t)n : 0;
}

static void test_rtp_recovery(void)
{
    rtp_prime_t prime;
    rtp_prime_reset(&prime);
    expect(prime.prime == 3, "clean call primes at 3 frames");
    rtp_prime_on_underrun(&prime);
    expect(prime.prime == 4, "first underrun raises the prime target by one");
    rtp_prime_on_underrun(&prime);
    rtp_prime_on_underrun(&prime);
    rtp_prime_on_underrun(&prime);
    expect(prime.prime == APP_JB_PRIME_MAX_FRAMES, "prime target stops at the max");
    for (int i = 0; i < APP_JB_PRIME_DECAY_FRAMES - 1; i++) {
        rtp_prime_on_good_frame(&prime);
    }
    expect(prime.prime == APP_JB_PRIME_MAX_FRAMES, "prime stays up through a short clean stretch");
    rtp_prime_on_good_frame(&prime);
    expect(prime.prime == APP_JB_PRIME_MAX_FRAMES - 1, "prime decays one frame after a clean stretch");
    rtp_prime_reset(&prime);
    expect(prime.prime == 3, "a new call resets the prime target");

    uint8_t loud[RTP_PLC_FRAME];
    uint8_t quiet[RTP_PLC_FRAME];
    int16_t pcm[RTP_PLC_FRAME];
    for (int i = 0; i < RTP_PLC_FRAME; i++) {
        pcm[i] = (i & 1) ? 8000 : -8000;
    }
    g711_ulaw_encode_buf(pcm, loud, RTP_PLC_FRAME);
    memset(quiet, 0xff, sizeof(quiet));
    expect(!rtp_frame_quiet(loud, RTP_PLC_FRAME), "speech-level frame is not quiet");
    expect(rtp_frame_quiet(quiet, RTP_PLC_FRAME), "silence frame is quiet");

    rtp_plc_t plc;
    rtp_plc_reset(&plc);
    expect(!rtp_plc_begin_conceal(&plc), "no concealment before a good frame");
    rtp_plc_note_good(&plc, loud);
    expect(rtp_plc_begin_conceal(&plc), "first missing frame is concealed");
    uint8_t faded1[RTP_PLC_FRAME];
    rtp_plc_fade(plc.last, 0, 0, faded1, RTP_PLC_FRAME);
    expect(rtp_plc_begin_conceal(&plc), "second missing frame is concealed");
    uint8_t faded2[RTP_PLC_FRAME];
    rtp_plc_fade(plc.last, 1, 0, faded2, RTP_PLC_FRAME);
    expect(!rtp_plc_begin_conceal(&plc), "concealment stops after two frames");
    uint32_t loud_e = mean_abs_ulaw(loud, RTP_PLC_FRAME);
    uint32_t e1 = mean_abs_ulaw(faded1, RTP_PLC_FRAME);
    uint32_t e2 = mean_abs_ulaw(faded2, RTP_PLC_FRAME);
    expect(e1 < loud_e && e1 > 0, "first concealed frame is a faded repeat");
    expect(e2 < e1, "second concealed frame fades further");
    rtp_plc_note_good(&plc, loud);
    expect(rtp_plc_begin_conceal(&plc), "a good frame restarts the conceal cap");

    rtp_catchup_t catchup;
    rtp_catchup_reset(&catchup);
    expect(!rtp_catchup_should_skip(&catchup, 4, 3, true), "near the prime target, even a pause is kept");
    expect(!rtp_catchup_should_skip(&catchup, 12, 3, false), "a loud frame is kept while waiting for a pause");
    expect(rtp_catchup_should_skip(&catchup, 12, 3, true), "a quiet frame is skipped to drain latency");
    rtp_catchup_reset(&catchup);
    bool forced = false;
    for (int i = 0; i < APP_JB_CATCHUP_WAIT; i++) {
        forced = rtp_catchup_should_skip(&catchup, 12, 3, false);
    }
    expect(forced, "continuous speech still drops a frame so latency drains");
}

static void feed_digits(md_state_t *s, const char *digits, int64_t *now, char *num, size_t num_len, md_action_t *last)
{
    *last = MD_ACT_NONE;
    for (const char *p = digits; *p; p++) {
        int slot = *p == '0' ? 9 : *p - '1';
        char digit = 0;
        *now += 200;
        *last = md_on_press(s, slot, *now, &digit, num, num_len);
        md_on_release(s, slot);
        if (*last == MD_ACT_PLACE) {
            return;
        }
    }
}

static void test_manual_dial(void)
{
    expect(md_digit_for_slot(0) == '1', "slot 0 is digit 1");
    expect(md_digit_for_slot(8) == '9', "slot 8 is digit 9");
    expect(md_digit_for_slot(9) == '0', "slot 9 is digit 0");
    expect(md_digit_for_slot(10) == 0, "slot 10 has no digit");

    char num[20];
    bool complete = false;
    expect(md_normalize("911", num, sizeof(num), &complete) && complete && strcmp(num, "911") == 0, "911 completes");
    expect(md_normalize("4055551234", num, sizeof(num), &complete) && complete && strcmp(num, "+14055551234") == 0,
           "10-digit US completes");
    expect(md_normalize("14055551234", num, sizeof(num), &complete) && complete && strcmp(num, "+14055551234") == 0,
           "1 plus 10 digits completes");
    expect(!md_normalize("405555", num, sizeof(num), &complete), "short number waits");
    expect(!md_normalize("1555123456", num, sizeof(num), &complete), "10 digits starting with 1 waits");

    md_cfg_t cfg;
    md_cfg_defaults(&cfg);
    expect(cfg.trigger == MD_TRIG_OFF && cfg.slot == MD_DEFAULT_SLOT, "default trigger off, slot 10");
    expect(md_cfg_valid(&cfg, 10), "off is valid");
    cfg.trigger = MD_TRIG_BUTTON;
    cfg.slot = 9;
    expect(md_cfg_valid(&cfg, 10), "button 10 trigger valid");
    expect(!md_cfg_valid(&cfg, 4), "button 10 trigger needs 10 buttons");
    cfg.trigger = 9;
    expect(!md_cfg_valid(&cfg, 10), "unknown trigger refused");

    md_state_t s;
    md_cfg_defaults(&cfg);
    cfg.trigger = MD_TRIG_BUTTON;
    cfg.slot = 9;
    md_reset(&s, &cfg);
    expect(!md_active(&s), "starts idle");

    /* Dedicated button: firmware enters, then digits. */
    md_enter(&s, 1000, 9);
    expect(md_active(&s), "entered");
    char digit = 0;
    expect(md_on_press(&s, 9, 1100, &digit, num, sizeof(num)) == MD_ACT_NONE, "entering press is not a digit");
    md_on_release(&s, 9);
    int64_t now = 1200;
    md_action_t last = MD_ACT_NONE;
    feed_digits(&s, "4055551234", &now, num, sizeof(num), &last);
    expect(last == MD_ACT_PLACE && strcmp(num, "+14055551234") == 0, "typed 10-digit places");
    expect(!md_active(&s), "place leaves dial mode");

    md_reset(&s, &cfg);
    md_enter(&s, 0, -1);
    now = 0;
    feed_digits(&s, "911", &now, num, sizeof(num), &last);
    expect(last == MD_ACT_PLACE && strcmp(num, "911") == 0, "typed 911 places");

    md_reset(&s, &cfg);
    md_enter(&s, 0, -1);
    now = 0;
    feed_digits(&s, "14055551234", &now, num, sizeof(num), &last);
    expect(last == MD_ACT_PLACE && strcmp(num, "+14055551234") == 0, "typed 1+10 places");

    /* Inter-digit timeout with a too-short number. */
    md_reset(&s, &cfg);
    md_enter(&s, 0, -1);
    now = 0;
    feed_digits(&s, "40555", &now, num, sizeof(num), &last);
    expect(last == MD_ACT_DIGIT && md_active(&s), "short number still collecting");
    expect(md_tick(&s, now + MD_INTERDIGIT_MS - 1, num, sizeof(num)) == MD_ACT_NONE, "timeout not yet");
    expect(md_tick(&s, now + MD_INTERDIGIT_MS, num, sizeof(num)) == MD_ACT_BAD, "timeout rejects a short number");
    expect(!md_active(&s), "bad timeout leaves dial mode");

    /* Hang-up cancels. */
    md_reset(&s, &cfg);
    md_enter(&s, 0, -1);
    expect(md_on_hook(&s, true, false, false, 50) == MD_ACT_CANCEL, "hang-up cancels dial mode");
    expect(!md_active(&s), "cancelled");

    /* Idle timeout with no digits. */
    md_reset(&s, &cfg);
    md_enter(&s, 100, -1);
    expect(md_tick(&s, 100 + MD_IDLE_MS, num, sizeof(num)) == MD_ACT_CANCEL, "idle timeout cancels");

    /* Long-press trigger. */
    md_cfg_defaults(&cfg);
    cfg.trigger = MD_TRIG_HOLD;
    cfg.slot = 0;
    md_reset(&s, &cfg);
    expect(md_on_hold(&s, 0, MD_HOLD_MS - 1, 10) == MD_ACT_NONE, "short hold does not enter");
    expect(md_on_hold(&s, 1, MD_HOLD_MS, 10) == MD_ACT_NONE, "other button hold does not enter");
    expect(md_on_hold(&s, 0, MD_HOLD_MS, 10) == MD_ACT_ENTER && md_active(&s), "long press enters");
    expect(md_on_press(&s, 0, 20, &digit, num, sizeof(num)) == MD_ACT_NONE, "hold that entered is swallowed");
    md_on_release(&s, 0);
    expect(md_on_press(&s, 0, 40, &digit, num, sizeof(num)) == MD_ACT_DIGIT && digit == '1', "after release, slot 0 is digit 1");

    /* Hook flash and hold-while-lift. Debounce in firmware is 30 ms; a flash
     * is an on-hook of MD_FLASH_MIN_MS..MD_FLASH_MAX_MS while idle. */
    md_cfg_defaults(&cfg);
    cfg.trigger = MD_TRIG_HOOK;
    md_reset(&s, &cfg);
    expect(md_on_hook(&s, true, false, false, 1000) == MD_ACT_NONE, "flash starts on hook down");
    expect(md_on_hook(&s, false, false, false, 1000 + 40) == MD_ACT_NONE, "too-short flash ignored");
    expect(!md_active(&s), "too-short flash stays idle");
    expect(md_on_hook(&s, true, false, false, 2000) == MD_ACT_NONE, "second flash down");
    expect(md_on_hook(&s, false, false, false, 2000 + 300) == MD_ACT_ENTER && md_active(&s), "hook flash enters");
    md_cancel(&s);
    expect(md_on_hook(&s, true, false, false, 3000) == MD_ACT_NONE, "long hang-up down");
    expect(md_on_hook(&s, false, false, false, 3000 + MD_FLASH_MAX_MS + 50) == MD_ACT_NONE, "too-long flash ignored");
    expect(md_on_hook(&s, false, true, false, 4000) == MD_ACT_ENTER && md_active(&s), "hold while lifting enters");
    md_cancel(&s);
    expect(md_on_hook(&s, true, false, true, 5000) == MD_ACT_NONE, "flash ignored during a call");
    expect(md_on_hook(&s, false, false, true, 5300) == MD_ACT_NONE, "lift during a call does not enter");

    /* Off keeps every trigger inert. */
    md_cfg_defaults(&cfg);
    md_reset(&s, &cfg);
    expect(md_on_hold(&s, 9, MD_HOLD_MS, 10) == MD_ACT_NONE, "off ignores long press");
    expect(md_on_hook(&s, true, false, false, 10) == MD_ACT_NONE, "off ignores hook down");
    expect(md_on_hook(&s, false, true, false, 400) == MD_ACT_NONE && !md_active(&s), "off ignores hold-lift");

    /* Allowlist: a typed extra is allowed only when Kid outbound approved is on. */
    char contacts[2][20] = {"+15551110000", "+15553330000"};
    char extras[1][20] = {"+14055551234"};
    expect(md_normalize("4055551234", num, sizeof(num), &complete), "normalize extra");
    expect(!call_policy_out_ok(false, false, num, contacts, 2, extras, 1, false, false),
           "kid manual dial blocks extra when outbound approved is off");
    expect(call_policy_out_ok(false, false, num, contacts, 2, extras, 1, false, true),
           "kid manual dial allows extra when outbound approved is on");
    expect(call_policy_out_ok(false, false, "+15551110000", contacts, 2, extras, 1, false, false),
           "kid manual dial still allows a button number");
    expect(!call_policy_out_ok(false, false, "+15559990000", contacts, 2, extras, 1, false, true),
           "kid manual dial still blocks an unlisted number");
    expect(!call_policy_out_ok(false, false, "911", contacts, 2, extras, 1, false, true), "typed 911 blocked when 911 is off");
    expect(call_policy_out_ok(false, false, "911", contacts, 2, extras, 1, true, false), "typed 911 allowed when 911 is on");
}

int main(void)
{
    expect(APP_JB_PRIME_FRAMES == 3, "playout still primes at 60 ms");
    expect(APP_JB_MAX_FRAMES >= 15, "jitter buffer holds a 300 ms burst");
    expect(APP_JB_PRIME_FRAMES <= APP_JB_MAX_FRAMES, "prime fits in the jitter buffer");
    test_rtp_recovery();
    test_targets();
    test_match();
    test_merge();
    test_identity();
    test_hook();
    test_policy();
    test_manual_dial();
    test_preset();
    test_pin_choice();
    expect(strcmp(boot_exc_name(28), "load prohibited") == 0, "exc 28");
    expect(strcmp(boot_exc_name(0), "illegal instruction") == 0, "exc 0");
    char detail[64] = "pc";
    int used = boot_fmt_exc(detail, sizeof(detail), 2, 0);
    expect(used == 2 && strcmp(detail, "pc") == 0, "exc 0 is omitted");
    used = boot_fmt_exc(detail, sizeof(detail), 2, 29);
    expect(strstr(detail, "exc 29") && strstr(detail, "store prohibited"), "exc appended");
    strcpy(detail, "pc");
    used = boot_fmt_exc(detail, sizeof(detail), 2, 1070294832u);
    expect(used == 2 && strcmp(detail, "pc") == 0, "watchdog stack word is not an exception cause");
    expect(prompt_lang_from_code("en") == PROMPT_LANG_EN, "English language code");
    expect(prompt_lang_from_code("ca") == PROMPT_LANG_EN, "saved Catalan loads as English");
    expect(prompt_lang_from_code("es") == PROMPT_LANG_EN, "saved Spanish loads as English");
    expect(prompt_lang_from_code("fr") == PROMPT_LANG_COUNT, "unknown language is rejected");
    expect(prompt_lang_from_code(NULL) == PROMPT_LANG_COUNT, "missing language is rejected");
    expect(strcmp(prompt_lang_code(PROMPT_LANG_CA), "en") == 0, "retired language is reported as English");
    test_ringtones();
    expect(fw_version_cmp("0.9.24", "0.9.23") > 0, "0.9.24 newer than 0.9.23");
    expect(fw_version_cmp("0.9.10", "0.9.9") > 0, "0.9.10 newer than 0.9.9");
    expect(fw_version_cmp("0.9.24", "0.9.24") == 0, "same version");
    expect(fw_version_cmp("0.9.23", "0.9.24") < 0, "older version");
    expect(fw_version_cmp("1.0.0", "0.9.99") > 0, "major wins");
    int maj = 0, min = 0, pat = 0;
    expect(fw_version_parse("0.9.24", &maj, &min, &pat) && maj == 0 && min == 9 && pat == 24, "parse 0.9.24");
    expect(!fw_version_parse("0.9", &maj, &min, &pat), "reject short version");
    expect(!fw_version_parse("0.9.24-dirty", &maj, &min, &pat), "reject suffix");
    if (g_fail) {
        fprintf(stderr, "%d failed\n", g_fail);
        return 1;
    }
    printf("ok\n");
    return 0;
}
