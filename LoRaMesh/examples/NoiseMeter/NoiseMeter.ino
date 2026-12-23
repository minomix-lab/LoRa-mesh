// NoiseMeter - измеритель шума для LilyGo T3S3 SX1262: плата только слушает
// и показывает, насколько шумно в эфире там, где она лежит. Ничего не передаёт.
//
// Зачем: 23.12 шлюз у ноутбука слышал шум около -85 дБм при расчётных -117.
// Чем число меньше (-110 тише, чем -90), тем слабее сигнал можно принять.
//
// На частоту - 200 замеров уровня за 0,2 с. «Обычно» - медиана, «всплески» -
// уровень, который превышает каждый десятый замер. Свои платы на время
// замера выключить: их передачи - тоже «шум».
#include <LoRaMesh.h>
#include <RadioLib.h>
#include <SPI.h>
#include <algorithm>
#include <status_screen.h>

#if !ARDUINO_USB_CDC_ON_BOOT
#error "Включите Инструменты - USB CDC On Boot - Enabled"
#endif

using namespace loramesh;

// Первая - рабочая частота сети, дальше соседние и две далеко в стороне:
// шумно везде - помеха широкая (техника рядом), только на своей - чужой передатчик.
const float FREQS[] = {869.0f, 868.8f, 869.1f, 866.5f, 864.5f};
const int COUNT = sizeof(FREQS) / sizeof(FREQS[0]);
const int SAMPLES = 200;

const BoardPins& pins = kPinsDefault;
Module module(pins.cs, pins.dio1, pins.rst, pins.busy, SPI);
SX1262 radio(&module);
StatusScreen screen;

int16_t startRadio() {
#if RADIOLIB_VERSION_MAJOR >= 8
    ConfigLoRa_t c;
    c.frequency = 869000000UL;
    c.bandwidth = 125000UL;
    c.spreadingFactor = 10;
    c.codingRate = 5;
    radio.tcxoVoltage = RadioLibTCXOVoltage_t::Voltage1V8;
    return radio.begin(c);
#else
    return radio.begin(869.0, 125.0, 10, 5, 0x25, 10, 8, 1.8);
#endif
}

void setup() {
    Serial.begin(115200);
    Serial.setTxTimeoutMs(0);  // порт не читают - не ждать
    screen.begin();
    SPI.begin(pins.sck, pins.miso, pins.mosi, pins.cs);
    const int16_t st = startRadio();
    if (st != RADIOLIB_ERR_NONE) {
        while (true) {
            Serial.printf("ОШИБКА: радио не отвечает, код %d\n", st);
            delay(1000);
        }
    }
}

void loop() {
    static float v[SAMPLES];
    screen.clear();
    screen.line(0, "ШУМ, дБм");
    screen.line(1, "МГц обычно/всплески");
    Serial.print("ШУМ");
    for (int f = 0; f < COUNT; ++f) {
        radio.standby();
        const int16_t st = radio.setFrequency(FREQS[f]);
        if (st != RADIOLIB_ERR_NONE || radio.startReceive() != RADIOLIB_ERR_NONE) {
            Serial.printf(" | %.1f: ошибка", FREQS[f]);
            continue;
        }
        delay(5);  // приёмник настраивается
        for (float& x : v) {
            x = radio.getRSSI(false);
            delay(1);
        }
        std::sort(v, v + SAMPLES);
        const float usual = v[SAMPLES / 2], peak = v[SAMPLES * 9 / 10];
        Serial.printf(" | %.1f: %.1f / %.1f", FREQS[f], usual, peak);
        screen.line(f + 2, "%.1f  %.0f / %.0f", FREQS[f], usual, peak);
    }
    Serial.println();
    screen.show();
}
