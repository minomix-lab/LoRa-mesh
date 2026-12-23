// Настройка библиотеки: все параметры с значениями по умолчанию.
// Имена в комментариях (T_отпр, N_пам ...) - из заметки «Параметры
// библиотеки», значения по умолчанию - оттуда же.
// Файл без Arduino.h: проверяется и на компьютере.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace loramesh {

// Выводы платы, к которым подключено радио, и полезные выводы платы.
// -1 - вывод не подключён.
struct BoardPins {
    int8_t sck, miso, mosi, cs;  // шина SPI к радиочипу
    int8_t rst;                  // сброс радиочипа
    int8_t dio1;                 // SX1262: прерывание «пакет принят / передан»;
                                 // SX1276: DIO1 (не обязателен, библиотеке не нужен)
    int8_t busy;                 // SX1262: радиочип занят (у SX1276 нет)
    float tcxoVolts;             // питание кварца радиочипа (0 - без него)
    int8_t led;                  // светодиод на плате (-1 - нет)
    int8_t button;               // кнопка на плате (-1 - нет)
    int8_t batteryAdc;           // вывод, где меряется заряд (-1 - нет)
    int8_t dio0;                 // SX1276: прерывание «пакет принят / передан» (у SX1262 нет)
    bool ledActiveLow;           // светодиод горит, когда на выводе 0 (так у ESP8266)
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
    -1,          // DIO0 (у SX1262 нет)
    false,       // светодиод горит от 1
};

// ESP8266 (модуль ESP8266MOD, платы NodeMCU / Wemos D1 mini) с радиомодулем
// SX1276 (RFM95W, Ra-01H, Ra-02 868 и подобные).
// ВЫВОДЫ - ПРОВЕРИТЬ ПО ПЛАТЕ: на разных платах разводка разная,
// здесь самая частая схема подключения. Самотест ESP8266_SX1276_SelfTest
// сам находит, к каким выводам подключён модуль, и печатает их. Другие
// выводы - своя постоянная BoardPins в скетче, она передаётся в LoRaMesh(cfg,
// pins) или RadioSx1276(pins, cfg).
// Почему так (номера - GPIO, в скобках - подпись на NodeMCU):
// - SPI только аппаратный: SCK 14 (D5), MISO 12 (D6), MOSI 13 (D7);
// - NSS 15 (D8): обычный выбор; на плате он притянут к земле для загрузки,
//   радиомодулю это не мешает (во время загрузки модуль просто выбран);
// - DIO0 4 (D2): ножка с прерыванием, ни на что не влияет при загрузке;
//   так подключён модуль на проверенной плате, но самотест
//   сигнала DIO0 на D2 не увидел - библиотека DIO0 не требует;
// - RST 5 (D1): свободная ножка (если сброс модуля не
//   подключён - библиотека работает и без него). НЕ GPIO0 и НЕ GPIO2 - если они окажутся в 0
//   при включении, ESP8266 не запустит программу, а сброс радиомодуля как
//   раз держит 0 первые миллисекунды после включения питания;
// - GPIO16 (D0) не занят: для пробуждения из глубокого сна его соединяют
//   перемычкой с RST платы;
// - DIO1 не нужен: занятость канала библиотека узнаёт из регистра радио;
// - светодиод - GPIO2 (D4), горит от 0; кнопка - FLASH, GPIO0 (D3):
//   как BOOT у T3S3, при включении её не держать;
// - заряд: на ESP8266 один вход АЦП (A0), делитель на каждой плате свой -
//   по умолчанию не меряется.
constexpr BoardPins kPinsEsp8266Sx1276 = {
    14, 12, 13, 15,  // SCK, MISO, MOSI, NSS
    5,               // RST - GPIO5 (D1)
    -1,              // DIO1 - не нужен
    -1,              // BUSY - у SX1276 нет
    0.0f,            // кварц обычный
    2,               // светодиод GPIO2 (D4)
    0,               // кнопка FLASH, GPIO0 (D3)
    -1,              // заряд не меряется
    4,               // DIO0 - GPIO4 (D2)
    true,            // светодиод горит от 0
};

