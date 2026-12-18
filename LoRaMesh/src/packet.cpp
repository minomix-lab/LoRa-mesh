#include "packet.h"

namespace loramesh {

namespace {

void put16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}
void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
uint16_t get16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
uint32_t get32(const uint8_t* p) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(p[i]) << (8 * i);
    return v;
}

constexpr uint8_t kMaxType = static_cast<uint8_t>(PacketType::UserData);
constexpr uint8_t kMaxRole = static_cast<uint8_t>(Role::Gateway);

// Второй байт заголовка: роль в битах 5-4, вид в битах 3-0.
uint8_t packTypeRole(PacketType t, Role r) {
    return static_cast<uint8_t>((static_cast<uint8_t>(r) << 4) | static_cast<uint8_t>(t));
}

}  // namespace

size_t encodeHeader(const Header& h, uint8_t* buf, size_t cap) {
    if (buf == nullptr || cap < kHeaderSize) return 0;
    if (h.type == PacketType::Beacon) return 0;  // у маяка свой короткий вид
    if (static_cast<uint8_t>(h.type) > kMaxType) return 0;
    if (static_cast<uint8_t>(h.role) > kMaxRole) return 0;
    if (h.hops > kMaxHops || (h.flags & 0x0F) != 0) return 0;
    buf[0] = h.net;
    buf[1] = packTypeRole(h.type, h.role);
    put16(buf + 2, h.device);
    put16(buf + 4, h.seq);
    buf[6] = static_cast<uint8_t>(h.flags | h.hops);
    return kHeaderSize;
}

bool decodeHeader(const uint8_t* buf, size_t len, Header& out) {
    if (buf == nullptr || len < kHeaderSize) return false;
    const uint8_t type = buf[1] & 0x0F;
    const uint8_t role = (buf[1] >> 4) & 0x03;
    if (type == static_cast<uint8_t>(PacketType::Beacon) || type > kMaxType) return false;
    if (role > kMaxRole || (buf[1] & 0xC0) != 0) return false;
    out.net = buf[0];
    out.type = static_cast<PacketType>(type);
    out.role = static_cast<Role>(role);
    out.device = get16(buf + 2);
    out.seq = get16(buf + 4);
    out.hops = buf[6] & 0x0F;
    out.flags = buf[6] & 0xF0;
    return true;
}

bool setHops(uint8_t* buf, size_t len, uint8_t hops) {
    if (buf == nullptr || hops > kMaxHops) return false;
    if (len >= 3 && (buf[1] & 0x0F) == static_cast<uint8_t>(PacketType::Beacon)) {
        buf[2] = hops;  // у маяка счётчик - третий байт
        return true;
    }
    if (len < kHeaderSize) return false;
    buf[6] = static_cast<uint8_t>((buf[6] & 0xF0) | hops);
    return true;
}

size_t encodeBeacon(const Beacon& b, uint8_t* buf, size_t cap) {
    if (buf == nullptr || cap < kBeaconSize || b.hops > kMaxHops) return 0;
    buf[0] = b.net;
    buf[1] = packTypeRole(PacketType::Beacon, Role::Gateway);
    buf[2] = b.hops;
    put32(buf + 3, b.unixTime);
    return kBeaconSize;
}

bool decodeBeacon(const uint8_t* buf, size_t len, Beacon& out) {
    if (buf == nullptr || len < kBeaconSize) return false;
    if ((buf[1] & 0x0F) != static_cast<uint8_t>(PacketType::Beacon)) return false;
    if (buf[2] > kMaxHops) return false;
    out.net = buf[0];
    out.hops = buf[2];
    out.unixTime = get32(buf + 3);
    return true;
}

size_t writeCode(uint16_t code, uint8_t* buf, size_t cap) {
    if (buf == nullptr || code > kMaxCode) return 0;
    if (code < 128) {
        if (cap < 1) return 0;
        buf[0] = static_cast<uint8_t>(code);
        return 1;
    }
    if (cap < 2) return 0;
    buf[0] = static_cast<uint8_t>(0x80 | (code >> 8));
    buf[1] = static_cast<uint8_t>(code);
    return 2;
}

