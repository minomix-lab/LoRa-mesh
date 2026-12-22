// Радио SX1262 через RadioLib (MIT, Jan Gromes). Приём по прерыванию DIO1
// с флагом - как в примере RadioLib SX126x_Receive_Interrupt.
// Собирается и с RadioLib 7.x, и с 8.x (в 8.x другой способ запуска).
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

// Порог проверки канала: выше - меньше ложных «занято», но хуже слышны
// слабые сигналы. RadioLib берёт SF + 13; на проверке 8в (22.12) при SF10
// этого мало - «занято» бывало и в тишине. Берём на 1 больше и не меньше 22.
// Подобрано осторожно, без таблицы производителя: проверить на платах.
uint8_t cadPeak(uint8_t sf) { return sf < 8 ? 22 : static_cast<uint8_t>(sf + 14); }
}  // namespace

RadioSx1262::RadioSx1262(const BoardPins& pins, const Config& cfg)
    : pins_(pins),
      cfg_(cfg),
      module_(pins.cs, pins.dio1, pins.rst, pins.busy, SPI),
      chip_(&module_) {}

#if RADIOLIB_VERSION_MAJOR >= 8
// RadioLib 8 задаёт напряжение кварца выбором из списка, а не числом.
static RadioLibTCXOVoltage_t tcxoFromVolts(float v) {
    if (v <= 0) return RadioLibTCXOVoltage_t::VoltageNone;
    if (v < 1.65f) return RadioLibTCXOVoltage_t::Voltage1V6;
    if (v < 1.75f) return RadioLibTCXOVoltage_t::Voltage1V7;
    if (v < 2.0f) return RadioLibTCXOVoltage_t::Voltage1V8;
    if (v < 2.3f) return RadioLibTCXOVoltage_t::Voltage2V2;
    if (v < 2.55f) return RadioLibTCXOVoltage_t::Voltage2V4;
    if (v < 2.85f) return RadioLibTCXOVoltage_t::Voltage2V7;
    if (v < 3.15f) return RadioLibTCXOVoltage_t::Voltage3V0;
    return RadioLibTCXOVoltage_t::Voltage3V3;
}
#endif

int16_t RadioSx1262::startChip(float tcxoVolts) {
#if RADIOLIB_VERSION_MAJOR >= 8
    // RadioLib 8: все настройки одним набором, частота и полоса в герцах.
    ConfigLoRa_t c;
    c.frequency = static_cast<uint32_t>(cfg_.frequencyMHz * 1000000.0f + 0.5f);
    c.bandwidth = static_cast<uint32_t>(cfg_.bandwidthKHz * 1000.0f + 0.5f);
    c.spreadingFactor = cfg_.spreadingFactor;
    c.codingRate = cfg_.codingRate;
    c.syncWord = cfg_.syncWord;
    c.power = cfg_.txPowerDbm;
    c.preambleLength = cfg_.preambleLength;
    chip_.tcxoVoltage = tcxoFromVolts(tcxoVolts);
    return chip_.begin(c);
#else
    // RadioLib 7: настройки списком, частота в МГц, полоса в кГц.
    return chip_.begin(cfg_.frequencyMHz, cfg_.bandwidthKHz, cfg_.spreadingFactor,
                       cfg_.codingRate, cfg_.syncWord, cfg_.txPowerDbm,
                       cfg_.preambleLength, tcxoVolts);
#endif
}

bool RadioSx1262::begin() {
    lastError_ = 0;
#if defined(ESP8266)
    SPI.begin();  // у ESP8266 шина SPI только на своих выводах: 14, 12, 13
#else
    SPI.begin(pins_.sck, pins_.miso, pins_.mosi, pins_.cs);
#endif
    int16_t st = startChip(pins_.tcxoVolts);
    if (st != RADIOLIB_ERR_NONE && pins_.tcxoVolts > 0) {
        // На части модулей вместо управляемого кварца (TCXO) обычный -
        // пробуем без него.
        st = startChip(0);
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
    watch_.reset();
    // Кроме обычных отметок просим «слышу начало пакета»: по ней channelBusy
    // узнаёт, что идёт приём. Прерывание - по-прежнему только «пакет принят».
    int16_t st = chip_.startReceive(RADIOLIB_SX126X_RX_TIMEOUT_INF,
                                    RADIOLIB_IRQ_RX_DEFAULT_FLAGS | (1UL << RADIOLIB_IRQ_PREAMBLE_DETECTED),
                                    RADIOLIB_IRQ_RX_DEFAULT_MASK, 0);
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

bool RadioSx1262::receivingNow() {
    if (asleep_) return false;
    if (gDio1Flag) return true;  // принят, но ещё не прочитан
    const uint32_t irq = chip_.getIrqFlags();
    return watch_.receiving(millis(), (irq & RADIOLIB_SX126X_IRQ_PREAMBLE_DETECTED) != 0,
                            (irq & RADIOLIB_SX126X_IRQ_HEADER_VALID) != 0,
                            preambleHeaderMs(cfg_.spreadingFactor, cfg_.bandwidthKHz, cfg_.preambleLength),
                            airTimeMs(255));
}

int RadioSx1262::channelBusy() {
    if (!started_) return RADIOLIB_ERR_CHIP_NOT_FOUND;
    // Проверка канала обрывает приём - посреди пакета её не делаем (rx_watch.h).
    if (receivingNow()) return radio_status::Busy;
    // «Занят» - только если проверка канала услышала LoRa два раза подряд.
    // На проверке 8в (22.12, SF10) SX1262 у шлюза и листа десятки раз подряд
    // слышала «занято», когда никто не передавал, а SX1276 рядом - ни разу:
    // одиночные ложные срабатывания. Настоящий пакет при SF10 длится сотни
    // мс и попадает в обе проверки (каждая - 4 символа, около 33 мс).
    ChannelScanConfig_t scan = {};
    scan.cad.symNum = RADIOLIB_SX126X_CAD_ON_4_SYMB;
    scan.cad.detPeak = cadPeak(cfg_.spreadingFactor);
    scan.cad.detMin = RADIOLIB_SX126X_CAD_PARAM_DET_MIN;
    scan.cad.exitMode = RADIOLIB_SX126X_CAD_GOTO_STDBY;
    scan.cad.irqFlags = RADIOLIB_IRQ_CAD_DEFAULT_FLAGS;
    scan.cad.irqMask = RADIOLIB_IRQ_CAD_DEFAULT_MASK;
    int16_t st = chip_.scanChannel(scan);
    if (st == RADIOLIB_LORA_DETECTED) st = chip_.scanChannel(scan);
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
    watch_.reset();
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
