#include "wdt_monitor.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

#if !CONFIG_ESP_TASK_WDT_INIT
#error "CONFIG_ESP_TASK_WDT_INIT must be enabled: the tasks subscribe to the TWDT"
#endif

#define RECORD_MAGIC 0x42414A41 // "BAJA"
#define TASK_LIST_LENGTH 64 // Fits all subscribed tasks, "main" and both Idles.
#define MAX_FED_TASKS 8     // Tasks beyond this rely on the TWDT list only.
// Above the 5 s that one SD write may take, below the TWDT timeout.
#define LATE_AFTER_US (CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000000LL * 3 / 4)

static const char *TAG = "wdt_monitor";

typedef struct {
  uint32_t magic;
  uint32_t consecutive_resets;
  char late_tasks[TASK_LIST_LENGTH];    // Did not feed the TWDT in time.
  char running_tasks[TASK_LIST_LENGTH]; // On each CPU at the timeout.
} wdt_record_t;

// Not initialized at boot: survives watchdog resets, not a power cycle.
static RTC_NOINIT_ATTR wdt_record_t s_record;

// Copy of the record that describes the previous run.
static wdt_record_t s_previous;
static esp_reset_reason_t s_reason;
static bool s_watchdog_reset;

// Last feed of each task. The TWDT alone is not enough: a task that feeds it and
// then hangs counts as on time until every other task has also reported.
static struct {
  TaskHandle_t task; // NULL if the entry is free.
  int64_t fed_at_us;
} s_fed_tasks[MAX_FED_TASKS];
// Lock order: this one, then the TWDT's own (inside esp_task_wdt_reset()).
static portMUX_TYPE s_fed_lock = portMUX_INITIALIZER_UNLOCKED;

static const char *reset_name(esp_reset_reason_t reason) {
  switch (reason) {
  case ESP_RST_POWERON: return "POWERON";
  case ESP_RST_SW: return "SW";
  case ESP_RST_PANIC: return "PANIC";
  case ESP_RST_INT_WDT: return "INT_WDT";
  case ESP_RST_TASK_WDT: return "TASK_WDT";
  case ESP_RST_WDT: return "RTC_WDT";
  case ESP_RST_BROWNOUT: return "BROWNOUT";
  default: return "OTHER";
  }
}

static void append_name(char *list, const char *name) {
  size_t used = strlen(list);
  if (used > 0 && used < TASK_LIST_LENGTH - 1) list[used++] = '/';
  strlcpy(list + used, name, TASK_LIST_LENGTH - used);
}

static bool has_name(const char *list, const char *name) {
  size_t length = strlen(name);
  while (*list) {
    size_t item = strcspn(list, "/");
    if (item == length && memcmp(list, name, length) == 0) return true;
    list += item;
    if (*list) list++;
  }
  return false;
}

void wdt_monitor_feed(void) {
  TaskHandle_t task = xTaskGetCurrentTaskHandle();
  portENTER_CRITICAL(&s_fed_lock);
  // Both steps under the lock, and only for subscribed tasks: a task being
  // removed by another one cannot register itself again.
  if (esp_task_wdt_reset() == ESP_OK) {
    int slot = -1;
    for (int i = 0; i < MAX_FED_TASKS; i++) {
      if (s_fed_tasks[i].task == task) {
        slot = i;
        break;
      }
      if (slot < 0 && !s_fed_tasks[i].task) slot = i;
    }
    if (slot >= 0) {
      s_fed_tasks[slot].task = task;
      s_fed_tasks[slot].fed_at_us = esp_timer_get_time();
    }
  }
  portEXIT_CRITICAL(&s_fed_lock);
}

void wdt_monitor_remove(TaskHandle_t task) {
  if (!task) task = xTaskGetCurrentTaskHandle();
  portENTER_CRITICAL(&s_fed_lock);
  for (int i = 0; i < MAX_FED_TASKS; i++)
    if (s_fed_tasks[i].task == task) s_fed_tasks[i].task = NULL;
  portEXIT_CRITICAL(&s_fed_lock);
}

// The TWDT passes the caption, then "\n - ", task name and CPU for each task.
static void capture_late_task(void *opaque, const char *message) {
  bool *name_is_next = opaque;
  if (*name_is_next) append_name(s_record.late_tasks, message);
  *name_is_next = strcmp(message, "\n - ") == 0;
}

// ESP-IDF calls this hook from the TWDT interrupt, before the panic. Only copy
// to RTC memory here: no logging, blocking or file access.
void esp_task_wdt_isr_user_handler(void) {
  bool name_is_next = false;
  s_record.late_tasks[0] = '\0';
  s_record.running_tasks[0] = '\0';
  esp_task_wdt_print_triggered_tasks(capture_late_task, &name_is_next, NULL);
  portENTER_CRITICAL_ISR(&s_fed_lock);
  int64_t now = esp_timer_get_time();
  for (int i = 0; i < MAX_FED_TASKS; i++) {
    if (!s_fed_tasks[i].task || now - s_fed_tasks[i].fed_at_us <= LATE_AFTER_US)
      continue;
    const char *name = pcTaskGetName(s_fed_tasks[i].task);
    if (!has_name(s_record.late_tasks, name))
      append_name(s_record.late_tasks, name);
  }
  portEXIT_CRITICAL_ISR(&s_fed_lock);
  for (int core = 0; core < CONFIG_FREERTOS_NUMBER_OF_CORES; core++)
    append_name(s_record.running_tasks,
                pcTaskGetName(xTaskGetCurrentTaskHandleForCore(core)));
}

