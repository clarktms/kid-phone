#include "ota_update.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "app_config.h"
#include "app_task.h"
#include "fw_version.h"
#include "health.h"
#include "schedule.h"
#include "sip.h"
#include "wifi.h"

static const char *TAG = "ota";

#define OTA_CHUNK 4096
#define OTA_MANIFEST_MAX 4096
#define OTA_HTTP_TIMEOUT_MS 20000
#define OTA_CHECK_WAIT_MS 25000
#define OTA_REBOOT_DELAY_MS 1500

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

/* ---------------------------------------------------------------------------
 * One-tap update from the public firmware site
 * ------------------------------------------------------------------------- */

static SemaphoreHandle_t s_lock;
static SemaphoreHandle_t s_check_done;
static SemaphoreHandle_t s_work;
static ota_remote_status_t s_status;
static ota_check_t s_check;
static volatile bool s_busy;
static volatile bool s_worker_started;

typedef enum {
    OTA_JOB_CHECK = 1,
    OTA_JOB_INSTALL,
} ota_job_t;

static volatile ota_job_t s_job;

static void current_version(char *out, size_t out_len)
{
    const esp_app_desc_t *d = esp_app_get_description();
    snprintf(out, out_len, "%s", (d && d->version[0]) ? d->version : APP_VERSION);
}

static void status_set_error(const char *msg)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_status.state = OTA_REMOTE_ERROR;
    s_status.progress_pct = 0;
    snprintf(s_status.error, sizeof(s_status.error), "%s", msg ? msg : "The update failed.");
    current_version(s_status.current_version, sizeof(s_status.current_version));
    xSemaphoreGive(s_lock);
}

static void status_set_progress(size_t written, size_t total)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_status.state = OTA_REMOTE_DOWNLOADING;
    s_status.bytes_written = written;
    s_status.total_bytes = total;
    if (total > 0) {
        unsigned pct = (unsigned)((written * 100ull) / total);
        s_status.progress_pct = pct > 100 ? 100 : (int)pct;
    } else {
        s_status.progress_pct = 0;
    }
    s_status.error[0] = '\0';
    xSemaphoreGive(s_lock);
}

void ota_remote_init(void)
{
    if (s_lock) {
        return;
    }
    s_lock = xSemaphoreCreateMutex();
    s_check_done = xSemaphoreCreateBinary();
    s_work = xSemaphoreCreateBinary();
    memset(&s_status, 0, sizeof(s_status));
    s_status.state = OTA_REMOTE_IDLE;
    current_version(s_status.current_version, sizeof(s_status.current_version));
}

bool ota_remote_busy(void)
{
    return s_busy;
}

const char *ota_remote_state_name(ota_remote_state_t state)
{
    switch (state) {
    case OTA_REMOTE_DOWNLOADING:
        return "downloading";
    case OTA_REMOTE_REBOOTING:
        return "rebooting";
    case OTA_REMOTE_ERROR:
        return "error";
    case OTA_REMOTE_IDLE:
    default:
        return "idle";
    }
}

void ota_remote_status(ota_remote_status_t *out)
{
    if (!out) {
        return;
    }
    ota_remote_init();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_status;
    current_version(out->current_version, sizeof(out->current_version));
    xSemaphoreGive(s_lock);
}

static bool url_host_ok(const char *url)
{
    static const char prefix[] = "https://" APP_OTA_HOST;
    const size_t n = sizeof(prefix) - 1;
    if (strncmp(url, prefix, n) != 0) {
        return false;
    }
    return url[n] == '/' || url[n] == '\0';
}

static bool path_safe(const char *path)
{
    if (!path || !path[0] || strstr(path, "..") || strchr(path, '\\') || strstr(path, "://")) {
        return false;
    }
    return true;
}

