#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_http_server.h"

/* Read a PlatformIO firmware.bin from this request into the inactive OTA
 * slot. ESP_OK means the next boot will run it, and the caller should
 * restart. On failure err receives a sentence for the setup page. */
esp_err_t ota_write_request(httpd_req_t *req, char *err, size_t err_len);

/* One-tap Wi-Fi update from the public firmware site. The HTTP handlers
 * call these; TLS and flash writes run on a dedicated internal-RAM task. */
void ota_remote_init(void);

typedef struct {
    char current_version[32];
    char latest_version[32];
    char bin_url[192];
    bool update_available;
    char error[160];
} ota_check_t;

/* Fetch the public manifest over HTTPS. Blocks until the worker finishes.
 * ESP_OK fills out (update_available may still be false). */
esp_err_t ota_check_update(ota_check_t *out);

/* Start download + flash of the newer app image. Returns immediately. */
esp_err_t ota_start_install(char *err, size_t err_len);

typedef enum {
    OTA_REMOTE_IDLE = 0,
    OTA_REMOTE_DOWNLOADING,
    OTA_REMOTE_REBOOTING,
    OTA_REMOTE_ERROR,
} ota_remote_state_t;

typedef struct {
    ota_remote_state_t state;
    int progress_pct;
    size_t bytes_written;
    size_t total_bytes;
    char error[160];
    char current_version[32];
} ota_remote_status_t;

void ota_remote_status(ota_remote_status_t *out);

/* True while a check or install worker is using TLS / the inactive slot. */
bool ota_remote_busy(void);

const char *ota_remote_state_name(ota_remote_state_t state);