static void stable_run_reached(void *arg) {
  s_record.consecutive_resets = 0;
}

esp_err_t wdt_monitor_init(const char *essential_task) {
  s_reason = esp_reset_reason();
  s_watchdog_reset = s_reason == ESP_RST_TASK_WDT ||
                     s_reason == ESP_RST_INT_WDT || s_reason == ESP_RST_WDT;
  if (s_record.magic != RECORD_MAGIC || s_reason == ESP_RST_POWERON ||
      s_reason == ESP_RST_BROWNOUT) {
    memset(&s_record, 0, sizeof(s_record));
    s_record.magic = RECORD_MAGIC;
  }
  s_record.late_tasks[TASK_LIST_LENGTH - 1] = '\0';
  s_record.running_tasks[TASK_LIST_LENGTH - 1] = '\0';
  if (s_watchdog_reset)
    s_record.consecutive_resets++;
  else
    s_record.consecutive_resets = 0;
  s_previous = s_record;
  s_record.late_tasks[0] = '\0';
  s_record.running_tasks[0] = '\0';

  char description[160];
  wdt_monitor_describe(description, sizeof(description));
  if (s_watchdog_reset)
    ESP_LOGE(TAG, "Recovered by watchdog:%s", description);
  else
    ESP_LOGI(TAG, "Last reset:%s", description);
#if !CONFIG_ESP_TASK_WDT_PANIC
  ESP_LOGW(TAG, "ESP_TASK_WDT_PANIC is off: hung tasks are reported, not recovered");
#endif
#if CONFIG_WDT_MONITOR_FAULT_INJECTION
  ESP_LOGW(TAG, "FAULT INJECTION ENABLED: do not use this build in the vehicle");
#endif

  bool essential_hung = s_reason == ESP_RST_TASK_WDT && essential_task &&
                        strstr(s_previous.late_tasks, essential_task);
  if (CONFIG_WDT_MONITOR_MAX_RESETS > 0 && !essential_hung &&
      s_record.consecutive_resets >= CONFIG_WDT_MONITOR_MAX_RESETS) {
    // Keep the count: only a power cycle or another kind of reset leaves this
    // mode. Tasks that still work keep acquiring data.
    ESP_LOGE(TAG, "%lu consecutive watchdog resets; TWDT now only reports",
             (unsigned long)s_record.consecutive_resets);
    const esp_task_wdt_config_t config = {
        .timeout_ms = CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000,
        .idle_core_mask = 0
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
            | BIT(0)
#endif
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
            | BIT(1)
#endif
            ,
        .trigger_panic = false,
    };
    return esp_task_wdt_reconfigure(&config);
  }

  const esp_timer_create_args_t timer_args = {
      .callback = stable_run_reached, .name = "wdt_stable"};
  esp_timer_handle_t timer;
  esp_err_t err = esp_timer_create(&timer_args, &timer);
  if (err != ESP_OK) return err;
  return esp_timer_start_once(timer, CONFIG_WDT_MONITOR_STABLE_S * 1000000ULL);
}

int wdt_monitor_describe(char *buffer, size_t size) {
  if (!s_watchdog_reset)
    return snprintf(buffer, size, " reset=%s", reset_name(s_reason));
  // Only the TWDT knows which tasks were late.
  bool known = s_reason == ESP_RST_TASK_WDT && s_previous.late_tasks[0];
  return snprintf(buffer, size, " reset=%s consecutive=%lu late=%s running=%s",
                  reset_name(s_reason),
                  (unsigned long)s_previous.consecutive_resets,
                  known ? s_previous.late_tasks : "?",
                  known ? s_previous.running_tasks : "?");
}

#if CONFIG_WDT_MONITOR_FAULT_INJECTION
void wdt_monitor_test_point(const char *task_name) {
  if (strcmp(task_name, CONFIG_WDT_MONITOR_FAULT_TASK_NAME) != 0 ||
      esp_timer_get_time() < CONFIG_WDT_MONITOR_FAULT_DELAY_S * 1000000LL)
    return;
#if CONFIG_WDT_MONITOR_FAULT_ONCE
  if (s_watchdog_reset) return;
#endif
  ESP_LOGW(TAG, "Injecting fault in %s", task_name);
#if CONFIG_WDT_MONITOR_FAULT_BLOCK
  while (1) vTaskDelay(portMAX_DELAY);
#else
#if CONFIG_WDT_MONITOR_FAULT_INTERRUPTS_OFF
  portDISABLE_INTERRUPTS();
#endif
  while (1) __asm__ __volatile__("nop");
#endif
}
#endif