size_t readCode(const uint8_t* buf, size_t len, uint16_t& code) {
    if (buf == nullptr || len < 1) return 0;
    if ((buf[0] & 0x80) == 0) {
        code = buf[0];
        return 1;
    }
    if (len < 2) return 0;
    code = static_cast<uint16_t>(((buf[0] & 0x7F) << 8) | buf[1]);
    return 2;
}

bool DataPacketWriter::begin(const Header& h, uint8_t battery, uint32_t firstSampleTime,
                             uint16_t periodSec, uint8_t samples) {
    started_ = false;
    len_ = 0;
    if (samples == 0 || periodSec < 5 || periodSec > 2554) return false;
    Header hd = h;
    hd.type = PacketType::Data;
    if (encodeHeader(hd, buf_, sizeof buf_) == 0) return false;
    uint8_t* p = buf_ + kHeaderSize;
    p[0] = battery;
    put32(p + 1, firstSampleTime);
    p[5] = static_cast<uint8_t>((periodSec + 5) / 10);  // округление до 10 с
    p[6] = samples;
    p[7] = 0;  // датчиков пока нет
    len_ = kHeaderSize + kDataFixedSize;
    samples_ = samples;
    started_ = true;
    return true;
}

bool DataPacketWriter::addSensor(uint16_t code, uint8_t width, const int32_t* values) {
    if (!started_ || values == nullptr || width < 1 || width > 4) return false;
    uint8_t& sensors = buf_[kHeaderSize + 7];
    if (sensors == 255) return false;
    uint8_t tmp[2];
    const size_t codeLen = writeCode(code, tmp, sizeof tmp);
    if (codeLen == 0) return false;
    const size_t need = codeLen + static_cast<size_t>(samples_) * width;
    if (len_ + need > kMaxPacket) return false;
    for (size_t i = 0; i < codeLen; ++i) buf_[len_++] = tmp[i];
    for (uint8_t s = 0; s < samples_; ++s) {
        const uint32_t v = static_cast<uint32_t>(values[s]);
        for (uint8_t b = 0; b < width; ++b) buf_[len_++] = static_cast<uint8_t>(v >> (8 * b));
    }
    ++sensors;
    return true;
}

bool decodeData(const uint8_t* buf, size_t len, WidthByCode widthOf,
                DataSummary& out, ValueCallback onValue, void* ctx) {
    if (widthOf == nullptr) return false;
    if (!decodeHeader(buf, len, out.header) || out.header.type != PacketType::Data) return false;
    if (len < kHeaderSize + kDataFixedSize) return false;
    const uint8_t* p = buf + kHeaderSize;
    out.battery = p[0];
    out.firstSampleTime = get32(p + 1);
    out.periodSec = static_cast<uint16_t>(p[5] * 10);
    out.samples = p[6];
    out.sensors = p[7];
    size_t pos = kHeaderSize + kDataFixedSize;
    for (uint8_t s = 0; s < out.sensors; ++s) {
        uint16_t code = 0;
        const size_t n = readCode(buf + pos, len - pos, code);
        if (n == 0) return false;
        pos += n;
        const uint8_t width = widthOf(code);
        if (width < 1 || width > 4) return false;  // неизвестный код: дальше разобрать нельзя
        if (pos + static_cast<size_t>(out.samples) * width > len) return false;
        for (uint8_t i = 0; i < out.samples; ++i) {
            uint32_t v = 0;
            for (uint8_t b = 0; b < width; ++b) v |= static_cast<uint32_t>(buf[pos++]) << (8 * b);
            if (onValue != nullptr) onValue(code, i, v, ctx);
        }
    }
    return pos == len;  // лишние байты в конце - признак повреждения
}

}  // namespace loramesh
