#include "datalogger.h"
#include "speed_measurement.h"
#include "speed_sensor.h"

#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdmmc_cmd.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define SPEED_LOG_PATH CONFIG_MOUNT_POINT "/speed_sensor_validation.csv"
#define SAMPLE_QUEUE_LENGTH 32
#define STORAGE_RETRY_US INT64_C(2000000)
#define LOGGER_TASK_STACK_SIZE 4096
#define SAMPLER_TASK_STACK_SIZE 4096
#define LOGGER_TASK_PRIORITY 2
#define SAMPLER_TASK_PRIORITY 3

static const char *TAG = "speed_validation";
static const char *SPEED_LOG_HEADER =
    "pulse_count,period_us,frequency_hz,rpm,time_since_last_pulse_ms,state\n";

typedef struct {
  uint64_t pulse_count;
  int64_t time_since_last_pulse_us;
  int64_t period_us;
  double frequency_hz;
  double rpm;
  speed_measurement_state_t state;
  bool has_reading;
  bool has_time_since_last_pulse;
  bool has_current_period;
} speed_log_record_t;

static QueueHandle_t s_sample_queue;
static speed_sensor_handle_t s_speed_sensor;
static esp_err_t s_sensor_init_error = ESP_FAIL;
static uint32_t s_queue_drops_total;
static uint32_t s_storage_lost_records_total;
static uint32_t s_storage_failures_total;
static uint32_t s_tail_repairs_total;
static int64_t s_sensor_started_us;

static uint32_t counter_get(const uint32_t *counter) {
  return __atomic_load_n(counter, __ATOMIC_RELAXED);
}

static void counter_add(uint32_t *counter) {
  __atomic_fetch_add(counter, 1, __ATOMIC_RELAXED);
}

static const char *state_name(speed_measurement_state_t state) {
  switch (state) {
    case SPEED_MEASUREMENT_SEM_PULSOS:
      return "SEM_PULSOS";
    case SPEED_MEASUREMENT_PRIMEIRO_PULSO:
      return "PRIMEIRO_PULSO";
    case SPEED_MEASUREMENT_MEDINDO:
      return "MEDINDO";
    case SPEED_MEASUREMENT_TIMEOUT:
      return "TIMEOUT";
    case SPEED_MEASUREMENT_ERRO:
    default:
      return "ERRO";
  }
}

static bool gpio_conflicts_with_sd(gpio_num_t sensor_gpio) {
  return sensor_gpio == CONFIG_PIN_CLK || sensor_gpio == CONFIG_PIN_CS ||
         sensor_gpio == CONFIG_PIN_MISO || sensor_gpio == CONFIG_PIN_MOSI;
}

static void init_speed_sensor(void) {
  s_sensor_started_us = esp_timer_get_time();
  speed_sensor_config_t config = SPEED_SENSOR_CONFIG_DEFAULT();
  config.gpio = (gpio_num_t)CONFIG_SPEED_SENSOR_GPIO;
  config.distance_per_pulse_m = 0.0f;
  config.stop_timeout_ms = (uint32_t)CONFIG_SPEED_SENSOR_STOP_TIMEOUT_MS;
  config.min_pulse_interval_us =
      (uint32_t)CONFIG_SPEED_SENSOR_MIN_PULSE_INTERVAL_US;
#ifdef CONFIG_SPEED_SENSOR_FALLING_EDGE
  config.pulse_edge = GPIO_INTR_NEGEDGE;
#else
  config.pulse_edge = GPIO_INTR_POSEDGE;
#endif

  if (gpio_conflicts_with_sd(config.gpio)) {
    s_sensor_init_error = ESP_ERR_INVALID_STATE;
    ESP_LOGE(TAG, "Sensor GPIO conflicts with an SD SPI GPIO");
    return;
  }

  s_sensor_init_error = speed_sensor_init(&config, &s_speed_sensor);
  if (s_sensor_init_error != ESP_OK)
    ESP_LOGE(TAG, "Speed sensor init failed: %s",
             esp_err_to_name(s_sensor_init_error));
}

static void sample_task(void *arg) {
  const int64_t timeout_us =
      (int64_t)CONFIG_SPEED_SENSOR_STOP_TIMEOUT_MS * INT64_C(1000);
  TickType_t last_wake = xTaskGetTickCount();

  while (true) {
    vTaskDelayUntil(&last_wake,
                    pdMS_TO_TICKS(CONFIG_SPEED_SENSOR_SAMPLE_INTERVAL_MS));
    speed_log_record_t record = {.state = SPEED_MEASUREMENT_ERRO};

    if (s_sensor_init_error == ESP_OK) {
      speed_sensor_reading_t reading = {0};
      esp_err_t read_error = speed_sensor_read(s_speed_sensor, &reading);
      if (read_error == ESP_OK) {
        const int64_t now_us = esp_timer_get_time();
        record.has_reading = true;
        record.pulse_count = reading.pulse_count;
        if (reading.pulse_count > 0 && now_us >= reading.last_pulse_us) {
          record.has_time_since_last_pulse = true;
          record.time_since_last_pulse_us = now_us - reading.last_pulse_us;
        }

        speed_measurement_state_t state = SPEED_MEASUREMENT_ERRO;
        bool evaluated = speed_measurement_evaluate(
            reading.pulse_count, s_sensor_started_us, reading.last_pulse_us,
            reading.period_us, reading.period_available, now_us, timeout_us,
            (uint32_t)CONFIG_SPEED_SENSOR_PULSES_PER_REVOLUTION, &state,
            &record.frequency_hz, &record.rpm);
        if (evaluated) {
          record.state = state;
          if (state == SPEED_MEASUREMENT_MEDINDO) {
            record.has_current_period = true;
            record.period_us = reading.period_us;
          }
        }
      }
    }

    if (xQueueSend(s_sample_queue, &record, 0) != pdTRUE)
      counter_add(&s_queue_drops_total);
  }
}

