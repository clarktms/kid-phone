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
 * dashes, dots, parentheses and slashes are ignored. A leading national
 * number (no '+' and no "00") is refused so the country code is not guessed. */
static bool parse_pstn(const char *p, char *out, size_t out_len)
{
    if (p[0] == '0' && p[1] == '0') {
        p += 2;
    } else if (*p == '+') {
        p++;
    } else {
        return false;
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
    if (n < 8 || digits[0] == '0' || out_len < n + 2) {
        return false;
    }
    out[0] = '+';
    memcpy(out + 1, digits, n);
    out[n + 1] = '\0';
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
    /* A sip: URI (From / P-Asserted-Identity) uses the user part. */
    const char *sip = NULL;
    if (strncasecmp(p, "sip:", 4) == 0) {
        sip = p + 4;
    } else {
        const char *lt = strstr(p, "<sip:");
        if (!lt) {
            lt = strstr(p, "<SIP:");
        }
        if (lt) {
            sip = lt + 5;
        }
    }
    char user[64];
    if (sip) {
        size_t i = 0;
        while (sip[i] && sip[i] != '@' && sip[i] != ';' && sip[i] != '>' && i + 1 < sizeof(user)) {
            user[i] = sip[i];
            i++;
        }
        user[i] = '\0';
        /* Percent-encoded '+' (%2B) from an X- header Twilio echoed back. */
        if ((user[0] == '%' && user[1] == '2' && (user[2] == 'B' || user[2] == 'b'))) {
            char dec[64];
            dec[0] = '+';
            copy_out(dec + 1, sizeof(dec) - 1, user + 3);
            copy_out(user, sizeof(user), dec);
        }
        p = user;
    }
    if (parse_peer(p, out, out_len)) {
        return CALL_TARGET_PEER;
    }
    if (parse_pstn(p, out, out_len)) {
        return CALL_TARGET_PSTN;
    }
    return CALL_TARGET_BAD;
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
    if (k != CALL_TARGET_PSTN && k != CALL_TARGET_PEER) {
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
        if (k == CALL_TARGET_PSTN || k == CALL_TARGET_PEER) {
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

bool call_allow_merge(const char *shared, const char *drop, const char *keep, char *out, size_t out_len)
{
    char sh[48][20], dr[48][20], kp[48][20], result[64][20];
    int ns = split_tokens(shared, sh, 48);
    int nd = split_tokens(drop, dr, 48);
    int nk = split_tokens(keep, kp, 48);
    int nr = 0;
    if (out_len) {
        out[0] = '\0';
    }
    for (int i = 0; i < ns; i++) {
        bool removed = token_in(dr, nd, sh[i]) && !token_in(kp, nk, sh[i]);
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

bool hook_level_on_hook(int level, bool nc)
{
    /* Pressed by the handset in its cradle. NO wiring closes to ground
     * (reads 0); NC wiring opens, so the pull-up reads 1. */
    return nc ? level != 0 : level == 0;
}
