// Радио SX1276 через RadioLib (MIT, Jan Gromes). Принят ли пакет, всегда
// решает флаг в регистре радио (чтение по SPI); прерывание DIO0 только
// подсказка. Так приём верен и без DIO0 (pins.dio0 = -1), и когда провод
// DIO0 подключён не туда.
// Собирается и с RadioLib 7.x, и с 8.x (в 8.x другой способ запуска).
//
// Почему SX1276 слышит SX1262 и наоборот (проверено по исходникам RadioLib 8.0.0):
// 1. Слово синхронизации. У SX127x это один байт в регистре 0x39 -
//    SX127x::setSyncWord пишет его как есть. У SX126x - два байта в регистрах
//    0x0740-0x0741, и SX126x::setSyncWord(sw, controlBits = 0x44) раскладывает
//    байт так: старшие половины - в первый байт, младшие - во второй, а
//    свободные места заполняет 4: 0x25 -> 0x24 0x54. Это ровно то, как SX126x
//    понимает однобайтовое слово SX127x (известная пара: 0x12 у SX127x =
//    0x1424 у SX126x, 0x34 = 0x3444). Поэтому обоим чипам передаётся одно и
//    то же значение Config::syncWord (0x25), и они слышат друг друга.
//    Ставить SX1276 «0x2454» нельзя - его регистр однобайтовый.
// 2. Контрольная сумма. radio_sx1262 включает её как setCRC(2) (2 байта),
//    SX1276 - setCRC(true): у LoRa она всегда 16-битная, одна и та же.
// 3. Оптимизация низкой скорости (LDRO). RadioLib включает её сам у обоих
//    чипов по одному правилу: символ длиннее 16 мс (SF11 и SF12 при 125 кГц).
//    При SF7 и SF10 выключена у обоих - совпадает.
// 4. Явный заголовок, прямая (не перевёрнутая) модуляция, преамбула 8 -
//    по умолчанию у обоих, преамбула берётся из Config.
// 5. Частота: SX1276 (и RFM95W, Ra-01H) - 862-1020 МГц, 869 МГц подходит.
//    SX1278 (Ra-01, Ra-02 433) отвечает той же версией чипа 0x12, но на
//    869 МГц не работает - отличить можно только по надписи на модуле.
#ifdef ARDUINO

#include "radio_sx1276.h"

#include <SPI.h>

