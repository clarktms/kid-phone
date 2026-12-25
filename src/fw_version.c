#include "fw_version.h"

#include <ctype.h>
#include <stddef.h>

static bool parse_part(const char **p, int *out)
{
    const char *s = *p;
    if (!isdigit((unsigned char)*s)) {
        return false;
    }
    int v = 0;
    int digits = 0;
    while (isdigit((unsigned char)*s)) {
        if (digits >= 6) {
            return false;
        }
        v = v * 10 + (*s - '0');
        s++;
        digits++;
    }
    *out = v;
    *p = s;
    return true;
}

bool fw_version_parse(const char *s, int *major, int *minor, int *patch)
{
    if (!s || !major || !minor || !patch) {
        return false;
    }
    const char *p = s;
    int maj = 0, min = 0, pat = 0;
    if (!parse_part(&p, &maj) || *p != '.') {
        return false;
    }
    p++;
    if (!parse_part(&p, &min) || *p != '.') {
        return false;
    }
    p++;
    if (!parse_part(&p, &pat) || *p != '\0') {
        return false;
    }
    *major = maj;
    *minor = min;
    *patch = pat;
    return true;
}

int fw_version_cmp(const char *a, const char *b)
{
    int am = 0, an = 0, ap = 0;
    int bm = 0, bn = 0, bp = 0;
    const bool a_ok = fw_version_parse(a, &am, &an, &ap);
    const bool b_ok = fw_version_parse(b, &bm, &bn, &bp);
    if (!a_ok && !b_ok) {
        return 0;
    }
    if (!a_ok) {
        return -1;
    }
    if (!b_ok) {
        return 1;
    }
    if (am != bm) {
        return am > bm ? 1 : -1;
    }
    if (an != bn) {
        return an > bn ? 1 : -1;
    }
    if (ap != bp) {
        return ap > bp ? 1 : -1;
    }
    return 0;
}
