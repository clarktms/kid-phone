#include "call_allow.h"

#include <ctype.h>
#include <string.h>
#include <strings.h>

static void copy_out(char *out, size_t out_len, const char *s)
{
    if (out_len == 0) {
        return;
    }
    size_t i = 0;
    for (; s[i] && i + 1 < out_len; i++) {
        out[i] = s[i];
    }
    out[i] = '\0';
}

static const char *skip_space(const char *p)
{
    while (*p && isspace((unsigned char)*p)) {
        p++;
    }
    return p;
}

/* kidphone- and exactly 6 hex digits, nothing else. */
static bool parse_peer(const char *p, char *out, size_t out_len)
{
    static const char prefix[] = "kidphone-";
    const size_t n = sizeof(prefix) - 1;
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)p[i]) != prefix[i]) {
            return false;
        }
    }
    for (size_t i = 0; i < 6; i++) {
        if (!isxdigit((unsigned char)p[n + i])) {
            return false;
        }
    }
    if (p[n + 6] != '\0') {
        return false;
    }
    if (out_len < n + 7) {
        return false;
    }
    memcpy(out, prefix, n);
    for (size_t i = 0; i < 6; i++) {
        out[n + i] = (char)tolower((unsigned char)p[n + i]);
    }
    out[n + 6] = '\0';
    return true;
}

/* '+' and 8..15 digits. "00" as an international prefix is accepted. Spaces,
 * dashes, dots, parentheses and slashes are ignored. A US number may also be
 * typed or dialled without a country code: 10 digits, or 11 digits starting
 * with 1, become +1 and those digits. Other bare national numbers stay
 * refused so a non-US country code is not guessed. */
static bool parse_pstn(const char *p, char *out, size_t out_len)
{
    bool international = false;
    if (p[0] == '0' && p[1] == '0') {
        p += 2;
        international = true;
    } else if (*p == '+') {
        p++;
        international = true;
    }
    char digits[16];
    size_t n = 0;
    for (; *p; p++) {
        if (isdigit((unsigned char)*p)) {
            if (n >= 15) {
                return false;
            }
            digits[n++] = *p;
        } else if (!strchr(" -.()/", *p)) {
            return false;
        }
    }
    if (!international) {
        if (n == 10 && digits[0] >= '2' && digits[0] <= '9') {
            if (out_len < 13) {
                return false;
            }
            out[0] = '+';
            out[1] = '1';
            memcpy(out + 2, digits, 10);
            out[12] = '\0';
            return true;
        }
        if (n == 11 && digits[0] == '1' && digits[1] >= '2' && digits[1] <= '9') {
            if (out_len < 13) {
                return false;
            }
            out[0] = '+';
            memcpy(out + 1, digits, 11);
            out[12] = '\0';
            return true;
        }
        return false;
    }
    if (n < 8 || digits[0] == '0' || out_len < n + 2) {
        return false;
    }
    out[0] = '+';
    memcpy(out + 1, digits, n);
    out[n + 1] = '\0';
    return true;
}

/* 911, 9-1-1, or +1911. Stored as "911". */
static bool parse_911(const char *p, char *out, size_t out_len)
{
    char digits[8];
    size_t n = 0;
    if (*p == '+') {
        p++;
    }
    for (; *p; p++) {
        if (isdigit((unsigned char)*p)) {
            if (n >= sizeof(digits) - 1) {
                return false;
            }
            digits[n++] = *p;
        } else if (!strchr(" -.()/", *p)) {
            return false;
        }
    }
    digits[n] = '\0';
    if (n == 4 && digits[0] == '1' && digits[1] == '9' && digits[2] == '1' && digits[3] == '1') {
        /* +1911 or 1911 */
    } else if (!(n == 3 && digits[0] == '9' && digits[1] == '1' && digits[2] == '1')) {
        return false;
    }
    if (out_len < 4) {
        return false;
    }
    memcpy(out, "911", 4);
    return true;
}

