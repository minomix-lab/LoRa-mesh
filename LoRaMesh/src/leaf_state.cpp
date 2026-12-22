#include "leaf_state.h"

#include <string.h>

#include "bytes.h"
#include "commands.h"
#include "packet.h"

namespace loramesh {

using bytes::get32;
using bytes::put32;

static_assert(LeafState::kBufferSize > 0 && LeafState::kBufferSize <= 65535, "N_буф: от 1 до 65535");
static_assert(LeafState::kCommands > 0 && LeafState::kCommands <= 255, "N_ком: от 1 до 255");
static_assert(LeafState::kSensors > 0 && LeafState::kSensors <= 16,
              "leafSensors: от 1 до 16 (выключенные датчики - 16 бит)");
static_assert(Config::leafBufferBytes >= 5 + 4 * LeafState::kSensors, "места меньше чем на один замер");

namespace {

// CRC-16/CCITT-FALSE: многочлен 0x1021, начальное значение 0xFFFF.
uint16_t crc16(const uint8_t* p, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint16_t>(p[i]) << 8;
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021)
                                 : static_cast<uint16_t>(crc << 1);
        }
    }
    return crc;
}

}  // namespace

uint16_t LeafState::crcOf(const Data& d) {
    return crc16(reinterpret_cast<const uint8_t*>(&d), offsetof(Data, crc));
}

void LeafState::reset(IClock& clock, const Config& cfg) {
    memset(static_cast<void*>(&d_), 0, sizeof(d_));  // и пропуски между полями - нули
    d_.version = kVersion;
    d_.nextSeq = static_cast<uint16_t>(clock.random(65536));  // З-08
    d_.measurePeriodMs = cfg.measurePeriodMs;
    d_.sendPeriodMs = cfg.sendPeriodMs;
}

namespace {

// Период ставят только настройка (cfg) и команда (в пределах kMinPeriodSec..kMaxPeriodSec).
bool periodOk(uint32_t ms, uint32_t cfgMs) {
    return ms == cfgMs || (ms >= kMinPeriodSec * 1000UL && ms <= kMaxPeriodSec * 1000UL);
}

}  // namespace

// Поля, которые не может испортить сама программа: защита на случай,
// если испорченные байты случайно дали верную сумму.
bool LeafState::valid(const Config& cfg) const {
    // Период 0 - лист просыпался бы каждую секунду; 49 суток - молчал бы (T2).
    if (!periodOk(d_.measurePeriodMs, cfg.measurePeriodMs) || !periodOk(d_.sendPeriodMs, cfg.sendPeriodMs))
        return false;
    if (d_.commandNext >= kCommands || d_.commandCount > kCommands) return false;
    if (d_.sensorCount > kSensors) return false;
    for (size_t i = 0; i < d_.commandCount; ++i) {
        if (d_.commandStatus[i] > static_cast<uint8_t>(CommandStatus::Busy)) return false;
    }
    for (uint8_t i = 0; i < d_.sensorCount; ++i) {
        if (d_.sensorWidth[i] < 1 || d_.sensorWidth[i] > 4) return false;
    }
    // Место замеров зависит от ширин датчиков, поэтому после них.
    return d_.head < capacity() && d_.count <= capacity();
}

size_t LeafState::recordSize() const {
    size_t n = kRecordHead;
    for (uint8_t i = 0; i < d_.sensorCount; ++i) n += d_.sensorWidth[i];
    return n;
}

size_t LeafState::capacity() const {
    const size_t n = kBufferBytes / recordSize();
    return n < kBufferSize ? n : kBufferSize;
}

LeafState::LoadResult LeafState::load(IStorage& storage, IClock& clock, const Config& cfg) {
    if (!storage.load(&d_, sizeof(d_))) {
        reset(clock, cfg);
        return LoadResult::Empty;
    }
    if (d_.version != kVersion) {
        reset(clock, cfg);
        return LoadResult::OtherVersion;
    }
    if (d_.crc != crcOf(d_) || !valid(cfg)) {
        reset(clock, cfg);
        return LoadResult::Corrupted;
    }
    return LoadResult::Restored;
}

void LeafState::save(IStorage& storage) {
    d_.version = kVersion;
    d_.crc = crcOf(d_);
    storage.save(&d_, sizeof(d_));
}

