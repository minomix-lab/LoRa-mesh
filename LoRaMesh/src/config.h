// Настройка библиотеки: все параметры с значениями по умолчанию.
// Имена в комментариях (T_отпр, N_пам ...) - из заметки «Параметры
// библиотеки», значения по умолчанию - оттуда же.
// Файл без Arduino.h: проверяется и на компьютере.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace loramesh {

// Выводы платы, к которым подключено радио, и полезные выводы платы.
struct BoardPins {
    int8_t sck, miso, mosi, cs;  // шина SPI к радиочипу
    int8_t rst;                  // сброс радиочипа
    int8_t dio1;                 // прерывание «пакет принят / передан»
    int8_t busy;                 // радиочип занят
    float tcxoVolts;             // питание кварца радиочипа (0 - без него)
    int8_t led;                  // светодиод на плате (-1 - нет)
    int8_t button;               // кнопка на плате (-1 - нет)
    int8_t batteryAdc;           // вывод, где меряется заряд (-1 - нет)
};

// LilyGo T3S3 с радиочипом SX1262 (ESP32-S3).
// Источник: ядро esp32 для Arduino 3.3.12,
// variants/lilygo_t3_s3_sx1262/pins_arduino.h (LORA_SCK ... LORA_BUSY,
// LED_BUILTIN, BUTTON_1, BAT_VOLT); сверено с examples/Factory/utilities.h
// из github.com/Xinyuan-LilyGO/LilyGo-LoRa-Series (T3_S3_V1_2_SX1262).
// Кварц радиочипа 1,8 В - как у этой платы в Meshtastic (только число);
// если радио не запустится с ним, radio_sx1262 пробует без кварца.
constexpr BoardPins kPinsT3S3 = {
    5, 3, 6, 7,  // SCK, MISO, MOSI, CS
    8,           // RST
    33,          // DIO1
    34,          // BUSY
    1.8f,        // TCXO
    37,          // светодиод
    0,           // кнопка BOOT
    1,           // заряд на АЦП
};

// Функция, которая возвращает заряд батареи в милливольтах
// (0 - неизвестен). Пишет разработчик устройства.
using BatteryReader = uint16_t (*)();

struct Config {
    // --- Кто я ---
    uint8_t netId = 1;          // номер сети (чужие пакеты отбрасываются)
    uint16_t deviceId = 0;      // номер устройства, выдаёт сервер
    int8_t rolePin = -1;        // вывод тумблера роли, выбирает разработчик (-1 - нет)
    BatteryReader readBatteryMv = nullptr;  // нет функции - заряд «неизвестен»

    // --- Радио ---
    float frequencyMHz = 869.0f;  // f: середина полосы 868,7-869,2 МГц
    float bandwidthKHz = 125.0f;  // ширина канала; 125 кГц - вся передача в полосе
    uint8_t spreadingFactor = 7;  // SF
    uint8_t codingRate = 5;       // избыточность 4/5, как в LoRaWAN
    int8_t txPowerDbm = 14;       // P_макс: 14 дБм = 25 мВт (от -9 до 14)
    uint8_t syncWord = 0x25;      // своё синхрослово: чужие сети LoRa не слышим
    uint16_t preambleLength = 8;  // начало пакета, по которому его ловит приёмник
    bool crc = true;              // контрольная сумма пакета в радио
    uint8_t airtimePercent = 10;  // D: доля эфира в полосе 868,7-869,2 МГц

