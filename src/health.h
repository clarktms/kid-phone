#pragma once

/* Boot record, task watchdog, and the long-offline restart.
 *
 * The button task and the SIP task subscribe and feed a 30 s task watchdog.
 * A wedge in either one restarts the phone, including during a call: a hung
 * loop is not a healthy call. DNS and the normal loops return well inside
 * that window. A phone with Wi-Fi saved that stays disconnected for
 * APP_OFFLINE_REBOOT_MS restarts only while no call is up.
 *
 * An OTA image stays pending until Wi-Fi has come up on this boot. A restart
 * before that rolls back to the previous firmware.
 */

void health_init(void);

/* Subscribe the calling task to the task watchdog. */
void health_subscribe(void);

/* Call from the button task and the SIP task on every trip around the loop,
 * after health_subscribe. */
void health_feed(void);

/* Mark this firmware good once Wi-Fi is up, and restart if the phone has
 * been offline too long. Called about once a second. */
void health_poll(void);

/* Remember why, then restart. why is a short token: "ota", "offline",
 * "factory". */
void health_restart(const char *why) __attribute__((noreturn));

/* Parent-facing sentence for the setup page, and a short code. */
const char *health_boot_text(void);
const char *health_boot_code(void);
