#include "boot_fmt.h"

#include <stdio.h>

const char *boot_exc_name(uint32_t exc)
{
    switch (exc) {
    case 0:
        return "illegal instruction";
    case 2:
        return "instruction fetch error";
    case 3:
        return "load or store error";
    case 6:
        return "divide by zero";
    case 8:
        return "privileged instruction";
    case 9:
        return "unaligned load or store";
    case 20:
        return "instruction fetch prohibited";
    case 28:
        return "load prohibited";
    case 29:
        return "store prohibited";
    default:
        return "exception";
    }
}

int boot_fmt_exc(char *dst, size_t cap, int used, uint32_t exc)
{
    /* Cause 0 is omitted, as before. A cause above 63 is not an Xtensa
     * exception: a watchdog abort leaves a stack word in that field. */
    if (!dst || cap == 0 || used < 0 || (size_t)used >= cap || exc == 0 || exc > 63) {
        return used;
    }
    const int n = snprintf(dst + used, cap - (size_t)used, " exc %u (%s)", (unsigned)exc, boot_exc_name(exc));
    if (n < 0) {
        return used;
    }
    if ((size_t)used + (size_t)n >= cap) {
        dst[cap - 1] = '\0';
        return (int)cap - 1;
    }
    return used + n;
}
