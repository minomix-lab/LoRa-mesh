#include "leaf_state.h"

#include <string.h>

#include "commands.h"

namespace loramesh {

static_assert(LeafState::kBufferSize > 0 && LeafState::kBufferSize <= 65535, "N_буф: от 1 до 65535");
static_assert(LeafState::kCommands > 0 && LeafState::kCommands <= 255, "N_ком: от 1 до 255");
static_assert(LeafState::kSensors > 0 && LeafState::kSensors <= 8,
              "leafSensors: от 1 до 8 (выключенные датчики - 8 бит)");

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
    if (d_.head >= kBufferSize || d_.count > kBufferSize) return false;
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
    return true;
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
    if (d_.count == kBufferSize) {  // В-03: вытеснить самый старый
        d_.head = static_cast<uint16_t>((d_.head + 1) % kBufferSize);
        --d_.count;
        if (d_.lost != UINT32_MAX) ++d_.lost;
        fit = false;
    }
    d_.buf[(d_.head + d_.count) % kBufferSize] = m;
    ++d_.count;
    return fit;
}

const LeafMeasurement& LeafState::at(size_t i) const {
    return d_.buf[(d_.head + i) % kBufferSize];
}

void LeafState::dropOldest(size_t n) {
    if (n > d_.count) n = d_.count;
    d_.head = static_cast<uint16_t>((d_.head + n) % kBufferSize);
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
    const uint8_t bit = static_cast<uint8_t>(1u << i);
    d_.sensorsOff = static_cast<uint8_t>(on ? (d_.sensorsOff & ~bit) : (d_.sensorsOff | bit));
}

}  // namespace loramesh
