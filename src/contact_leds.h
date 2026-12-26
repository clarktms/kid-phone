/*
 * One LED per contact, on the pin picked on the setup page (pins.h;
 * pins_write_lamp picks active-high or active-low). A contact may have none:
 *   on        contact i can be called now (schedule off, inside a window, or
 *             the clock is not synced yet)
 *   off       no number in that slot, outside the contact's available hours,
 *             or bedtime (home time zone, see schedule.h)
 *   blinking  this contact is being called (calling, ringing, talking), or
 *             a secret message for this button is going (secret.h)
 * A dedicated secret button's light is on whenever a press would record a
 * secret instead (secret_slot_ready).
 * Manual dial mode: every light stays on so the buttons read as a keypad.
 */
#pragma once

void contact_leds_start(void);

/* All the contact lights blink together, then go back to the call pattern.
 * 2 = speaker on, 1 = handset. */
void contact_leds_confirm(int blinks);
