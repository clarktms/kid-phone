#pragma once

#include <stdbool.h>
#include <stddef.h>

/* Settings as JSON. Passwords (Wi-Fi, SIP, the numbers-key secret, mail)
 * are included only when with_passwords is set. Uploaded ringtone audio is
 * never included. The Twilio Auth Token is not stored, so it is never
 * included. Caller frees the string and should wipe it. */
char *settings_backup_json(bool with_passwords);

/* Replace the saved settings from a backup. A missing password keeps the
 * one already on the phone when the account it belongs to did not change.
 * err receives a sentence for the setup page. */
bool settings_backup_apply(const char *json, size_t len, char *err, size_t err_len);
