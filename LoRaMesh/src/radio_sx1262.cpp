// Радио SX1262 через RadioLib (MIT, Jan Gromes). Приём по прерыванию DIO1
// с флагом - как в примере RadioLib SX126x_Receive_Interrupt.
#ifdef ARDUINO

#include "radio_sx1262.h"

#include <SPI.h>

namespace loramesh {

namespace {
// Радиочип дёргает вывод DIO1, когда пакет принят (или передан, или
// закончилась проверка канала). Обработчик прерывания только ставит флаг,
// всё остальное делается в обычном коде.
volatile bool gDio1Flag = false;

void IRAM_ATTR onDio1() { gDio1Flag = true; }
}  // namespace

RadioSx1262::RadioSx1262(const BoardPins& pins, const Config& cfg)
    : pins_(pins),
      cfg_(cfg),
      module_(pins.cs, pins.dio1, pins.rst, pins.busy, SPI),
      chip_(&module_) {}

bool RadioSx1262::begin() {
    lastError_ = 0;
    SPI.begin(pins_.sck, pins_.miso, pins_.mosi, pins_.cs);
    int16_t st = chip_.begin(cfg_.frequencyMHz, cfg_.bandwidthKHz, cfg_.spreadingFactor,
                             cfg_.codingRate, cfg_.syncWord, cfg_.txPowerDbm,
                             cfg_.preambleLength, pins_.tcxoVolts);
    if (st != RADIOLIB_ERR_NONE && pins_.tcxoVolts > 0) {
        // На части модулей вместо управляемого кварца (TCXO) обычный -
        // пробуем без него.
        st = chip_.begin(cfg_.frequencyMHz, cfg_.bandwidthKHz, cfg_.spreadingFactor,
                         cfg_.codingRate, cfg_.syncWord, cfg_.txPowerDbm,
                         cfg_.preambleLength, 0);
    }
    if (st == RADIOLIB_ERR_NONE) st = chip_.setCRC(cfg_.crc ? 2 : 0);
    // Ограничение тока передатчика с запасом (по умолчанию RadioLib - 60 мА).
    if (st == RADIOLIB_ERR_NONE) st = chip_.setCurrentLimit(140.0f);
    if (st != RADIOLIB_ERR_NONE) {
        lastError_ = st;
        return false;
    }
    chip_.setDio1Action(onDio1);
    started_ = true;
    listen();
    return lastError_ == 0;
}

void RadioSx1262::listen() {
    asleep_ = false;
    gDio1Flag = false;
    int16_t st = chip_.startReceive();
    if (st != RADIOLIB_ERR_NONE) lastError_ = st;
}

int RadioSx1262::send(const uint8_t* data, size_t len) {
    if (!started_) return RADIOLIB_ERR_CHIP_NOT_FOUND;
    // transmit ждёт конца передачи; DIO1 при этом тоже срабатывает,
    // поэтому listen() сбрасывает флаг.
    int16_t st = chip_.transmit(data, len);
    if (st != RADIOLIB_ERR_NONE) lastError_ = st;
    listen();
    return st;
}

int RadioSx1262::channelBusy() {
    if (!started_) return RADIOLIB_ERR_CHIP_NOT_FOUND;
    int16_t st = chip_.scanChannel();
    listen();
    if (st == RADIOLIB_LORA_DETECTED) return radio_status::Busy;
    if (st == RADIOLIB_CHANNEL_FREE) return radio_status::Free;
    lastError_ = st;
    return st;
}

bool RadioSx1262::receive(uint8_t* buf, size_t& len, int16_t& rssi, float& snr) {
    if (!started_) return false;
    if (asleep_) listen();  // после сна снова слушаем эфир
    if (!gDio1Flag) return false;
    gDio1Flag = false;
    size_t n = chip_.getPacketLength();
    if (n > len) n = len;  // больше 255 не бывает, буфер обычно 255
    int16_t st = chip_.readData(buf, n);
    if (st == RADIOLIB_ERR_CRC_MISMATCH) {
        crcErrors_++;
        return false;
    }
    if (st != RADIOLIB_ERR_NONE || n == 0) {
        if (st != RADIOLIB_ERR_NONE) lastError_ = st;
        return false;
    }
    len = n;
    rssi = static_cast<int16_t>(chip_.getRSSI());
    snr = chip_.getSNR();
    return true;
}

uint32_t RadioSx1262::airTimeMs(size_t len) {
    // RadioLib считает в микросекундах; округляем вверх.
    return static_cast<uint32_t>((chip_.getTimeOnAir(len) + 999) / 1000);
}

void RadioSx1262::sleep() {
    if (!started_) return;
    chip_.sleep();
    asleep_ = true;
    gDio1Flag = false;
}

}  // namespace loramesh

#endif  // ARDUINO