namespace loramesh {

namespace {
// Радиочип поднимает DIO0, когда пакет принят (или передан, или закончилась
// проверка канала). Обработчик прерывания только ставит флаг.
volatile bool gDio0Flag = false;

void IRAM_ATTR onDio0() { gDio0Flag = true; }

constexpr uint8_t kPowerBoostMin = 2;   // PA_BOOST: от 2 дБм
constexpr uint8_t kPowerBoostMax = 17;  // PA_BOOST без режима 20 дБм
constexpr int8_t kPowerRfoMin = -4;
constexpr int8_t kPowerRfoMax = 15;
}  // namespace

RadioSx1276::RadioSx1276(const BoardPins& pins, const Config& cfg, bool useRfo)
    : pins_(pins),
      cfg_(cfg),
      useRfo_(useRfo),
      // Module(NSS, «прерывание» = DIO0, сброс, «вывод» = DIO1).
      module_(pins.cs, pins.dio0 >= 0 ? pins.dio0 : RADIOLIB_NC,
              pins.rst >= 0 ? pins.rst : RADIOLIB_NC, pins.dio1 >= 0 ? pins.dio1 : RADIOLIB_NC, SPI),
      chip_(&module_) {}

int16_t RadioSx1276::startChip() {
    // Мощность сразу правильная: у SX1276 выход PA_BOOST не умеет меньше 2 дБм,
    // RFO - меньше -4. Config разрешает до -9 (для стола) - поднимаем.
    int p = cfg_.txPowerDbm;
    if (useRfo_) {
        if (p < kPowerRfoMin) p = kPowerRfoMin;
        if (p > kPowerRfoMax) p = kPowerRfoMax;
    } else {
        if (p < kPowerBoostMin) p = kPowerBoostMin;
        if (p > kPowerBoostMax) p = kPowerBoostMax;
    }
    power_ = static_cast<int8_t>(p);
    // В begin мощность ставится в 10 дБм (через PA_BOOST), настоящая - ниже.
#if RADIOLIB_VERSION_MAJOR >= 8
    // RadioLib 8: все настройки одним набором, частота и полоса в герцах.
    ConfigLoRa_t c;
    c.frequency = static_cast<uint32_t>(cfg_.frequencyMHz * 1000000.0f + 0.5f);
    c.bandwidth = static_cast<uint32_t>(cfg_.bandwidthKHz * 1000.0f + 0.5f);
    c.spreadingFactor = cfg_.spreadingFactor;
    c.codingRate = cfg_.codingRate;
    c.syncWord = cfg_.syncWord;
    c.power = 10;
    c.preambleLength = cfg_.preambleLength;
    return chip_.begin(c);
#else
    // RadioLib 7: настройки списком, частота в МГц, полоса в кГц.
    return chip_.begin(cfg_.frequencyMHz, cfg_.bandwidthKHz, cfg_.spreadingFactor, cfg_.codingRate,
                       cfg_.syncWord, 10, cfg_.preambleLength);
#endif
}

bool RadioSx1276::begin() {
    lastError_ = 0;
#if defined(ESP8266)
    SPI.begin();  // у ESP8266 шина SPI только на своих выводах: 14, 12, 13
#else
    SPI.begin(pins_.sck, pins_.miso, pins_.mosi, pins_.cs);
#endif
    int16_t st = startChip();
    if (st == RADIOLIB_ERR_NONE) st = chip_.setOutputPower(power_, useRfo_);
    if (st == RADIOLIB_ERR_NONE) st = chip_.setCRC(cfg_.crc);
    // Ограничение тока передатчика (по умолчанию у SX127x - 100 мА): при
    // 14 дБм через PA_BOOST модуль берёт около 90 мА - оставляем запас.
    if (st == RADIOLIB_ERR_NONE) st = chip_.setCurrentLimit(120);
    if (st != RADIOLIB_ERR_NONE) {
        lastError_ = st;
        return false;
    }
    if (pins_.dio0 >= 0) chip_.setDio0Action(onDio0, RISING);
    started_ = true;
    listen();
    return lastError_ == 0;
}

uint16_t RadioSx1276::irqFlags() { return chip_.getIRQFlags(); }

void RadioSx1276::listen() {
    asleep_ = false;
    gDio0Flag = false;
    watch_.reset();
    int16_t st = chip_.startReceive();
    if (st != RADIOLIB_ERR_NONE) lastError_ = st;
}

int RadioSx1276::send(const uint8_t* data, size_t len) {
    if (!started_) return RADIOLIB_ERR_CHIP_NOT_FOUND;
    // Передаём сами и ждём флаг «передано» в регистре радио: так передача
    // работает, даже если DIO0 не подключён или подключён не туда.
    int16_t st = chip_.startTransmit(data, len);
    if (st == RADIOLIB_ERR_NONE) {
        // Запас вдвое к расчётному времени в эфире и ещё 100 мс.
        const uint32_t limitMs = airTimeMs(len) * 2 + 100;
        const uint32_t start = millis();
        while ((irqFlags() & RADIOLIB_SX127X_CLEAR_IRQ_FLAG_TX_DONE) == 0) {
            if (millis() - start > limitMs) {
                st = RADIOLIB_ERR_TX_TIMEOUT;
                break;
            }
            delay(1);  // ESP8266: дать поработать системе (иначе сторож перезагрузит плату)
        }
        const int16_t fin = chip_.finishTransmit();
        if (st == RADIOLIB_ERR_NONE) st = fin;
    }
    if (st != RADIOLIB_ERR_NONE) lastError_ = st;
    listen();
    return st;
}

bool RadioSx1276::receivingNow() {
    if (asleep_) return false;
    if (irqFlags() & RADIOLIB_SX127X_CLEAR_IRQ_FLAG_RX_DONE) return true;  // ещё не прочитан
    // Регистр RegModemStat: бит 0 - слышен сигнал LoRa, бит 1 - приёмник под
    // него подстроился. Отметки живые: пропал сигнал - погасли.
    const bool signal = (chip_.getModemStatus() & 0x03) != 0;
    const uint32_t longest = airTimeMs(255);
    return watch_.receiving(millis(), signal, false, longest, longest);
}

int RadioSx1276::channelBusy() {
    if (!started_) return RADIOLIB_ERR_CHIP_NOT_FOUND;
    // Проверка канала обрывает приём - посреди пакета её не делаем (rx_watch.h).
    if (receivingNow()) return radio_status::Busy;
    // scanChannel из RadioLib ждёт ответ на выводах DIO0 и DIO1, а DIO1 у
    // плат часто не подключён. Поэтому: запустить проверку канала и читать
    // флаги «проверка закончена» и «слышна LoRa» из регистра радио.
    int16_t st = chip_.startChannelScan();
    int result = radio_status::Free;
    if (st == RADIOLIB_ERR_NONE) {
        // Проверка длится около 2 символов: при SF12 - 66 мс; ждём до 200 мс.
        const uint32_t start = millis();
        uint16_t f = 0;
        while (((f = irqFlags()) & RADIOLIB_SX127X_CLEAR_IRQ_FLAG_CAD_DONE) == 0) {
            if (millis() - start > 200) {
                st = RADIOLIB_ERR_TX_TIMEOUT;
                break;
            }
            delay(1);
        }
        if (st == RADIOLIB_ERR_NONE && (f & RADIOLIB_SX127X_CLEAR_IRQ_FLAG_CAD_DETECTED))
            result = radio_status::Busy;
    }
    listen();
    if (st != RADIOLIB_ERR_NONE) {
        lastError_ = st;
        return st;
    }
    return result;
}

bool RadioSx1276::receive(uint8_t* buf, size_t& len, int16_t& rssi, float& snr) {
    if (!started_) return false;
    if (asleep_) listen();  // после сна снова слушаем эфир
    // Пакет есть, только если радио само говорит «принят» (флаг в регистре).
    // Флаг от DIO0 одному не верим: если провод DIO0 не дошёл до модуля, вывод
    // висит в воздухе и ловит наводки, а прочитать буфер без нового пакета -
    // значит выдать прошлый пакет ещё раз (так было на плате руководителя
    // 22.12, проверка 8б: каждый ping печатался дважды).
    gDio0Flag = false;
    if ((irqFlags() & RADIOLIB_SX127X_CLEAR_IRQ_FLAG_RX_DONE) == 0) return false;
    size_t n = chip_.getPacketLength();
    if (n > len) n = len;  // больше 255 не бывает, буфер обычно 255
    // readData сам проверяет контрольную сумму и сбрасывает флаги;
    // радио при этом продолжает слушать эфир.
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

uint32_t RadioSx1276::airTimeMs(size_t len) {
    // RadioLib считает в микросекундах; округляем вверх.
    return static_cast<uint32_t>((chip_.getTimeOnAir(len) + 999) / 1000);
}

void RadioSx1276::sleep() {
    if (!started_) return;
    chip_.sleep();
    asleep_ = true;
    gDio0Flag = false;
}

}  // namespace loramesh

#endif  // ARDUINO
