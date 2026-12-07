#include <Arduino.h>
#include <EEPROM.h>
#include <stdint.h>
#include "settings.h"
#include "conf.h"


namespace Settings {
  constexpr uint16_t brightness_format_tag = 0xA000;
  constexpr uint16_t brightness_format_mask = 0xFF00;
  constexpr uint32_t legacy_max_brightness = 4095;

  void begin() {
    EEPROM.begin(EEPROM_SIZE);
  }

  void saveBrightness(uint32_t brightness) {
    uint16_t value = brightness_format_tag | uint16_t(brightness > 100 ? 100 : brightness);

    EEPROM.write(0, highByte(value));
    EEPROM.write(1, lowByte(value));
    EEPROM.commit();
  }

  uint32_t loadBrightness() {
    uint16_t value = (uint16_t(EEPROM.read(0)) << 8) | EEPROM.read(1);

    if ((value & brightness_format_mask) == brightness_format_tag) {
      uint32_t brightness = value & 0xFF;
      return brightness <= 100 ? brightness : 0;
    }

    if (value <= legacy_max_brightness) {
      uint32_t brightness = (uint32_t(value) * 100 + legacy_max_brightness / 2) / legacy_max_brightness;

      saveBrightness(brightness);
      return brightness;
    }

    // Invalid EEPROM
    return 0;
  }
}