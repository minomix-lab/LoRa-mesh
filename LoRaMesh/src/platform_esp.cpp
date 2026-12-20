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
esp_timer_handle_t gWarnTimer = nullptr;
uint32_t gWarnMs = 0;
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

// Пользовательская RTC-память ESP8266 - 512 байт блоками по 4 байта.
bool RtcStorage::load(void* data, size_t size) {
    if (size > kCapacity) return false;
    uint32_t head[2];
    if (!ESP.rtcUserMemoryRead(0, head, sizeof(head))) return false;
    if (head[0] != kMagic || head[1] != size) return false;
    static Block block;
    if (!ESP.rtcUserMemoryRead(0, reinterpret_cast<uint32_t*>(&block), sizeof(block))) return false;
    memcpy(data, block.data, size);
    return true;
}

void RtcStorage::save(const void* data, size_t size) {
    if (size > kCapacity) return;
    static Block block;
    block.magic = kMagic;
    block.size = static_cast<uint32_t>(size);
    memcpy(block.data, data, size);
    ESP.rtcUserMemoryWrite(0, reinterpret_cast<uint32_t*>(&block), sizeof(block));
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
#else
    return ResetReason::Other;  // ESP8266 - в задаче F1
#endif
}

uint32_t espUnixTime(bool& exact) {
    const time_t now = time(nullptr);
    // Время раньше 2020 года - точно не настоящее (часы с нуля после включения).
    exact = rtcTimeExact != 0 && now > 1577836800;
    return now > 0 ? static_cast<uint32_t>(now) : 0;
}

void espSetUnixTime(uint32_t unixSec) {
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
#else
    (void)holdPin;
    ESP.deepSleep(static_cast<uint64_t>(ms) * 1000ULL);  // F1: GPIO16 соединить с RST
#endif
    for (;;) {
    }
}

#if defined(ESP32)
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
#else
    (void)ms;
#endif
}

void espCancelSleepWarning() {
#if defined(ESP32)
    if (gWarnTimer != nullptr) esp_timer_stop(gWarnTimer);
#endif
}

}  // namespace loramesh

#endif  // ARDUINO
