#include "speed_measurement.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

static const int64_t timeout_us = INT64_C(1000000);

static bool evaluate(const speed_measurement_t *measurement, int64_t now_us,
                     uint32_t pulses_per_revolution,
                     speed_measurement_state_t *state, double *frequency_hz,
                     double *rpm) {
  bool period_available = speed_measurement_period_available(
      measurement, now_us, timeout_us);
  return speed_measurement_evaluate(
      measurement->pulse_count, measurement->started_us,
      measurement->last_pulse_us, measurement->period_us, period_available,
      now_us, timeout_us, pulses_per_revolution, state, frequency_hz, rpm);
}

static void test_period_to_frequency(void) {
  double frequency_hz = 0.0;
  double rpm = 0.0;
  const double expected_frequency = 1000000.0 / 8696.0;
  assert(speed_measurement_calculate_rate(8696, 69, &frequency_hz, &rpm));
  assert(fabs(frequency_hz - expected_frequency) < 1e-12);
}

static void test_rpm_with_69_pulses_per_revolution(void) {
  double frequency_hz = 0.0;
  double rpm = 0.0;
  const double expected_frequency = 1000000.0 / 8696.0;
  const double expected_rpm = (expected_frequency * 60.0) / 69.0;
  assert(speed_measurement_calculate_rate(8696, 69, &frequency_hz, &rpm));
  assert(fabs(rpm - expected_rpm) < 1e-12);
  assert(fabs(rpm - 100.0) < 0.01);
}

static void test_zero_period_and_zero_ppr_rejected(void) {
  double frequency_hz = 7.0;
  double rpm = 9.0;
  assert(!speed_measurement_calculate_rate(0, 69, &frequency_hz, &rpm));
  assert(frequency_hz == 0.0 && rpm == 0.0);
  frequency_hz = 7.0;
  rpm = 9.0;
  assert(!speed_measurement_calculate_rate(1000, 0, &frequency_hz, &rpm));
  assert(frequency_hz == 0.0 && rpm == 0.0);
  assert(!speed_measurement_calculate_rate(-1, 69, &frequency_hz, &rpm));
}

static void test_startup_and_first_pulse(void) {
  speed_measurement_t measurement = {.started_us = 100};
  speed_measurement_state_t state;
  double frequency_hz;
  double rpm;

  assert(evaluate(&measurement, 100, 69, &state, &frequency_hz, &rpm));
  assert(state == SPEED_MEASUREMENT_SEM_PULSOS);
  assert(frequency_hz == 0.0 && rpm == 0.0);

  assert(speed_measurement_pulse(&measurement, 2000, timeout_us, 0));
  assert(evaluate(&measurement, 2000, 69, &state, &frequency_hz, &rpm));
  assert(state == SPEED_MEASUREMENT_PRIMEIRO_PULSO);
  assert(frequency_hz == 0.0 && rpm == 0.0);

  assert(speed_measurement_pulse(&measurement, 10696, timeout_us, 0));
  assert(evaluate(&measurement, 10696, 69, &state, &frequency_hz, &rpm));
  assert(state == SPEED_MEASUREMENT_MEDINDO);
  assert(measurement.period_us == 8696);
}

static void test_timeout_and_zero_rate(void) {
  speed_measurement_t measurement = {.started_us = 50};
  speed_measurement_state_t state;
  double frequency_hz = -1.0;
  double rpm = -1.0;

  assert(evaluate(&measurement, 50 + timeout_us - 1, 69, &state,
                  &frequency_hz, &rpm));
  assert(state == SPEED_MEASUREMENT_SEM_PULSOS);
  assert(evaluate(&measurement, 50 + timeout_us, 69, &state, &frequency_hz,
                  &rpm));
  assert(state == SPEED_MEASUREMENT_TIMEOUT);
  assert(frequency_hz == 0.0 && rpm == 0.0);

  assert(speed_measurement_pulse(&measurement, 2000000, timeout_us, 0));
  assert(speed_measurement_pulse(&measurement, 2010000, timeout_us, 0));
  assert(evaluate(&measurement, 2010000, 69, &state, &frequency_hz, &rpm));
  assert(state == SPEED_MEASUREMENT_MEDINDO && rpm > 0.0);

  int64_t stop_time = measurement.last_pulse_us + timeout_us;
  assert(!speed_measurement_period_available(&measurement, stop_time,
                                             timeout_us));
  assert(evaluate(&measurement, stop_time, 69, &state, &frequency_hz, &rpm));
  assert(state == SPEED_MEASUREMENT_TIMEOUT);
  assert(frequency_hz == 0.0 && rpm == 0.0);
}

static void test_resume_after_timeout_discards_gap(void) {
  speed_measurement_t measurement = {.started_us = 0};
  speed_measurement_state_t state;
  double frequency_hz;
  double rpm;
  assert(speed_measurement_pulse(&measurement, 1000, timeout_us, 0));
  assert(speed_measurement_pulse(&measurement, 2000, timeout_us, 0));
  assert(measurement.period_us == 1000);

  int64_t resumed_first = measurement.last_pulse_us + timeout_us;
  assert(speed_measurement_pulse(&measurement, resumed_first, timeout_us, 0));
  assert(measurement.pulse_count == 3);
  assert(measurement.period_us == 0);
  assert(evaluate(&measurement, resumed_first, 69, &state, &frequency_hz,
                  &rpm));
  assert(state == SPEED_MEASUREMENT_PRIMEIRO_PULSO);
  assert(frequency_hz == 0.0 && rpm == 0.0);

  assert(speed_measurement_pulse(&measurement, resumed_first + 10000,
                                 timeout_us, 0));
  assert(evaluate(&measurement, resumed_first + 10000, 69, &state,
                  &frequency_hz, &rpm));
  assert(state == SPEED_MEASUREMENT_MEDINDO);
  assert(measurement.period_us == 10000);
  assert(fabs(rpm - ((100.0 * 60.0) / 69.0)) < 1e-12);
}

