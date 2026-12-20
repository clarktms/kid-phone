#include "ring_store.h"

#include <stdio.h>
#include <string.h>

#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "ringtone.h"

static const char *TAG = "ring";

#define RING_MAGIC   0x4B525447u /* 'KRTG' */
#define RING_VERSION 2
#define RING_V1      1

typedef struct {
    uint32_t samples;
    char name[24];
} ring_slot_v1_t;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t nslots;
    ring_slot_v1_t slot[RING_CUSTOM_SLOTS];
} ring_toc_v1_t;

typedef struct {
    uint32_t bytes;
    uint32_t samples;
    uint16_t kind;
    uint16_t rate;
    char name[24];
} ring_slot_v2_t;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t nslots;
    ring_slot_v2_t slot[RING_CUSTOM_SLOTS];
} ring_toc_v2_t;

static SemaphoreHandle_t s_mu;
static const esp_partition_t *s_part;
static ring_toc_v1_t s_v1;
static ring_toc_v2_t s_v2;
static int s_ver;
static bool s_loaded;
static bool s_flash_blank;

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

static void blank_v2(void)
{
    memset(&s_v2, 0, sizeof(s_v2));
    s_v2.magic = RING_MAGIC;
    s_v2.version = RING_VERSION;
    s_v2.nslots = RING_CUSTOM_SLOTS;
    s_ver = RING_VERSION;
}

static uint32_t slot_off_ver(int index, int ver)
{
    const uint32_t stride = ver == RING_V1 ? RING_V1_SLOT_STRIDE : RING_SLOT_STRIDE;
    return RING_TOC_BYTES + (uint32_t)index * stride;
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

static bool toc_write(void)
{
    const esp_partition_t *p = part();
    if (!p || s_ver != RING_VERSION) {
        return false;
    }
    if (esp_partition_erase_range(p, 0, RING_TOC_BYTES) != ESP_OK) {
        return false;
    }
    return esp_partition_write(p, 0, &s_v2, sizeof(s_v2)) == ESP_OK;
}

static esp_err_t erase_span(const esp_partition_t *p, uint32_t off, uint32_t len)
{
    while (len) {
        const uint32_t n = len > 0x10000u ? 0x10000u : len;
        const esp_err_t err = esp_partition_erase_range(p, off, n);
        if (err != ESP_OK) {
            return err;
        }
        off += n;
        len -= n;
        vTaskDelay(1);
    }
    return ESP_OK;
}

static esp_err_t write_span(const esp_partition_t *p, uint32_t off, const void *src, uint32_t len)
{
    const uint8_t *b = src;
    while (len) {
        const uint32_t n = len > 0x10000u ? 0x10000u : len;
        const esp_err_t err = esp_partition_write(p, off, b, n);
        if (err != ESP_OK) {
            return err;
        }
        off += n;
        b += n;
        len -= n;
        vTaskDelay(1);
    }
    return ESP_OK;
}

static bool slot_room(int index, uint32_t nbytes)
{
    const esp_partition_t *p = part();
    if (!p || index < 0 || index >= RING_CUSTOM_SLOTS || nbytes == 0 || nbytes > RING_SLOT_STRIDE) {
        return false;
    }
    const uint32_t off = slot_off_ver(index, RING_VERSION);
    return off + RING_SLOT_STRIDE <= p->size && nbytes <= RING_SLOT_STRIDE;
}

/* Caller holds the lock. Slot is already marked empty in the TOC. */
static esp_err_t write_bytes_locked(int index, const void *data, uint32_t nbytes)
{
    const esp_partition_t *p = part();
    if (!slot_room(index, nbytes) || !p) {
        if (p && p->size < RING_PART_SIZE) {
            ESP_LOGE(TAG, "ringtone partition is %u bytes, this software expects %u. Flash the partition table with the app.",
                     (unsigned)p->size, (unsigned)RING_PART_SIZE);
        }
        return ESP_ERR_INVALID_SIZE;
    }
    const uint32_t off = slot_off_ver(index, RING_VERSION);
    esp_err_t err = erase_span(p, off, RING_SLOT_STRIDE);
    if (err == ESP_OK) {
        err = write_span(p, off, data, nbytes);
    }
    return err;
}

static esp_err_t mark_empty(int index, const char *name)
{
    s_v2.slot[index].kind = 0;
    s_v2.slot[index].bytes = 0;
    s_v2.slot[index].samples = 0;
    s_v2.slot[index].rate = 0;
    copy_name(s_v2.slot[index].name, name);
    return toc_write() ? ESP_OK : ESP_FAIL;
}

static void finish_slot(int index, uint16_t kind, uint32_t bytes, uint32_t samples, uint32_t rate)
{
    s_v2.slot[index].kind = kind;
    s_v2.slot[index].bytes = bytes;
    s_v2.slot[index].samples = samples;
    s_v2.slot[index].rate = (uint16_t)rate;
}

static bool load_toc(void)
{
    if (s_loaded) {
        return s_ver == RING_V1 || s_ver == RING_VERSION;
    }
    s_loaded = true;
    blank_v2();
    const esp_partition_t *p = part();
    if (!p) {
        ESP_LOGE(TAG, "no ringtones partition");
        s_ver = 0;
        return false;
    }
    if (p->size < RING_PART_SIZE) {
        ESP_LOGW(TAG, "ringtone partition is %u bytes; this software expects %u", (unsigned)p->size, (unsigned)RING_PART_SIZE);
    }
    uint8_t raw[sizeof(ring_toc_v2_t)];
    if (esp_partition_read(p, 0, raw, sizeof(raw)) != ESP_OK) {
        blank_v2();
        s_flash_blank = false;
        return true;
    }
    uint32_t magic = 0;
    uint16_t ver = 0, nslots = 0;
    memcpy(&magic, raw, 4);
    memcpy(&ver, raw + 4, 2);
    memcpy(&nslots, raw + 6, 2);
    if (magic == RING_MAGIC && ver == RING_VERSION && nslots == RING_CUSTOM_SLOTS) {
        memcpy(&s_v2, raw, sizeof(s_v2));
        s_ver = RING_VERSION;
        s_flash_blank = false;
        return true;
    }
    if (magic == RING_MAGIC && ver == RING_V1 && nslots == RING_CUSTOM_SLOTS && sizeof(ring_toc_v1_t) <= sizeof(raw)) {
        memcpy(&s_v1, raw, sizeof(s_v1));
        s_ver = RING_V1;
        s_flash_blank = false;
        return true;
    }
    blank_v2();
    s_flash_blank = true;
    return true;
}

static bool flash_read_abs(uint32_t addr, void *dst, uint32_t len)
{
    uint8_t *b = dst;
    while (len) {
        const uint32_t n = len > 0x10000u ? 0x10000u : len;
        if (esp_flash_read(esp_flash_default_chip, b, addr, n) != ESP_OK) {
            return false;
        }
        addr += n;
        b += n;
        len -= n;
        /* A multi-megabyte copy at boot has to let the idle task run, or the
         * task watchdog resets the phone in the middle of it. */
        vTaskDelay(1);
    }
    return true;
}

static void *spiram_alloc(uint32_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) {
        p = heap_caps_malloc(n, MALLOC_CAP_8BIT);
    }
    return p;
}