// Выводы платы, под которую сейчас собирается скетч: ESP8266 - SX1276,
// иначе - LilyGo T3S3.
#if defined(ESP8266)
constexpr BoardPins kPinsDefault = kPinsEsp8266Sx1276;
#else
constexpr BoardPins kPinsDefault = kPinsT3S3;
#endif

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
    // Повтор на участке: команду и её результат узел передаёт ещё до стольких
    // раз, пока не услышит, что сосед передал их дальше (0 - выключено).
    uint8_t hopRetries = 0;
    // Размеры таблиц - постоянные: память выделяется при сборке.
    // N_пам >= 1,6 × (устройств в сети) × t_пам / T_отпр: 256 хватает на 50
    // устройств с отправкой раз в 5 мин и на 5 устройств раз в 30 с. 3 КБ.
    static constexpr size_t dedupSize = 256;     // N_пам
    // N_буф - наибольшее число замеров в памяти листа. Сколько поместится на
    // самом деле, зависит от датчиков: замер занимает 5 байт + значения в
    // настоящей ширине, а места под замеры - leafBufferBytes
    // (LeafState::capacity()).
    static constexpr size_t leafBufferSize = 64; // N_буф
#if defined(ESP8266)
    // Память во сне - 512 байт: 2 датчика по 2 байта - 39 замеров, 16 датчиков - 9.
    static constexpr size_t leafBufferBytes = 352;
#else
    // 16 датчиков по 2 байта - все 64 замера; 16 по 4 байта - 37.
    static constexpr size_t leafBufferBytes = 2560;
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
    static constexpr size_t leafSensors = maxSensors;  // у листа столько же
    // Сколько пакетов ждут передачи дальше. В заметке отдельного имени
    // нет, взято как N_оч.
    static constexpr size_t forwardQueueSize = 8;
    // Сколько пакетов шлюз копит для сервера, пока нет связи (В-13).
    // В заметке отдельного имени нет; 32 пакета - около 9 КБ памяти.
#if defined(ESP8266)
    // У ESP8266 всего около 50 КБ свободной памяти, из них Wi-Fi и HTTP
    // берут больше половины: очередь вчетверо меньше.
    static constexpr size_t uplinkQueueSize = 8;
#else
    static constexpr size_t uplinkQueueSize = 32;
#endif
    // Сколько пакетов уходит на сервер в одном запросе POST /uplink.
    static constexpr size_t uplinkBatchSize = 8;
    // Сколько пакетов шлюз берёт из одного ответа GET /downlink
    // (остальные сервер пришлёт снова, когда будет повторять команду).
    static constexpr size_t downlinkMaxPackets = 4;
    // Память для разбора ответа сервера, байт (выделяется при сборке).
#if defined(ESP8266)
    // ESP8266: вдвое меньше (ответ сервера до 2 КБ, 4 команды по 250 байт
    // в base64 - около 1,4 КБ, влезает).
    static constexpr size_t downlinkJsonPool = 4096;
#else
    static constexpr size_t downlinkJsonPool = 8192;
#endif

    // --- Питание ---
    uint16_t lowBatteryMv = 3500;       // U_низ
    uint16_t criticalBatteryMv = 3300;  // U_крит

    // --- Дополнительные настройки ---
    bool leafCad = true;             // лист проверяет канал перед передачей
    uint8_t suppressCopies = 0;      // 0 - выкл, иначе K_отм (предлагается 2)
    // Без шлюза лист хранит замеры. Включать, только если сервер пишет
    // замеры по времени замера. По умолчанию выключено: ответил сосед -
    // замеры стёрты.
    bool keepWithoutGateway = false;
    // Когда замеры копятся (keepWithoutGateway) и путь к шлюзу появился, лист
    // отдаёт накопленное порциями: не больше стольких пакетов за сеанс,
    // остальное - в следующие, чтобы не забивать эфир (В-21).
    uint8_t backlogPackets = 2;  // N_порц (0 - без ограничения)
};

// ================= ОДНА НАСТРОЙКА ДАЛЬНОСТИ НА ВСЮ СЕТЬ =================
// true  - «дальность»: SF10 и 14 дБм (25 мВт - предел для полосы
//         868,7-869,2 МГц). Пакет передаётся примерно вшестеро дольше, зато
//         приёмник разбирает сигнал на ~7,5 дБ слабее; лист ждёт ответ 2 с
//         вместо 0,4 с - ответ тоже идёт дольше.
// false - «стол»: SF7 и -9 дБм, платы лежат рядом или в одной комнате.
// Платы с разным SF не слышат друг друга: поменяли здесь - загрузите
// прошивку заново во ВСЕ платы сети. Все примеры берут настройку отсюда.
constexpr bool kLongRange = true;

// Применить её к настройкам платы. Скетч вызывает в makeConfig().
inline void applyRange(Config& c, bool longRange = kLongRange) {
    c.txPowerDbm = longRange ? 14 : -9;
    c.spreadingFactor = longRange ? 10 : 7;
    c.ackWaitMs = longRange ? 2000 : 400;
    c.hopRetries = longRange ? 3 : 0;
}

}  // namespace loramesh