static bool resolve_bin_url(const char *path, char *out, size_t out_len)
{
    if (!path_safe(path)) {
        return false;
    }
    if (strncmp(path, "https://", 8) == 0) {
        if (!url_host_ok(path) || strlen(path) + 1 > out_len) {
            return false;
        }
        snprintf(out, out_len, "%s", path);
        return true;
    }
    if (path[0] == '/') {
        if (snprintf(out, out_len, "https://%s%s", APP_OTA_HOST, path) >= (int)out_len) {
            return false;
        }
        return url_host_ok(out);
    }
    if (snprintf(out, out_len, "%s%s", APP_OTA_FIRMWARE_BASE, path) >= (int)out_len) {
        return false;
    }
    return url_host_ok(out);
}

static const char *manifest_app_path(const cJSON *root)
{
    const cJSON *builds = cJSON_GetObjectItem(root, "builds");
    if (!cJSON_IsArray(builds)) {
        return "kid_phone_app.bin";
    }
    const cJSON *build = NULL;
    cJSON_ArrayForEach(build, builds) {
        const cJSON *parts = cJSON_GetObjectItem(build, "parts");
        if (!cJSON_IsArray(parts)) {
            continue;
        }
        const cJSON *part = NULL;
        cJSON_ArrayForEach(part, parts) {
            const cJSON *path = cJSON_GetObjectItem(part, "path");
            if (!cJSON_IsString(path) || !path->valuestring) {
                continue;
            }
            const char *p = path->valuestring;
            const char *slash = strrchr(p, '/');
            const char *name = slash ? slash + 1 : p;
            if (strcmp(name, "kid_phone_app.bin") == 0) {
                return p;
            }
        }
    }
    return "kid_phone_app.bin";
}

static void tls_fail_msg(char *err, size_t err_len, const char *fallback)
{
    if (!wifi_is_connected()) {
        fail(err, err_len, "The phone is not on Wi-Fi. Connect it, then try again.");
        return;
    }
    if (!schedule_time_synced()) {
        fail(err, err_len, "The phone clock is not set yet. Wait a minute and try again.");
        return;
    }
    fail(err, err_len, fallback);
}

static esp_http_client_handle_t https_open(const char *url, int *status, int *content_len, char *err, size_t err_len)
{
    *status = 0;
    *content_len = -1;
    if (!url_host_ok(url)) {
        fail(err, err_len, "The update address is not allowed.");
        return NULL;
    }
    if (!wifi_is_connected()) {
        fail(err, err_len, "The phone is not on Wi-Fi. Connect it, then try again.");
        return NULL;
    }
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = OTA_HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        fail(err, err_len, "The phone is low on memory. Try again.");
        return NULL;
    }
    esp_http_client_set_header(c, "User-Agent", APP_SIP_USER_AGENT);
    esp_http_client_set_header(c, "Accept-Encoding", "identity");
    esp_err_t e = esp_http_client_open(c, 0);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "open %s failed: %s", url, esp_err_to_name(e));
        tls_fail_msg(err, err_len, "Could not reach the update site. Check Wi-Fi and try again.");
        esp_http_client_cleanup(c);
        return NULL;
    }
    const int hdr = esp_http_client_fetch_headers(c);
    if (hdr < 0) {
        tls_fail_msg(err, err_len, "The update site did not answer. Try again.");
        esp_http_client_close(c);
        esp_http_client_cleanup(c);
        return NULL;
    }
    *status = esp_http_client_get_status_code(c);
    *content_len = hdr;
    if (*status != 200) {
        ESP_LOGW(TAG, "GET %s -> %d", url, *status);
        snprintf(err, err_len, "The update site answered with HTTP %d.", *status);
        esp_http_client_close(c);
        esp_http_client_cleanup(c);
        return NULL;
    }
    return c;
}

