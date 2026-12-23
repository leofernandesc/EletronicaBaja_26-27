#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Diagnostics for the ESP-IDF watchdogs. Supervision itself uses the native
 * Task Watchdog: each task calls esp_task_wdt_add() and esp_task_wdt_reset().
 * This component keeps the cause of a watchdog reset across that reset and
 * limits consecutive resets.
 */

/**
 * Call once, at the start of app_main(), before creating the tasks.
 * The reset limit does not apply when essential_task is the one that hangs:
 * without it, keeping the other tasks alive is useless. NULL means none.
 */
esp_err_t wdt_monitor_init(const char *essential_task);

/**
 * Write " reset=NAME", plus the watchdog details when the last reset came from
 * one. Returns the snprintf() result.
 */
int wdt_monitor_describe(char *buffer, size_t size);

#if CONFIG_WDT_MONITOR_FAULT_INJECTION
/** Hang here if menuconfig selected this task and the delay has elapsed. */
void wdt_monitor_test_point(const char *task_name);
#else
static inline void wdt_monitor_test_point(const char *task_name) {
  (void)task_name;
}
#endif

#ifdef __cplusplus
}
#endif
