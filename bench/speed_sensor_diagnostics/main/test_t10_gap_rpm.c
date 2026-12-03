#include "diagnostics.h"

#include <inttypes.h>
#include <stdio.h>

#define T10_GAPS_PER_REVOLUTION 8U

static uint64_t s_previous_count;

esp_err_t test_t10_start(diag_runtime_t *runtime) {
  s_previous_count = 0;
  diag_config_t config = runtime->config;
  config.timeout_ms = config.t10_timeout_ms;
  return diag_capture_start(&config, config.edge_mode, config.pull_mode, 0);
}

esp_err_t test_t10_update(diag_runtime_t *runtime, int64_t now_us) {
  (void)now_us;
  diag_capture_snapshot_t snapshot;
  int level = -1;
  esp_err_t err = diag_capture_read(&snapshot);
  if (err != ESP_OK) return err;
  err = diag_capture_read_level(&level);
  if (err != ESP_OK) return err;

  uint64_t delta = snapshot.raw_count - s_previous_count;
  s_previous_count = snapshot.raw_count;
  bool period_valid = snapshot.raw_state == DIAG_STATE_MEASURING &&
                      snapshot.raw_period_valid && snapshot.raw_period_us > 0;
  bool timed_out = snapshot.raw_state == DIAG_STATE_TIMEOUT;
  double frequency_hz = 0.0;
  double rpm_estimate = 0.0;
  if (period_valid) {
    frequency_hz = 1000000.0 / (double)snapshot.raw_period_us;
    rpm_estimate = frequency_hz * 60.0 /
                   (double)T10_GAPS_PER_REVOLUTION;
  }

  diag_print_prefix(runtime, "T10",
                    "GAP_RPM_PPR_ASSUMED_8_HOST_XLS_STREAM",
                    snapshot.read_time_us);
  printf("GPIO=%d EDGE=%s LEVEL=%d GAP_EVENTS_TOTAL=%" PRIu64
         " DELTA=%" PRIu64 " GAPS_PER_REV_ASSUMED=%u PERIOD_US=",
         runtime->config.input_gpio, diag_edge_name(runtime->config.edge_mode),
         level, snapshot.raw_count, delta, T10_GAPS_PER_REVOLUTION);
  if (period_valid)
    printf("%" PRId64, snapshot.raw_period_us);
  else
    printf("--");
  printf(" FREQ_HZ=");
  if (period_valid)
    printf("%.6f", frequency_hz);
  else
    printf("%s", timed_out ? "0.000000" : "--");
  printf(" RPM_EST=");
  if (period_valid)
    printf("%.2f", rpm_estimate);
  else
    printf("%s", timed_out ? "0.00" : "--");
  printf(" LAST_US=");
  if (snapshot.raw_count)
    printf("%" PRId64, snapshot.last_event_us);
  else
    printf("--");
  printf(" LAST_AGE_MS=");
  if (snapshot.raw_count)
    printf("%.3f", (double)snapshot.since_last_event_us / 1000.0);
  else
    printf("--");
  printf(" STATE=%s LOGGER=HOST_XLS\r\n",
         diag_state_name(snapshot.raw_state));
  return ESP_OK;
}

esp_err_t test_t10_stop(diag_runtime_t *runtime) {
  (void)runtime;
  return diag_capture_stop();
}