static void https_close(esp_http_client_handle_t c)
{
    if (!c) {
        return;
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
}

static bool fetch_manifest(ota_check_t *out, char *err, size_t err_len)
{
    memset(out, 0, sizeof(*out));
    current_version(out->current_version, sizeof(out->current_version));

#ifdef APP_HW_ADAPTER
    fail(err, err_len, "This adapter updates from a firmware file on this page.");
    return false;
#endif

    int status = 0, content_len = -1;
    esp_http_client_handle_t c = https_open(APP_OTA_MANIFEST_URL, &status, &content_len, err, err_len);
    if (!c) {
        return false;
    }
    char *body = heap_caps_malloc(OTA_MANIFEST_MAX + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!body) {
        body = malloc(OTA_MANIFEST_MAX + 1);
    }
    if (!body) {
        https_close(c);
        fail(err, err_len, "The phone is low on memory. Try again.");
        return false;
    }
    size_t got = 0;
    while (got < OTA_MANIFEST_MAX) {
        const int n = esp_http_client_read(c, body + got, OTA_MANIFEST_MAX - got);
        if (n < 0) {
            free(body);
            https_close(c);
            fail(err, err_len, "The update list download stopped. Try again.");
            return false;
        }
        if (n == 0) {
            break;
        }
        got += (size_t)n;
    }
    https_close(c);
    if (got == 0 || got >= OTA_MANIFEST_MAX) {
        free(body);
        fail(err, err_len, "The update list was empty or too large.");
        return false;
    }
    body[got] = '\0';
    cJSON *root = cJSON_ParseWithLength(body, got);
    free(body);
    if (!root) {
        fail(err, err_len, "The update list could not be read.");
        return false;
    }
    const cJSON *ver = cJSON_GetObjectItem(root, "version");
    int maj = 0, min = 0, pat = 0;
    if (!cJSON_IsString(ver) || !fw_version_parse(ver->valuestring, &maj, &min, &pat)) {
        cJSON_Delete(root);
        fail(err, err_len, "The update list has no version.");
        return false;
    }
    snprintf(out->latest_version, sizeof(out->latest_version), "%s", ver->valuestring);
    if (!resolve_bin_url(manifest_app_path(root), out->bin_url, sizeof(out->bin_url))) {
        cJSON_Delete(root);
        fail(err, err_len, "The update list has no firmware file.");
        return false;
    }
    cJSON_Delete(root);
    out->update_available = fw_version_cmp(out->latest_version, out->current_version) > 0;
    ESP_LOGI(TAG, "manifest %s (running %s), bin %s", out->latest_version, out->current_version, out->bin_url);
    return true;
}

static bool refuse_if_busy_phone(char *err, size_t err_len)
{
    if (sip_call_state() != CALL_IDLE) {
        fail(err, err_len, "Hang up the call first.");
        return true;
    }
    return false;
}

static bool download_and_flash(const char *bin_url, char *err, size_t err_len)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) {
        fail(err, err_len, "This phone has no second firmware slot. Update it once from USB.");
        return false;
    }

    int status = 0, content_len = -1;
    esp_http_client_handle_t c = https_open(bin_url, &status, &content_len, err, err_len);
    if (!c) {
        return false;
    }
    if (content_len > 0 && ((size_t)content_len <= sizeof(esp_image_header_t) || (size_t)content_len > part->size)) {
        https_close(c);
        fail(err, err_len, "The update file is the wrong size.");
        return false;
    }

    uint8_t *buf = heap_caps_malloc(OTA_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) {
        https_close(c);
        fail(err, err_len, "The phone is low on memory. Try again.");
        return false;
    }

    const size_t total = content_len > 0 ? (size_t)content_len : 0;
    status_set_progress(0, total);

    esp_err_t ret = ESP_OK;
    esp_ota_handle_t handle = 0;
    bool began = false;
    size_t filled = 0;
    while (filled < sizeof(esp_image_header_t)) {
        const int n = esp_http_client_read(c, (char *)buf + filled, OTA_CHUNK - filled);
        if (n < 0) {
            fail(err, err_len, "The firmware download stopped. Try again.");
            ret = ESP_FAIL;
            goto done;
        }
        if (n == 0) {
            fail(err, err_len, "The firmware download ended too soon. Try again.");
            ret = ESP_FAIL;
            goto done;
        }
        filled += (size_t)n;
    }
    esp_image_header_t hdr;
    memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != ESP_IMAGE_HEADER_MAGIC || hdr.chip_id != ESP_CHIP_ID_ESP32S3) {
        fail(err, err_len, "That download is not firmware for this phone.");
        ret = ESP_ERR_INVALID_ARG;
        goto done;
    }
    if (refuse_if_busy_phone(err, err_len)) {
        ret = ESP_ERR_INVALID_STATE;
        goto done;
    }

    ret = esp_ota_begin(part, total ? total : OTA_SIZE_UNKNOWN, &handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "begin failed: %s", esp_err_to_name(ret));
        fail(err, err_len, "The phone could not start the update. Try again.");
        goto done;
    }
    began = true;
    size_t got = 0;
    ret = esp_ota_write(handle, buf, filled);
    got = filled;
    status_set_progress(got, total);
    while (ret == ESP_OK) {
        if (refuse_if_busy_phone(err, err_len)) {
            ret = ESP_ERR_INVALID_STATE;
            goto done;
        }
        if (total && got >= total) {
            break;
        }
        const size_t want = total ? (total - got) : OTA_CHUNK;
        const int n = esp_http_client_read(c, (char *)buf, want > OTA_CHUNK ? OTA_CHUNK : want);
        if (n < 0) {
            fail(err, err_len, "The firmware download stopped. Try again.");
            ret = ESP_FAIL;
            goto done;
        }
        if (n == 0) {
            break;
        }
        if (got + (size_t)n > part->size) {
            fail(err, err_len, "The update file is the wrong size.");
            ret = ESP_ERR_INVALID_SIZE;
            goto done;
        }
        ret = esp_ota_write(handle, buf, (size_t)n);
        got += (size_t)n;
        status_set_progress(got, total ? total : got);
    }
    https_close(c);
    c = NULL;
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "write failed: %s", esp_err_to_name(ret));
        fail(err, err_len, "The phone could not store the update. Try again.");
        goto done;
    }
    if (total && got != total) {
        fail(err, err_len, "The firmware download ended too soon. Try again.");
        ret = ESP_FAIL;
        goto done;
    }
    if (got <= sizeof(esp_image_header_t)) {
        fail(err, err_len, "The firmware download ended too soon. Try again.");
        ret = ESP_FAIL;
        goto done;
    }
    ret = esp_ota_end(handle);
    began = false;
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "image rejected: %s", esp_err_to_name(ret));
        fail(err, err_len, "That download is not a valid firmware image.");
        goto done;
    }
    esp_app_desc_t desc;
    if (esp_ota_get_partition_description(part, &desc) != ESP_OK || strcmp(desc.project_name, "kid_phone") != 0) {
        fail(err, err_len, "That download is not firmware for this phone.");
        ret = ESP_ERR_INVALID_ARG;
        goto done;
    }
    if (refuse_if_busy_phone(err, err_len)) {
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
    status_set_progress(got, total ? total : got);
    ret = ESP_OK;

done:
    if (began) {
        esp_ota_abort(handle);
    }
    https_close(c);
    heap_caps_free(buf);
    return ret == ESP_OK;
}