    // --- Время и периоды (миллисекунды, если не сказано иное) ---
    uint32_t measurePeriodMs = 60000UL;          // T_зам
    uint32_t sendPeriodMs = 5 * 60000UL;         // T_отпр
    // t_сдвиг не задаётся: считается из номера устройства (от 0 до T_отпр)
    uint32_t jitterMaxMs = 5000;                 // t_дрож
    uint32_t ackWaitMs = 400;                    // t_отв
    uint32_t forwardDelayMinMs = 20;             // t_пауз.мин
    uint32_t forwardDelayMaxMs = 500;            // t_пауз.макс
    uint32_t dedupMemoryMs = 10 * 60000UL;       // t_пам
    uint32_t roleSwitchDelayMs = 60000UL;        // t_зад
    uint32_t wifiRetryPeriodMs = 5 * 60000UL;    // T_WiFi
    uint32_t pollPeriodMs = 30000UL;             // T_опр
    uint32_t retryMinMs = 1000;                  // t_повт.мин
    uint32_t retryMaxMs = 60000UL;               // t_повт.макс
    uint32_t beaconPeriodMs = 12 * 3600000UL;    // T_мая
    uint32_t mailboxKeepMs = 30 * 60000UL;       // t_хран
    uint32_t uplinkKeepMs = 20 * 60000UL;        // t_оч
    uint32_t neighborForgetMs = 24 * 3600000UL;  // t_сосед
    uint32_t sleepWarnMs = 60000UL;              // t_пред
    uint32_t timeToleranceSec = 5 * 60;          // Δt_доп, секунды
    uint16_t minValidYear = 2026;                // Y_мин
    // Насколько могут уходить часы, миллионные доли (в заметке «О
    // синхронизации времени» без отдельного имени). Бодрствующий узел
    // считает по основному кварцу 40 МГц - лучше 10 миллионных, берём с
    // запасом 50. Спящий лист - по встроенному генератору (кварца часов
    // на T3S3 нет): «секунды в час, до процентов», берём 1 % - Δt_доп
    // наберётся за 8 ч без связи (Т-07). Измерить на плате (T4).
    uint32_t awakeClockDriftPpm = 50;
    uint32_t sleepClockDriftPpm = 10000;
    // Спрашивать ли у соседей время после включения, если его нет (Т-08).
    bool timeRequestOnStart = true;
    // Наибольшая случайная пауза перед запросом времени после включения
    // (Т-08): узлы, включённые разом, не спросят одновременно.
    uint32_t timeRequestDelayMaxMs = 2000;

    // --- Количества ---
    uint8_t initialHops = 4;   // H_нач
    uint8_t sendAttempts = 3;  // N_попыт
    uint8_t cadAttempts = 5;   // N_CAD
    // Размеры таблиц - постоянные: память выделяется при сборке.
    static constexpr size_t dedupSize = 64;      // N_пам
#if defined(ESP8266)
    // У ESP8266 память во сне - всего 512 байт, 64 замера в неё не влезают.
    static constexpr size_t leafBufferSize = 16; // N_буф
#else
    static constexpr size_t leafBufferSize = 64; // N_буф
#endif
    static constexpr size_t mailboxSize = 8;     // N_ящ
    // Сколько соседей-листов узел помнит для почтовых ящиков (в заметке
    // отдельного имени нет). Самый давно не слышанный забывается первым.
    static constexpr size_t mailboxLeaves = 16;
#if defined(ESP8266)
    // Сколько команд всего лежит во всех ящиках узла (у одного листа - не
    // больше N_ящ). Команда занимает до 250 байт, поэтому место общее.
    static constexpr size_t mailboxSlots = 8;
#else
    static constexpr size_t mailboxSlots = 32;
#endif
    static constexpr size_t commandMemory = 8;   // N_ком
    static constexpr size_t rxQueueSize = 8;     // N_оч
    static constexpr size_t maxSensors = 16;     // N_дат
    // Сколько датчиков лист хранит в памяти во сне (отдельного имени в
    // заметке нет, это часть N_дат): 64 замера по 16 датчиков заняли бы
    // больше 4 КБ памяти часов, по 4 датчика - около 1,6 КБ.
    static constexpr size_t leafSensors = 4;
    // Сколько пакетов ждут передачи дальше. В заметке отдельного имени
    // нет, взято как N_оч.
    static constexpr size_t forwardQueueSize = 8;
    // Сколько пакетов шлюз копит для сервера, пока нет связи (В-13).
    // В заметке отдельного имени нет; 32 пакета - около 9 КБ памяти.
    static constexpr size_t uplinkQueueSize = 32;
    // Сколько пакетов уходит на сервер в одном запросе POST /uplink.
    static constexpr size_t uplinkBatchSize = 8;
    // Сколько пакетов шлюз берёт из одного ответа GET /downlink
    // (остальные сервер пришлёт снова, когда будет повторять команду).
    static constexpr size_t downlinkMaxPackets = 4;
    // Память для разбора ответа сервера, байт (выделяется при сборке).
    static constexpr size_t downlinkJsonPool = 8192;

    // --- Питание ---
    uint16_t lowBatteryMv = 3500;       // U_низ
    uint16_t criticalBatteryMv = 3300;  // U_крит

    // --- Спорные решения (ждут ответа руководителя) ---
    bool leafCad = true;             // лист проверяет канал перед передачей
    uint8_t suppressCopies = 0;      // 0 - выкл, иначе K_отм (предлагается 2)
    bool keepWithoutGateway = true;  // без шлюза лист хранит замеры
};

}  // namespace loramesh
