#include "ring_store.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "ringtone.h"

static const char *TAG = "ring";

#define RING_MAGIC   0x4B525447u /* 'KRTG' */
#define RING_VERSION 1

typedef struct {
    uint32_t samples;
    char name[24];
} ring_slot_t;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t nslots;
    ring_slot_t slot[RING_CUSTOM_SLOTS];
} ring_toc_t;

static SemaphoreHandle_t s_mu;
static const esp_partition_t *s_part;
static ring_toc_t s_toc;
static bool s_toc_ok;

static void blank_toc(void)
{
    memset(&s_toc, 0, sizeof(s_toc));
    s_toc.magic = RING_MAGIC;
    s_toc.version = RING_VERSION;
    s_toc.nslots = RING_CUSTOM_SLOTS;
    s_toc_ok = true;
}

static const esp_partition_t *part(void)
{
    if (!s_part) {
        s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)RING_PART_SUBTYPE, "ringtones");
    }
    return s_part;
}

static void lock(void)
{
    if (!s_mu) {
        s_mu = xSemaphoreCreateMutex();
    }
    xSemaphoreTake(s_mu, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_mu);
}

static bool toc_write(void)
{
    const esp_partition_t *p = part();
    if (!p) {
        return false;
    }
    if (esp_partition_erase_range(p, 0, RING_TOC_BYTES) != ESP_OK) {
        return false;
    }
    return esp_partition_write(p, 0, &s_toc, sizeof(s_toc)) == ESP_OK;
}

static void toc_load(void)
{
    if (s_toc_ok) {
        return;
    }
    blank_toc();
    const esp_partition_t *p = part();
    if (!p) {
        ESP_LOGE(TAG, "no ringtones partition");
        s_toc_ok = false;
        return;
    }
    ring_toc_t t;
    if (esp_partition_read(p, 0, &t, sizeof(t)) != ESP_OK || t.magic != RING_MAGIC || t.version != RING_VERSION ||
        t.nslots != RING_CUSTOM_SLOTS) {
        blank_toc();
        return;
    }
    s_toc = t;
    s_toc_ok = true;
}

static uint32_t slot_off(int index)
{
    return RING_TOC_BYTES + (uint32_t)index * RING_SLOT_STRIDE;
}

static void copy_name(char *dst, const char *src)
{
    memset(dst, 0, 24);
    if (!src) {
        return;
    }
    size_t j = 0;
    for (size_t i = 0; src[i] && j < 23; i++) {
        const unsigned char c = (unsigned char)src[i];
        if (c >= 32 && c < 127) {
            dst[j++] = (char)c;
        }
    }
}

void ring_store_init(void)
{
    lock();
    toc_load();
    unlock();
}

bool ring_store_get(int index, char *name, size_t name_len, uint32_t *samples)
{
    if (name && name_len) {
        name[0] = '\0';
    }
    if (samples) {
        *samples = 0;
    }
    if (index < 0 || index >= RING_CUSTOM_SLOTS) {
        return false;
    }
    lock();
    toc_load();
    const uint32_t n = s_toc_ok ? s_toc.slot[index].samples : 0;
    if (name && name_len && s_toc_ok) {
        snprintf(name, name_len, "%s", s_toc.slot[index].name);
    }
    unlock();
    if (samples) {
        *samples = n;
    }
    return n > 0;
}

esp_err_t ring_store_write(int index, const char *name, const int16_t *pcm, uint32_t nsamples)
{
    if (index < 0 || index >= RING_CUSTOM_SLOTS || !pcm || nsamples == 0 || nsamples > RING_MAX_SAMPLES) {
        return ESP_ERR_INVALID_ARG;
    }
    if ((uint32_t)nsamples * 2u > RING_SLOT_STRIDE) {
        return ESP_ERR_INVALID_SIZE;
    }
    lock();
    if (!part()) {
        unlock();
        return ESP_ERR_NOT_FOUND;
    }
    toc_load();
    /* Mark the slot empty before the bytes change, so a power cut mid-write
     * cannot play a half-written sound. */
    s_toc.slot[index].samples = 0;
    copy_name(s_toc.slot[index].name, name);
    if (!toc_write()) {
        unlock();
        return ESP_FAIL;
    }
    const esp_partition_t *p = part();
    const uint32_t off = slot_off(index);
    esp_err_t err = esp_partition_erase_range(p, off, RING_SLOT_STRIDE);
    if (err == ESP_OK) {
        err = esp_partition_write(p, off, pcm, nsamples * 2u);
    }
    if (err == ESP_OK) {
        s_toc.slot[index].samples = nsamples;
        if (!toc_write()) {
            s_toc.slot[index].samples = 0;
            err = ESP_FAIL;
        }
    }
    unlock();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving sound %d failed: %s", index + 1, esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "saved sound %d, %u samples", index + 1, (unsigned)nsamples);
    }
    return err;
}

bool ring_store_read(int index, uint32_t start, int16_t *dst, uint32_t n)
{
    if (!dst || n == 0 || index < 0 || index >= RING_CUSTOM_SLOTS) {
        return false;
    }
    lock();
    toc_load();
    const uint32_t total = s_toc_ok ? s_toc.slot[index].samples : 0;
    const esp_partition_t *p = part();
    if (!p || total == 0) {
        unlock();
        return false;
    }
    bool ok = true;
    uint32_t done = 0;
    while (done < n) {
        const uint32_t idx = (start + done) % total;
        uint32_t chunk = total - idx;
        if (chunk > n - done) {
            chunk = n - done;
        }
        if (esp_partition_read(p, slot_off(index) + idx * 2u, dst + done, chunk * 2u) != ESP_OK) {
            ok = false;
            break;
        }
        done += chunk;
    }
    unlock();
    return ok;
}

esp_err_t ring_store_clear(int index)
{
    if (index < 0 || index >= RING_CUSTOM_SLOTS) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    if (!part()) {
        unlock();
        return ESP_ERR_NOT_FOUND;
    }
    toc_load();
    memset(&s_toc.slot[index], 0, sizeof(s_toc.slot[index]));
    esp_err_t err = toc_write() ? ESP_OK : ESP_FAIL;
    if (err == ESP_OK) {
        err = esp_partition_erase_range(part(), slot_off(index), RING_SLOT_STRIDE);
    }
    unlock();
    return err;
}

esp_err_t ring_store_erase_all(void)
{
    lock();
    const esp_partition_t *p = part();
    if (!p) {
        unlock();
        return ESP_ERR_NOT_FOUND;
    }
    const esp_err_t err = esp_partition_erase_range(p, 0, p->size);
    blank_toc();
    unlock();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "erasing ringtones failed: %s", esp_err_to_name(err));
    }
    return err;
}