static void run_check_job(void)
{
    char err[160];
    err[0] = '\0';
    ota_check_t result;
    const bool ok = fetch_manifest(&result, err, sizeof(err));
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_check = result;
    if (!ok) {
        snprintf(s_check.error, sizeof(s_check.error), "%s", err[0] ? err : "Could not check for an update.");
        current_version(s_check.current_version, sizeof(s_check.current_version));
    }
    xSemaphoreGive(s_lock);
    s_busy = false;
    xSemaphoreGive(s_check_done);
}

static void run_install_job(void)
{
    char err[160];
    err[0] = '\0';
    ota_check_t info;
    if (!fetch_manifest(&info, err, sizeof(err))) {
        status_set_error(err);
        s_busy = false;
        return;
    }
    if (!info.update_available) {
        status_set_error("This phone is already up to date.");
        s_busy = false;
        return;
    }
    if (!download_and_flash(info.bin_url, err, sizeof(err))) {
        status_set_error(err[0] ? err : "The update failed.");
        s_busy = false;
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_status.state = OTA_REMOTE_REBOOTING;
    s_status.progress_pct = 100;
    s_status.error[0] = '\0';
    xSemaphoreGive(s_lock);
    vTaskDelay(pdMS_TO_TICKS(OTA_REBOOT_DELAY_MS));
    health_restart("ota");
}

static void ota_worker(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_work, portMAX_DELAY);
        const ota_job_t job = s_job;
        if (job == OTA_JOB_CHECK) {
            run_check_job();
        } else if (job == OTA_JOB_INSTALL) {
            run_install_job();
        }
    }
}

