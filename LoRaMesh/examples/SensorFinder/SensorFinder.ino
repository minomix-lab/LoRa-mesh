// SensorFinder - искалка датчика I2C (BME280, BMP280 и других) на LilyGo T3S3.
// Загрузите, если пример StandLeaf пишет «датчик не найден».
//
// Каждые 5 секунд программа:
//  1) смотрит, на каких ножках гребёнки есть подтяжка к питанию: у модуля
//     с датчиком она есть на SDA и SCL, если модуль получает питание;
//  2) пробует все пары ножек как SDA и SCL и печатает, кто ответил.
// Радио не включается, антенна не нужна.

#include <Wire.h>

#if defined(ARDUINO_LILYGO_T3S3_SX1262) && !ARDUINO_USB_CDC_ON_BOOT
#error "Включите Инструменты - USB CDC On Boot - Enabled"
#endif

// Свободные ножки гребёнки (без выводов радио, экрана и карты памяти).
const uint8_t PINS[] = {38, 39, 40, 41, 42, 45, 46, 43, 44, 15, 16, 12, 47, 48};
// Адреса датчиков: BME280, BMP280, BMP180 - 0x76, 0x77; AHT20 - 0x38; SHT3x - 0x44, 0x45.
const uint8_t ADDRESSES[] = {0x76, 0x77, 0x38, 0x44, 0x45};

const char* chipName(int id) {
    switch (id) {
        case 0x60: return "BME280 (температура, влажность, давление)";
        case 0x56: case 0x57: case 0x58: return "BMP280 (температура и давление)";
        case 0x55: return "BMP180 (старый датчик, библиотека его не поддерживает)";
        case 0x61: return "BME680 (библиотека его не поддерживает)";
        default: return "не BME280 и не BMP280";
    }
}

int readId(uint8_t address) {
    Wire1.beginTransmission(address);
    Wire1.write(0xD0);
    if (Wire1.endTransmission(false) != 0 || Wire1.requestFrom(address, (uint8_t)1) != 1) return -1;
    return Wire1.read();
}

bool pulledUp(uint8_t pin) {
    pinMode(pin, INPUT_PULLDOWN);  // слабо тянем вниз: останется «1» - снаружи есть подтяжка
    delay(2);
    const bool high = digitalRead(pin) == HIGH;
    pinMode(pin, INPUT);
    return high;
}

void setup() {
    Serial.begin(115200);
    delay(1500);
    Serial.setDebugOutput(false);
}

void loop() {
    Serial.println("\n=== Ищу датчик ===");
    Serial.print("подтяжка к питанию есть на ножках:");
    uint8_t up = 0;
    for (uint8_t pin : PINS)
        if (pulledUp(pin)) {
            Serial.printf(" %u", pin);
            up++;
        }
    Serial.println(up ? "" : " нигде - модуль без питания или провода не касаются");

    uint8_t found = 0;
    for (uint8_t sda : PINS)
        for (uint8_t scl : PINS) {
            if (sda == scl) continue;
            // Без линий в покое «1» обмена не будет: такие пары не ждём.
            pinMode(sda, INPUT_PULLUP);
            pinMode(scl, INPUT_PULLUP);
            delayMicroseconds(200);
            if (digitalRead(sda) == LOW || digitalRead(scl) == LOW) continue;
            if (!Wire1.begin(sda, scl, 100000)) continue;
            Wire1.setTimeOut(20);
            for (uint8_t address : ADDRESSES) {
                Wire1.beginTransmission(address);
                if (Wire1.endTransmission() != 0) continue;
                const int id = readId(address);
                Serial.printf("НАШЁЛ: SDA на %u, SCL на %u, адрес 0x%02X, код 0x%02X - %s\n", sda, scl,
                              address, id < 0 ? 0 : id, chipName(id));
                found++;
            }
            Wire1.end();
        }
    if (found == 0) Serial.println("датчик не ответил ни на одной паре ножек");
    delay(5000);
}