bool call_sip_uri_user(const char *header, char *out, size_t out_len)
{
    if (out_len) {
        out[0] = '\0';
    }
    if (!header || out_len == 0) {
        return false;
    }
    const char *p = skip_space(header);
    const char *uri = NULL;
    const char *lt = strchr(p, '<');
    if (lt) {
        /* Angle brackets win, and a sip: inside the display name is ignored.
         * A bracket that is not a SIP URI is not a user. */
        const char *u = lt + 1;
        while (*u == ' ' || *u == '\t') {
            u++;
        }
        if (strncasecmp(u, "sips:", 5) == 0) {
            uri = u + 5;
        } else if (strncasecmp(u, "sip:", 4) == 0) {
            uri = u + 4;
        } else {
            return false;
        }
    } else if (strncasecmp(p, "sips:", 5) == 0) {
        uri = p + 5;
    } else if (strncasecmp(p, "sip:", 4) == 0) {
        uri = p + 4;
    } else {
        return false;
    }
    char user[64];
    size_t i = 0;
    while (uri[i] && uri[i] != '@' && uri[i] != ';' && uri[i] != '>' && !isspace((unsigned char)uri[i]) &&
           i + 1 < sizeof(user)) {
        user[i] = uri[i];
        i++;
    }
    user[i] = '\0';
    /* Percent-encoded '+' (%2B) from an X- header Twilio echoed back. */
    if (user[0] == '%' && user[1] == '2' && (user[2] == 'B' || user[2] == 'b')) {
        char dec[64];
        dec[0] = '+';
        copy_out(dec + 1, sizeof(dec) - 1, user + 3);
        copy_out(user, sizeof(user), dec);
    }
    if (!user[0]) {
        return false;
    }
    copy_out(out, out_len, user);
    return true;
}

call_target_kind_t call_target_parse(const char *in, char *out, size_t out_len)
{
    if (out_len) {
        out[0] = '\0';
    }
    if (!in) {
        return CALL_TARGET_NONE;
    }
    const char *p = skip_space(in);
    if (!*p) {
        return CALL_TARGET_NONE;
    }
    char user[64];
    if (call_sip_uri_user(p, user, sizeof(user))) {
        p = user;
    } else if (strchr(p, '<') || strncasecmp(p, "sip:", 4) == 0 || strncasecmp(p, "sips:", 5) == 0) {
        return CALL_TARGET_BAD;
    }
    if (parse_peer(p, out, out_len)) {
        return CALL_TARGET_PEER;
    }
    if (parse_911(p, out, out_len)) {
        return CALL_TARGET_EMERGENCY;
    }
    if (parse_pstn(p, out, out_len)) {
        return CALL_TARGET_PSTN;
    }
    return CALL_TARGET_BAD;
}

bool call_is_911(const char *target)
{
    char canon[20];
    return call_target_parse(target ? target : "", canon, sizeof(canon)) == CALL_TARGET_EMERGENCY;
}

bool call_target_is_self(const char *target, const char *sip_user)
{
    char a[20], b[20];
    if (call_target_parse(target, a, sizeof(a)) != CALL_TARGET_PEER) {
        return false;
    }
    if (call_target_parse(sip_user, b, sizeof(b)) != CALL_TARGET_PEER) {
        return false;
    }
    return strcmp(a, b) == 0;
}

int call_allow_match(const char *caller, const char (*numbers)[20], int nslots)
{
    char want[20];
    call_target_kind_t k = call_target_parse(caller, want, sizeof(want));
    if (k != CALL_TARGET_PSTN && k != CALL_TARGET_PEER && k != CALL_TARGET_EMERGENCY) {
        return -1;
    }
    if (!numbers || nslots < 0) {
        return -1;
    }
    for (int i = 0; i < nslots; i++) {
        char got[20];
        if (call_target_parse(numbers[i], got, sizeof(got)) != k) {
            continue;
        }
        if (strcmp(want, got) == 0) {
            return i;
        }
    }
    return -1;
}

bool call_allow_caller(const char *x_from, const char *pai, const char *from_hdr, char *out, size_t out_len)
{
    const char *cands[3] = {x_from, pai, from_hdr};
    for (int i = 0; i < 3; i++) {
        char tmp[32];
        call_target_kind_t k = call_target_parse(cands[i], tmp, sizeof(tmp));
        if (k == CALL_TARGET_PSTN || k == CALL_TARGET_PEER || k == CALL_TARGET_EMERGENCY) {
            copy_out(out, out_len, tmp);
            return true;
        }
    }
    if (out_len) {
        out[0] = '\0';
    }
    return false;
}

/* Split a comma-separated list into tokens. Returns the count, stopping at
 * max. Empty tokens (from a trailing comma) are skipped. */
static int split_tokens(const char *s, char tok[][20], int max)
{
    int n = 0;
    if (!s) {
        return 0;
    }
    while (*s && n < max) {
        while (*s == ',' || isspace((unsigned char)*s)) {
            s++;
        }
        if (!*s) {
            break;
        }
        const char *e = s;
        while (*e && *e != ',') {
            e++;
        }
        size_t len = (size_t)(e - s);
        while (len && isspace((unsigned char)s[len - 1])) {
            len--;
        }
        if (len && len < sizeof(tok[0])) {
            memcpy(tok[n], s, len);
            tok[n][len] = '\0';
            n++;
        }
        s = e;
    }
    return n;
}

static bool token_in(char tok[][20], int n, const char *s)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(tok[i], s) == 0) {
            return true;
        }
    }
    return false;
}

