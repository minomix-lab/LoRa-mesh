// Копия tests/boards/LilyGo_T3S3/T3S3_SelfTest - чтобы самотест был виден в
// Arduino IDE в меню Файл - Примеры - LoRaMesh. Править оба файла вместе.
// T3S3_SelfTest - стандартная проверка платы LilyGo T3S3 с радио SX1262.
// Не зависит от библиотеки LoRaMesh: проверяет только железо.
// По образцу заводской прошивки LilyGo (examples/Factory в
// github.com/Xinyuan-LilyGO/LilyGo-LoRa-Series, MIT) - только идеи,
// код свой. Выводы берутся из описания платы в ядре esp32
// (variants/lilygo_t3_s3_sx1262/pins_arduino.h).
//
// Что проверяется, по порядку:
//   1. чип ESP32-S3: модель, память, адрес;
//   2. светодиод: мигает 3 раза (смотрите на плату);
//   3. кнопка BOOT: нажмите её в течение 10 секунд;
//   4. батарея: напряжение;
//   5. шина I2C: какие устройства на ней, экран засветится на 2 секунды;
//   6. карта памяти microSD, если вставлена;
//   7. радио SX1262: отвечает, проверка канала работает.
// В конце - итог: сколько ОК, сколько пропущено, сколько ошибок.
// Ничего не передаёт в эфир, поэтому безопасна и без антенны.
//
// Плата в Arduino IDE: «LilyGo T3-S3», Инструменты - Revision - Radio-SX1262.
// Нужна библиотека RadioLib 7.x или 8.x (менеджер библиотек).
// RadioLib 8 при сборке пишет предупреждение «Use of USB CDC for debug
// output is not recommended» - это нормально, на работу не влияет.

#include <RadioLib.h>
#include <SD.h>
#include <SPI.h>
#include <Wire.h>

// На T3S3 кабель USB подключён прямо к ESP32-S3: без этого пункта
// печать уходит не в USB, и монитор порта пуст.
#if defined(ARDUINO_LILYGO_T3S3_SX1262) && !ARDUINO_USB_CDC_ON_BOOT
#error "Включите Инструменты - USB CDC On Boot - Enabled"
#endif

#ifndef LORA_CS
#error "Выберите в Инструменты - Revision пункт Radio-SX1262"
#endif

// Выводы, которых нет в описании платы (из utilities.h LilyGo).
constexpr uint8_t kSdSck = 14, kSdMiso = 2, kSdMosi = 11, kSdCs = 13;
constexpr uint8_t kOledAddress = 0x3C;  // экран SSD1306 0,96 дюйма

int okCount = 0, skipCount = 0, failCount = 0;

void ok(const char* what) {
    okCount++;
    Serial.printf("  [ОК]        %s\n", what);
}
void skip(const char* what) {
    skipCount++;
    Serial.printf("  [ПРОПУЩЕНО] %s\n", what);
}
void fail(const char* what) {
    failCount++;
    Serial.printf("  [ОШИБКА]    %s\n", what);
}

void testChip() {
    Serial.println("1. Чип");
    Serial.printf("     %s, ядер %d, %lu МГц\n", ESP.getChipModel(), ESP.getChipCores(),
                  (unsigned long)ESP.getCpuFreqMHz());
    Serial.printf("     флеш-память %lu МБ, PSRAM %lu МБ\n",
                  (unsigned long)(ESP.getFlashChipSize() >> 20),
                  (unsigned long)(ESP.getPsramSize() >> 20));
    uint64_t mac = ESP.getEfuseMac();
    Serial.printf("     адрес (MAC) %02X:%02X:%02X:%02X:%02X:%02X\n", (int)(mac & 0xFF),
                  (int)(mac >> 8 & 0xFF), (int)(mac >> 16 & 0xFF), (int)(mac >> 24 & 0xFF),
                  (int)(mac >> 32 & 0xFF), (int)(mac >> 40 & 0xFF));
    ok("чип отвечает");
}

void testLed() {
    Serial.println("2. Светодиод: должен мигнуть 3 раза");
    pinMode(LED_BUILTIN, OUTPUT);
    for (int i = 0; i < 3; i++) {
        digitalWrite(LED_BUILTIN, HIGH);
        delay(300);
        digitalWrite(LED_BUILTIN, LOW);
        delay(300);
    }
    ok("светодиод включался (проверьте глазами)");
}

void testButton() {
    Serial.println("3. Кнопка BOOT: нажмите её в течение 10 секунд");
    pinMode(BUTTON_1, INPUT_PULLUP);
    uint32_t start = millis();
    while (millis() - start < 10000) {
        if (digitalRead(BUTTON_1) == LOW) {
            ok("кнопка BOOT нажата");
            while (digitalRead(BUTTON_1) == LOW) delay(10);
            return;
        }
        delay(10);
    }
    skip("кнопку не нажали за 10 секунд");
}

void testBattery() {
    Serial.println("4. Батарея");
    // Делитель 100 кОм / 100 кОм: на выводе половина напряжения батареи.
    uint32_t mv = analogReadMilliVolts(BAT_VOLT) * 2;
    Serial.printf("     напряжение %lu мВ\n", (unsigned long)mv);
    if (mv > 3000 && mv < 4400) {
        ok("батарея подключена");
    } else if (mv < 500) {
        skip("батареи нет (питание по USB)");
    } else {
        skip("батарея не подключена или разряжена: число выше - для справки");
    }
}

