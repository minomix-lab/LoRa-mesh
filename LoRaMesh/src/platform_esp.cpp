#ifdef ARDUINO

#include "platform_esp.h"

#include <string.h>

#if defined(ESP32)
#include <esp_attr.h>
#include <esp_random.h>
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
RTC_DATA_ATTR Block rtcBlock;  // переживает глубокий сон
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

}  // namespace loramesh

#endif  // ARDUINO