static bool format_record(const speed_log_record_t *record, char *line,
                          size_t line_size) {
  char pulse_count[32] = "";
  char period[32] = "";
  char frequency[40] = "";
  char rpm[40] = "";
  char elapsed_ms[32] = "";

  if (record->has_reading)
    snprintf(pulse_count, sizeof(pulse_count), "%" PRIu64,
             record->pulse_count);
  if (record->has_time_since_last_pulse)
    snprintf(elapsed_ms, sizeof(elapsed_ms), "%.3f",
             (double)record->time_since_last_pulse_us / 1000.0);
  if (record->has_current_period) {
    snprintf(period, sizeof(period), "%" PRId64, record->period_us);
    snprintf(frequency, sizeof(frequency), "%.6f", record->frequency_hz);
    snprintf(rpm, sizeof(rpm), "%.6f", record->rpm);
  } else if (record->state == SPEED_MEASUREMENT_TIMEOUT) {
    snprintf(frequency, sizeof(frequency), "0.000000");
    snprintf(rpm, sizeof(rpm), "0.000000");
  }

  int written = snprintf(line, line_size, "%s,%s,%s,%s,%s,%s\n",
                         pulse_count, period, frequency, rpm, elapsed_ms,
                         state_name(record->state));
  return written >= 0 && (size_t)written < line_size;
}

static void logger_task(void *arg) {
  sdmmc_card_t *card = NULL;
  sdmmc_host_t host = SDSPI_HOST_DEFAULT();
  bool mounted = false;
  int64_t retry_after_us = 0;
  speed_log_record_t record;
  char line[192];

  while (true) {
    int64_t now_us = esp_timer_get_time();
    if (!mounted && now_us >= retry_after_us) {
      esp_err_t err = datalogger_init(&card, &host, CONFIG_MOUNT_POINT);
      bool trimmed_tail = false;
      if (err == ESP_OK)
        err = datalogger_prepare_file(SPEED_LOG_PATH, SPEED_LOG_HEADER,
                                      &trimmed_tail);
      if (err == ESP_OK) {
        mounted = true;
        if (trimmed_tail) counter_add(&s_tail_repairs_total);
        uint32_t queue_drops = counter_get(&s_queue_drops_total);
        uint32_t storage_lost = counter_get(&s_storage_lost_records_total);
        uint32_t storage_failures = counter_get(&s_storage_failures_total);
        uint32_t tail_repairs = counter_get(&s_tail_repairs_total);
        if (queue_drops || storage_lost || storage_failures || tail_repairs) {
          ESP_LOGW(TAG,
                   "SD ready; logger totals: queue drops=%" PRIu32
                   ", storage-lost rows=%" PRIu32 ", failures=%" PRIu32
                   ", repaired tails=%" PRIu32,
                   queue_drops, storage_lost, storage_failures, tail_repairs);
        } else {
          ESP_LOGI(TAG, "SD ready; writing %s", SPEED_LOG_PATH);
        }
      } else {
        counter_add(&s_storage_failures_total);
        ESP_LOGE(TAG, "SD logger unavailable: %s", esp_err_to_name(err));
        if (card) datalogger_deinit(&card, &host, CONFIG_MOUNT_POINT);
        retry_after_us = now_us + STORAGE_RETRY_US;
      }
    }

    if (xQueueReceive(s_sample_queue, &record, pdMS_TO_TICKS(100)) != pdTRUE)
      continue;
    if (!mounted) {
      counter_add(&s_storage_lost_records_total);
      continue;
    }
    if (!format_record(&record, line, sizeof(line))) {
      counter_add(&s_storage_failures_total);
      counter_add(&s_storage_lost_records_total);
      ESP_LOGE(TAG, "Could not format a speed record");
      continue;
    }

    esp_err_t err = datalogger_append_to_file(SPEED_LOG_PATH, line);
    if (err != ESP_OK) {
      counter_add(&s_storage_failures_total);
      counter_add(&s_storage_lost_records_total);
      ESP_LOGE(TAG, "SD write failed; retrying mount in 2 seconds");
      mounted = false;
      if (card) datalogger_deinit(&card, &host, CONFIG_MOUNT_POINT);
      retry_after_us = esp_timer_get_time() + STORAGE_RETRY_US;
    }
  }
}

void app_main(void) {
  s_sample_queue = xQueueCreate(SAMPLE_QUEUE_LENGTH, sizeof(speed_log_record_t));
  if (!s_sample_queue) {
    ESP_LOGE(TAG, "Cannot create sample queue");
    return;
  }

  init_speed_sensor();
  if (xTaskCreate(logger_task, "speed_sd_logger", LOGGER_TASK_STACK_SIZE,
                  NULL, LOGGER_TASK_PRIORITY, NULL) != pdPASS ||
      xTaskCreate(sample_task, "speed_sampler", SAMPLER_TASK_STACK_SIZE, NULL,
                  SAMPLER_TASK_PRIORITY, NULL) != pdPASS) {
    ESP_LOGE(TAG, "Could not create logger/sampler tasks");
    return;
  }
}
