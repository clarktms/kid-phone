#include "boot_diag.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_cpu_utils.h"
#include "esp_debug_helpers.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_private/panic_internal.h"
#include "esp_system.h"
#include "nvs.h"
#include "soc/extmem_reg.h"
#include "xtensa_context.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "boot_fmt.h"
#include "esp_task_wdt.h"

static const char *TAG = "boot";

/* RTC slow memory is 8 KB. 0.9.18 used 4284 bytes of it. 6144 leaves
 * headroom for the watchdog table and the rest of the boot record. */
#define BOOT_LOG_N 6144
#define BOOT_MAGIC_A 0xB007D1A7u
#define BOOT_MAGIC_B 0xA71D70B0u
#define BOOT_WDT_N 12
#define BOOT_WDT_STALE_TICKS (28u * 1000u) /* watchdog timeout is 30 s, tick is 1 ms */
#define NVS_NS "kidphone"

typedef struct {
    uint32_t magic_a;
    uint32_t magic_b;
    uint32_t boot_count;
    uint32_t alive_s;
    char why[24];
    uint8_t panic;
    uint8_t bt_n;
    char task[16];
    char reason[48];
    uint32_t pc;
    uint32_t exc;
    uint32_t bt[8];
    uint32_t log_pos;
    uint32_t log_len;
    char hw[48];
    char missed[48];
    uint8_t wdt_n;
    char wdt_name[BOOT_WDT_N][16];
    uint32_t wdt_tick[BOOT_WDT_N];
    char log[BOOT_LOG_N];
} boot_rtc_t;

RTC_NOINIT_ATTR static boot_rtc_t s_rtc;

static bool s_rtc_ok;
static bool s_live;
static uint32_t s_count;
static uint32_t s_prev_up;
static char s_why[24];
static char s_task[16];
static char s_reason[48];
static uint32_t s_pc;
static uint32_t s_exc;
static uint32_t s_bt[8];
static uint8_t s_bt_n;
static uint8_t s_had_panic;
static char s_code[16];
static char s_text[192];
static char s_detail[280];
static char s_hw[48];
static char s_missed[48];
static char *s_prev_log;

