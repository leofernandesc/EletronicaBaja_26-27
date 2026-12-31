#include "speed_sensor.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdio.h>

#define SAMPLE_INTERVAL_MS 200

void app_main(void) {
  speed_sensor_config_t config = SPEED_SENSOR_CONFIG_DEFAULT();
  config.gpio = CONFIG_SPEED_SENSOR_GPIO;
  config.pulses_per_revolution = CONFIG_SPEED_SENSOR_PULSES_PER_REVOLUTION;
  config.stop_timeout_ms = CONFIG_SPEED_SENSOR_STOP_TIMEOUT_MS;
  config.min_pulse_interval_us = CONFIG_SPEED_SENSOR_MIN_PULSE_INTERVAL_US;
#ifdef CONFIG_SPEED_SENSOR_FALLING_EDGE
  config.pulse_edge = GPIO_INTR_NEGEDGE;
#endif

  const esp_app_desc_t *app = esp_app_get_description();
  printf("[RPM_TEST] app=%s version=%s build=%s %s\n",
         app->project_name, app->version, app->date, app->time);
  printf("[RPM_TEST] GPIO=%d EDGE=%s PPR=%" PRIu32
         " TIMEOUT_MS=%" PRIu32 " FILTER_US=%" PRIu32 " UPDATE_MS=%d\n",
         config.gpio, config.pulse_edge == GPIO_INTR_POSEDGE ? "RISING" : "FALLING",
         config.pulses_per_revolution, config.stop_timeout_ms,
         config.min_pulse_interval_us, SAMPLE_INTERVAL_MS);

  if (config.pulses_per_revolution == 0) {
    printf("[RPM_TEST] ERRO: configure PPR maior que zero\n");
    return;
  }

  speed_sensor_handle_t sensor = NULL;
  esp_err_t err = speed_sensor_init(&config, &sensor);
  if (err != ESP_OK) {
    printf("[RPM_TEST] ERRO init=%s\n", esp_err_to_name(err));
    return;
  }

  printf("[RPM_TEST] init=OK\n");
  uint64_t previous_count = 0;
  TickType_t last_wake = xTaskGetTickCount();
  while (1) {
    speed_sensor_reading_t reading;
    err = speed_sensor_read(sensor, &reading);
    if (err != ESP_OK) {
      printf("[RPM_TEST] ERRO read=%s\n", esp_err_to_name(err));
    } else {
      // The driver computes RPM/timeout using its own coherent snapshot.
      // Get the clock after the read only to display the age of that snapshot.
      const int64_t now_us = esp_timer_get_time();
      const uint64_t delta = reading.pulse_count - previous_count;
      previous_count = reading.pulse_count;
      const bool measuring = reading.rpm_available && reading.rpm > 0.0 &&
                             reading.period_us > 0;
      const bool timed_out = reading.rpm_available && reading.rpm == 0.0;
      const char *state = measuring ? "MEDINDO" :
                          timed_out ? "TIMEOUT" :
                          reading.pulse_count ? "PRIMEIRO_PULSO" : "SEM_PULSOS";
      printf("[RPM_TEST] Pulsos=%" PRIu64 " Delta=%" PRIu64 " Periodo=",
             reading.pulse_count, delta);
      if (measuring) {
        printf("%" PRId64 " us | Freq=%.3f Hz | RPM=%.2f",
               reading.period_us, 1000000.0 / (double)reading.period_us,
               reading.rpm);
      } else {
        printf("-- us | Freq=%s Hz | RPM=%s",
               timed_out ? "0.000" : "--", timed_out ? "0.00" : "--");
      }
      if (reading.pulse_count)
        printf(" | Idade=%.3f ms", (double)(now_us - reading.last_pulse_us) / 1000.0);
      else
        printf(" | Idade=--");
      printf(" | %s\n", state);
    }
    vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(SAMPLE_INTERVAL_MS));
  }
}
