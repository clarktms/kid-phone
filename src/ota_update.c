#include "ota_update.h"

#include <stdio.h>
#include <string.h>

#include "esp_app_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"

#include "sip.h"

static const char *TAG = "ota";

static void fail(char *err, size_t err_len, const char *msg)
{
    snprintf(err, err_len, "%s", msg);
}

esp_err_t ota_write_request(httpd_req_t *req, char *err, size_t err_len)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) {
        fail(err, err_len, "This phone has no second firmware slot. Update it once from USB.");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (req->content_len <= (int)sizeof(esp_image_header_t) || (size_t)req->content_len > part->size) {
        fail(err, err_len, "That file is the wrong size. Choose the firmware.bin from the PlatformIO build, not the browser installer.");
        return ESP_ERR_INVALID_SIZE;
    }

    uint8_t buf[4096];
    size_t filled = 0;
    int timeouts = 0;
    while (filled < sizeof(esp_image_header_t)) {
        const int n = httpd_req_recv(req, (char *)buf + filled, sizeof(buf) - filled);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts > 60) {
                fail(err, err_len, "The upload stalled. Try again.");
                return ESP_FAIL;
            }
            continue;
        }
        timeouts = 0;
        if (n <= 0) {
            fail(err, err_len, "The upload stopped before the phone could read it. Try again.");
            return ESP_FAIL;
        }
        filled += (size_t)n;
    }
    esp_image_header_t hdr;
    memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != ESP_IMAGE_HEADER_MAGIC || hdr.chip_id != ESP_CHIP_ID_ESP32S3) {
        fail(err, err_len, "That file is not firmware for this phone. Choose the firmware.bin from the PlatformIO build.");
        return ESP_ERR_INVALID_ARG;
    }
    if (sip_call_state() != CALL_IDLE) {
        fail(err, err_len, "Hang up the call first.");
        return ESP_ERR_INVALID_STATE;
    }

    esp_ota_handle_t handle = 0;
    esp_err_t e = esp_ota_begin(part, (size_t)req->content_len, &handle);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "begin failed: %s", esp_err_to_name(e));
        fail(err, err_len, "The phone could not start the update. Try again.");
        return e;
    }
    size_t got = 0;
    e = esp_ota_write(handle, buf, filled);
    got = filled;
    timeouts = 0;
    int n = 0;
    while (e == ESP_OK && got < (size_t)req->content_len) {
        if (sip_call_state() != CALL_IDLE) {
            esp_ota_abort(handle);
            fail(err, err_len, "Hang up the call first.");
            return ESP_ERR_INVALID_STATE;
        }
        const size_t want = (size_t)req->content_len - got;
        n = httpd_req_recv(req, (char *)buf, want > sizeof(buf) ? sizeof(buf) : want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts > 60) {
                esp_ota_abort(handle);
                fail(err, err_len, "The upload stalled. Try again.");
                return ESP_FAIL;
            }
            continue;
        }
        timeouts = 0;
        if (n <= 0) {
            esp_ota_abort(handle);
            fail(err, err_len, "The upload stopped. Try again.");
            return ESP_FAIL;
        }
        e = esp_ota_write(handle, buf, (size_t)n);
        got += (size_t)n;
    }
    if (e != ESP_OK) {
        esp_ota_abort(handle);
        ESP_LOGE(TAG, "write failed: %s", esp_err_to_name(e));
        fail(err, err_len, "The phone could not store the update. Try again.");
        return e;
    }
    e = esp_ota_end(handle);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "image rejected: %s", esp_err_to_name(e));
        fail(err, err_len, "That file is not a valid firmware image. Choose the firmware.bin from the PlatformIO build.");
        return e;
    }
    esp_app_desc_t desc;
    if (esp_ota_get_partition_description(part, &desc) != ESP_OK || strcmp(desc.project_name, "kid_phone") != 0) {
        fail(err, err_len, "That file is not firmware for this phone. Choose the firmware.bin from the PlatformIO build.");
        return ESP_ERR_INVALID_ARG;
    }
    if (sip_call_state() != CALL_IDLE) {
        fail(err, err_len, "Hang up the call first.");
        return ESP_ERR_INVALID_STATE;
    }
    e = esp_ota_set_boot_partition(part);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "set boot failed: %s", esp_err_to_name(e));
        fail(err, err_len, "The phone could not switch to the new firmware. Try again.");
        return e;
    }
    ESP_LOGI(TAG, "staged %s (%s) in %s, %u bytes", desc.version, desc.project_name, part->label, (unsigned)got);
    snprintf(err, err_len, "Installed %s. The phone restarts in a few seconds. If it never comes back on Wi-Fi, it returns to this version.",
             desc.version);
    return ESP_OK;
}
