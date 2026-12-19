/* Level 3: ask before calling a number that is not already approved. */
#pragma once

#include <stdbool.h>

/* Start the prompt for this canonical number. False if a call or prompt is
 * already up, or the clip cannot start. */
bool approve_call_begin(const char *number);

/* 1 adds the number, then calls. 2 calls without adding. Other digits ignored. */
void approve_call_digit(char digit);

/* Hang-up during the prompt: no add and no call. */
void approve_call_cancel(void);

/* Finish the prompt, apply the 5 second wait, and place the call. */
void approve_call_poll(void);

bool approve_call_pending(void);
bool approve_call_busy(void);
const char *approve_call_number(void);
