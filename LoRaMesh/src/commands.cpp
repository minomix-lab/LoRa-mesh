#include "commands.h"

#include <string.h>

#include "bytes.h"

namespace loramesh {

static_assert(Config::commandMemory > 0 && Config::commandMemory <= 255, "N_ком: от 1 до 255");

bool readUintLE(const uint8_t* v, size_t len, uint32_t& out) {
    if (v == nullptr || len == 0 || len > 4) return false;
    uint32_t x = 0;
    for (size_t i = len; i-- > 0;) x = (x << 8) | v[i];
    out = x;
    return true;
}

bool commandPeriodSec(const Command& c, uint32_t& sec) {
    uint32_t v = 0;
    if (!readUintLE(c.value, c.valueLen, v)) return false;
    if (v < kMinPeriodSec || v > kMaxPeriodSec || v % kPeriodStepSec != 0) return false;
    sec = v;
    return true;
}

bool commandSensor(const Command& c, uint16_t& sensorCode, bool& on) {
    if (c.value == nullptr || c.valueLen < 2) return false;
    uint16_t code = 0;
    const size_t n = readCode(c.value, c.valueLen, code);
    if (n == 0 || n + 1 != c.valueLen) return false;
    const uint8_t flag = c.value[n];
    if (flag > 1) return false;
    sensorCode = code;
    on = flag == 1;
    return true;
}

bool CommandReply::set(const uint8_t* bytes, size_t n) {
    if (n > kMaxResultData || (n > 0 && bytes == nullptr)) return false;
    if (n > 0) memcpy(data, bytes, n);
    len = n;
    return true;
}

size_t encodeStateReport(const StateReport& s, uint8_t* buf, size_t cap) {
    if (buf == nullptr || cap < kStateReportSize) return 0;
    buf[0] = kStateReportVersion;
    buf[1] = static_cast<uint8_t>(s.role);
    bytes::put16(buf + 2, s.batteryMv);
    bytes::put32(buf + 4, s.uptimeSec);
    bytes::put16(buf + 8, s.resets);
    bytes::put32(buf + 10, s.sent);
    bytes::put32(buf + 14, s.lost);
    bytes::put16(buf + 18, s.buffered);
    bytes::put32(buf + 20, s.measurePeriodSec);
    bytes::put32(buf + 24, s.sendPeriodSec);
    return kStateReportSize;
}

bool decodeStateReport(const uint8_t* buf, size_t len, StateReport& out) {
    if (buf == nullptr || len != kStateReportSize || buf[0] != kStateReportVersion) return false;
    if (buf[1] > static_cast<uint8_t>(Role::Gateway)) return false;
    StateReport s;
    s.role = static_cast<Role>(buf[1]);
    s.batteryMv = bytes::get16(buf + 2);
    s.uptimeSec = bytes::get32(buf + 4);
    s.resets = bytes::get16(buf + 8);
    s.sent = bytes::get32(buf + 10);
    s.lost = bytes::get32(buf + 14);
    s.buffered = bytes::get16(buf + 18);
    s.measurePeriodSec = bytes::get32(buf + 20);
    s.sendPeriodSec = bytes::get32(buf + 24);
    out = s;
    return true;
}

const char* commandName(uint16_t code) {
    switch (code) {
        case CommandCode::SetSamplePeriod: return "сменить период замеров";
        case CommandCode::SetSendPeriod: return "сменить период отправки";
        case CommandCode::SensorOnOff: return "включить или выключить датчик";
        case CommandCode::SampleNow: return "опросить датчики сейчас";
        case CommandCode::ReportState: return "прислать состояние";
        case CommandCode::Reboot: return "перезагрузиться";
        default: return code >= CommandCode::FirstUser ? "команда разработчика" : "неизвестная команда";
    }
}

const char* commandStatusName(CommandStatus s) {
    switch (s) {
        case CommandStatus::Done: return "выполнена";
        case CommandStatus::UnknownCode: return "не поддерживается";
        case CommandStatus::BadValue: return "неверное значение";
        case CommandStatus::Busy: return "занято, повторить позже";
    }
    return "?";
}

bool CommandMemory::find(uint16_t id, CommandStatus& status) const {
    for (size_t i = 0; i < count_; ++i) {
        if (ids_[i] == id) {
            status = static_cast<CommandStatus>(status_[i]);
            return true;
        }
    }
    return false;
}

void CommandMemory::remember(uint16_t id, CommandStatus status) {
    for (size_t i = 0; i < count_; ++i) {
        if (ids_[i] == id) {
            status_[i] = static_cast<uint8_t>(status);
            return;
        }
    }
    ids_[next_] = id;
    status_[next_] = static_cast<uint8_t>(status);
    next_ = static_cast<uint8_t>((next_ + 1) % kSize);
    if (count_ < kSize) ++count_;
}

}  // namespace loramesh