bool LeafState::setSensors(const uint16_t* codes, const uint8_t* widths, uint8_t count) {
    if (count > kSensors) return false;
    for (uint8_t i = 0; i < count; ++i) {
        if (widths[i] < 1 || widths[i] > 4) return false;
    }
    bool same = count == d_.sensorCount;
    for (uint8_t i = 0; same && i < count; ++i) {
        same = codes[i] == d_.sensorCode[i] && widths[i] == d_.sensorWidth[i];
    }
    if (same) return true;
    // Старые замеры с другими кодами отправить нельзя.
    d_.lost += d_.count;
    d_.count = 0;
    d_.head = 0;
    memset(d_.sensorCode, 0, sizeof(d_.sensorCode));
    memset(d_.sensorWidth, 0, sizeof(d_.sensorWidth));
    for (uint8_t i = 0; i < count; ++i) {
        d_.sensorCode[i] = codes[i];
        d_.sensorWidth[i] = widths[i];
    }
    d_.sensorCount = count;
    d_.sensorsOff = 0;  // другие датчики - прежние «выключено» не относятся к ним
    return true;
}

bool LeafState::push(const LeafMeasurement& m) {
    bool fit = true;
    if (full()) {  // В-03: вытеснить самый старый
        d_.head = static_cast<uint16_t>((d_.head + 1) % capacity());
        --d_.count;
        if (d_.lost != UINT32_MAX) ++d_.lost;
        fit = false;
    }
    uint8_t* p = d_.buf + recordAt(d_.count);
    put32(p, m.time);
    p[4] = static_cast<uint8_t>(m.flags);
    p += kRecordHead;
    for (uint8_t s = 0; s < d_.sensorCount; ++s) {
        const uint8_t w = d_.sensorWidth[s];
        const uint32_t none = noValueRaw(w);
        uint32_t v = static_cast<uint32_t>(m.value[s]) & none;
        if (((m.present >> s) & 1u) == 0) v = none;
        else if (v == none) v = none - 1;  // как в пакете: не спутать с «нет значения»
        for (uint8_t b = 0; b < w; ++b) *p++ = static_cast<uint8_t>(v >> (8 * b));
    }
    ++d_.count;
    return fit;
}

LeafMeasurement LeafState::at(size_t i) const {
    LeafMeasurement m;
    const uint8_t* p = d_.buf + recordAt(i);
    m.time = get32(p);
    m.flags = p[4];
    p += kRecordHead;
    for (uint8_t s = 0; s < d_.sensorCount; ++s) {
        const uint8_t w = d_.sensorWidth[s];
        const uint32_t none = noValueRaw(w);
        uint32_t v = 0;
        for (uint8_t b = 0; b < w; ++b) v |= static_cast<uint32_t>(*p++) << (8 * b);
        if (v == none) continue;  // «нет значения»
        if (((v >> (8 * w - 1)) & 1u) != 0) v |= ~none;  // знак
        m.value[s] = static_cast<int32_t>(v);
        m.present = static_cast<uint16_t>(m.present | (1u << s));
    }
    return m;
}

void LeafState::setTime(size_t i, uint32_t time, bool exact) {
    uint8_t* p = d_.buf + recordAt(i);
    put32(p, time);
    p[4] = static_cast<uint8_t>(exact ? (p[4] | LeafMeasurement::TimeExact)
                                      : (p[4] & ~LeafMeasurement::TimeExact));
}

void LeafState::dropOldest(size_t n) {
    if (n > d_.count) n = d_.count;
    d_.head = static_cast<uint16_t>((d_.head + n) % capacity());
    d_.count = static_cast<uint16_t>(d_.count - n);
}

void LeafState::rememberCommand(uint16_t id, CommandStatus status) {
    for (size_t i = 0; i < d_.commandCount; ++i) {
        if (d_.commands[i] == id) {
            d_.commandStatus[i] = static_cast<uint8_t>(status);
            return;
        }
    }
    d_.commands[d_.commandNext] = id;
    d_.commandStatus[d_.commandNext] = static_cast<uint8_t>(status);
    d_.commandNext = static_cast<uint8_t>((d_.commandNext + 1) % kCommands);
    if (d_.commandCount < kCommands) ++d_.commandCount;
}

bool LeafState::commandDone(uint16_t id, CommandStatus* status) const {
    for (size_t i = 0; i < d_.commandCount; ++i) {
        if (d_.commands[i] == id) {
            if (status != nullptr) *status = static_cast<CommandStatus>(d_.commandStatus[i]);
            return true;
        }
    }
    return false;
}

void LeafState::setSensorOn(uint8_t i, bool on) {
    if (i >= kSensors) return;
    const uint16_t bit = static_cast<uint16_t>(1u << i);
    d_.sensorsOff = static_cast<uint16_t>(on ? (d_.sensorsOff & ~bit) : (d_.sensorsOff | bit));
}

}  // namespace loramesh