static void copy_cap(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (!src) {
        src = "";
    }
    while (i + 1 < cap && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static bool rtc_sane(void)
{
    return s_rtc.magic_a == BOOT_MAGIC_A && s_rtc.magic_b == BOOT_MAGIC_B && s_rtc.log_len <= BOOT_LOG_N &&
           s_rtc.log_pos < BOOT_LOG_N && s_rtc.bt_n <= 8;
}

static void snap_log(void)
{
    uint32_t len = s_rtc.log_len;
    char *buf = heap_caps_malloc((size_t)len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        buf = malloc((size_t)len + 1);
    }
    if (!buf) {
        return;
    }
    uint32_t start = (s_rtc.log_pos + BOOT_LOG_N - len) % BOOT_LOG_N;
    for (uint32_t i = 0; i < len; i++) {
        buf[i] = s_rtc.log[(start + i) % BOOT_LOG_N];
    }
    buf[len] = '\0';
    s_prev_log = buf;
}

static void dur(char *out, size_t n, uint32_t s)
{
    if (s < 90) {
        snprintf(out, n, "%u s", (unsigned)s);
    } else if (s < 3600) {
        snprintf(out, n, "%u min %u s", (unsigned)(s / 60), (unsigned)(s % 60));
    } else {
        snprintf(out, n, "%u h %u min", (unsigned)(s / 3600), (unsigned)((s % 3600) / 60));
    }
}

static const char *why_words(const char *why)
{
    if (strcmp(why, "ota") == 0) {
        return "firmware update";
    }
    if (strcmp(why, "offline") == 0) {
        return "off Wi-Fi for 30 minutes";
    }
    if (strcmp(why, "factory") == 0) {
        return "factory reset";
    }
    if (strcmp(why, "esp_restart") == 0) {
        return "software restart, no reason recorded";
    }
    return why[0] ? why : "software restart";
}

static void reason_of(esp_reset_reason_t r, const char **code, const char **words)
{
    switch (r) {
    case ESP_RST_POWERON:
        *code = "poweron";
        *words = "Power was turned on";
        break;
    case ESP_RST_SW:
        *code = "software";
        *words = "The phone restarted itself";
        break;
    case ESP_RST_PANIC:
        *code = "panic";
        *words = "A software crash";
        break;
    case ESP_RST_INT_WDT:
        *code = "int_wdt";
        *words = "The interrupt watchdog restarted the phone";
        break;
    case ESP_RST_TASK_WDT:
        *code = "task_wdt";
        *words = "A task was stuck, so the task watchdog restarted the phone";
        break;
    case ESP_RST_WDT:
        *code = "wdt";
        *words = "A watchdog restarted the phone";
        break;
    case ESP_RST_BROWNOUT:
        *code = "brownout";
        *words = "The power dipped (brownout)";
        break;
    case ESP_RST_DEEPSLEEP:
        *code = "sleep";
        *words = "Woke from deep sleep";
        break;
    case ESP_RST_USB:
        *code = "usb";
        *words = "Restarted over USB";
        break;
    case ESP_RST_JTAG:
        *code = "jtag";
        *words = "Restarted by the debugger";
        break;
    case ESP_RST_PWR_GLITCH:
        *code = "glitch";
        *words = "A power glitch reset the chip";
        break;
    case ESP_RST_CPU_LOCKUP:
        *code = "lockup";
        *words = "The CPU locked up (a second crash while handling the first)";
        break;
    case ESP_RST_EFUSE:
        *code = "efuse";
        *words = "An eFuse error reset the chip";
        break;
    case ESP_RST_SDIO:
        *code = "sdio";
        *words = "Reset over SDIO";
        break;
    default:
        *code = "unknown";
        *words = "Restarted, reason not recognised";
        break;
    }
}

static void on_shutdown(void)
{
    if (s_rtc.why[0] == '\0') {
        copy_cap(s_rtc.why, sizeof(s_rtc.why), "esp_restart");
    }
}

void boot_diag_prepare(void)
{
    s_rtc_ok = rtc_sane();
    if (s_rtc_ok) {
        s_rtc.why[sizeof(s_rtc.why) - 1] = '\0';
        s_rtc.task[sizeof(s_rtc.task) - 1] = '\0';
        s_rtc.reason[sizeof(s_rtc.reason) - 1] = '\0';
        snap_log();
        copy_cap(s_why, sizeof(s_why), s_rtc.why);
        copy_cap(s_task, sizeof(s_task), s_rtc.task);
        copy_cap(s_reason, sizeof(s_reason), s_rtc.reason);
        s_rtc.hw[sizeof(s_rtc.hw) - 1] = '\0';
        s_rtc.missed[sizeof(s_rtc.missed) - 1] = '\0';
        copy_cap(s_hw, sizeof(s_hw), s_rtc.hw);
        copy_cap(s_missed, sizeof(s_missed), s_rtc.missed);
        s_pc = s_rtc.pc;
        s_exc = s_rtc.exc;
        s_bt_n = s_rtc.bt_n;
        s_had_panic = s_rtc.panic;
        for (uint8_t i = 0; i < s_bt_n; i++) {
            s_bt[i] = s_rtc.bt[i];
        }
        s_prev_up = s_rtc.alive_s;
        s_count = s_rtc.boot_count + 1;
    } else {
        memset(&s_rtc, 0, sizeof(s_rtc));
        s_count = 1;
    }
    s_rtc.magic_a = BOOT_MAGIC_A;
    s_rtc.magic_b = BOOT_MAGIC_B;
    s_rtc.boot_count = s_count;
    s_rtc.alive_s = 0;
    s_rtc.why[0] = '\0';
    s_rtc.panic = 0;
    s_rtc.bt_n = 0;
    s_rtc.task[0] = '\0';
    s_rtc.reason[0] = '\0';
    s_rtc.pc = 0;
    s_rtc.exc = 0;
    s_rtc.hw[0] = '\0';
    s_rtc.missed[0] = '\0';
    s_rtc.wdt_n = 0;
    if (!s_rtc_ok) {
        s_rtc.log_pos = 0;
        s_rtc.log_len = 0;
    }
    s_live = true;
    esp_register_shutdown_handler(on_shutdown);
}

void boot_diag_note(const char *s, size_t n)
{
    if (!s_live || !s) {
        return;
    }
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '\r') {
            continue;
        }
        s_rtc.log[s_rtc.log_pos] = c;
        s_rtc.log_pos++;
        if (s_rtc.log_pos >= BOOT_LOG_N) {
            s_rtc.log_pos = 0;
        }
        if (s_rtc.log_len < BOOT_LOG_N) {
            s_rtc.log_len++;
        }
    }
}

void boot_diag_set_why(const char *why)
{
    copy_cap(s_rtc.why, sizeof(s_rtc.why), why ? why : "");
}

void boot_diag_alive(uint32_t uptime_s)
{
    if (!s_live) {
        return;
    }
    s_rtc.alive_s = uptime_s;
}

