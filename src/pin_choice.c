#include "pin_choice.h"

#include <stdbool.h>
#include <stdio.h>

#include "app_config.h"

static bool pin_choice_assignable(int gpio)
{
    static const int allow[] = APP_ASSIGNABLE_GPIOS;
    for (size_t i = 0; i < sizeof(allow) / sizeof(allow[0]); i++) {
        if (allow[i] == gpio) {
            return true;
        }
    }
    return false;
}

const char *pin_choice_block(int gpio, char *err, size_t err_len)
{
    if (!err || !err_len) {
        return "";
    }
    if (pin_choice_assignable(gpio)) {
        return NULL;
    }
    if (gpio < 0 || gpio > 48 || (gpio >= 22 && gpio <= 25)) {
        snprintf(err, err_len, "GPIO %d does not exist on this board.", gpio);
    } else if (gpio == 0) {
        snprintf(err, err_len, "GPIO 0 is the BOOT button and a strapping pin, so it cannot be used.");
    } else if (gpio == 3 || gpio == 45 || gpio == 46) {
        snprintf(err, err_len, "GPIO %d is a strapping pin, so it cannot be used.", gpio);
    } else if (gpio == 19 || gpio == 20) {
        snprintf(err, err_len, "GPIO %d is the USB port for the handset, so it cannot be used.", gpio);
    } else if (gpio >= 26 && gpio <= 32) {
        snprintf(err, err_len, "GPIO %d is the flash chip, so it cannot be used.", gpio);
    } else if (gpio >= 33 && gpio <= 37) {
        snprintf(err, err_len, "GPIO %d is the PSRAM chip, so it cannot be used.", gpio);
    } else if (gpio == 43 || gpio == 44) {
        snprintf(err, err_len, "GPIO %d is the serial console, so it cannot be used.", gpio);
    } else if (gpio == 48) {
        snprintf(err, err_len, "GPIO 48 is the status light, so it cannot be used.");
    } else {
        snprintf(err, err_len, "GPIO %d cannot be used.", gpio);
    }
    return err;
}