static void test_minimum_interval_rejection(void) {
  speed_measurement_t measurement = {.started_us = 0};
  assert(speed_measurement_pulse(&measurement, 1000, timeout_us, 100));
  assert(!speed_measurement_pulse(&measurement, 1099, timeout_us, 100));
  assert(measurement.pulse_count == 1 && measurement.last_pulse_us == 1000);
  assert(speed_measurement_pulse(&measurement, 1100, timeout_us, 100));
  assert(measurement.pulse_count == 2 && measurement.period_us == 100);
}

static void test_count_is_stable_across_reads_and_timeout(void) {
  speed_measurement_t measurement = {.started_us = 100};
  speed_measurement_state_t state;
  double frequency_hz;
  double rpm;
  assert(speed_measurement_pulse(&measurement, 200, timeout_us, 0));
  assert(speed_measurement_pulse(&measurement, 1200, timeout_us, 0));
  for (int i = 0; i < 5; ++i) {
    assert(evaluate(&measurement, 1300 + i, 69, &state, &frequency_hz, &rpm));
    assert(state == SPEED_MEASUREMENT_MEDINDO);
    assert(measurement.pulse_count == 2);
  }
  assert(evaluate(&measurement, 1200 + timeout_us, 69, &state,
                  &frequency_hz, &rpm));
  assert(state == SPEED_MEASUREMENT_TIMEOUT);
  assert(measurement.pulse_count == 2);
  assert(measurement.period_us == 1000); // Raw history remains, not current.
}

static void test_pulses_per_revolution_is_configurable(void) {
  double frequency_69;
  double rpm_69;
  double frequency_50;
  double rpm_50;
  assert(speed_measurement_calculate_rate(12000, 69, &frequency_69, &rpm_69));
  assert(speed_measurement_calculate_rate(12000, 50, &frequency_50, &rpm_50));
  assert(frequency_69 == frequency_50);
  assert(fabs(rpm_69 - ((1000000.0 / 12000.0) * 60.0 / 69.0)) < 1e-12);
  assert(fabs(rpm_50 - 100.0) < 1e-12);
  assert(rpm_50 != rpm_69);
}

static void test_historical_period_is_not_current_after_timeout(void) {
  speed_measurement_t measurement = {.started_us = 0};
  speed_measurement_state_t state;
  double frequency_hz;
  double rpm;
  assert(speed_measurement_pulse(&measurement, 1000, timeout_us, 0));
  assert(speed_measurement_pulse(&measurement, 11000, timeout_us, 0));
  assert(measurement.period_us == 10000);
  assert(evaluate(&measurement, 11000 + timeout_us - 1, 69, &state,
                  &frequency_hz, &rpm));
  assert(state == SPEED_MEASUREMENT_MEDINDO);
  assert(evaluate(&measurement, 11000 + timeout_us, 69, &state,
                  &frequency_hz, &rpm));
  assert(state == SPEED_MEASUREMENT_TIMEOUT);
  assert(!speed_measurement_period_available(&measurement,
                                              11000 + timeout_us,
                                              timeout_us));
  assert(frequency_hz == 0.0 && rpm == 0.0);
}

static void test_invalid_and_long_running_counts(void) {
  speed_measurement_t measurement = {.started_us = INT64_C(5000000000)};
  assert(speed_measurement_pulse(&measurement, measurement.started_us + 1,
                                 timeout_us, 0));
  measurement.pulse_count = UINT32_MAX;
  assert(speed_measurement_pulse(&measurement, measurement.last_pulse_us + 1,
                                 timeout_us, 0));
  assert(measurement.pulse_count == UINT64_C(4294967296));

  speed_measurement_state_t state;
  double frequency_hz = -1.0;
  double rpm = -1.0;
  assert(!speed_measurement_evaluate(
      measurement.pulse_count, measurement.started_us,
      measurement.last_pulse_us, measurement.period_us, false,
      measurement.last_pulse_us, 0, 69, &state, &frequency_hz, &rpm));
  assert(state == SPEED_MEASUREMENT_ERRO);
  assert(frequency_hz == 0.0 && rpm == 0.0);
}

int main(void) {
  test_period_to_frequency();
  test_rpm_with_69_pulses_per_revolution();
  test_zero_period_and_zero_ppr_rejected();
  test_startup_and_first_pulse();
  test_timeout_and_zero_rate();
  test_resume_after_timeout_discards_gap();
  test_minimum_interval_rejection();
  test_count_is_stable_across_reads_and_timeout();
  test_pulses_per_revolution_is_configurable();
  test_historical_period_is_not_current_after_timeout();
  test_invalid_and_long_running_counts();
  puts("speed sensor bench tests passed");
  return 0;
}
