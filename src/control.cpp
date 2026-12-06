#include <Arduino.h>
#include <atomic>
#include <stdint.h>
#include <cmath>

#include "control.h"
#include "settings.h"

namespace Control {
namespace {
  std::atomic<uint32_t> requestedBrightness{0};

  constexpr float non_linear_coeff = 2.2f;

  constexpr uint32_t max_control_pwm = 2000;
  constexpr uint32_t max_pwm_val = 4095;
  constexpr uint16_t max_current_ma = 1100;
  constexpr float shunt_res_ohm = 0.240;
  constexpr float transfer_coef = 0.93107;
  constexpr uint32_t zero_voltage_mv = 252;
  constexpr uint8_t averaging_counts = 32;

  // PI
  constexpr float proportional_part = 0.1;
  constexpr float integral_part = 0.05;


  constexpr uint32_t threshold_close_transistor_pct = 2;
  constexpr uint32_t threshold_open_transistor_pct = 98;

  struct CurrentLutEntry {
    uint16_t pwm;
    float current_mA;
  };

  constexpr CurrentLutEntry currentLut[] = {
    {1400,    3.0f},
    {1450,   16.0f},
    {1500,   43.0f},
    {1550,  141.0f},
    {1600,  309.0f},
    {1640,  479.0f},
    {1680,  656.0f},
    {1700,  743.0f},
    {1740,  925.0f},
    {1760,  996.0f},
    {1800, 1066.0f},
    {1920, 1093.0f}
  };

  constexpr size_t currentLutSize = sizeof(currentLut) / sizeof(currentLut[0]);

  uint32_t calculate_duty(uint32_t in) {
    return map(in, SERVER_SLIDER_MIN, SERVER_SLIDER_MAX, 0, (1UL << resolution) - 1);
  }

  void applyPwmDuty(uint32_t duty) {
    ledcWrite(ledPin, duty);
  }

  float perceptive_correction(float brightness) {
    return powf(brightness / 100.0f, non_linear_coeff);
  }

  float target_current(float perceptive_corrected) {
    return max_current_ma * perceptive_corrected;
  }

  uint32_t lut_interpolation(float target_current) {
    if (!(target_current > 0.0f)) {
        return 0;
    }

    if (target_current >= max_current_ma) {
        return max_pwm_val;
    }

    if (target_current <= currentLut[0].current_mA) {
        return currentLut[0].pwm;
    }

    if (target_current >= currentLut[currentLutSize - 1].current_mA) {
        return currentLut[currentLutSize - 1].pwm;
    }

    for (size_t i = 1; i < currentLutSize; i++) {
        const CurrentLutEntry& prev = currentLut[i - 1];
        const CurrentLutEntry& curr = currentLut[i];

        if (curr.current_mA >= target_current) {
            float I1 = prev.current_mA;
            float I2 = curr.current_mA;

            uint32_t PWM1 = prev.pwm;
            uint32_t PWM2 = curr.pwm;

            if (I2 <= I1) {
                return PWM2;
            }

            float k = (target_current - I1) / (I2 - I1);
            float pwm = PWM1 + k * (PWM2 - PWM1);

            return static_cast<uint32_t>(roundf(pwm));
        }
    }

    return currentLut[currentLutSize - 1].pwm;
  }

  float read_current() {
    float accumulator = 0;
    for (int i = 0; i < averaging_counts; i++) {
      float voltage_mv = static_cast<float>(analogReadMilliVolts(ADCPin));
      float current_ma = (voltage_mv - zero_voltage_mv) / (shunt_res_ohm * transfer_coef);

      accumulator += current_ma;
    }

    return max(0.0f, accumulator / averaging_counts);
  }

  uint32_t pi_step(uint32_t expectedBrightness) {
    static float oldIntegratorS = 0;

    float expectedBrightnessPct = expectedBrightness * 100.0f / SERVER_SLIDER_MAX;

    if (expectedBrightnessPct < threshold_close_transistor_pct) {
      oldIntegratorS = 0;
      return 0;
    }

    if (expectedBrightnessPct > threshold_open_transistor_pct) {
      oldIntegratorS = 0;
      return max_pwm_val;
    }

    float correctedBrighness = perceptive_correction(expectedBrightnessPct);
    float targetCurrent = target_current(correctedBrighness);
    uint32_t interpolatedPWM = lut_interpolation(targetCurrent);

    float error_current = targetCurrent - read_current();

    float correctionP = proportional_part * error_current;
    float newIntegratorS = oldIntegratorS + error_current * integral_part * (CONTROL_TASK_DELAY_MS / 1000.0f); // TODO: Measure real dt

    float candidatePWM = interpolatedPWM + correctionP + newIntegratorS;

    // TODO: Create more readable if for anti-windup
    if (!((candidatePWM > max_control_pwm && error_current > 0.0f) || (candidatePWM < 0.0f && error_current < 0.0f))) {
        oldIntegratorS = newIntegratorS;
    }

    float resultedPWM = interpolatedPWM + correctionP + oldIntegratorS;

    float clampedPWM = constrain(resultedPWM, 0.0f, float(max_control_pwm));

    return static_cast<uint32_t>(clampedPWM);
  }

  void controlThread(void *arg) {
    pinMode(ledPin, OUTPUT);
    digitalWrite(ledPin, LOW);

    ledcAttach(ledPin, freq, resolution);

    while(1) {
      applyPwmDuty(pi_step(requestedBrightness.load()));
      vTaskDelay(pdMS_TO_TICKS(CONTROL_TASK_DELAY_MS));
    }
  }

  void storageThread(void *arg) {

    while(1) {
      vTaskDelay(pdMS_TO_TICKS(SAVE_PWM_VALUE_TIMEOUT_S * 1000));

      uint32_t current_setpoint = requestedBrightness.load();

      if (current_setpoint != Settings::loadBrightness()) {
          Settings::saveBrightness(current_setpoint);
      }
    }
  }

  void init_ADC() {
    pinMode(ADCPin, INPUT);
    analogReadResolution(ADCRes);
    analogSetPinAttenuation(ADCPin, ADC_0db);
  }

  } // anonymous namespace

  void begin() {
    Settings::begin();

    requestedBrightness.store(Settings::loadBrightness());
    init_ADC();

    xTaskCreate(controlThread, "controlThread", 4096, NULL, 2, NULL);
    xTaskCreate(storageThread, "storageThread", 2048, NULL, 1, NULL);
  }

  void setBrightness(uint32_t brightness) {
    requestedBrightness.store(brightness);
  }

  uint32_t getBrightness() {
    return requestedBrightness.load();
  }
}