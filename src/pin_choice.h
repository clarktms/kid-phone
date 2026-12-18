/*
 * Which GPIOs a parent may assign to a button, a light, the hook switch, or
 * the MAX98357A speaker. The handset earpiece and microphone are the USB
 * port (GPIO 19 and 20) and are not in this list.
 */
#pragma once

#include <stddef.h>

/* NULL if gpio is in APP_ASSIGNABLE_GPIOS. Otherwise a sentence for the
 * parent, written into err: the pin does not exist, or it is a strapping
 * pin, USB, flash, PSRAM, the serial console, or the status light. */
const char *pin_choice_block(int gpio, char *err, size_t err_len);
