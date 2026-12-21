#ifdef ARDUINO

#include "platform_esp.h"

#include <string.h>

#include <sys/time.h>
#include <time.h>

#if defined(ESP32)
#include <driver/gpio.h>
#include <esp_attr.h>
#include <esp_random.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <esp_timer.h>
#elif defined(ESP8266)
#include <Ticker.h>
extern "C" {
#include <user_interface.h>
}
#endif

namespace loramesh {

namespace {

constexpr uint32_t kMagic = 0x4C4D5348UL;  // «LMSH»: данные записаны нами

// Заголовок перед данными: метка и размер, чтобы не принять мусор за данные.
struct Block {
    uint32_t magic;
    uint32_t size;
    uint8_t data[RtcStorage::kCapacity];
};

#if defined(ESP32)
// Переживает глубокий сон и перезагрузку программы (команда 6, сбой).
// RTC_DATA_ATTR тут не годится: при любом запуске, кроме пробуждения,
// загрузчик заново пишет туда начальные нули, и память листа пропадала
// бы при перезагрузке по команде. После включения питания здесь мусор -
// его отсеивают метка kMagic и контрольная сумма в leaf_state.
RTC_NOINIT_ATTR Block rtcBlock;
// Часы платы точные: ставили точное время после включения питания.
RTC_DATA_ATTR uint32_t rtcTimeExact = 0;
RTC_DATA_ATTR uint32_t rtcWakeCount = 0;
esp_timer_handle_t gWarnTimer = nullptr;
uint32_t gWarnMs = 0;
#elif defined(ESP8266)
// У ESP8266 нет памяти с атрибутом «переживает сон» - только 512 байт
// пользовательской RTC-памяти, которую читают и пишут блоками по 4 байта
// (ESP.rtcUserMemoryRead/Write, номер блока = смещение / 4). Раскладка:
//   блоки 0-5  - служебная часть SysRtc (24 байта);
//   блоки 6-127 - Block с памятью листа (8 + 480 байт).
// Часы ESP8266 в глубоком сне останавливаются, и после пробуждения time()
// начинается с нуля. Поэтому перед сном запоминается, сколько будет на
// часах в момент пробуждения, а после пробуждения часы ставятся на это
// значение. Точность - как у таймера сна ESP8266 (несколько процентов);
// это учитывает Config::sleepClockDriftPpm.
// Замечание: обновление прошивки по Wi-Fi (OTA) затирает начало этой
// памяти - библиотека его не использует.
struct SysRtc {
    uint32_t magic;
    uint32_t wakeCount;    // пробуждений с включения питания
    uint32_t wakeSec;      // показание часов в момент пробуждения, секунды
    uint32_t wakeMs;       // и миллисекунды (0-999)
    uint32_t sleepLeftMs;  // сколько осталось доспать (длинный сон по частям)
    uint32_t check;        // проверка: все поля через «исключающее или»
};
constexpr uint32_t kSysMagic = 0x4C4D5359UL;  // «LMSY»
constexpr uint32_t kSysFlagExact = 0x80000000UL;  // в wakeMs: время точное
constexpr uint32_t kDataBlock = sizeof(SysRtc) / 4;
static_assert(sizeof(SysRtc) % 4 == 0, "RTC-память ESP8266 - блоками по 4 байта");
static_assert(sizeof(SysRtc) + sizeof(Block) <= 512, "RTC-память ESP8266 - 512 байт");

uint32_t rtcTimeExact = 0;
SysRtc gSys = {};
bool gSysLoaded = false;
Ticker gWarnTicker;
uint32_t gWarnMs = 0;

uint32_t sysCheck(const SysRtc& s) {
    return s.magic ^ s.wakeCount ^ s.wakeSec ^ s.wakeMs ^ s.sleepLeftMs ^ 0xA5A5A5A5UL;
}

bool wokeFromSleep() { return ESP.getResetInfoPtr()->reason == REASON_DEEP_SLEEP_AWAKE; }

// Служебная часть: читается один раз после запуска. После пробуждения из
// сна заодно ставит часы; после любого другого запуска остаток сна и часы
// забываются (счётчик пробуждений обнуляет LoRaMeshLeaf).
SysRtc& sys() {
    if (gSysLoaded) return gSys;
    gSysLoaded = true;
    if (!ESP.rtcUserMemoryRead(0, reinterpret_cast<uint32_t*>(&gSys), sizeof(gSys)) ||
        gSys.magic != kSysMagic || gSys.check != sysCheck(gSys)) {
        gSys = {};
        gSys.magic = kSysMagic;
    }
    if (!wokeFromSleep()) {
        gSys.sleepLeftMs = 0;
        gSys.wakeSec = 0;
        gSys.wakeMs = 0;
        return gSys;
    }
    // Часы: показание при пробуждении плюс то, что прошло с запуска программы.
    const uint64_t ms = static_cast<uint64_t>(gSys.wakeSec) * 1000ULL +
                        (gSys.wakeMs & ~kSysFlagExact) % 1000 + millis();
    timeval tv;
    tv.tv_sec = static_cast<time_t>(ms / 1000);
    tv.tv_usec = static_cast<suseconds_t>(ms % 1000 * 1000);
    settimeofday(&tv, nullptr);
    rtcTimeExact = (gSys.wakeMs & kSysFlagExact) ? 1 : 0;
    return gSys;
}

void sysSave() {
    gSys.check = sysCheck(gSys);
    ESP.rtcUserMemoryWrite(0, reinterpret_cast<uint32_t*>(&gSys), sizeof(gSys));
}
#else
uint32_t rtcTimeExact = 0;
#endif

}  // namespace

uint32_t EspClock::random(uint32_t max) {
    if (max == 0) return 0;
#if defined(ESP32)
    return esp_random() % max;
#elif defined(ESP8266)
    return ESP.random() % max;
#else
    return static_cast<uint32_t>(::random(static_cast<long>(max)));
#endif
}

#if defined(ESP32)

bool RtcStorage::load(void* data, size_t size) {
    if (rtcBlock.magic != kMagic || rtcBlock.size != size || size > kCapacity) return false;
    memcpy(data, rtcBlock.data, size);
    return true;
}

void RtcStorage::save(const void* data, size_t size) {
    if (size > kCapacity) return;
    memcpy(rtcBlock.data, data, size);
    rtcBlock.size = static_cast<uint32_t>(size);
    rtcBlock.magic = kMagic;
}

#elif defined(ESP8266)

// Пользовательская RTC-память ESP8266 - 512 байт блоками по 4 байта;
// память листа - после служебной части (с блока kDataBlock).
bool RtcStorage::load(void* data, size_t size) {
    if (size > kCapacity) return false;
    uint32_t head[2];
    if (!ESP.rtcUserMemoryRead(kDataBlock, head, sizeof(head))) return false;
    if (head[0] != kMagic || head[1] != size) return false;
    static Block block;
    if (!ESP.rtcUserMemoryRead(kDataBlock, reinterpret_cast<uint32_t*>(&block), sizeof(block)))
        return false;
    memcpy(data, block.data, size);
    return true;
}

void RtcStorage::save(const void* data, size_t size) {
    if (size > kCapacity) return;
    static Block block;
    block.magic = kMagic;
    block.size = static_cast<uint32_t>(size);
    memcpy(block.data, data, size);
    ESP.rtcUserMemoryWrite(kDataBlock, reinterpret_cast<uint32_t*>(&block), sizeof(block));
}

#else

bool RtcStorage::load(void*, size_t) { return false; }
void RtcStorage::save(const void*, size_t) {}

#endif

// --- Сон, причина запуска, часы ---

ResetReason espResetReason() {
#if defined(ESP32)
    switch (esp_reset_reason()) {
        case ESP_RST_DEEPSLEEP:
            return ResetReason::DeepSleep;
        case ESP_RST_BROWNOUT:
            return ResetReason::Brownout;
        case ESP_RST_POWERON:
        case ESP_RST_EXT:
            return ResetReason::PowerOn;
        default:
            return ResetReason::Other;
    }
#elif defined(ESP8266)
    sys();  // после сна - поставить часы
    // Просадку питания ESP8266 отдельно не сообщает: она выглядит как включение.
    switch (ESP.getResetInfoPtr()->reason) {
        case REASON_DEEP_SLEEP_AWAKE:
            return ResetReason::DeepSleep;
        case REASON_DEFAULT_RST:
        case REASON_EXT_SYS_RST:
            return ResetReason::PowerOn;
        default:
            return ResetReason::Other;
    }
#else
    return ResetReason::Other;
#endif
}

uint32_t espWakeCount() {
#if defined(ESP32)
    return rtcWakeCount;
#elif defined(ESP8266)
    return sys().wakeCount;
#else
    return 0;
#endif
}

void espSetWakeCount(uint32_t n) {
#if defined(ESP32)
    rtcWakeCount = n;
#elif defined(ESP8266)
    sys().wakeCount = n;
    sysSave();
#else
    (void)n;
#endif
}

void espContinueLongSleep() {
#if defined(ESP8266)
    if (wokeFromSleep() && sys().sleepLeftMs > 0) espDeepSleep(sys().sleepLeftMs, -1);
#endif
}

uint32_t espUnixTime(bool& exact) {
#if defined(ESP8266)
    sys();  // после сна - поставить часы
#endif
    const time_t now = time(nullptr);
    // Время раньше 2020 года - точно не настоящее (часы с нуля после включения).
    exact = rtcTimeExact != 0 && now > 1577836800;
    return now > 0 ? static_cast<uint32_t>(now) : 0;
}

void espSetUnixTime(uint32_t unixSec) {
#if defined(ESP8266)
    sys();  // сначала прочитать служебную часть, иначе она потом перепишет часы
#endif
    timeval tv;
    tv.tv_sec = static_cast<time_t>(unixSec);
    tv.tv_usec = 0;
    settimeofday(&tv, nullptr);
    rtcTimeExact = 1;
}

void espReleaseHold(int8_t pin) {
#if defined(ESP32)
    if (pin >= 0) gpio_hold_dis(static_cast<gpio_num_t>(pin));
#else
    (void)pin;
#endif
}

void espDeepSleep(uint32_t ms, int8_t holdPin) {
    espCancelSleepWarning();
    Serial.flush();
#if defined(ESP32)
    if (holdPin >= 0) {
        // Выбор радиочипа держим в 1: иначе вывод «повиснет» и помеха
        // может разбудить радио, которое съест батарею.
        pinMode(holdPin, OUTPUT);
        digitalWrite(holdPin, HIGH);
        gpio_hold_en(static_cast<gpio_num_t>(holdPin));
        gpio_deep_sleep_hold_en();
    }
    esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(ms) * 1000ULL);
    esp_deep_sleep_start();
#elif defined(ESP8266)
    // Удержать выводы во сне ESP8266 не умеет; NSS (GPIO15) во сне притянут
    // к земле резистором платы - радио при этом спит, ток почти не растёт.
    (void)holdPin;
    SysRtc& s = sys();
    // Таймер сна ESP8266 ограничен (~3,5 ч, точнее - ESP.deepSleepMax()); берём
    // 95 % предела, остаток доспим после следующего пробуждения.
    const uint64_t maxMs = ESP.deepSleepMax() / 1000ULL * 95 / 100;
    uint32_t chunk = static_cast<uint64_t>(ms) > maxMs ? static_cast<uint32_t>(maxMs) : ms;
    if (chunk == 0) chunk = 1;  // ESP.deepSleep(0) - сон навсегда
    s.sleepLeftMs = ms > chunk ? ms - chunk : 0;
    // Что будет на часах в момент пробуждения.
    timeval tv;
    gettimeofday(&tv, nullptr);
    const uint64_t wake = static_cast<uint64_t>(tv.tv_sec) * 1000ULL +
                          static_cast<uint64_t>(tv.tv_usec) / 1000ULL + chunk;
    s.wakeSec = static_cast<uint32_t>(wake / 1000);
    s.wakeMs = static_cast<uint32_t>(wake % 1000) | (rtcTimeExact ? kSysFlagExact : 0);
    sysSave();
    // Проснётся плата, только если GPIO16 (D0) соединён перемычкой с RST.
    ESP.deepSleep(static_cast<uint64_t>(chunk) * 1000ULL);
#else
    (void)holdPin;
#endif
    for (;;) {
    }
}

