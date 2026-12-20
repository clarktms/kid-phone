#pragma once

#include <stddef.h>

#include "esp_err.h"
#include "esp_http_server.h"

/* Read a PlatformIO firmware.bin from this request into the inactive OTA
 * slot. ESP_OK means the next boot will run it, and the caller should
 * restart. On failure err receives a sentence for the setup page. */
esp_err_t ota_write_request(httpd_req_t *req, char *err, size_t err_len);
