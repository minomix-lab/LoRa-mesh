// Датчик температуры, влажности и давления BME280 (и его младший брат
// BMP280 - без влажности) на шине I2C. Для примеров со стендом: своя
// маленькая программа датчика, без сторонних библиотек.
//
//   Bme280 env;
//   env.begin();                 // false - датчика нет (ищет по адресам 0x76 и 0x77)
//   Bme280::Reading r;
//   if (env.read(r)) {           // один замер, около 10 мс
//       r.tempC100;              // температура в сотых градуса: 2345 = 23,45 °C
//       r.humidity100;           // влажность в сотых процента (только BME280)
//       r.pressurePa;            // давление в паскалях: 101325 = 1013,25 гПа
//   }
//
// Датчик работает «по запросу» (forced mode): меряет один раз и засыпает,
// так что между замерами почти не тратит ток - подходит листу.
// Выводы - SDA 40, SCL 39 (вторая шина I2C, Wire1): выводы экрана T3S3, 18 и
// 17, на гребёнку платы не выведены. Другие выводы - в begin(sda, scl).
//
// Только для плат (ESP32, ESP8266): на компьютере файл пустой.
#pragma once

#ifdef ARDUINO

#include <Arduino.h>

namespace loramesh {

class Bme280 {
public:
    struct Reading {
        int32_t tempC100 = 0;     // температура, 0,01 °C
        uint32_t humidity100 = 0; // влажность, 0,01 % (0 у BMP280)
        uint32_t pressurePa = 0;  // давление, Па
        bool hasHumidity = false; // false у BMP280
    };

    // Найти датчик на шине I2C и прочитать
    // его заводские поправки. false - датчика нет или он не ответил.
    bool begin(int8_t sda = 40, int8_t scl = 39);
    // Один замер. false - датчик не ответил (отпал провод): тогда
    // следующий read() сам попробует найти его заново.
    bool read(Reading& out);

    bool present() const { return present_; }
    bool hasHumidity() const { return chipId_ == kChipBme; }
    // "BME280", "BMP280" или "нет".
    const char* name() const;
    uint8_t address() const { return addr_; }

private:
    static constexpr uint8_t kChipBme = 0x60;
    bool probe(uint8_t addr);
    bool readCalibration();
    bool readRegs(uint8_t reg, uint8_t* buf, uint8_t len);
    bool writeReg(uint8_t reg, uint8_t value);

    bool present_ = false;
    uint8_t addr_ = 0;
    uint8_t chipId_ = 0;
    int8_t sda_ = 40, scl_ = 39;
    // Заводские поправки (названия - как в описании Bosch).
    uint16_t t1_ = 0;
    int16_t t2_ = 0, t3_ = 0;
    uint16_t p1_ = 0;
    int16_t p2_ = 0, p3_ = 0, p4_ = 0, p5_ = 0, p6_ = 0, p7_ = 0, p8_ = 0, p9_ = 0;
    uint8_t h1_ = 0, h3_ = 0;
    int16_t h2_ = 0, h4_ = 0, h5_ = 0;
    int8_t h6_ = 0;
};

}  // namespace loramesh

#endif  // ARDUINO
