// Часы, случайные числа и память во сне для ESP32 (и ESP8266).
// Реализуют IClock и IStorage из platform.h. Только для платы.
#pragma once

#ifdef ARDUINO

#include <Arduino.h>

#include "leaf.h"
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
    // 512 байт пользовательской RTC-памяти ESP8266: 24 байта - служебные
    // (счётчик пробуждений, часы, остаток длинного сна), 8 - заголовок блока.
    static constexpr size_t kCapacity = 480;
#else
    static constexpr size_t kCapacity = 2048;  // байт из 8 КБ памяти часов ESP32
#endif
    bool load(void* data, size_t size) override;
    void save(const void* data, size_t size) override;
};

// --- Сон, причина запуска, часы, идущие во сне ---

// Почему плата запустилась: после глубокого сна, включения, просадки
// напряжения (П-06) или по другой причине.
ResetReason espResetReason();

// Часы платы в секундах. На ESP32 они идут и во время глубокого сна
// (системное время ESP-IDF), но обнуляются при выключении питания.
// exact - время точное (его ставили через espSetUnixTime после включения).
uint32_t espUnixTime(bool& exact);
// Поставить точное время (UNIX, секунды).
void espSetUnixTime(uint32_t unixSec);

// Уснуть глубоким сном на ms миллисекунд; плата проснётся с начала
// программы (setup). holdPin - вывод, который держать во сне как есть
// (выбор радиочипа, чтобы радио не проснулось от помехи), -1 - никакой.
// Не возвращается.
[[noreturn]] void espDeepSleep(uint32_t ms, int8_t holdPin);
// Отпустить вывод, удержанный во сне (звать после пробуждения до работы с радио).
void espReleaseHold(int8_t pin);

// ESP8266 спит не дольше ~3,5 ч за раз (предел таймера, ESP.deepSleepMax()).
// Более длинный сон espDeepSleep делит на части и помнит остаток; эту функцию
// надо вызвать первой после пробуждения: если от сна остался остаток, плата
// сразу засыпает снова (не возвращается). На ESP32 ничего не делает.
// Для пробуждения ESP8266 вывод GPIO16 (D0) соединяют перемычкой с RST.
void espContinueLongSleep();

// Счётчик пробуждений, который переживает глубокий сон (на ESP32 - в памяти
// часов, на ESP8266 - в служебной части RTC-памяти).
uint32_t espWakeCount();
void espSetWakeCount(uint32_t n);

// Предупреждение «не уснул вовремя» (П-05): через ms миллисекунд после
// вызова напечатать предупреждение, если до этого не позвали
// espCancelSleepWarning. ms = 0 - не следить.
void espStartSleepWarning(uint32_t ms);
void espCancelSleepWarning();

// Память листа (leaf_state.h) обязана помещаться в память во сне.
static_assert(LeafState::kStoredSize <= RtcStorage::kCapacity,
              "состояние листа не влезает в память во сне: уменьшите N_буф или leafSensors");

}  // namespace loramesh

#endif  // ARDUINO
