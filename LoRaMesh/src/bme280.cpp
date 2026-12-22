// Датчик BME280 / BMP280 - см. bme280.h.
//
// Регистры, порядок замера и формулы пересчёта (целочисленные, раздел
// «Compensation formulas») - по описанию Bosch Sensortec: BME280 Datasheet
// BST-BME280-DS002 и BMP280 Datasheet BST-BMP280-DS001. Код написан для
// этого проекта по формулам из описаний.
#ifdef ARDUINO

#include "bme280.h"

#include <Wire.h>

namespace loramesh {

namespace {
constexpr uint8_t kRegCalib1 = 0x88;   // 26 байт: T1..T3, P1..P9, -, H1
constexpr uint8_t kRegChipId = 0xD0;
constexpr uint8_t kRegCalib2 = 0xE1;   // 7 байт: H2..H6
constexpr uint8_t kRegCtrlHum = 0xF2;
constexpr uint8_t kRegStatus = 0xF3;
constexpr uint8_t kRegCtrlMeas = 0xF4;
constexpr uint8_t kRegData = 0xF7;     // давление 3, температура 3, влажность 2
constexpr uint8_t kChipBmp = 0x58;

uint16_t u16(const uint8_t* b) { return static_cast<uint16_t>(b[0] | (b[1] << 8)); }
int16_t s16(const uint8_t* b) { return static_cast<int16_t>(u16(b)); }

// Шина датчика. Выводы экрана T3S3 (18 и 17) - общая с экраном Wire; любые
// другие выводы - вторая шина Wire1, если она есть у чипа (у ESP32-S3 есть).
TwoWire& bus(int8_t sda, int8_t scl) {
#if defined(ESP32) && SOC_I2C_NUM > 1
    if (sda != 18 || scl != 17) return Wire1;
#endif
    (void)sda;
    (void)scl;
    return Wire;
}
}  // namespace

bool Bme280::readRegs(uint8_t reg, uint8_t* buf, uint8_t len) {
    TwoWire& wire = bus(sda_, scl_);
    wire.beginTransmission(addr_);
    wire.write(reg);
    if (wire.endTransmission(false) != 0) return false;
    if (wire.requestFrom(addr_, len) != len) return false;
    for (uint8_t i = 0; i < len; i++) buf[i] = static_cast<uint8_t>(wire.read());
    return true;
}

bool Bme280::writeReg(uint8_t reg, uint8_t value) {
    TwoWire& wire = bus(sda_, scl_);
    wire.beginTransmission(addr_);
    wire.write(reg);
    wire.write(value);
    return wire.endTransmission() == 0;
}

bool Bme280::probe(uint8_t addr) {
    addr_ = addr;
    uint8_t id = 0;
    if (!readRegs(kRegChipId, &id, 1)) return false;
    if (id != kChipBme && id != kChipBmp && id != 0x56 && id != 0x57) return false;
    chipId_ = id;
    return true;
}

bool Bme280::readCalibration() {
    uint8_t b[26];
    if (!readRegs(kRegCalib1, b, sizeof(b))) return false;
    t1_ = u16(b + 0);
    t2_ = s16(b + 2);
    t3_ = s16(b + 4);
    p1_ = u16(b + 6);
    p2_ = s16(b + 8);
    p3_ = s16(b + 10);
    p4_ = s16(b + 12);
    p5_ = s16(b + 14);
    p6_ = s16(b + 16);
    p7_ = s16(b + 18);
    p8_ = s16(b + 20);
    p9_ = s16(b + 22);
    h1_ = b[25];
    if (chipId_ != kChipBme) return true;
    uint8_t h[7];
    if (!readRegs(kRegCalib2, h, sizeof(h))) return false;
    h2_ = s16(h + 0);
    h3_ = h[2];
    h4_ = static_cast<int16_t>((static_cast<int8_t>(h[3]) * 16) | (h[4] & 0x0F));
    h5_ = static_cast<int16_t>((static_cast<int8_t>(h[5]) * 16) | (h[4] >> 4));
    h6_ = static_cast<int8_t>(h[6]);
    return true;
}

bool Bme280::begin(int8_t sda, int8_t scl) {
    sda_ = sda;
    scl_ = scl;
    present_ = false;
    bus(sda, scl).begin(sda, scl);  // если шина уже запущена - ничего не меняет
    if (!probe(0x76) && !probe(0x77)) {
        chipId_ = 0;
        return false;
    }
    present_ = readCalibration();
    return present_;
}

const char* Bme280::name() const {
    if (!present_) return "нет";
    return chipId_ == kChipBme ? "BME280" : "BMP280";
}

bool Bme280::read(Reading& out) {
    if (!present_ && !begin(sda_, scl_)) return false;
    // Один замер: влажность x1 (только BME280), затем температура x1,
    // давление x1, режим «по запросу».
    if (chipId_ == kChipBme && !writeReg(kRegCtrlHum, 0x01)) {
        present_ = false;
        return false;
    }
    if (!writeReg(kRegCtrlMeas, (1 << 5) | (1 << 2) | 0x01)) {
        present_ = false;
        return false;
    }
    // Замер x1 длится до 10 мс; ждём, пока датчик не скажет «готово».
    const uint32_t start = millis();
    uint8_t st = 0x08;
    do {
        delay(2);
        if (!readRegs(kRegStatus, &st, 1)) {
            present_ = false;
            return false;
        }
    } while ((st & 0x08) && millis() - start < 50);

    uint8_t d[8] = {};
    const uint8_t len = chipId_ == kChipBme ? 8 : 6;
    if (!readRegs(kRegData, d, len)) {
        present_ = false;
        return false;
    }
    const int32_t adcP = (static_cast<int32_t>(d[0]) << 12) | (d[1] << 4) | (d[2] >> 4);
    const int32_t adcT = (static_cast<int32_t>(d[3]) << 12) | (d[4] << 4) | (d[5] >> 4);
    const int32_t adcH = (static_cast<int32_t>(d[6]) << 8) | d[7];
    if (adcT == 0x80000) return false;  // датчик ещё не сделал ни одного замера

    // Температура (формула Bosch, 32 бита).
    int32_t v1 = ((((adcT >> 3) - (static_cast<int32_t>(t1_) << 1))) * t2_) >> 11;
    int32_t v2 = (((((adcT >> 4) - t1_) * ((adcT >> 4) - t1_)) >> 12) * t3_) >> 14;
    const int32_t tFine = v1 + v2;
    out.tempC100 = (tFine * 5 + 128) >> 8;

    // Давление (64 бита), результат в 1/256 Па.
    int64_t a = static_cast<int64_t>(tFine) - 128000;
    int64_t b = a * a * p6_;
    b += (a * p5_) * 131072;
    b += static_cast<int64_t>(p4_) * 34359738368LL;
    a = ((a * a * p3_) / 256) + ((a * p2_) * 4096);
    a = ((static_cast<int64_t>(1) << 47) + a) * p1_ / 8589934592LL;
    if (a == 0) {
        out.pressurePa = 0;
    } else {
        int64_t p = 1048576 - adcP;
        p = (((p * 2147483648LL) - b) * 3125) / a;
        a = (static_cast<int64_t>(p9_) * (p / 8192) * (p / 8192)) / 33554432;
        b = (static_cast<int64_t>(p8_) * p) / 524288;
        p = ((p + a + b) / 256) + (static_cast<int64_t>(p7_) * 16);
        out.pressurePa = static_cast<uint32_t>(p / 256);
    }

    // Влажность (32 бита), результат в 1/1024 %.
    out.hasHumidity = chipId_ == kChipBme;
    out.humidity100 = 0;
    if (out.hasHumidity) {
        int32_t x = tFine - 76800;
        x = (((((adcH << 14) - (static_cast<int32_t>(h4_) << 20) - (h5_ * x)) + 16384) >> 15) *
             (((((((x * h6_) >> 10) * (((x * h3_) >> 11) + 32768)) >> 10) + 2097152) * h2_ + 8192) >>
              14));
        x = x - (((((x >> 15) * (x >> 15)) >> 7) * h1_) >> 4);
        if (x < 0) x = 0;
        if (x > 419430400) x = 419430400;
        const uint32_t h1024 = static_cast<uint32_t>(x) >> 12;
        out.humidity100 = (h1024 * 100 + 512) / 1024;
    }
    return true;
}

}  // namespace loramesh

#endif  // ARDUINO