void boot_diag_finish(const char *nvs_why)
{
    if (!s_rtc_ok) {
        nvs_handle_t h;
        uint32_t n = 0;
        if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
            nvs_get_u32(h, "boot_n", &n);
            nvs_close(h);
        }
        s_count = n + 1;
        s_rtc.boot_count = s_count;
    }

    const char *use_why = s_why;
    if (!use_why[0] && nvs_why && nvs_why[0]) {
        copy_cap(s_why, sizeof(s_why), nvs_why);
        use_why = s_why;
    }

    const char *code = "unknown";
    const char *words = "Restarted";
    reason_of(esp_reset_reason(), &code, &words);
    copy_cap(s_code, sizeof(s_code), code);

    char alive[64] = "";
    if (s_rtc_ok) {
        if (s_prev_up == 0) {
            snprintf(alive, sizeof(alive), " Last alive under 1 min.");
        } else {
            char d[24];
            dur(d, sizeof(d), s_prev_up);
            snprintf(alive, sizeof(alive), " Last alive at %s.", d);
        }
    } else {
        snprintf(alive, sizeof(alive), " No trace kept from the previous boot.");
    }

    if (strcmp(code, "software") == 0 && use_why[0]) {
        snprintf(s_text, sizeof(s_text), "Software restart (%s).%s Boot %u.", why_words(use_why), alive,
                 (unsigned)s_count);
    } else if (strcmp(code, "panic") == 0 && s_task[0]) {
        snprintf(s_text, sizeof(s_text), "A software crash in task %s.%s Boot %u.", s_task, alive, (unsigned)s_count);
    } else if (strcmp(code, "task_wdt") == 0 && s_missed[0]) {
        snprintf(s_text, sizeof(s_text), "A task was stuck (%s), so the task watchdog restarted the phone.%s Boot %u.",
                 s_missed, alive, (unsigned)s_count);
    } else {
        snprintf(s_text, sizeof(s_text), "%s.%s Boot %u.", words, alive, (unsigned)s_count);
    }

    s_detail[0] = '\0';
    if (s_had_panic || strcmp(code, "panic") == 0 || strcmp(code, "int_wdt") == 0 || strcmp(code, "task_wdt") == 0 ||
        strcmp(code, "lockup") == 0) {
        int n = snprintf(s_detail, sizeof(s_detail), "pc 0x%08x", (unsigned)s_pc);
        if (s_task[0] && n > 0 && (size_t)n < sizeof(s_detail)) {
            n += snprintf(s_detail + n, sizeof(s_detail) - (size_t)n, " task %s", s_task);
        }
        if (s_reason[0] && n > 0 && (size_t)n < sizeof(s_detail)) {
            n += snprintf(s_detail + n, sizeof(s_detail) - (size_t)n, " (%s)", s_reason);
        }
        if (s_bt_n && n > 0 && (size_t)n < sizeof(s_detail)) {
            n += snprintf(s_detail + n, sizeof(s_detail) - (size_t)n, " backtrace");
            for (uint8_t i = 0; i < s_bt_n && (size_t)n < sizeof(s_detail); i++) {
                n += snprintf(s_detail + n, sizeof(s_detail) - (size_t)n, " 0x%08x", (unsigned)s_bt[i]);
            }
        }
        if (s_had_panic) {
            n = boot_fmt_exc(s_detail, sizeof(s_detail), n, s_exc);
        }
        if (s_missed[0] && n > 0 && (size_t)n < sizeof(s_detail)) {
            n += snprintf(s_detail + n, sizeof(s_detail) - (size_t)n, " missed %s", s_missed);
        }
        if (s_hw[0] && n > 0 && (size_t)n < sizeof(s_detail)) {
            snprintf(s_detail + n, sizeof(s_detail) - (size_t)n, " hwtest %s", s_hw);
        }
    } else if (s_hw[0]) {
        snprintf(s_detail, sizeof(s_detail), "hwtest %s", s_hw);
    }

    ESP_LOGW(TAG, "last reboot: %s [%s]", s_text, s_code);
    if (s_detail[0]) {
        ESP_LOGW(TAG, "crash: %s", s_detail);
    }
    if (s_prev_log && s_prev_log[0]) {
        ESP_LOGI(TAG, "before last reboot: %u bytes kept (setup page and /log)", (unsigned)strlen(s_prev_log));
    }

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u32(h, "boot_n", s_count);
        nvs_set_u32(h, "boot_up", s_prev_up);
        nvs_set_str(h, "boot_rst", s_code);
        nvs_commit(h);
        nvs_close(h);
    }
}

