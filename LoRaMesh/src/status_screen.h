// Экран и светодиод платы: чтобы было видно, что плата работает.
//
// StatusScreen - текст на экране SSD1306 0,96 дюйма (128x64 точки, шина
// I2C, адрес 0x3C), как на LilyGo T3S3. 8 строк по 21 знаку, русские и
// латинские буквы. Своя маленькая программа экрана, без библиотек экрана:
// команды SSD1306 идут прямо по шине I2C (Wire).
//
//   StatusScreen screen;
//   screen.begin();                       // false - экрана нет, всё дальше молча ничего не делает
//   screen.clear();
//   screen.line(0, "Узел %u", 5);         // строка 0..7, как printf
//   screen.show();                        // отправить на экран (только изменившиеся строки)
//
// StatusLed - мигание светодиодом. blink() не останавливает программу:
// мигание идёт само, если в loop() вызывать led.loop(). blinkNow() -
// мигнуть сразу и подождать (для листа, у которого нет постоянного loop).
//
// Только для плат (ESP32, ESP8266): на компьютере файл пустой.
#pragma once

#ifdef ARDUINO

#include <Arduino.h>

namespace loramesh {

// Выводы экрана на LilyGo T3S3 (ядро esp32, variants/lilygo_t3_s3_sx1262:
// SDA 18, SCL 17).
constexpr int8_t kOledSdaT3S3 = 18;
constexpr int8_t kOledSclT3S3 = 17;
constexpr uint8_t kOledAddress = 0x3C;
// Выводы экрана по умолчанию для платы, под которую собирается скетч. У
// ESP8266 с SX1276 экрана обычно нет: -1 - begin() сразу отвечает «экрана
// нет», а скетч работает без картинки. Если экран есть - begin(SDA, SCL).
#if defined(ESP8266)
constexpr int8_t kOledSdaDefault = -1;
constexpr int8_t kOledSclDefault = -1;
#else
constexpr int8_t kOledSdaDefault = kOledSdaT3S3;
constexpr int8_t kOledSclDefault = kOledSclT3S3;
#endif

// Освободить шину I2C перед Wire.begin(): девять тактов и «стоп». Если плату
// перезагрузили посреди передачи, экран может держать линию данных: своего
// вывода сброса у экрана T3S3 нет, перезагрузка платы его не трогает.
// После вызова обе линии должны быть отпущены (на них 1). Возвращает
// nullptr, если так и есть, иначе - какая линия прижата (для печати).
const char* freeI2cBus(int8_t sda, int8_t scl);

class StatusScreen {
public:
    static constexpr uint8_t kRows = 8;   // строк текста
    static constexpr uint8_t kCols = 21;  // знаков в строке (6 точек на знак)

    // Запустить шину I2C и экран: до 5 попыток, перед каждой освобождает
    // шину. Если экран не ответил, на это уходит около 0,2 с. false - экран не ответил: тогда все
    // остальные вызовы ничего не делают, скетч работает дальше без экрана.
    bool begin(int8_t sda = kOledSdaDefault, int8_t scl = kOledSclDefault,
               uint8_t address = kOledAddress);
    bool present() const { return present_; }
    // Почему begin() не нашёл экран - для печати в монитор порта.
    const char* problem() const { return problem_; }

    // Стереть все строки (в памяти; на экран попадёт при show()).
    void clear();
    // Записать строку row (0..7), как printf. Что не влезло в 21 знак -
    // обрезается. Строка в UTF-8 (как пишет Arduino IDE): русские буквы,
    // Ё, знак градуса; неизвестный знак рисуется как «?».
    void line(uint8_t row, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
    // Отправить на экран строки, которые изменились с прошлого show().
    // Весь экран - около 25 мс, одна строка - около 3 мс.
    void show();

    // Погасить экран (он спит и почти не тратит ток, картинка в нём
    // хранится) и включить снова.
    void off();
    void on();

private:
    void command(uint8_t c);
    void sendPage(uint8_t page);
    void drawRow(uint8_t row, const char* text);

    uint8_t buf_[kRows * 128] = {};  // кадр: 8 полос по 128 столбцов, бит - точка
    uint32_t sent_[kRows] = {};      // отпечаток каждой полосы, уже отправленной на экран
    bool sentValid_[kRows] = {};
    bool present_ = false;
    const char* problem_ = "begin() не вызывали";
    uint8_t address_ = kOledAddress;
};

class StatusLed {
public:
    // activeLow - светодиод горит, когда на выводе 0 (у ESP8266 на GPIO2).
    explicit StatusLed(int8_t pin, bool activeLow = false) : pin_(pin), activeLow_(activeLow) {}
    void begin();

    // Мигнуть times раз (горит onMs, пауза offMs), не останавливая
    // программу. Нужен вызов loop() в loop() скетча. Новое мигание
    // заменяет недоигранное.
    void blink(uint8_t times = 1, uint16_t onMs = 30, uint16_t offMs = 150);
    void loop();
    // Мигнуть и дождаться конца (останавливает программу на время мигания).
    void blinkNow(uint8_t times = 1, uint16_t onMs = 30, uint16_t offMs = 150);
    void set(bool on);

private:
    int8_t pin_;
    bool activeLow_;
    uint8_t steps_ = 0;  // сколько переключений осталось
    uint16_t onMs_ = 0, offMs_ = 0;
    uint32_t nextMs_ = 0;
    bool lit_ = false;
};

}  // namespace loramesh

#endif  // ARDUINO