bool call_allow_merge(const char *shared, const char *drop, const char *keep, const char *also_keep, char *out,
                      size_t out_len)
{
    char sh[48][20], dr[48][20], kp[48][20], extra[48][20], result[64][20];
    int ns = split_tokens(shared, sh, 48);
    int nd = split_tokens(drop, dr, 48);
    int nk = split_tokens(keep, kp, 48);
    int ne = split_tokens(also_keep, extra, 48);
    int nr = 0;
    if (out_len) {
        out[0] = '\0';
    }
    for (int i = 0; i < ns; i++) {
        bool removed = token_in(dr, nd, sh[i]) && !token_in(kp, nk, sh[i]) && !token_in(extra, ne, sh[i]);
        if (removed || token_in(result, nr, sh[i])) {
            continue;
        }
        if (nr == 64) {
            return false;
        }
        memcpy(result[nr], sh[i], sizeof(result[0]));
        nr++;
    }
    for (int i = 0; i < nk; i++) {
        if (token_in(result, nr, kp[i])) {
            continue;
        }
        if (nr == 64) {
            return false;
        }
        memcpy(result[nr], kp[i], sizeof(result[0]));
        nr++;
    }
    size_t used = 0;
    for (int i = 0; i < nr; i++) {
        size_t len = strlen(result[i]);
        size_t need = len + (used ? 1 : 0);
        if (used + need + 1 > out_len) {
            if (out_len) {
                out[0] = '\0';
            }
            return false;
        }
        if (used) {
            out[used++] = ',';
        }
        memcpy(out + used, result[i], len);
        used += len;
        out[used] = '\0';
    }
    return true;
}

bool call_invite_retransmit(bool inbound, bool got_provisional, int final_code)
{
    return !inbound && !got_provisional && final_code == 0;
}

static bool cidr_has(const uint8_t ip[4], const uint8_t base[4], int prefix)
{
    if (!ip || !base || prefix < 0 || prefix > 32) {
        return false;
    }
    int bits = prefix;
    for (int i = 0; i < 4 && bits > 0; i++) {
        int take = bits > 8 ? 8 : bits;
        uint8_t mask = (uint8_t)(take == 8 ? 0xff : (0xffu << (8 - take)));
        if ((ip[i] & mask) != (base[i] & mask)) {
            return false;
        }
        bits -= take;
    }
    return true;
}

bool call_twilio_signaling_ip(const uint8_t ip[4])
{
    /* Public internet SIP signaling, one /30 per region. From Twilio's
     * Elastic SIP Trunking IP list (the same addresses Programmable Voice
     * uses). Not the Interconnect set. */
    static const uint8_t bases[][4] = {
        {54, 172, 60, 0},       /* Virginia */
        {54, 244, 51, 0},       /* Oregon */
        {54, 171, 127, 192},    /* Ireland */
        {35, 156, 191, 128},    /* Frankfurt */
        {54, 65, 63, 192},      /* Tokyo */
        {54, 169, 127, 128},    /* Singapore */
        {54, 252, 254, 64},     /* Sydney */
        {177, 71, 206, 192},    /* São Paulo */
    };
    if (!ip) {
        return false;
    }
    for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); i++) {
        if (cidr_has(ip, bases[i], 30)) {
            return true;
        }
    }
    return false;
}

bool call_twilio_media_ip(const uint8_t ip[4])
{
    static const uint8_t base[4] = {168, 86, 128, 0}; /* 168.86.128.0/18 */
    return ip && cidr_has(ip, base, 18);
}

bool call_rtp_source_ok(const uint8_t offer[4], const uint8_t source[4])
{
    if (!offer || !source) {
        return false;
    }
    if (memcmp(offer, source, 4) == 0) {
        return true;
    }
    return call_twilio_media_ip(offer) && call_twilio_media_ip(source);
}

bool call_policy_out_ok(bool grownup, bool out_any, const char *target, const char (*contacts)[20], int ncontacts,
                        const char (*extras)[20], int nextras, bool allow_911, bool out_approved)
{
    char canon[20];
    const call_target_kind_t kind = call_target_parse(target ? target : "", canon, sizeof(canon));
    if (kind == CALL_TARGET_EMERGENCY) {
        return allow_911;
    }
    if (kind != CALL_TARGET_PSTN && kind != CALL_TARGET_PEER) {
        return false;
    }
    if (grownup && out_any) {
        return true;
    }
    if (contacts && call_allow_match(canon, contacts, ncontacts) >= 0) {
        return true;
    }
    if (!extras || call_allow_match(canon, extras, nextras) < 0) {
        return false;
    }
    return grownup || out_approved;
}

bool call_approve_needs_prompt(int level, bool listed, const char *target)
{
    if (level != 3 || listed) {
        return false;
    }
    char canon[20];
    const call_target_kind_t kind = call_target_parse(target ? target : "", canon, sizeof(canon));
    return kind == CALL_TARGET_PSTN || kind == CALL_TARGET_PEER;
}

