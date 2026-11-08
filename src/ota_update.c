#include "ota_update.h"

#include <stdio.h>
#include <string.h>

#include "esp_app_format.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"

#include "sip.h"

static const char *TAG = "ota";

#define OTA_CHUNK 4096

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

    /* Internal RAM: esp_ota_write reads this buffer while the cache is off.
     * It used to sit on the HTTP task stack, which forced that stack over
     * the PSRAM threshold. */
    uint8_t *buf = heap_caps_malloc(OTA_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) {
        fail(err, err_len, "The phone is low on memory. Try again.");
        return ESP_ERR_NO_MEM;
    }

    esp_err_t ret = ESP_OK;
    esp_ota_handle_t handle = 0;
    bool began = false;
    size_t filled = 0;
    int timeouts = 0;
    while (filled < sizeof(esp_image_header_t)) {
        const int n = httpd_req_recv(req, (char *)buf + filled, OTA_CHUNK - filled);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts > 60) {
                fail(err, err_len, "The upload stalled. Try again.");
                ret = ESP_FAIL;
                goto done;
            }
            continue;
        }
        timeouts = 0;
        if (n <= 0) {
            fail(err, err_len, "The upload stopped before the phone could read it. Try again.");
            ret = ESP_FAIL;
            goto done;
        }
        filled += (size_t)n;
    }
    esp_image_header_t hdr;
    memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != ESP_IMAGE_HEADER_MAGIC || hdr.chip_id != ESP_CHIP_ID_ESP32S3) {
        fail(err, err_len, "That file is not firmware for this phone. Choose the firmware.bin from the PlatformIO build.");
        ret = ESP_ERR_INVALID_ARG;
        goto done;
    }
    if (sip_call_state() != CALL_IDLE) {
        fail(err, err_len, "Hang up the call first.");
        ret = ESP_ERR_INVALID_STATE;
        goto done;
    }

    ret = esp_ota_begin(part, (size_t)req->content_len, &handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "begin failed: %s", esp_err_to_name(ret));
        fail(err, err_len, "The phone could not start the update. Try again.");
        goto done;
    }
    began = true;
    size_t got = 0;
    ret = esp_ota_write(handle, buf, filled);
    got = filled;
    timeouts = 0;
    int n = 0;
    while (ret == ESP_OK && got < (size_t)req->content_len) {
        if (sip_call_state() != CALL_IDLE) {
            fail(err, err_len, "Hang up the call first.");
            ret = ESP_ERR_INVALID_STATE;
            goto done;
        }
        const size_t want = (size_t)req->content_len - got;
        n = httpd_req_recv(req, (char *)buf, want > OTA_CHUNK ? OTA_CHUNK : want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts > 60) {
                fail(err, err_len, "The upload stalled. Try again.");
                ret = ESP_FAIL;
                goto done;
            }
            continue;
        }
        timeouts = 0;
        if (n <= 0) {
            fail(err, err_len, "The upload stopped. Try again.");
            ret = ESP_FAIL;
            goto done;
        }
        ret = esp_ota_write(handle, buf, (size_t)n);
        got += (size_t)n;
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "write failed: %s", esp_err_to_name(ret));
        fail(err, err_len, "The phone could not store the update. Try again.");
        goto done;
    }
    ret = esp_ota_end(handle);
    began = false;
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "image rejected: %s", esp_err_to_name(ret));
        fail(err, err_len, "That file is not a valid firmware image. Choose the firmware.bin from the PlatformIO build.");
        goto done;
    }
    esp_app_desc_t desc;
    if (esp_ota_get_partition_description(part, &desc) != ESP_OK || strcmp(desc.project_name, "kid_phone") != 0) {
        fail(err, err_len, "That file is not firmware for this phone. Choose the firmware.bin from the PlatformIO build.");
        ret = ESP_ERR_INVALID_ARG;
        goto done;
    }
    if (sip_call_state() != CALL_IDLE) {
        fail(err, err_len, "Hang up the call first.");
        ret = ESP_ERR_INVALID_STATE;
        goto done;
    }
    ret = esp_ota_set_boot_partition(part);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "set boot failed: %s", esp_err_to_name(ret));
        fail(err, err_len, "The phone could not switch to the new firmware. Try again.");
        goto done;
    }
    ESP_LOGI(TAG, "staged %s (%s) in %s, %u bytes", desc.version, desc.project_name, part->label, (unsigned)got);
    snprintf(err, err_len, "Installed %s. The phone restarts in a few seconds. If it never comes back on Wi-Fi, it returns to this version.",
             desc.version);
    ret = ESP_OK;

done:
    if (began) {
        esp_ota_abort(handle);
    }
    heap_caps_free(buf);
    return ret;
}
