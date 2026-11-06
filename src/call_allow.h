/*
 * Who a button may call, and who may call this phone.
 *
 * A contact is either an E.164 number ("+15551234567") or another kid phone
 * on the same Twilio account ("kidphone-" plus 6 hex digits, the SIP user
 * provisioning creates from the WiFi MAC). The same strings are the inbound
 * allowlist: a caller who does not match a contact is declined.
 *
 * No ESP-IDF types, so the host test (test/host_test.c) can compile this.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    CALL_TARGET_NONE = 0, /* empty */
    CALL_TARGET_PSTN,     /* E.164, stored as '+' and 8..15 digits */
    CALL_TARGET_PEER,     /* kidphone- plus 6 lowercase hex digits */
    CALL_TARGET_BAD,      /* something was typed, and it is neither */
} call_target_kind_t;

/* Canonical form into out. NONE if in is empty or only spaces, BAD if it is
 * neither a phone number nor a kid-phone name, otherwise PSTN or PEER. */
call_target_kind_t call_target_parse(const char *in, char *out, size_t out_len);

/* True when both are the same kid-phone name (this phone dialling itself). */
bool call_target_is_self(const char *target, const char *sip_user);

/* First contact slot whose number is the same caller, or -1. numbers[i] is
 * a stored contact (empty string = unused slot). caller is a raw SIP user,
 * an X-Kidphone-From value, or a header that contains a sip: URI. */
int call_allow_match(const char *caller, const char (*numbers)[20], int nslots);

/* Pick the caller identity out of the inbound INVITE. x_from is the
 * X-Kidphone-From header (a phone-to-phone call), pai is P-Asserted-Identity,
 * from_hdr is From. The first one that parses wins. Returns false if none do. */
bool call_allow_caller(const char *x_from, const char *pai, const char *from_hdr, char *out, size_t out_len);

/* Merge this phone's allowlist into the shared Twilio ALLOWED variable.
 * shared is the value already in Twilio, drop is the list this phone last
 * published (removed from shared when it is not in keep), keep is the list
 * this phone wants now. Tokens are comma-separated. Returns false if the
 * result does not fit in out (out is then empty). */
bool call_allow_merge(const char *shared, const char *drop, const char *keep, char *out, size_t out_len);

/* On-hook when the switch is pressed by the resting handset.
 * nc == false: COM and NO, so pressed pulls the pin to ground (level 0).
 * nc == true:  COM and NC, so pressed opens that path (level 1, pull-up). */
bool hook_level_on_hook(int level, bool nc);