void boot_diag_log_resources(void)
{
    const unsigned free_now = (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const unsigned free_min = (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    const unsigned largest = (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    ESP_LOGI(TAG, "heap internal free %u min %u largest %u", free_now, free_min, largest);

    UBaseType_t cap = uxTaskGetNumberOfTasks();
    TaskStatus_t *st = heap_caps_malloc(cap * sizeof(TaskStatus_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!st) {
        ESP_LOGW(TAG, "stack marks: no memory to list tasks");
        return;
    }
    UBaseType_t n = uxTaskGetSystemState(st, cap, NULL);
    if (n > cap) {
        n = cap;
    }
    char line[160];
    size_t pos = 0;
    line[0] = '\0';
    for (UBaseType_t i = 0; i < n; i++) {
        const char *name = st[i].pcTaskName ? st[i].pcTaskName : "?";
        char piece[40];
        snprintf(piece, sizeof(piece), "%s%s %u", pos ? ", " : "", name, (unsigned)st[i].usStackHighWaterMark);
        size_t plen = strlen(piece);
        if (pos && pos + plen >= sizeof(line) - 1) {
            ESP_LOGI(TAG, "stack free %s", line);
            pos = 0;
            line[0] = '\0';
            snprintf(piece, sizeof(piece), "%s %u", name, (unsigned)st[i].usStackHighWaterMark);
            plen = strlen(piece);
        }
        if (plen >= sizeof(line)) {
            continue;
        }
        memcpy(line + pos, piece, plen + 1);
        pos += plen;
    }
    if (pos) {
        ESP_LOGI(TAG, "stack free %s", line);
    }
    heap_caps_free(st);
}

const char *boot_diag_code(void)
{
    return s_code[0] ? s_code : "unknown";
}

const char *boot_diag_text(void)
{
    return s_text[0] ? s_text : "Restarted";
}

const char *boot_diag_detail(void)
{
    return s_detail;
}

uint32_t boot_diag_count(void)
{
    return s_count;
}

uint32_t boot_diag_prev_uptime_s(void)
{
    return s_prev_up;
}

const char *boot_diag_why(void)
{
    return s_why;
}

const char *boot_diag_task(void)
{
    return s_task;
}

uint32_t boot_diag_pc(void)
{
    return s_pc;
}

int boot_diag_backtrace(const uint32_t **pcs)
{
    if (pcs) {
        *pcs = s_bt;
    }
    return s_bt_n;
}

const char *boot_diag_prev_log(void)
{
    return s_prev_log ? s_prev_log : "";
}

/* Runs from the panic handler. Cache may be off, so stay in IRAM and do not
 * call into flash unless the data cache is still enabled. */
static void IRAM_ATTR copy_iram(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    while (i + 1 < cap && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void IRAM_ATTR note_missed_locked(void)
{
    const uint32_t now = xTaskGetTickCount();
    size_t used = 0;
    s_rtc.missed[0] = '\0';
    const uint8_t n = s_rtc.wdt_n > BOOT_WDT_N ? BOOT_WDT_N : s_rtc.wdt_n;
    for (uint8_t i = 0; i < n; i++) {
        s_rtc.wdt_name[i][sizeof(s_rtc.wdt_name[i]) - 1] = '\0';
        if (!s_rtc.wdt_name[i][0]) {
            continue;
        }
        if ((uint32_t)(now - s_rtc.wdt_tick[i]) < BOOT_WDT_STALE_TICKS) {
            continue;
        }
        const char *name = s_rtc.wdt_name[i];
        if (used && used + 2 < sizeof(s_rtc.missed)) {
            s_rtc.missed[used++] = ',';
            s_rtc.missed[used++] = ' ';
        }
        for (size_t k = 0; name[k] && used + 1 < sizeof(s_rtc.missed); k++) {
            s_rtc.missed[used++] = name[k];
        }
        s_rtc.missed[used] = '\0';
    }
}

void IRAM_ATTR boot_diag_on_panic(panic_info_t *info)
{
    s_rtc.panic = 1;
    s_rtc.pc = 0;
    s_rtc.exc = 0;
    s_rtc.bt_n = 0;
    s_rtc.task[0] = '\0';
    s_rtc.reason[0] = '\0';
    if (info && info->frame) {
        const XtExcFrame *xt = (const XtExcFrame *)info->frame;
        s_rtc.pc = xt->pc;
        /* A task-watchdog abort snapshots the task that happened to be
         * running. That snapshot is not an exception frame, so EXCCAUSE is
         * whatever word sat on the stack. Xtensa causes are 0..63. */
        s_rtc.exc = xt->exccause < 64 ? xt->exccause : 0;
        esp_backtrace_frame_t fr = {
            .pc = xt->pc,
            .sp = xt->a1,
            .next_pc = xt->a0,
            .exc_frame = xt,
        };
        for (int i = 0; i < 8; i++) {
            s_rtc.bt[s_rtc.bt_n++] = esp_cpu_process_stack_pc(fr.pc);
            /* get_next reads below SP before it checks the pointer. */
            const bool dram = fr.sp >= SOC_DRAM_LOW + 0x20 && fr.sp <= SOC_DRAM_HIGH - 0x10;
            const bool ext = fr.sp >= 0x3C000020 && fr.sp < 0x3E000000;
            if (fr.next_pc == 0 || (fr.sp & 0xF) != 0 || (!dram && !ext) || !esp_backtrace_get_next_frame(&fr)) {
                break;
            }
        }
    } else if (info && info->addr) {
        s_rtc.pc = (uint32_t)info->addr;
    }
    const bool cache = (REG_READ(EXTMEM_DCACHE_CTRL_REG) & EXTMEM_DCACHE_ENABLE) != 0;
    if (cache) {
        copy_iram(s_rtc.task, sizeof(s_rtc.task), pcTaskGetName(NULL));
        if (info && info->reason) {
            copy_iram(s_rtc.reason, sizeof(s_rtc.reason), info->reason);
        }
    } else {
        copy_iram(s_rtc.reason, sizeof(s_rtc.reason), "cache off");
    }
    note_missed_locked();
}

static int wdt_slot(const char *name)
{
    if (!name || !name[0]) {
        return -1;
    }
    const uint8_t n = s_rtc.wdt_n > BOOT_WDT_N ? BOOT_WDT_N : s_rtc.wdt_n;
    for (uint8_t i = 0; i < n; i++) {
        if (strncmp(s_rtc.wdt_name[i], name, sizeof(s_rtc.wdt_name[i])) == 0) {
            return i;
        }
    }
    return -1;
}

void boot_diag_wdt_feed(const char *name)
{
    if (!s_live || !name || !name[0]) {
        return;
    }
    int slot = wdt_slot(name);
    if (slot < 0) {
        if (s_rtc.wdt_n >= BOOT_WDT_N) {
            return;
        }
        slot = s_rtc.wdt_n++;
        copy_cap(s_rtc.wdt_name[slot], sizeof(s_rtc.wdt_name[slot]), name);
    }
    s_rtc.wdt_tick[slot] = xTaskGetTickCount();
}

void boot_diag_wdt_drop(const char *name)
{
    const int slot = wdt_slot(name);
    if (slot < 0) {
        return;
    }
    s_rtc.wdt_name[slot][0] = '\0';
}

/* Idle tasks feed the task watchdog from inside the IDF driver, so a linker
 * wrap never sees those check-ins. This hook runs in the idle task. */
void vApplicationIdleHook(void)
{
    const char *name = pcTaskGetName(NULL);
    boot_diag_wdt_feed(name ? name : "IDLE");
}

void boot_diag_wdt_start(void)
{
}

void boot_diag_hw(const char *what)
{
    copy_cap(s_rtc.hw, sizeof(s_rtc.hw), what ? what : "");
    if (what && what[0]) {
        ESP_LOGI("hwtest", "%s", what);
    }
}

esp_err_t __real_esp_task_wdt_reset(void);
esp_err_t __real_esp_task_wdt_add(TaskHandle_t task);
esp_err_t __real_esp_task_wdt_delete(TaskHandle_t task);

esp_err_t __wrap_esp_task_wdt_reset(void)
{
    boot_diag_wdt_feed(pcTaskGetName(NULL));
    return __real_esp_task_wdt_reset();
}

esp_err_t __wrap_esp_task_wdt_add(TaskHandle_t task)
{
    const esp_err_t err = __real_esp_task_wdt_add(task);
    if (err == ESP_OK) {
        boot_diag_wdt_feed(pcTaskGetName(task ? task : NULL));
    }
    return err;
}

esp_err_t __wrap_esp_task_wdt_delete(TaskHandle_t task)
{
    boot_diag_wdt_drop(pcTaskGetName(task ? task : NULL));
    return __real_esp_task_wdt_delete(task);
}

void __real_esp_panic_handler(panic_info_t *info);
void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t *info)
{
    boot_diag_on_panic(info);
    __real_esp_panic_handler(info);
}
