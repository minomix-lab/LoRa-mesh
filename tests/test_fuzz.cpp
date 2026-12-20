// T2. Случайные и испорченные входы: мусор из эфира, от сервера и из
// памяти во сне не роняет библиотеку и не заставляет её читать за краем
// буфера; каждый разбор кончается «не разобралось» или правильным
// результатом.
//
// Чтение за краем ловится так: принятые байты кладутся вплотную к странице
// памяти, к которой запрещён доступ (Windows: VirtualProtect). Шаг за край -
// программа падает, проверка не проходит. Попеременно - вплотную к концу
// и к началу.
//
// Случайные числа - свой генератор с записанным зерном: упавший случай
// повторяется запуском `test_fuzz.exe <зерно>`. Без зерна - три зерна.
// Запуск: tests/run_tests.bat
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN  // без COM: там свой IStorage
#include <windows.h>
#endif

#include "check.h"
#include "fakes.h"

#include "commands.h"
#include "leaf.h"
#include "leaf_state.h"
#include "node.h"
#include "packet.h"
#include "payloads.h"
#include "uplink.h"

using namespace loramesh;
using namespace fake;

namespace {

uint32_t g_seed = 1;
uint32_t g_rng = 1;

// xorshift32 (Джордж Марсалья, 2003).
uint32_t rnd() {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}
uint32_t rnd(uint32_t n) { return n == 0 ? 0 : rnd() % n; }
void fill(uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; ++i) p[i] = static_cast<uint8_t>(rnd());
}

