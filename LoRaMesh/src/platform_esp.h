// Часы, случайные числа и память во сне для ESP32 (и ESP8266).
// Реализуют IClock и IStorage из platform.h. Только для платы.
#pragma once

#ifdef ARDUINO

#include <Arduino.h>

#include "leaf_state.h"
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
#if defined(ESP8266)
    static constexpr size_t kCapacity = 504;   // байт: 512 минус заголовок блока
#else
    static constexpr size_t kCapacity = 2048;  // байт из 8 КБ памяти часов ESP32
#endif
    bool load(void* data, size_t size) override;
    void save(const void* data, size_t size) override;
};

// Память листа (leaf_state.h) обязана помещаться в память во сне.
static_assert(LeafState::kStoredSize <= RtcStorage::kCapacity,
              "состояние листа не влезает в память во сне: уменьшите N_буф или leafSensors");

}  // namespace loramesh

#endif  // ARDUINO
