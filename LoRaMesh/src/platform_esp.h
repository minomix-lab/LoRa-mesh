// Часы, случайные числа и память во сне для ESP32 (и ESP8266).
// Реализуют IClock и IStorage из platform.h. Только для платы.
#pragma once

#ifdef ARDUINO

#include <Arduino.h>

#include "platform.h"

namespace loramesh {

// millis() и аппаратный генератор случайных чисел.
class EspClock : public IClock {
public:
    uint32_t nowMs() override { return millis(); }
    uint32_t random(uint32_t max) override;
};

// Память, которая переживает глубокий сон: на ESP32 - RTC-память
// (RTC_DATA_ATTR), на ESP8266 - пользовательская RTC-память.
// При выключении питания стирается.
class RtcStorage : public IStorage {
public:
    static constexpr size_t kCapacity = 480;  // байт
    bool load(void* data, size_t size) override;
    void save(const void* data, size_t size) override;
};

}  // namespace loramesh

#endif  // ARDUINO
