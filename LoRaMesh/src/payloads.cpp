#include "payloads.h"

#include "bytes.h"

namespace loramesh {

namespace {

using bytes::get16;
using bytes::get32;
using bytes::put16;
using bytes::put32;

// Больше kMaxPacket пакет не бывает, даже если буфер больше.
size_t limit(size_t cap) { return cap < kMaxPacket ? cap : kMaxPacket; }

// Заголовок с заданным видом пакета (вид из h не важен).
size_t putHeader(const Header& h, PacketType type, uint8_t* buf, size_t cap) {
    Header hd = h;
    hd.type = type;
    return encodeHeader(hd, buf, cap);
}

// Заголовок пакета нужного вида и длина не больше kMaxPacket.
bool getHeader(const uint8_t* buf, size_t len, PacketType type, Header& h) {
    if (len > kMaxPacket) return false;
    return decodeHeader(buf, len, h) && h.type == type;
}

}  // namespace

// ---------------- Команда ----------------

size_t encodeCommandBody(const Command& c, uint8_t* buf, size_t cap) {
    if (buf == nullptr || c.valueLen > 255) return 0;
    if (c.valueLen > 0 && c.value == nullptr) return 0;
    uint8_t code[2];
    const size_t codeLen = writeCode(c.code, code, sizeof code);
    if (codeLen == 0) return 0;
    const size_t need = 5 + codeLen + 1 + c.valueLen;
    if (need > cap) return 0;
    put16(buf, c.target);
    put16(buf + 2, c.id);
    buf[4] = c.ttlMin;
    size_t pos = 5;
    for (size_t i = 0; i < codeLen; ++i) buf[pos++] = code[i];
    buf[pos++] = static_cast<uint8_t>(c.valueLen);
    for (size_t i = 0; i < c.valueLen; ++i) buf[pos++] = c.value[i];
    return pos;
}

size_t decodeCommandBody(const uint8_t* buf, size_t len, Command& out) {
    if (buf == nullptr || len < 5) return 0;
    Command c;
    c.target = get16(buf);
    c.id = get16(buf + 2);
    c.ttlMin = buf[4];
    size_t pos = 5;
    const size_t codeLen = readCode(buf + pos, len - pos, c.code);
    if (codeLen == 0) return 0;
    pos += codeLen;
    if (pos >= len) return 0;  // нет байта длины
    c.valueLen = buf[pos++];
    if (pos + c.valueLen > len) return 0;
    c.value = c.valueLen > 0 ? buf + pos : nullptr;
    pos += c.valueLen;
    out = c;
    return pos;
}

size_t encodeCommand(const Header& h, const Command& c, uint8_t* buf, size_t cap) {
    cap = limit(cap);
    if (putHeader(h, PacketType::Command, buf, cap) == 0) return 0;
    const size_t body = encodeCommandBody(c, buf + kHeaderSize, cap - kHeaderSize);
    return body == 0 ? 0 : kHeaderSize + body;
}

bool decodeCommand(const uint8_t* buf, size_t len, Header& h, Command& out) {
    Header hd;
    if (!getHeader(buf, len, PacketType::Command, hd)) return false;
    Command c;
    const size_t body = decodeCommandBody(buf + kHeaderSize, len - kHeaderSize, c);
    if (body == 0 || kHeaderSize + body != len) return false;
    h = hd;
    out = c;
    return true;
}

// ---------------- Подтверждение ----------------

bool AckWriter::begin(const Header& h, const Ack& a) {
    started_ = false;
    len_ = 0;
    if ((a.flags & ~ackflags::All) != 0) return false;
    if (putHeader(h, PacketType::Ack, buf_, sizeof buf_) == 0) return false;
    uint8_t* p = buf_ + kHeaderSize;
    put16(p, a.ackSeq);
    put32(p + 2, a.unixTime);
    p[6] = a.flags;
    len_ = kHeaderSize + kAckFixedSize;
    started_ = true;
    return true;
}

bool AckWriter::addCommand(const Command& c) {
    if (!started_) return false;
    if (len_ >= limit_) return false;
    const size_t n = encodeCommandBody(c, buf_ + len_, limit_ - len_);
    if (n == 0) return false;
    len_ += n;
    return true;
}

bool AckWriter::setFlags(uint8_t flags) {
    if (!started_ || (flags & ~ackflags::All) != 0) return false;
    buf_[kHeaderSize + 6] = flags;
    return true;
}

bool decodeAck(const uint8_t* buf, size_t len, Header& h, Ack& out,
               CommandCallback onCommand, void* ctx) {
    Header hd;
    if (!getHeader(buf, len, PacketType::Ack, hd)) return false;
    if (len < kHeaderSize + kAckFixedSize) return false;
    const uint8_t* p = buf + kHeaderSize;
    Ack a;
    a.ackSeq = get16(p);
    a.unixTime = get32(p + 2);
    a.flags = p[6];
    if ((a.flags & ~ackflags::All) != 0) return false;

    // Первый проход: весь ли пакет целый и сколько в нём команд.
    const size_t start = kHeaderSize + kAckFixedSize;
    size_t pos = start;
    while (pos < len) {
        Command c;
        const size_t n = decodeCommandBody(buf + pos, len - pos, c);
        if (n == 0) return false;
        pos += n;
        ++a.commands;
    }
    // Второй проход: отдать команды тому, кто разбирает.
    if (onCommand != nullptr) {
        for (pos = start; pos < len;) {
            Command c;
            pos += decodeCommandBody(buf + pos, len - pos, c);
            onCommand(c, ctx);
        }
    }
    h = hd;
    out = a;
    return true;
}

// ---------------- Результат команды ----------------

size_t encodeCommandResult(const Header& h, const CommandResult& r, uint8_t* buf, size_t cap) {
    cap = limit(cap);
    if (r.dataLen > 255 || (r.dataLen > 0 && r.data == nullptr)) return 0;
    if (static_cast<uint8_t>(r.status) > static_cast<uint8_t>(CommandStatus::Busy)) return 0;
    const size_t need = kHeaderSize + 4 + r.dataLen;
    if (need > cap) return 0;
    if (putHeader(h, PacketType::CommandResult, buf, cap) == 0) return 0;
    uint8_t* p = buf + kHeaderSize;
    put16(p, r.commandId);
    p[2] = static_cast<uint8_t>(r.status);
    p[3] = static_cast<uint8_t>(r.dataLen);
    for (size_t i = 0; i < r.dataLen; ++i) p[4 + i] = r.data[i];
    return need;
}

bool decodeCommandResult(const uint8_t* buf, size_t len, Header& h, CommandResult& out) {
    Header hd;
    if (!getHeader(buf, len, PacketType::CommandResult, hd)) return false;
    if (len < kHeaderSize + 4) return false;
    const uint8_t* p = buf + kHeaderSize;
    if (p[2] > static_cast<uint8_t>(CommandStatus::Busy)) return false;
    if (kHeaderSize + 4 + p[3] != len) return false;
    CommandResult r;
    r.commandId = get16(p);
    r.status = static_cast<CommandStatus>(p[2]);
    r.dataLen = p[3];
    r.data = r.dataLen > 0 ? p + 4 : nullptr;
    h = hd;
    out = r;
    return true;
}

// ---------------- Запрос времени ----------------

size_t encodeTimeRequest(const Header& h, uint8_t* buf, size_t cap) {
    return putHeader(h, PacketType::TimeRequest, buf, cap);
}

bool decodeTimeRequest(const uint8_t* buf, size_t len, Header& h) {
    Header hd;
    if (len != kHeaderSize || !getHeader(buf, len, PacketType::TimeRequest, hd)) return false;
    h = hd;
    return true;
}

// ---------------- Свои данные ----------------

size_t encodeUserData(const Header& h, const UserData& u, uint8_t* buf, size_t cap) {
    cap = limit(cap);
    if (u.dataLen > kMaxUserData || (u.dataLen > 0 && u.data == nullptr)) return 0;
    const size_t need = kHeaderSize + kUserDataFixedSize + u.dataLen;
    if (need > cap) return 0;
    if (putHeader(h, PacketType::UserData, buf, cap) == 0) return 0;
    uint8_t* p = buf + kHeaderSize;
    put16(p, u.target);
    p[2] = u.channel;
    for (size_t i = 0; i < u.dataLen; ++i) p[3 + i] = u.data[i];
    return need;
}

bool decodeUserData(const uint8_t* buf, size_t len, Header& h, UserData& out) {
    Header hd;
    if (!getHeader(buf, len, PacketType::UserData, hd)) return false;
    if (len < kHeaderSize + kUserDataFixedSize) return false;
    const uint8_t* p = buf + kHeaderSize;
    UserData u;
    u.target = get16(p);
    u.channel = p[2];
    u.dataLen = len - kHeaderSize - kUserDataFixedSize;
    u.data = u.dataLen > 0 ? p + 3 : nullptr;
    h = hd;
    out = u;
    return true;
}

}  // namespace loramesh
