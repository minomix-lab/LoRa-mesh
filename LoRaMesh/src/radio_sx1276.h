// Радио SX1276 (модули RFM95W, Ra-01H и подобные) через библиотеку RadioLib
// (MIT, автор Jan Gromes, github.com/jgromes/RadioLib), версии 7.x и 8.x.
// Реализует IRadio из platform.h - так же, как radio_sx1262, поэтому вся
// остальная библиотека работает с ним без изменений. Главная плата для
// него - ESP8266, но собирается и для ESP32.
// Только для платы: на компьютере файл пустой.
//
// Совместимость в эфире с SX1262 (LilyGo T3S3): частота, SF, полоса,
// избыточность, преамбула, контрольная сумма и явный заголовок берутся из
// того же Config, что и у SX1262, а слово синхронизации пересчитывается
// самим RadioLib (подробно - в radio_sx1276.cpp).
#pragma once

#ifdef ARDUINO

#include <RadioLib.h>

#include "config.h"
#include "platform.h"
#include "rx_watch.h"

namespace loramesh {

class RadioSx1276 : public IRadio {
public:
    // pins - выводы платы (например, kPinsEsp8266Sx1276), cfg - частота,
    // мощность и т.д. Объекты запоминаются по ссылке: они должны жить, пока
    // живёт радио. useRfo - передатчик на выходе RFO вместо PA_BOOST: у
    // модулей RFM95W, Ra-01H, Ra-02 антенна подключена к PA_BOOST, и с RFO они
    // почти не излучают, поэтому по умолчанию false.
    RadioSx1276(const BoardPins& pins, const Config& cfg, bool useRfo = false);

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
    // Мощность, которую радио поставило на самом деле (дБм): через PA_BOOST
    // меньше 2 дБм не бывает, и меньшие значения поднимаются до 2.
    int8_t actualPowerDbm() const { return power_; }

private:
    void listen();  // снова слушать эфир
    bool receivingNow();  // идёт приём (или пакет ещё не забрали): радио не трогать
    int16_t startChip();  // запуск чипа (разный в RadioLib 7 и 8)
    uint16_t irqFlags();  // флаги радио, прочитанные по SPI

    const BoardPins& pins_;
    const Config& cfg_;
    bool useRfo_;
    Module module_;
    SX1276 chip_;
    bool started_ = false;
    bool asleep_ = false;
    RxWatch watch_;
    int8_t power_ = 0;
    int lastError_ = 0;
    uint32_t crcErrors_ = 0;
};

}  // namespace loramesh

#endif  // ARDUINO
