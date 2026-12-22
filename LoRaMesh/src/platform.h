// Интерфейсы к железу: часы, радио, память во сне.
// Логика библиотеки работает только через них, а не через Arduino напрямую.
// На плате их реализуют radio_sx1262 и platform_esp, в проверках на
// компьютере - заглушки из tests/fakes.h. Поэтому файл без Arduino.h.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace loramesh {

// Часы и случайные числа.
class IClock {
public:
    virtual ~IClock() = default;
    // Миллисекунды с запуска. Через ~49 суток переходит через 0,
    // поэтому разницу времени считать вычитанием: now - before.
    virtual uint32_t nowMs() = 0;
    // Случайное число от 0 до max - 1 (max = 0 - всегда 0).
    virtual uint32_t random(uint32_t max) = 0;
};

// Коды ответа радио (совпадают с RadioLib там, где он даёт свой код).
namespace radio_status {
constexpr int Ok = 0;
constexpr int Free = 0;   // channelBusy: канал свободен
constexpr int Busy = 1;   // channelBusy: в канале кто-то говорит
}  // namespace radio_status

// Радиомодуль LoRa.
class IRadio {
public:
    virtual ~IRadio() = default;
    // Включить и настроить радио. false - модуль не отвечает или
    // настройка не принята (код ошибки - у конкретной реализации).
    virtual bool begin() = 0;
    // Передать пакет и дождаться конца передачи. 0 - передан,
    // меньше 0 - ошибка. После передачи радио снова слушает эфир.
    virtual int send(const uint8_t* data, size_t len) = 0;
    // Проверка канала (CAD): radio_status::Busy - кто-то говорит,
    // radio_status::Free - свободно, меньше 0 - ошибка. Не обрывает приём:
    // пакет принимается или уже принят, но не забран через receive, - Busy.
    virtual int channelBusy() = 0;
    // Не ждёт: есть ли принятый пакет. len на входе - размер buf,
    // на выходе - длина пакета. Пакеты с испорченной суммой (CRC)
    // не отдаются. rssi - сила сигнала в дБм, snr - отношение
    // сигнал/шум в дБ.
    virtual bool receive(uint8_t* buf, size_t& len, int16_t& rssi, float& snr) = 0;
    // Сколько миллисекунд займёт в эфире пакет длиной len.
    virtual uint32_t airTimeMs(size_t len) = 0;
    // Усыпить радио (настройки сохраняются). Любая следующая
    // операция будит его сама.
    virtual void sleep() = 0;
};

// Память, которая переживает глубокий сон (на ESP32 - RTC-память).
class IStorage {
public:
    virtual ~IStorage() = default;
    // false - сохранённых данных нет (первое включение).
    virtual bool load(void* data, size_t size) = 0;
    virtual void save(const void* data, size_t size) = 0;
};

}  // namespace loramesh
