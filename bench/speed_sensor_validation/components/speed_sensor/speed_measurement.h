#pragma once

// Internal pulse model, also built directly for deterministic host tests.
#include <stdbool.h>
#include <stdint.h>

typedef enum {
  SPEED_MEASUREMENT_SEM_PULSOS,
  SPEED_MEASUREMENT_PRIMEIRO_PULSO,
  SPEED_MEASUREMENT_MEDINDO,
  SPEED_MEASUREMENT_TIMEOUT,
  SPEED_MEASUREMENT_ERRO,
} speed_measurement_state_t;

typedef struct {
  int64_t started_us;
  int64_t last_pulse_us;
  int64_t period_us;
  uint64_t pulse_count;
} speed_measurement_t;

bool speed_measurement_pulse(speed_measurement_t *state, int64_t now_us,
                             int64_t stop_timeout_us,
                             uint32_t min_pulse_interval_us);
bool speed_measurement_period_available(const speed_measurement_t *state,
                                        int64_t now_us,
                                        int64_t stop_timeout_us);
bool speed_measurement_read(const speed_measurement_t *state, int64_t now_us,
                            int64_t stop_timeout_us,
                            float distance_per_pulse_m, float *speed_mps);
bool speed_measurement_calculate_rate(int64_t period_us,
                                      uint32_t pulses_per_revolution,
                                      double *frequency_hz, double *rpm);
bool speed_measurement_evaluate(uint64_t pulse_count, int64_t started_us,
                                int64_t last_pulse_us, int64_t period_us,
                                bool period_available, int64_t now_us,
                                int64_t stop_timeout_us,
                                uint32_t pulses_per_revolution,
                                speed_measurement_state_t *out_state,
                                double *out_frequency_hz, double *out_rpm);
