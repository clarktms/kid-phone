/*
 * What the previous boot was doing when the chip reset.
 *
 * A block in RTC memory (kept across a software restart, panic, watchdog,
 * and usually a brownout; lost on a full power removal) holds:
 *   the boot count, the uptime written once a minute, the reason string
 *   set just before our own esp_restart(), a panic task name and backtrace,
 *   and the last 6144 bytes of log lines.
 *
 * boot_diag_prepare() runs before the log tee so that snapshot is not
 * overwritten by this boot's first lines. NVS is written once per boot
 * (boot count, reset reason, previous uptime) so a later power-on still
 * has the count. The log itself is not copied to flash.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* Snapshot the RTC block. Call once, before log_buf_install(). */
void boot_diag_prepare(void);

/* Append one already-formatted log line. Safe from the log tee. */
void boot_diag_note(const char *s, size_t n);

/* Remember the latest hardware-test action in RTC memory, and log it. */
void boot_diag_hw(const char *what);

/* Start recording watchdog check-ins. Call once the scheduler is running. */
void boot_diag_wdt_start(void);

/* A subscribed task, or an idle task, just checked in. */
void boot_diag_wdt_feed(const char *name);
void boot_diag_wdt_drop(const char *name);

/* Remember why we are about to call esp_restart. A short token. */
void boot_diag_set_why(const char *why);

/* After NVS is up: fold in a saved restart token, build the summary, and
 * write the boot count. nvs_why may be empty. */
void boot_diag_finish(const char *nvs_why);

/* Once a minute from the health task. A single word in RTC, not flash. */
void boot_diag_alive(uint32_t uptime_s);

/* Heap watermarks and task stack high-water marks. About every 5 minutes. */
void boot_diag_log_resources(void);

const char *boot_diag_code(void);
const char *boot_diag_text(void);
const char *boot_diag_detail(void);
uint32_t boot_diag_count(void);
uint32_t boot_diag_prev_uptime_s(void);
const char *boot_diag_why(void);
const char *boot_diag_task(void);
uint32_t boot_diag_pc(void);
int boot_diag_backtrace(const uint32_t **pcs);
const char *boot_diag_prev_log(void);