bool call_approve_out_ok(int level, bool grownup, bool out_any, const char *target, const char (*contacts)[20],
                         int ncontacts, const char (*extras)[20], int nextras, bool allow_911, bool out_approved)
{
    if (call_is_911(target)) {
        return allow_911;
    }
    if (level == 4) {
        grownup = true;
        out_any = true;
    }
    if (level == 3 && grownup) {
        char canon[20];
        const call_target_kind_t kind = call_target_parse(target ? target : "", canon, sizeof(canon));
        return kind == CALL_TARGET_PSTN || kind == CALL_TARGET_PEER;
    }
    return call_policy_out_ok(grownup, out_any, target, contacts, ncontacts, extras, nextras, allow_911, out_approved);
}

static bool already_listed(char (*out)[20], int n, const char *canon)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(out[i], canon) == 0) {
            return true;
        }
    }
    return false;
}

int call_allowed_collect(const char (*contacts)[20], int ncontacts, const char (*extras)[20], int nextras,
                         char (*out)[20], int max)
{
    int n = 0;
    if (!out || max <= 0) {
        return -1;
    }
    for (int pass = 0; pass < 2; pass++) {
        const char (*src)[20] = pass == 0 ? contacts : extras;
        int ns = pass == 0 ? ncontacts : nextras;
        if (!src || ns <= 0) {
            continue;
        }
        for (int i = 0; i < ns; i++) {
            char canon[20];
            const call_target_kind_t kind = call_target_parse(src[i], canon, sizeof(canon));
            if (kind != CALL_TARGET_PSTN && kind != CALL_TARGET_PEER && kind != CALL_TARGET_EMERGENCY) {
                continue;
            }
            if (already_listed(out, n, canon)) {
                continue;
            }
            if (n >= max) {
                return -1;
            }
            memcpy(out[n], canon, sizeof(out[0]));
            n++;
        }
    }
    return n;
}

bool call_policy_in_ok(bool grownup, bool in_any, const char *caller, const char (*contacts)[20], int ncontacts,
                       const char (*extras)[20], int nextras, bool in_approved)
{
    if (grownup && in_any) {
        return true;
    }
    if (!caller || !caller[0]) {
        return false;
    }
    if (contacts && call_allow_match(caller, contacts, ncontacts) >= 0) {
        return true;
    }
    if (!extras || call_allow_match(caller, extras, nextras) < 0) {
        return false;
    }
    return grownup || in_approved;
}

bool call_policy_twilio_extras(bool grownup, bool in_approved, bool out_approved)
{
    return grownup || in_approved || out_approved;
}

void call_policy_code(bool grownup, bool out_any, bool in_any, char out[4])
{
    if (!out) {
        return;
    }
    if (!grownup) {
        out[0] = 'k';
        out[1] = '\0';
        return;
    }
    out[0] = 'g';
    out[1] = out_any ? 'a' : 'l';
    out[2] = in_any ? 'a' : 'l';
    out[3] = '\0';
}

bool call_inbound_listed(bool has_own, const char *own_list, const char *caller)
{
    if (!has_own) {
        return false;
    }
    char nums[48][20];
    int n = split_tokens(own_list, nums, 48);
    return call_allow_match(caller, nums, n) >= 0;
}

bool call_stir_accept(const char *verstat, bool allow_c)
{
    if (!verstat || !verstat[0]) {
        return allow_c;
    }
    if (strncmp(verstat, "TN-Validation-Failed", 20) == 0) {
        return false;
    }
    if (strcmp(verstat, "TN-Validation-Passed-A") == 0 || strcmp(verstat, "TN-Validation-Passed-B") == 0) {
        return true;
    }
    if (strcmp(verstat, "TN-Validation-Passed-C") == 0 || strcmp(verstat, "No-TN-Validation") == 0) {
        return allow_c;
    }
    return false;
}

bool call_voice_url_claimable(const char *voice_url, const char *our_url)
{
    if (!voice_url || !voice_url[0]) {
        return true;
    }
    if (our_url && our_url[0] && strcmp(voice_url, our_url) == 0) {
        return true;
    }
    const char *p = voice_url;
    if (strncmp(p, "https://", 8) == 0) {
        p += 8;
    } else if (strncmp(p, "http://", 7) == 0) {
        p += 7;
    }
    if (strncasecmp(p, "demo.twilio.com", 15) != 0) {
        return false;
    }
    char n = p[15];
    return n == '/' || n == '\0' || n == ':' || n == '?';
}

bool hook_level_on_hook(int level, bool nc)
{
    /* Pressed by the handset in its cradle. NO wiring closes to ground
     * (reads 0); NC wiring opens, so the pull-up reads 1. */
    return nc ? level != 0 : level == 0;
}
