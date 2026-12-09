/*
 * Button and light test, driven by the setup page at /hwtest.
 *
 * While the page is polling, button presses and the hook are counted and
 * do not place, answer, or hang up a call. The contact-light task draws
 * the test pattern instead of the normal "who can be called" lights.
 * A few seconds after the page stops polling (or as soon as it says it
 * left), the lights and the buttons go back to normal.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "config_store.h"

/* True while a browser still has the test page open. */
bool hwtest_active(void);

/* The page is still there. Starts a session (counters back to 0) when the
 * previous one has already ended. */
void hwtest_touch(void);

/* The page closed. Lights return to normal on the next pass of the light task. */
void hwtest_leave(void);

/* Button task: a debounced press (the down edge) while the test is active. */
void hwtest_note_press(int idx);

/* Button task: the hook changed while the test is active. */
void hwtest_note_hook_edge(void);

uint32_t hwtest_press_count(int idx);
uint32_t hwtest_hook_count(void);

/* index is a button slot. index < 0 with hwtest_set_all turns every light
 * on or off. Any of these turns the chase off and keeps the session alive. */
void hwtest_set_lamp(int index, bool on);
void hwtest_set_all(bool on);
void hwtest_set_chase(bool on);

bool hwtest_chase_on(void);

/* What the light task should show for this slot right now. */
bool hwtest_lamp_is_on(int index, const cfg_pins_t *pins, int64_t ms);

/* Light task: if a test is active, drive every lamp and return true.
 * Otherwise return false and leave the GPIOs alone. */
bool hwtest_drive_lamps(const cfg_pins_t *pins, int64_t ms);
