// Радио SX1262 через библиотеку RadioLib (MIT, автор Jan Gromes,
// github.com/jgromes/RadioLib), версии 7.x и 8.x. Реализует IRadio из platform.h.
// Только для платы: на компьютере файл пустой.
#pragma once

#ifdef ARDUINO

#include <RadioLib.h>

#include "config.h"
#include "platform.h"
#include "rx_watch.h"

namespace loramesh {

class RadioSx1262 : public IRadio {
public:
    // pins - выводы платы (например, kPinsT3S3), cfg - частота, мощность и т.д.
    // Объекты запоминаются по ссылке: они должны жить, пока живёт радио.
    RadioSx1262(const BoardPins& pins, const Config& cfg);

    bool begin() override;
    int send(const uint8_t* data, size_t len) override;
    int channelBusy() override;
    bool receive(uint8_t* buf, size_t& len, int16_t& rssi, float& snr) override;
    uint32_t airTimeMs(size_t len) override;
    void sleep() override;

    // Код последней ошибки RadioLib (0 - ошибок не было).
    // Расшифровка: RadioLib, файл src/TypeDef.h.
    int lastError() const { return lastError_; }
    // Сколько пакетов пришло с испорченной контрольной суммой.
    uint32_t crcErrors() const { return crcErrors_; }

private:
    void listen();  // снова слушать эфир
    bool receivingNow();  // идёт приём (или пакет ещё не забрали): радио не трогать
    int16_t startChip(float tcxoVolts);  // запуск чипа (разный в RadioLib 7 и 8)

    const BoardPins& pins_;
    const Config& cfg_;
    Module module_;
    SX1262 chip_;
    bool started_ = false;
    bool asleep_ = false;
    RxWatch watch_;
    int lastError_ = 0;
    uint32_t crcErrors_ = 0;
};

}  // namespace loramesh

#endif  // ARDUINO