/* 0.8.2 and 0.8.3 stored sounds at 0x800000. The new partition starts at
 * 0xB60000, which overlaps the tail of the old fourth slot, so every slot
 * is read before anything here is erased. New slots 1-3 sit past that old
 * slot; they are written first so a power cut before the overlapping write
 * still leaves the old bytes readable for another try. The table of contents
 * is written last, and only after the files, so a blank table means "try
 * the old address again". */
static void migrate_old_address(void)
{
    uint8_t raw[sizeof(ring_toc_v2_t)];
    if (!flash_read_abs(RING_OLD_PART_OFFSET, raw, sizeof(raw))) {
        ESP_LOGW(TAG, "could not read the previous ringtone area");
        return;
    }
    uint32_t magic = 0;
    uint16_t ver = 0, nslots = 0;
    memcpy(&magic, raw, 4);
    memcpy(&ver, raw + 4, 2);
    memcpy(&nslots, raw + 6, 2);
    if (magic != RING_MAGIC || nslots != RING_CUSTOM_SLOTS || (ver != RING_VERSION && ver != RING_V1)) {
        return;
    }
    uint8_t *data[RING_CUSTOM_SLOTS] = {0};
    uint32_t nbytes[RING_CUSTOM_SLOTS] = {0};
    uint32_t samples[RING_CUSTOM_SLOTS] = {0};
    uint16_t kind[RING_CUSTOM_SLOTS] = {0};
    uint16_t rate[RING_CUSTOM_SLOTS] = {0};
    char names[RING_CUSTOM_SLOTS][24];
    memset(names, 0, sizeof(names));
    bool ok = true;
    if (ver == RING_V1) {
        ring_toc_v1_t old;
        memcpy(&old, raw, sizeof(old));
        for (int i = 0; i < RING_CUSTOM_SLOTS && ok; i++) {
            const uint32_t n = old.slot[i].samples;
            if (n == 0) {
                continue;
            }
            const uint32_t bytes = n * 2u;
            const uint32_t off = slot_off_ver(i, RING_V1);
            if (n > RING_RATE * 8u || off + bytes > RING_V1_PART_SIZE) {
                ESP_LOGW(TAG, "skipping previous sound %d", i + 1);
                continue;
            }
            data[i] = spiram_alloc(bytes);
            if (!data[i] || !flash_read_abs(RING_OLD_PART_OFFSET + off, data[i], bytes)) {
                ok = false;
                break;
            }
            nbytes[i] = bytes;
            samples[i] = n;
            kind[i] = RING_KIND_PCM;
            rate[i] = RING_RATE;
            memcpy(names[i], old.slot[i].name, 23);
        }
    } else {
        ring_toc_v2_t old;
        memcpy(&old, raw, sizeof(old));
        for (int i = 0; i < RING_CUSTOM_SLOTS && ok; i++) {
            const uint32_t bytes = old.slot[i].bytes;
            if (old.slot[i].kind == 0 || bytes == 0) {
                continue;
            }
            const uint32_t off = slot_off_ver(i, RING_VERSION);
            if ((old.slot[i].kind != RING_KIND_PCM && old.slot[i].kind != RING_KIND_MP3) || bytes > RING_FILE_MAX ||
                off + bytes > RING_OLD_PART_SIZE) {
                ESP_LOGW(TAG, "skipping previous sound %d", i + 1);
                continue;
            }
            data[i] = spiram_alloc(bytes);
            if (!data[i] || !flash_read_abs(RING_OLD_PART_OFFSET + off, data[i], bytes)) {
                ok = false;
                break;
            }
            nbytes[i] = bytes;
            samples[i] = old.slot[i].samples;
            kind[i] = old.slot[i].kind;
            rate[i] = old.slot[i].rate;
            memcpy(names[i], old.slot[i].name, 23);
        }
    }
    if (!ok) {
        ESP_LOGE(TAG, "could not read the previous sounds; they stay at the old address until the next boot");
        for (int i = 0; i < RING_CUSTOM_SLOTS; i++) {
            free(data[i]);
        }
        return;
    }
    int moved = 0;
    blank_v2();
    /* High slots first: they do not overlap the old fourth sound. */
    for (int i = RING_CUSTOM_SLOTS - 1; i >= 0 && ok; i--) {
        if (!data[i]) {
            continue;
        }
        if (write_bytes_locked(i, data[i], nbytes[i]) != ESP_OK) {
            ok = false;
            break;
        }
        copy_name(s_v2.slot[i].name, names[i]);
        finish_slot(i, kind[i], nbytes[i], samples[i], rate[i]);
        moved++;
    }
    if (ok && !toc_write()) {
        ok = false;
    }
    for (int i = 0; i < RING_CUSTOM_SLOTS; i++) {
        free(data[i]);
    }
    if (!ok) {
        ESP_LOGE(TAG, "could not finish moving the previous sounds");
        blank_v2();
        return;
    }
    s_flash_blank = false;
    if (moved) {
        ESP_LOGI(TAG, "moved %d saved sound%s from the previous firmware", moved, moved == 1 ? "" : "s");
    }
}

