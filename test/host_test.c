/* Host checks for the pieces that do not need the phone.
 *   gcc -std=c11 -Wall -Wextra -I src -o /tmp/kidphone_host_test \
 *       test/host_test.c src/call_allow.c && /tmp/kidphone_host_test
 */
#include <stdio.h>
#include <string.h>

#include "app_config.h"
#include "call_allow.h"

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
    expect(call_target_parse("5551234567", out, sizeof(out)) == CALL_TARGET_BAD, "national refused");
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
    expect(call_target_is_self("kidphone-aabbcc", "kidphone-AABBCC"), "self");
    expect(!call_target_is_self("kidphone-aabbcc", "kidphone-ddeeff"), "not self");
    expect(!call_target_is_self("+15551230000", "kidphone-aabbcc"), "number is not self");
}

static void test_match(void)
{
    char nums[4][20] = {"", "+15551110000", "kidphone-abc123", "+442079460958"};
    expect(call_allow_match("+1 555 111 0000", nums, 4) == 1, "match number");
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
    expect(call_allow_merge("+15551110000,+15552220000", "+15551110000,+15552220000", "+15551110000", out, sizeof(out)),
           "merge ok");
    expect(strcmp(out, "+15551110000") == 0, "dropped our old number");
    expect(call_allow_merge("+15551110000,kidphone-ddeeff", "", "kidphone-aabbcc", out, sizeof(out)), "merge add");
    expect(strcmp(out, "+15551110000,kidphone-ddeeff,kidphone-aabbcc") == 0, "union keeps the other phone");
    /* A number both phones had stays when we drop it from our old list but
     * the other phone's copy is not in `drop` — here the shared value still
     * has it only because we didn't list it in drop. If it was only ours, it
     * goes. If the other phone also published it, it remains in shared and
     * is not in drop, so it stays. */
    expect(call_allow_merge("+15551110000,+15553330000", "+15551110000", "", out, sizeof(out)), "drop one");
    expect(strcmp(out, "+15553330000") == 0, "other phone's number stays");
    expect(call_allow_merge("", "", "", out, sizeof(out)) && out[0] == '\0', "empty merge");
    expect(!call_allow_merge("+15551110000,+15552220000", "", "", out, 8), "too small");
    expect(out[0] == '\0', "too small clears");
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

int main(void)
{
    test_targets();
    test_match();
    test_merge();
    test_hook();
    test_preset();
    if (g_fail) {
        fprintf(stderr, "%d failed\n", g_fail);
        return 1;
    }
    printf("ok\n");
    return 0;
}