// Буфер, за краями которого - запрещённые страницы.
class Guarded {
public:
    Guarded() {
#ifdef _WIN32
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        page_ = si.dwPageSize;
        base_ = static_cast<uint8_t*>(VirtualAlloc(nullptr, 3 * page_, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        DWORD old;
        VirtualProtect(base_, page_, PAGE_NOACCESS, &old);
        VirtualProtect(base_ + 2 * page_, page_, PAGE_NOACCESS, &old);
        mid_ = base_ + page_;
#else
        page_ = sizeof(fallback_);
        mid_ = fallback_;
#endif
    }
    // Положить байты вплотную к одному из краёв; вернуть, где они лежат.
    const uint8_t* put(const uint8_t* data, size_t len) {
        atEnd_ = !atEnd_;
        uint8_t* p = atEnd_ ? mid_ + page_ - len : mid_;
        if (len > 0) memcpy(p, data, len);
        return p;
    }
    const char* putText(const char* s, size_t len) {
        return reinterpret_cast<const char*>(put(reinterpret_cast<const uint8_t*>(s), len));
    }

private:
    size_t page_ = 0;
    uint8_t* mid_ = nullptr;
    bool atEnd_ = false;
#ifdef _WIN32
    uint8_t* base_ = nullptr;
#else
    uint8_t fallback_[4096];
#endif
};

Guarded& guard() {
    static Guarded g;
    return g;
}

uint8_t widthOf(uint16_t code) { return code < 64 ? static_cast<uint8_t>(code % 4 + 1) : 0; }

void countValue(uint16_t, uint8_t, uint32_t, void* ctx) { ++*static_cast<uint32_t*>(ctx); }
void countCommand(const Command& c, void* ctx) {
    TEST_ASSERT_TRUE(c.valueLen <= kMaxPacket);
    ++*static_cast<uint32_t*>(ctx);
}

// Случайный правильный заголовок.
Header randomHeader(PacketType type) {
    Header h;
    h.net = static_cast<uint8_t>(rnd());
    h.type = type;
    h.role = static_cast<Role>(rnd(3));
    h.device = static_cast<uint16_t>(rnd());
    h.seq = static_cast<uint16_t>(rnd());
    h.hops = static_cast<uint8_t>(rnd(16));
    h.flags = static_cast<uint8_t>(rnd(8) << 4);
    return h;
}

// Все разборщики пакетов на одних байтах. Ни один не должен читать за
// краем; если разобрал - собранный обратно пакет даёт те же байты.
void decodeAll(const uint8_t* raw, size_t len) {
    const uint8_t* p = guard().put(raw, len);
    uint8_t out[kMaxPacket];

    Header h;
    if (decodeHeader(p, len, h)) {
        TEST_ASSERT_TRUE(len >= kHeaderSize);
        TEST_ASSERT_EQUAL(kHeaderSize, encodeHeader(h, out, sizeof out));
        TEST_ASSERT_EQUAL_UINT8_ARRAY(raw, out, kHeaderSize);
    }
    Beacon b;
    if (decodeBeacon(p, len, b)) {
        // Маяк разбирается мягко: роль во втором байте и длину проверяет
        // тот, кто его передаёт дальше (forwarder: ровно 7 байт).
        TEST_ASSERT_EQUAL(kBeaconSize, encodeBeacon(b, out, sizeof out));
        TEST_ASSERT_EQUAL_HEX8(raw[0], out[0]);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(raw + 2, out + 2, kBeaconSize - 2);
    }
    DataSummary ds;
    uint32_t values = 0;
    if (decodeData(p, len, widthOf, ds, countValue, &values)) {
        TEST_ASSERT_TRUE(ds.header.type == PacketType::Data);
        TEST_ASSERT_EQUAL(static_cast<uint32_t>(ds.samples) * ds.sensors, values);
    }
    Ack a;
    uint32_t cmds = 0;
    if (decodeAck(p, len, h, a, countCommand, &cmds)) {
        TEST_ASSERT_EQUAL(a.commands, cmds);
    }
    Command c;
    if (decodeCommand(p, len, h, c)) {
        TEST_ASSERT_TRUE(c.valueLen == 0 || (c.value >= p && c.value + c.valueLen <= p + len));
        // Код 0-127, записанный двумя байтами (0x80 0x05), тоже читается -
        // собирается обратно одним байтом. Поэтому сравниваем поля.
        const size_t n = encodeCommand(h, c, out, sizeof out);
        Header h2;
        Command c2;
        TEST_ASSERT_TRUE(n == len || n + 1 == len);
        TEST_ASSERT_TRUE(decodeCommand(out, n, h2, c2));
        TEST_ASSERT_TRUE(c2.target == c.target && c2.id == c.id && c2.ttlMin == c.ttlMin &&
                         c2.code == c.code && c2.valueLen == c.valueLen);
        TEST_ASSERT_TRUE(c.valueLen == 0 || memcmp(c.value, c2.value, c.valueLen) == 0);
    }
    CommandResult r;
    if (decodeCommandResult(p, len, h, r)) {
        TEST_ASSERT_TRUE(r.dataLen == 0 || (r.data >= p && r.data + r.dataLen <= p + len));
        TEST_ASSERT_EQUAL(len, encodeCommandResult(h, r, out, sizeof out));
        TEST_ASSERT_EQUAL_UINT8_ARRAY(raw, out, len);
    }
    if (decodeTimeRequest(p, len, h)) TEST_ASSERT_EQUAL(kHeaderSize, len);
    UserData u;
    if (decodeUserData(p, len, h, u)) {
        TEST_ASSERT_EQUAL(len, encodeUserData(h, u, out, sizeof out));
        TEST_ASSERT_EQUAL_UINT8_ARRAY(raw, out, len);
    }
    // Тела команд и коды - тоже отдельно (так их читает подтверждение).
    if (decodeCommandBody(p, len, c) > 0)
        TEST_ASSERT_TRUE(c.valueLen == 0 || (c.value >= p && c.value + c.valueLen <= p + len));
    uint16_t code;
    TEST_ASSERT_TRUE(readCode(p, len, code) <= 2);
    StateReport s;
    if (decodeStateReport(p, len, s)) TEST_ASSERT_TRUE(s.role == Role::Leaf || s.role == Role::Node || s.role == Role::Gateway);
    uint32_t v;
    readUintLE(p, len, v);
}

// Пакет, у которого заголовок верный, а остальное - мусор: так мусор
// проходит дальше первой проверки.
size_t randomTail(uint8_t* buf) {
    const PacketType t = static_cast<PacketType>(rnd(7));
    const Header h = randomHeader(t);
    encodeHeader(h, buf, kMaxPacket);
    const size_t len = kHeaderSize + rnd(kMaxPacket - kHeaderSize + 1);
    fill(buf + kHeaderSize, len - kHeaderSize);
    return len;
}

// Случайный правильный пакет любого вида.
size_t randomValid(uint8_t* buf) {
    static uint8_t value[kMaxPacket];
    fill(value, sizeof value);
    switch (rnd(6)) {
        case 0: {
            Beacon b;
            b.net = static_cast<uint8_t>(rnd());
            b.hops = static_cast<uint8_t>(rnd(16));
            b.unixTime = rnd();
            return encodeBeacon(b, buf, kMaxPacket);
        }
        case 1: {
            DataPacketWriter w;
            const uint8_t samples = static_cast<uint8_t>(1 + rnd(20));
            if (!w.begin(randomHeader(PacketType::Data), static_cast<uint8_t>(rnd()), rnd(),
                         static_cast<uint16_t>(10 * (1 + rnd(255))), samples))
                return 0;
            int32_t vals[20];
            bool present[20];
            for (int k = 0; k < 4; ++k) {
                const uint16_t code = static_cast<uint16_t>(rnd(64));
                for (int i = 0; i < 20; ++i) {
                    vals[i] = static_cast<int32_t>(rnd());
                    present[i] = rnd(4) != 0;
                }
                w.addSensor(code, widthOf(code), vals, present);
            }
            memcpy(buf, w.data(), w.size());
            return w.size();
        }
        case 2: {
            Command c;
            c.target = static_cast<uint16_t>(rnd());
            c.id = static_cast<uint16_t>(rnd());
            c.ttlMin = static_cast<uint8_t>(rnd());
            c.code = static_cast<uint16_t>(rnd(kMaxCode + 1));
            c.value = value;
            c.valueLen = rnd(240);
            return encodeCommand(randomHeader(PacketType::Command), c, buf, kMaxPacket);
        }
        case 3: {
            AckWriter w;
            Ack a;
            a.ackSeq = static_cast<uint16_t>(rnd());
            a.unixTime = rnd();
            a.flags = static_cast<uint8_t>(rnd(ackflags::All + 1));
            if (!w.begin(randomHeader(PacketType::Ack), a)) return 0;
            const uint32_t n = rnd(5);
            for (uint32_t k = 0; k < n; ++k) {
                Command c;
                c.target = static_cast<uint16_t>(rnd());
                c.id = static_cast<uint16_t>(rnd());
                c.code = static_cast<uint16_t>(rnd(200));
                c.value = value;
                c.valueLen = rnd(40);
                w.addCommand(c);
            }
            memcpy(buf, w.data(), w.size());
            return w.size();
        }
        case 4: {
            CommandResult r;
            r.commandId = static_cast<uint16_t>(rnd());
            r.status = static_cast<CommandStatus>(rnd(4));
            r.data = value;
            r.dataLen = rnd(200);
            return encodeCommandResult(randomHeader(PacketType::CommandResult), r, buf, kMaxPacket);
        }
        default: {
            UserData u;
            u.target = static_cast<uint16_t>(rnd());
            u.channel = static_cast<uint8_t>(rnd());
            u.data = value;
            u.dataLen = rnd(kMaxUserData + 1);
            return encodeUserData(randomHeader(PacketType::UserData), u, buf, kMaxPacket);
        }
    }
}

constexpr uint32_t kRuns = 100000;

}  // namespace

// Случайные буферы длиной 0-255 во все разборщики.
void test_random_bytes() {
    uint8_t buf[kMaxPacket];
    for (uint32_t i = 0; i < kRuns; ++i) {
        const size_t len = rnd(kMaxPacket + 1);
        fill(buf, len);
        decodeAll(buf, len);
    }
}

// Верный заголовок и мусор после него.
void test_valid_header_random_tail() {
    uint8_t buf[kMaxPacket];
    for (uint32_t i = 0; i < kRuns; ++i) decodeAll(buf, randomTail(buf));
}

// Случайные правильные пакеты: разбираются своим разборщиком, обрезанный
// на любой длине пакет - никогда не разбирается как целый, один
// перевёрнутый бит - не роняет разбор.
void test_valid_packets_cut_and_flipped() {
    uint8_t buf[kMaxPacket];
    uint32_t built = 0;
    for (uint32_t i = 0; i < kRuns; ++i) {
        const size_t len = randomValid(buf);
        if (len == 0) continue;
        ++built;
        const uint8_t* p = guard().put(buf, len);
        Header h;
        bool ok;
        if (len == kBeaconSize && (buf[1] & 0x0F) == 0) {
            Beacon b;
            ok = decodeBeacon(p, len, b);
        } else {
            TEST_ASSERT_TRUE(decodeHeader(p, len, h));
            switch (h.type) {
                case PacketType::Data: {
                    DataSummary ds;
                    uint32_t n = 0;
                    ok = decodeData(p, len, widthOf, ds, countValue, &n);
                    break;
                }
                case PacketType::Command: {
                    Command c;
                    ok = decodeCommand(p, len, h, c);
                    break;
                }
                case PacketType::Ack: {
                    Ack a;
                    uint32_t n = 0;
                    ok = decodeAck(p, len, h, a, countCommand, &n);
                    break;
                }
                case PacketType::CommandResult: {
                    CommandResult r;
                    ok = decodeCommandResult(p, len, h, r);
                    break;
                }
                default: {
                    UserData u;
                    ok = decodeUserData(p, len, h, u);
                }
            }
        }
        TEST_ASSERT_TRUE(ok);
        if (!ok) printf("    зерно %u, пакет %u: свой пакет не разобрался\n", g_seed, i);

        // Обрезанный пакет: свой разборщик не должен принять его целым.
        const size_t cut = rnd(static_cast<uint32_t>(len));
        decodeAll(buf, cut);
        // Один перевёрнутый бит.
        buf[rnd(static_cast<uint32_t>(len))] ^= static_cast<uint8_t>(1u << rnd(8));
        decodeAll(buf, len);
    }
    TEST_ASSERT_TRUE(built > kRuns / 2);
}

// Обрезанный пакет не разбирается как целый его же разборщиком
// (кроме конца, где отрезать нечего: например, данные без значения).
void test_truncated_never_whole() {
    uint8_t buf[kMaxPacket];
    for (uint32_t i = 0; i < kRuns / 10; ++i) {
        const size_t len = randomValid(buf);
        if (len <= kHeaderSize) continue;
        Header h;
        if (!decodeHeader(buf, len, h) || h.type == PacketType::UserData) continue;
        for (size_t cut = kHeaderSize; cut < len; ++cut) {
            const uint8_t* p = guard().put(buf, cut);
            bool ok = false;
            switch (h.type) {
                case PacketType::Data: {
                    DataSummary ds;
                    uint32_t n = 0;
                    ok = decodeData(p, cut, widthOf, ds, countValue, &n);
                    break;
                }
                case PacketType::Command: {
                    Command c;
                    ok = decodeCommand(p, cut, h, c);
                    break;
                }
                case PacketType::Ack: {
                    Ack a;
                    uint32_t n = 0;
                    ok = decodeAck(p, cut, h, a, countCommand, &n);
                    break;
                }
                case PacketType::CommandResult: {
                    CommandResult r;
                    ok = decodeCommandResult(p, cut, h, r);
                    break;
                }
                default:
                    break;
            }
            // Подтверждение без последней команды тоже целое - если
            // обрезали ровно по границе команды.
            if (ok && h.type != PacketType::Ack) {
                printf("    зерно %u: вид %d, обрезан до %u из %u - разобран как целый\n", g_seed,
                       static_cast<int>(h.type), static_cast<unsigned>(cut), static_cast<unsigned>(len));
                TEST_ASSERT_FALSE(ok);
            }
        }
    }
}

// base64: случайный текст - не пишет за cap; случайные байты - туда и обратно.
void test_base64_random() {
    static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=\n !\"";
    char text[400];
    uint8_t out[kMaxPacket + 8];
    uint8_t raw[kMaxPacket];
    for (uint32_t i = 0; i < kRuns; ++i) {
        const size_t len = rnd(sizeof text);
        for (size_t k = 0; k < len; ++k)
            text[k] = rnd(4) == 0 ? static_cast<char>(rnd(256)) : kAlphabet[rnd(sizeof kAlphabet - 1)];
        const char* p = guard().putText(text, len);
        const size_t cap = rnd(kMaxPacket + 1);
        memset(out, 0xA5, sizeof out);
        const int n = base64::decode(p, len, out, cap);
        TEST_ASSERT_TRUE(n <= static_cast<int>(cap));
        for (size_t k = cap; k < sizeof out; ++k) TEST_ASSERT_EQUAL_HEX8(0xA5, out[k]);

        const size_t rl = rnd(kMaxPacket + 1);
        fill(raw, rl);
        const size_t el = base64::encode(raw, rl, text, sizeof text);
        TEST_ASSERT_TRUE(el > 0 || rl == 0);
        TEST_ASSERT_EQUAL(rl, base64::decode(text, el, out, sizeof out));
        TEST_ASSERT_EQUAL_UINT8_ARRAY(raw, out, rl);
    }
}

// Ответ сервера GET /downlink: испорченный правильный ответ (замена,
// вставка, удаление байт, обрезка) и просто мусор. Разбор не падает,
// пакетов не больше kMax, каждый «годный» пакет - с верным заголовком.
void test_downlink_parser_random() {
    static DownlinkParser parser;
    static Downlink dl;
    static char good[Config::downlinkJsonPool / 2];
    static char text[Config::downlinkJsonPool / 2];
    uint8_t pkt[kMaxPacket];
    char b64[400];
    for (uint32_t i = 0; i < kRuns / 5; ++i) {
        // Правильный ответ с 0-3 пакетами.
        size_t pos = static_cast<size_t>(snprintf(good, sizeof good, "{\"packets\":["));
        const uint32_t n = rnd(4);
        for (uint32_t k = 0; k < n; ++k) {
            const size_t len = rnd(3) == 0 ? randomTail(pkt) : randomValid(pkt);
            base64::encode(pkt, len, b64, sizeof b64);
            pos += static_cast<size_t>(snprintf(good + pos, sizeof good - pos, "%s{\"id\":%u,\"data\":\"%s\"}",
                                                k ? "," : "", rnd(100000), b64));
        }
        pos += static_cast<size_t>(snprintf(good + pos, sizeof good - pos, "]}"));
        size_t len = pos;
        memcpy(text, good, len);
        // Порча.
        const uint32_t edits = rnd(6);
        for (uint32_t e = 0; e < edits && len > 0; ++e) {
            const size_t at = rnd(static_cast<uint32_t>(len));
            switch (rnd(4)) {
                case 0: text[at] = static_cast<char>(rnd(256)); break;
                case 1:
                    if (len + 1 < sizeof text) {
                        memmove(text + at + 1, text + at, len - at);
                        text[at] = "{}[]\",:0a\\"[rnd(10)];
                        ++len;
                    }
                    break;
                case 2:
                    memmove(text + at, text + at + 1, len - at - 1);
                    --len;
                    break;
                default: len = at; break;
            }
        }
        if (rnd(10) == 0) {  // просто мусор
            len = rnd(sizeof text);
            for (size_t k = 0; k < len; ++k) text[k] = static_cast<char>(rnd(256));
        }
        const char* p = guard().putText(text, len);
        if (parser.parse(p, len, dl)) {
            TEST_ASSERT_TRUE(dl.count <= Downlink::kMax);
            for (size_t k = 0; k < dl.count && k < Downlink::kMax; ++k) {
                Header h;
                Beacon bc;
                if (dl.packets[k].valid)
                    TEST_ASSERT_TRUE(decodeHeader(dl.packets[k].data, dl.packets[k].len, h) ||
                                     decodeBeacon(dl.packets[k].data, dl.packets[k].len, bc));
            }
        }
        if (edits == 0 && len == pos) {
            TEST_ASSERT_TRUE(parser.parse(good, pos, dl));  // неиспорченный - всегда разбирается
            TEST_ASSERT_EQUAL(n, dl.count + dl.skipped);
        }
    }
}

namespace {

// CRC-16/CCITT-FALSE - как в leaf_state.cpp: проверка подделывает верную
// сумму, чтобы мусор дошёл до проверки полей (LeafState::valid).
uint16_t crc16(const uint8_t* p, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint16_t>(p[i]) << 8;
        for (int b = 0; b < 8; ++b)
            crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
    }
    return crc;
}

constexpr uint16_t kCodes[] = {1, 2};
constexpr uint8_t kWidths[] = {2, 2};

// Лист с данной памятью во сне просыпается, мерит и отправляет: не падает,
// не зависает, пакеты в эфире разбираются.
void runLeafFrom(FakeStorage& storage, uint32_t& restored) {
    FakeTime t;
    t.ms = rnd();
    FakeMedium medium{t};
    FakeClock clock{t, rnd()};
    FakeRadio radio{medium, 0};
    FakeRadio ear{medium, 1};
    medium.link(0, 1, -60);
    Config cfg;
    cfg.deviceId = 50;
    Leaf leaf(cfg, clock, radio, storage);
    if (leaf.begin(rnd(), rnd(2) != 0, static_cast<ResetReason>(rnd(3))) == LeafState::LoadResult::Restored)
        ++restored;
    leaf.setSensors(kCodes, kWidths, 2);
    const int32_t v[2] = {static_cast<int32_t>(rnd()), static_cast<int32_t>(rnd())};
    leaf.addMeasurement(v, static_cast<uint16_t>(rnd()));
    // Периоды - из настройки или в пределах команды (испорченная память
    // с верной суммой не даёт период 0 или 49 суток).
    const uint32_t mp = leaf.state().measurePeriodMs(), sp = leaf.state().sendPeriodMs();
    TEST_ASSERT_TRUE(mp == cfg.measurePeriodMs || (mp >= kMinPeriodSec * 1000 && mp <= kMaxPeriodSec * 1000));
    TEST_ASSERT_TRUE(sp == cfg.sendPeriodMs || (sp >= kMinPeriodSec * 1000 && sp <= kMaxPeriodSec * 1000));
    if (leaf.startSession()) {
        uint32_t k = 0;
        for (; k < 60000 && leaf.running(); ++k) {
            ++t.ms;
            medium.tick();
            leaf.loop();
        }
        TEST_ASSERT_FALSE(leaf.running());  // сеанс кончается сам
    }
    uint8_t buf[kMaxPacket];
    size_t len = sizeof buf;
    int16_t rssi;
    float snr;
    while (ear.receive(buf, len, rssi, snr)) {
        Header h;
        TEST_ASSERT_TRUE(decodeHeader(buf, len, h));
        len = sizeof buf;
    }
}

}  // namespace