static bool ensure_worker(char *err, size_t err_len)
{
    if (s_worker_started) {
        return true;
    }
    /* Internal RAM: this task writes the OTA slot, which turns the cache off.
     * TLS handshake also needs a stack larger than the HTTP server's 8 KB. */
    if (app_task_create(ota_worker, "ota_net", APP_OTA_STACK, NULL, 4, NULL, 0, APP_TASK_INTERNAL) != pdPASS) {
        fail(err, err_len, "The phone is low on memory. Try again.");
        return false;
    }
    s_worker_started = true;
    return true;
}

esp_err_t ota_check_update(ota_check_t *out)
{
    ota_remote_init();
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    current_version(out->current_version, sizeof(out->current_version));
    if (s_busy) {
        fail(out->error, sizeof(out->error), "An update is already running.");
        return ESP_ERR_INVALID_STATE;
    }
    if (!wifi_is_connected()) {
        fail(out->error, sizeof(out->error), "The phone is not on Wi-Fi. Connect it, then try again.");
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_check_done, 0);
    char err[160];
    if (!ensure_worker(err, sizeof(err))) {
        fail(out->error, sizeof(out->error), err);
        return ESP_ERR_NO_MEM;
    }
    s_busy = true;
    s_job = OTA_JOB_CHECK;
    xSemaphoreGive(s_work);
    if (xSemaphoreTake(s_check_done, pdMS_TO_TICKS(OTA_CHECK_WAIT_MS)) != pdTRUE) {
        fail(out->error, sizeof(out->error), "The update check timed out. Try again.");
        return ESP_ERR_TIMEOUT;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_check;
    xSemaphoreGive(s_lock);
    return out->error[0] ? ESP_FAIL : ESP_OK;
}

esp_err_t ota_start_install(char *err, size_t err_len)
{
    ota_remote_init();
    if (s_busy) {
        fail(err, err_len, "An update is already running.");
        return ESP_ERR_INVALID_STATE;
    }
    if (sip_call_state() != CALL_IDLE) {
        fail(err, err_len, "Hang up the call first.");
        return ESP_ERR_INVALID_STATE;
    }
    if (!wifi_is_connected()) {
        fail(err, err_len, "The phone is not on Wi-Fi. Connect it, then try again.");
        return ESP_ERR_INVALID_STATE;
    }
#ifdef APP_HW_ADAPTER
    fail(err, err_len, "This adapter updates from a firmware file on this page.");
    return ESP_ERR_NOT_SUPPORTED;
#endif
    if (!ensure_worker(err, err_len)) {
        return ESP_ERR_NO_MEM;
    }
    s_busy = true;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_status.state = OTA_REMOTE_DOWNLOADING;
    s_status.progress_pct = 0;
    s_status.bytes_written = 0;
    s_status.total_bytes = 0;
    s_status.error[0] = '\0';
    current_version(s_status.current_version, sizeof(s_status.current_version));
    xSemaphoreGive(s_lock);
    s_job = OTA_JOB_INSTALL;
    xSemaphoreGive(s_work);
    return ESP_OK;
}