/* Copy 0.8.2 PCM slots into the 0.8.3 layout. The new slot 0 covers every
 * old slot, so the PCM is read into RAM before anything is erased. */
static bool migrate_v1(void)
{
    int16_t *pcm[RING_CUSTOM_SLOTS] = {0};
    uint32_t nsam[RING_CUSTOM_SLOTS] = {0};
    char names[RING_CUSTOM_SLOTS][24];
    memset(names, 0, sizeof(names));
    const esp_partition_t *p = part();
    if (!p || s_ver != RING_V1) {
        return false;
    }
    for (int i = 0; i < RING_CUSTOM_SLOTS; i++) {
        const uint32_t n = s_v1.slot[i].samples;
        if (n == 0) {
            continue;
        }
        if (n > RING_RATE * 8u || slot_off_ver(i, RING_V1) + n * 2u > RING_V1_PART_SIZE) {
            ESP_LOGW(TAG, "skipping saved sound %d", i + 1);
            continue;
        }
        pcm[i] = heap_caps_malloc(n * 2u, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!pcm[i]) {
            pcm[i] = heap_caps_malloc(n * 2u, MALLOC_CAP_8BIT);
        }
        if (!pcm[i] || esp_partition_read(p, slot_off_ver(i, RING_V1), pcm[i], n * 2u) != ESP_OK) {
            ESP_LOGE(TAG, "could not move saved sound %d", i + 1);
            for (int k = 0; k < RING_CUSTOM_SLOTS; k++) {
                free(pcm[k]);
            }
            return false;
        }
        memcpy(names[i], s_v1.slot[i].name, 24);
        names[i][23] = '\0';
        nsam[i] = n;
    }
    blank_v2();
    if (!toc_write()) {
        for (int k = 0; k < RING_CUSTOM_SLOTS; k++) {
            free(pcm[k]);
        }
        s_ver = RING_V1;
        return false;
    }
    for (int i = 0; i < RING_CUSTOM_SLOTS; i++) {
        if (!pcm[i]) {
            continue;
        }
        if (mark_empty(i, names[i]) == ESP_OK &&
            write_bytes_locked(i, pcm[i], nsam[i] * 2u) == ESP_OK) {
            finish_slot(i, RING_KIND_PCM, nsam[i] * 2u, nsam[i], RING_RATE);
            if (!toc_write()) {
                s_v2.slot[i].kind = 0;
                s_v2.slot[i].bytes = 0;
                s_v2.slot[i].samples = 0;
            }
        }
        free(pcm[i]);
        pcm[i] = NULL;
    }
    ESP_LOGI(TAG, "moved saved sounds into the larger ringtone area");
    return true;
}