// Память во сне: случайные байты (сумма не сходится), случайные байты с
// подделанной верной суммой (проверка полей), сохранённое состояние с
// одним перевёрнутым битом. Лист после этого работает как после первого
// включения или с уцелевшим состоянием.
void test_leaf_state_garbage() {
    constexpr size_t kSize = LeafState::kStoredSize;
    // Сумма - последнее поле, за ней 2 байта выравнивания (замеры по 4 байта).
    constexpr size_t kCrcAt = kSize - 4;
    constexpr uint32_t kTries = 3000;
    uint32_t restored = 0, forged = 0;
    for (uint32_t i = 0; i < kTries; ++i) {
        FakeStorage storage;
        const int kind = static_cast<int>(i % 4);
        if (kind == 0) {
            fill(storage.raw(), kSize);
            storage.save(storage.raw(), kSize);
        } else if (kind == 1) {
            // Целое состояние, в нём 1-8 случайных байт (кроме версии), сумма
            // подделана: мусор доходит до проверки полей.
            LeafState s;
            FakeTime t;
            FakeClock c{t, rnd()};
            Config cfg;
            s.reset(c, cfg);
            s.save(storage);
            uint8_t* raw = storage.raw();
            const uint32_t n = 1 + rnd(8);
            for (uint32_t k = 0; k < n; ++k) raw[2 + rnd(kCrcAt - 2)] = static_cast<uint8_t>(rnd());
            if (rnd(2)) {
                // Прицельно: периоды замера и отправки (байты 4-11, порядок
                // полей LeafState::Data) - 0, 1 мс, самое большое или случайное.
                static const uint32_t kOdd[] = {0, 1, 0xFFFFFFFFu, 9999};
                for (size_t at = 4; at <= 8; at += 4) {
                    const uint32_t v = rnd(2) ? kOdd[rnd(4)] : rnd();
                    memcpy(raw + at, &v, 4);
                }
            }
            const uint16_t crc = crc16(raw, kCrcAt);
            raw[kCrcAt] = static_cast<uint8_t>(crc);
            raw[kCrcAt + 1] = static_cast<uint8_t>(crc >> 8);
            ++forged;
        } else {
            LeafState s;
            FakeTime t;
            FakeClock c{t, rnd()};
            Config cfg;
            s.reset(c, cfg);
            s.save(storage);
            storage.raw()[rnd(kSize)] ^= static_cast<uint8_t>(1u << rnd(8));
        }
        runLeafFrom(storage, restored);
    }
    TEST_ASSERT_TRUE(forged > 0);
    printf("    памяти во сне: %u случаев, принято как целое: %u\n", kTries, restored);
}

