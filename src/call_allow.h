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
    CALL_TARGET_EMERGENCY, /* 911, stored as "911" */
    CALL_TARGET_BAD,      /* something was typed, and it is neither */
} call_target_kind_t;

/* Canonical form into out. NONE if in is empty or only spaces, BAD if it is
 * neither a phone number, a kid-phone name, nor 911, otherwise PSTN, PEER,
 * or EMERGENCY. A 10-digit US number, or 11 digits starting with 1, is
 * stored as +1 and the 10 digits. Spaces, dashes, dots, and parentheses
 * are ignored. */
call_target_kind_t call_target_parse(const char *in, char *out, size_t out_len);

/* True when target parses as 911. */
bool call_is_911(const char *target);

/* True when both are the same kid-phone name (this phone dialling itself). */
bool call_target_is_self(const char *target, const char *sip_user);

/* First contact slot whose number is the same caller, or -1. numbers[i] is
 * a stored contact (empty string = unused slot). caller is a raw SIP user,
 * an X-Kidphone-From value, or a header that contains a sip: URI. */
int call_allow_match(const char *caller, const char (*numbers)[20], int nslots);

/* Pick the caller identity out of the inbound INVITE. x_from is the
 * X-Kidphone-From header (a phone-to-phone call), pai is P-Asserted-Identity,
 * from_hdr is From. The first one that parses wins. Returns false if none do.
 * A SIP URI is taken only from an angle-bracket URI, or from the whole value
 * when that value itself is a sip: URI. A display name is not searched. */
bool call_allow_caller(const char *x_from, const char *pai, const char *from_hdr, char *out, size_t out_len);

/* User part of a SIP URI. If header contains '<', only the URI inside the
 * first angle brackets counts, and only when that URI is sip: or sips:.
 * Otherwise the whole value must itself start with sip: or sips:. A sip:
 * buried in a display name is ignored. Writes the raw user (with a leading
 * %2B decoded to '+') and returns false when there is no such user. */
bool call_sip_uri_user(const char *header, char *out, size_t out_len);

/* Outbound INVITE client timers (retransmit, Timer B). An inbound dialog is
 * never eligible, including one whose start time was zeroed with the rest
 * of the call. final_code is 0 until a final response. */
bool call_invite_retransmit(bool inbound, bool got_provisional, int final_code);

/* Twilio's published public-internet SIP signaling addresses (each region
 * is a /30) and the public media range 168.86.128.0/18. ip[0] is the first
 * octet. Interconnect addresses are not included. */
bool call_twilio_signaling_ip(const uint8_t ip[4]);
bool call_twilio_media_ip(const uint8_t ip[4]);

/* RTP may be sent to source when it is the same address as the SDP offer
 * (the port is allowed to differ; this only compares addresses) or when
 * both addresses are inside Twilio's published media range. */
bool call_rtp_source_ok(const uint8_t offer[4], const uint8_t source[4]);

/* Inbound ring for one phone. has_own is false when that phone's A_<hex>
 * variable is absent: then this returns false (do not fall back to the
 * shared union). An empty own_list is a published list of nobody. */
bool call_inbound_listed(bool has_own, const char *own_list, const char *caller);

/* STIR/SHAKEN. TN-Validation-Failed* is always refused. Passed-A and
 * Passed-B are always accepted. Passed-C, No-TN-Validation, and a missing
 * value follow allow_c (landlines often have no A/B attestation). Any other
 * value is refused. */
bool call_stir_accept(const char *verstat, bool allow_c);

/* A Twilio number may be pointed at this phone when its Voice URL is empty,
 * Twilio's own demo host, or already our_url. */
bool call_voice_url_claimable(const char *voice_url, const char *our_url);

/* Merge this phone's allowlist into the shared Twilio ALLOWED variable.
 * shared is the value already in Twilio, drop is the list this phone last
 * published (removed from shared when it is not in keep), keep is the list
 * this phone wants now. also_keep (other phones' own lists, or NULL) is
 * never removed. Tokens are comma-separated. Returns false if the result
 * does not fit in out (out is then empty). */
bool call_allow_merge(const char *shared, const char *drop, const char *keep, const char *also_keep, char *out,
                      size_t out_len);

/* Who may be dialled, and who may ring this phone.
 * Kid mode allows a contact. An extra Calls allowed number is also allowed
 * outbound when out_approved is true, and inbound when in_approved is true.
 * out_any and in_any do not apply in Kid mode. Grownup mode with out_any or
 * in_any allows any number that parses as a phone number or a kid-phone
 * name. Grownup list mode allows a contact or an extra, whether or not the
 * Kid-mode checkboxes are on. Full phone is grownup with both out_any and
 * in_any. An inbound caller that does not parse is allowed only for grownup
 * incoming-any, so a normal phone still rings when the network's caller id
 * is missing. 911 is allowed in every mode only when allow_911 is true. */
bool call_policy_out_ok(bool grownup, bool out_any, const char *target, const char (*contacts)[20], int ncontacts,
                        const char (*extras)[20], int nextras, bool allow_911, bool out_approved);

/* 1 kid, 2 advanced list from the page, 3 advanced list plus a spoken add,
 * 4 full phone (any incoming and outgoing). listed is true when the number
 * is a contact or an extra. A valid number that is not listed needs the
 * prompt only at level 3. 911 never needs the prompt. */
bool call_approve_needs_prompt(int level, bool listed, const char *target);
/* Level 3 lets an unlisted valid number through to the prompt. Level 4 is
 * outgoing-any. Other levels match call_policy_out_ok. */
bool call_approve_out_ok(int level, bool grownup, bool out_any, const char *target, const char (*contacts)[20],
                         int ncontacts, const char (*extras)[20], int nextras, bool allow_911, bool out_approved);
bool call_policy_in_ok(bool grownup, bool in_any, const char *caller, const char (*contacts)[20], int ncontacts,
                       const char (*extras)[20], int nextras, bool in_approved);

/* Kid mode publishes Calls allowed extras to Twilio when either approved-list
 * checkbox is on. Grownup modes always publish them. The phone still applies
 * the inbound and outbound split itself. */
bool call_policy_twilio_extras(bool grownup, bool in_approved, bool out_approved);

/* Unique allowed numbers: every non-empty contact, then every extra that is
 * not already listed. Contacts stay in the result even when extras change.
 * Returns the count written, or -1 if out is too small. */
int call_allowed_collect(const char (*contacts)[20], int ncontacts, const char (*extras)[20], int nextras,
                         char (*out)[20], int max);

/* Twilio env var M_<hex>. "k" is kid. Grownup is g, then a or l for outgoing,
 * then a or l for incoming: gaa, gal, gla, gll. out is 4 bytes. */
void call_policy_code(bool grownup, bool out_any, bool in_any, char out[4]);

/* On-hook when the switch is pressed by the resting handset.
 * nc == false: COM and NO, so pressed pulls the pin to ground (level 0).
 * nc == true:  COM and NC, so pressed opens that path (level 1, pull-up). */
bool hook_level_on_hook(int level, bool nc);
