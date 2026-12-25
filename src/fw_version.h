#pragma once

#include <stdbool.h>

/* Parse "major.minor.patch" (digits only). Extra text is rejected. */
bool fw_version_parse(const char *s, int *major, int *minor, int *patch);

/* Compare two "major.minor.patch" strings numerically.
 * Returns >0 if a is newer than b, 0 if equal, <0 if a is older.
 * An unparsable version sorts as older than a parsable one. */
int fw_version_cmp(const char *a, const char *b);