namespace {

// Сосед-узел принимает из эфира что угодно.
struct NodeBench {
    FakeTime t;
    FakeMedium medium{t};
    FakeClock clock{t, 7};
    FakeRadio radio{medium, 0};
    FakeRadio other{medium, 1};
    Config cfg;
    Node* node;
    uint32_t events = 0;
    NodeBench() {
        medium.link(0, 1, -60);
        cfg.deviceId = 2;
        node = new Node(cfg, clock, radio);
        node->begin();
        node->setRole(rnd(2) ? Role::Gateway : Role::Node);
        node->setUnixTime(1800000000UL);
        node->onPacket([](const ReceivedPacket& p, void* c) {
            ++static_cast<NodeBench*>(c)->events;
            TEST_ASSERT_TRUE(p.len <= kMaxPacket);
        }, this);
    }
    ~NodeBench() { delete node; }
};

}  // namespace

// Узел (и шлюз) получает из эфира мусор, мусор с верным заголовком и
// испорченные правильные пакеты: не падает, всё, что он передаёт сам,
// - с верным заголовком.
void test_node_receives_garbage() {
    NodeBench b;
    uint8_t buf[kMaxPacket];
    for (uint32_t i = 0; i < kRuns / 5; ++i) {
        size_t len;
        switch (rnd(3)) {
            case 0: len = rnd(kMaxPacket + 1); fill(buf, len); break;
            case 1: len = randomTail(buf); break;
            default:
                len = randomValid(buf);
                if (len > 0 && rnd(2)) buf[rnd(static_cast<uint32_t>(len))] ^= static_cast<uint8_t>(1u << rnd(8));
                if (len > kHeaderSize) buf[0] = static_cast<uint8_t>(b.cfg.netId);  // своя сеть
        }
        b.radio.deliver(buf, len, -60);
        for (int k = 0; k < 5; ++k) {
            ++b.t.ms;
            b.medium.tick();
            b.node->loop();
        }
        size_t got = sizeof buf;
        int16_t rssi;
        float snr;
        while (b.other.receive(buf, got, rssi, snr)) {
            Header h;
            Beacon bc;
            TEST_ASSERT_TRUE(decodeHeader(buf, got, h) || decodeBeacon(buf, got, bc));
            got = sizeof buf;
        }
    }
    b.t.ms += 600000;  // дослушать хвост: очереди не зависли
    for (int k = 0; k < 20000; ++k) {
        ++b.t.ms;
        b.medium.tick();
        b.node->loop();
    }
    TEST_ASSERT_TRUE(b.events > 0);
}

