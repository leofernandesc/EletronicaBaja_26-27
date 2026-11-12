#include "speed_measurement.h"
#include <math.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define IRAM_ATTR
#endif

bool IRAM_ATTR speed_measurement_pulse(speed_measurement_t *state,
                                      int64_t now_us, int64_t stop_timeout_us,
                                      uint32_t min_pulse_interval_us) {
  if (state->pulse_count) {
    int64_t interval_us = now_us - state->last_pulse_us;
    if (interval_us <= 0 || interval_us < min_pulse_interval_us) return false;
    // A new pulse after stopping begins a new period measurement.
    state->period_us = interval_us < stop_timeout_us ? interval_us : 0;
  }
  state->last_pulse_us = now_us;
  state->pulse_count++;
  return true;
}

bool speed_measurement_period_available(const speed_measurement_t *state,
                                        int64_t now_us,
                                        int64_t stop_timeout_us) {
  if (!state || state->pulse_count < 2 || state->period_us <= 0 ||
      stop_timeout_us <= 0 || now_us < state->last_pulse_us)
    return false;
  return now_us - state->last_pulse_us < stop_timeout_us;
}

bool speed_measurement_read(const speed_measurement_t *state, int64_t now_us,
                            int64_t stop_timeout_us,
                            float distance_per_pulse_m, float *speed_mps) {
  *speed_mps = 0.0f;
  if (!isfinite(distance_per_pulse_m) || distance_per_pulse_m <= 0.0f)
    return false;
  int64_t reference_us = state->pulse_count ? state->last_pulse_us
                                          : state->started_us;
  if (now_us - reference_us >= stop_timeout_us) return true;
  if (state->period_us <= 0) return false;
  *speed_mps = distance_per_pulse_m * (1000000.0f / (float)state->period_us);
  if (!isfinite(*speed_mps)) {
    *speed_mps = 0.0f;
    return false;
  }
  return true;
}

bool speed_measurement_calculate_rate(int64_t period_us,
                                      uint32_t pulses_per_revolution,
                                      double *frequency_hz, double *rpm) {
  if (!frequency_hz || !rpm) return false;
  *frequency_hz = 0.0;
  *rpm = 0.0;
  if (period_us <= 0 || pulses_per_revolution == 0) return false;

  double frequency = 1000000.0 / (double)period_us;
  double rotations_per_minute =
      (frequency * 60.0) / (double)pulses_per_revolution;
  if (!isfinite(frequency) || !isfinite(rotations_per_minute)) return false;
  *frequency_hz = frequency;
  *rpm = rotations_per_minute;
  return true;
}

bool speed_measurement_evaluate(uint64_t pulse_count, int64_t started_us,
                                int64_t last_pulse_us, int64_t period_us,
                                bool period_available, int64_t now_us,
                                int64_t stop_timeout_us,
                                uint32_t pulses_per_revolution,
                                speed_measurement_state_t *out_state,
                                double *out_frequency_hz, double *out_rpm) {
  if (!out_state || !out_frequency_hz || !out_rpm) return false;
  *out_state = SPEED_MEASUREMENT_ERRO;
  *out_frequency_hz = 0.0;
  *out_rpm = 0.0;
  if (stop_timeout_us <= 0 || now_us < started_us) return false;

  if (pulse_count == 0) {
    *out_state = now_us - started_us >= stop_timeout_us
                     ? SPEED_MEASUREMENT_TIMEOUT
                     : SPEED_MEASUREMENT_SEM_PULSOS;
    return true;
  }
  if (last_pulse_us < started_us || now_us < last_pulse_us) return false;
  if (now_us - last_pulse_us >= stop_timeout_us) {
    *out_state = SPEED_MEASUREMENT_TIMEOUT;
    return true;
  }
  if (!period_available) {
    *out_state = SPEED_MEASUREMENT_PRIMEIRO_PULSO;
    return true;
  }
  if (pulse_count < 2 || period_us <= 0 ||
      !speed_measurement_calculate_rate(period_us, pulses_per_revolution,
                                        out_frequency_hz, out_rpm))
    return false;

  *out_state = SPEED_MEASUREMENT_MEDINDO;
  return true;
}