void oledCommand(uint8_t c) {
    Wire.beginTransmission(kOledAddress);
    Wire.write(0x00);  // дальше команда
    Wire.write(c);
    Wire.endTransmission();
}

void testI2c() {
    Serial.println("5. Шина I2C");
    Wire.begin(SDA, SCL);
    int found = 0;
    bool oled = false;
    for (uint8_t a = 1; a < 127; a++) {
        Wire.beginTransmission(a);
        if (Wire.endTransmission() == 0) {
            Serial.printf("     устройство по адресу 0x%02X\n", a);
            found++;
            if (a == kOledAddress) oled = true;
        }
    }
    if (!oled) {
        if (found > 0) ok("на шине есть устройства");
        skip("экрана по адресу 0x3C нет");
        return;
    }
    // Минимальное включение экрана SSD1306 и «все точки горят» на 2 секунды.
    const uint8_t init[] = {0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40, 0x8D, 0x14,
                            0xA1, 0xC8, 0xDA, 0x12, 0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40,
                            0xA6, 0xAF, 0xA5};
    for (uint8_t c : init) oledCommand(c);
    Serial.println("     экран должен засветиться целиком на 2 секунды");
    delay(2000);
    oledCommand(0xA4);
    oledCommand(0xAE);
    ok("экран отвечает (проверьте глазами, что светился)");
}

void testSd() {
    Serial.println("6. Карта памяти");
    SPIClass sdSpi(HSPI);
    sdSpi.begin(kSdSck, kSdMiso, kSdMosi, kSdCs);
    if (!SD.begin(kSdCs, sdSpi)) {
        skip("карта не вставлена или не читается");
        sdSpi.end();
        return;
    }
    Serial.printf("     размер карты %llu МБ\n", SD.cardSize() >> 20);
    SD.end();
    sdSpi.end();
    ok("карта читается");
}

void testRadio() {
    Serial.println("7. Радио SX1262");
    SPI.begin(LORA_SCK, LORA_MISO, LORA_MOSI, LORA_CS);
    static Module module(LORA_CS, LORA_DIO1, LORA_RST, LORA_BUSY, SPI);
    static SX1262 radio(&module);
    // Кварц радиочипа 1,8 В; если не вышло - без него.
#if RADIOLIB_VERSION_MAJOR >= 8
    // RadioLib 8: настройки одним набором, частота и полоса в герцах.
    ConfigLoRa_t cfg;
    cfg.frequency = 869000000;
    cfg.bandwidth = 125000;
    cfg.spreadingFactor = 7;
    cfg.codingRate = 5;
    cfg.syncWord = 0x25;
    cfg.power = 14;
    cfg.preambleLength = 8;
    radio.tcxoVoltage = RadioLibTCXOVoltage_t::Voltage1V8;
    int16_t st = radio.begin(cfg);
    if (st != RADIOLIB_ERR_NONE) {
        Serial.printf("     с кварцем 1,8 В код %d, пробую без кварца\n", st);
        radio.tcxoVoltage = RadioLibTCXOVoltage_t::VoltageNone;
        st = radio.begin(cfg);
    }
#else
    int16_t st = radio.begin(869.0, 125.0, 7, 5, 0x25, 14, 8, 1.8);
    if (st != RADIOLIB_ERR_NONE) {
        Serial.printf("     с кварцем 1,8 В код %d, пробую без кварца\n", st);
        st = radio.begin(869.0, 125.0, 7, 5, 0x25, 14, 8, 0);
    }
#endif
    if (st != RADIOLIB_ERR_NONE) {
        Serial.printf("     код ошибки RadioLib %d\n", st);
        fail("радио не отвечает");
        return;
    }
    ok("радио включилось на 869,0 МГц");
    st = radio.scanChannel();
    if (st == RADIOLIB_CHANNEL_FREE || st == RADIOLIB_LORA_DETECTED) {
        Serial.printf("     канал %s\n", st == RADIOLIB_CHANNEL_FREE ? "свободен" : "занят");
        ok("проверка канала работает");
    } else {
        Serial.printf("     код ошибки RadioLib %d\n", st);
        fail("проверка канала не работает");
    }
    radio.sleep();
}

void setup() {
    Serial.begin(115200);
    while (!Serial && millis() < 3000) {
    }
    delay(500);
    Serial.println();
    Serial.println("=== Проверка платы LilyGo T3S3 SX1262 ===");
    Serial.printf("RadioLib %d.%d.%d\n", RADIOLIB_VERSION_MAJOR, RADIOLIB_VERSION_MINOR,
                  RADIOLIB_VERSION_PATCH);
    testChip();
    testLed();
    testButton();
    testBattery();
    testI2c();
    testSd();
    testRadio();
    Serial.println();
    Serial.printf("Итог: ОК %d, пропущено %d, ошибок %d\n", okCount, skipCount, failCount);
    Serial.println(failCount == 0 ? "ПЛАТА В ПОРЯДКЕ" : "ЕСТЬ ОШИБКИ - отправьте этот текст Claude");
    Serial.println("Повторить проверку - кнопка RST.");
}

void loop() {}