// Лист во время сеанса получает мусор и испорченные подтверждения: сеанс
// кончается сам, команды из испорченных подтверждений не выполняются
// больше одного раза на номер.
void test_leaf_receives_garbage() {
    uint8_t buf[kMaxPacket];
    for (uint32_t i = 0; i < 2000; ++i) {
        FakeTime t;
        FakeMedium medium{t};
        FakeClock clock{t, rnd()};
        FakeRadio radio{medium, 0};
        FakeStorage storage;
        Config cfg;
        cfg.deviceId = 50;
        Leaf leaf(cfg, clock, radio, storage);
        struct Seen { uint16_t ids[64]; int n; bool twice; } seen = {{}, 0, false};
        leaf.onCommand([](const Command& c, CommandReply&, void* ctx) {
            Seen& s = *static_cast<Seen*>(ctx);
            for (int k = 0; k < s.n; ++k) if (s.ids[k] == c.id) s.twice = true;
            if (s.n < 64) s.ids[s.n++] = c.id;
            return true;
        }, &seen);
        leaf.begin(1000, false, ResetReason::PowerOn);
        leaf.setSensors(kCodes, kWidths, 2);
        const int32_t v[2] = {1, 2};
        leaf.addMeasurement(v);
        if (!leaf.startSession()) continue;
        for (uint32_t k = 0; k < 60000 && leaf.running(); ++k) {
            ++t.ms;
            if (rnd(50) == 0) {
                size_t len;
                if (rnd(2)) {
                    // Подтверждение листу: верный заголовок, мусор или команды внутри.
                    len = randomValid(buf);
                    Header h = randomHeader(PacketType::Ack);
                    h.net = cfg.netId;
                    encodeHeader(h, buf, kMaxPacket);
                    buf[1] = static_cast<uint8_t>((buf[1] & 0xF0) | static_cast<uint8_t>(PacketType::Ack));
                    if (rnd(2)) {
                        buf[kHeaderSize] = static_cast<uint8_t>(rnd());
                        buf[kHeaderSize + 1] = static_cast<uint8_t>(rnd());
                    }
                    if (len < kHeaderSize) len = kHeaderSize;
                } else {
                    len = rnd(kMaxPacket + 1);
                    fill(buf, len);
                }
                radio.deliver(buf, len, -60);
            }
            medium.tick();
            leaf.loop();
        }
        TEST_ASSERT_FALSE(leaf.running());
        TEST_ASSERT_FALSE(seen.twice);
    }
}

int main(int argc, char** argv) {
    uint32_t seeds[3] = {1, 20261221, 0xC0FFEEu};
    int nseeds = 3;
    if (argc > 1) {
        seeds[0] = static_cast<uint32_t>(strtoul(argv[1], nullptr, 0));
        nseeds = 1;
    }
    UNITY_BEGIN();
    for (int s = 0; s < nseeds; ++s) {
        g_seed = seeds[s] == 0 ? 1 : seeds[s];
        g_rng = g_seed;
        printf("Зерно %u\n", g_seed);
        RUN_TEST(test_random_bytes);
        RUN_TEST(test_valid_header_random_tail);
        RUN_TEST(test_valid_packets_cut_and_flipped);
        RUN_TEST(test_truncated_never_whole);
        RUN_TEST(test_base64_random);
        RUN_TEST(test_downlink_parser_random);
        RUN_TEST(test_leaf_state_garbage);
        RUN_TEST(test_node_receives_garbage);
        RUN_TEST(test_leaf_receives_garbage);
    }
    return UNITY_END();
}