#if defined(ESP32) || defined(ESP8266)
namespace {
void onSleepWarning(void*) {
    Serial.printf("ПРЕДУПРЕЖДЕНИЕ: лист не уснул за %lu с после пробуждения (П-05) - "
                  "батарея садится быстрее, чем должна. Проверьте, что скетч "
                  "вызывает sleepUntilNext().\n",
                  static_cast<unsigned long>(gWarnMs / 1000));
}
}  // namespace
#endif

void espStartSleepWarning(uint32_t ms) {
#if defined(ESP32)
    gWarnMs = ms;
    if (ms == 0) return;
    if (gWarnTimer == nullptr) {
        esp_timer_create_args_t args = {};
        args.callback = onSleepWarning;
        args.name = "sleepwarn";
        if (esp_timer_create(&args, &gWarnTimer) != ESP_OK) return;
    }
    esp_timer_stop(gWarnTimer);
    esp_timer_start_once(gWarnTimer, static_cast<uint64_t>(ms) * 1000ULL);
#elif defined(ESP8266)
    gWarnMs = ms;
    gWarnTicker.detach();
    if (ms == 0) return;
    gWarnTicker.once_ms(ms, [] { onSleepWarning(nullptr); });
#else
    (void)ms;
#endif
}

void espCancelSleepWarning() {
#if defined(ESP32)
    if (gWarnTimer != nullptr) esp_timer_stop(gWarnTimer);
#elif defined(ESP8266)
    gWarnTicker.detach();
#endif
}

}  // namespace loramesh

#endif  // ARDUINO