static bool ensure_v2(void)
{
    if (!load_toc()) {
        return false;
    }
    if (s_ver == RING_VERSION) {
        return true;
    }
    if (s_ver == RING_V1) {
        return migrate_v1();
    }
    return false;
}

static void info_from_current(int index, ring_slot_info_t *info)
{
    memset(info, 0, sizeof(*info));
    if (s_ver == RING_V1) {
        const uint32_t n = s_v1.slot[index].samples;
        if (n == 0 || n > RING_RATE * 8u) {
            return;
        }
        info->kind = RING_KIND_PCM;
        info->samples = n;
        info->bytes = n * 2u;
        info->rate = RING_RATE;
        memcpy(info->name, s_v1.slot[index].name, 23);
        return;
    }
    if (s_ver != RING_VERSION) {
        return;
    }
    const ring_slot_v2_t *s = &s_v2.slot[index];
    if (s->bytes == 0 || s->samples == 0 || s->bytes > RING_SLOT_STRIDE) {
        return;
    }
    if (s->kind != RING_KIND_PCM && s->kind != RING_KIND_MP3) {
        return;
    }
    if (s->kind == RING_KIND_PCM && (s->rate != RING_RATE || s->bytes != s->samples * 2u)) {
        return;
    }
    if (s->kind == RING_KIND_MP3 && (s->rate < 8000 || s->rate > 48000)) {
        return;
    }
    info->kind = s->kind;
    info->bytes = s->bytes;
    info->samples = s->samples;
    info->rate = s->rate;
    memcpy(info->name, s->name, 23);
}

void ring_store_init(void)
{
    lock();
    if (!load_toc()) {
        unlock();
        return;
    }
    if (s_flash_blank) {
        migrate_old_address();
    } else if (s_ver == RING_V1) {
        if (!migrate_v1()) {
            ESP_LOGW(TAG, "older sounds stay in the small slots until the next upload");
        }
    }
    unlock();
}

bool ring_store_info(int index, ring_slot_info_t *info)
{
    if (!info) {
        return false;
    }
    memset(info, 0, sizeof(*info));
    if (index < 0 || index >= RING_CUSTOM_SLOTS) {
        return false;
    }
    lock();
    load_toc();
    info_from_current(index, info);
    unlock();
    return info->kind != 0;
}

bool ring_store_get(int index, char *name, size_t name_len, uint32_t *samples)
{
    ring_slot_info_t info;
    const bool ok = ring_store_info(index, &info);
    if (name && name_len) {
        snprintf(name, name_len, "%s", info.name);
    }
    if (samples) {
        *samples = info.samples;
    }
    return ok;
}

static esp_err_t write_common(int index, const char *name, const void *data, uint32_t nbytes, uint16_t kind,
                              uint32_t samples, uint32_t rate)
{
    if (index < 0 || index >= RING_CUSTOM_SLOTS || !data || samples == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    if (!ensure_v2()) {
        unlock();
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = mark_empty(index, name);
    if (err == ESP_OK) {
        err = write_bytes_locked(index, data, nbytes);
    }
    if (err == ESP_OK) {
        finish_slot(index, kind, nbytes, samples, rate);
        if (!toc_write()) {
            s_v2.slot[index].kind = 0;
            s_v2.slot[index].bytes = 0;
            s_v2.slot[index].samples = 0;
            err = ESP_FAIL;
        }
    }
    unlock();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving sound %d failed: %s", index + 1, esp_err_to_name(err));
    } else if (kind == RING_KIND_MP3) {
        ESP_LOGI(TAG, "saved MP3 %d, %u bytes", index + 1, (unsigned)nbytes);
    } else {
        ESP_LOGI(TAG, "saved sound %d, %u samples", index + 1, (unsigned)samples);
    }
    return err;
}

esp_err_t ring_store_write_pcm(int index, const char *name, const int16_t *pcm, uint32_t nsamples)
{
    if (!pcm || nsamples == 0 || nsamples > RING_WAV_MAX_SAMPLES) {
        return ESP_ERR_INVALID_ARG;
    }
    return write_common(index, name, pcm, nsamples * 2u, RING_KIND_PCM, nsamples, RING_RATE);
}

esp_err_t ring_store_write_mp3(int index, const char *name, const uint8_t *mp3, uint32_t nbytes, uint32_t src_samples,
                               uint32_t src_rate)
{
    if (!mp3 || nbytes > RING_FILE_MAX || src_rate < 8000 || src_rate > 48000) {
        return ESP_ERR_INVALID_ARG;
    }
    return write_common(index, name, mp3, nbytes, RING_KIND_MP3, src_samples, src_rate);
}

bool ring_store_read(int index, uint32_t start, int16_t *dst, uint32_t n)
{
    if (!dst || n == 0 || index < 0 || index >= RING_CUSTOM_SLOTS) {
        return false;
    }
    lock();
    load_toc();
    ring_slot_info_t info;
    info_from_current(index, &info);
    const esp_partition_t *p = part();
    const int ver = s_ver;
    if (!p || info.kind != RING_KIND_PCM || info.samples == 0) {
        unlock();
        return false;
    }
    bool ok = true;
    uint32_t done = 0;
    const uint32_t total = info.samples;
    while (done < n) {
        const uint32_t idx = (start + done) % total;
        uint32_t chunk = total - idx;
        if (chunk > n - done) {
            chunk = n - done;
        }
        if (esp_partition_read(p, slot_off_ver(index, ver) + idx * 2u, dst + done, chunk * 2u) != ESP_OK) {
            ok = false;
            break;
        }
        done += chunk;
    }
    unlock();
    return ok;
}

bool ring_store_read_bytes(int index, uint32_t offset, void *dst, uint32_t n)
{
    if (!dst || n == 0 || index < 0 || index >= RING_CUSTOM_SLOTS) {
        return false;
    }
    lock();
    load_toc();
    ring_slot_info_t info;
    info_from_current(index, &info);
    const esp_partition_t *p = part();
    const int ver = s_ver;
    bool ok = false;
    if (p && info.kind != 0 && (uint64_t)offset + n <= info.bytes) {
        ok = esp_partition_read(p, slot_off_ver(index, ver) + offset, dst, n) == ESP_OK;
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
    if (!ensure_v2()) {
        unlock();
        return ESP_ERR_INVALID_STATE;
    }
    memset(&s_v2.slot[index], 0, sizeof(s_v2.slot[index]));
    esp_err_t err = toc_write() ? ESP_OK : ESP_FAIL;
    if (err == ESP_OK && slot_room(index, 1)) {
        err = erase_span(part(), slot_off_ver(index, RING_VERSION), RING_SLOT_STRIDE);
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
    const esp_err_t err = erase_span(p, 0, p->size);
    blank_v2();
    s_loaded = true;
    unlock();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "erasing ringtones failed: %s", esp_err_to_name(err));
    }
    return err;
}
