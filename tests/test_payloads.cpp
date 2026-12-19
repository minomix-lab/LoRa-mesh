// Проверки остальных видов пакетов (payloads.h). Запуск: tests/run_tests.bat
#include <string.h>
#include "check.h"

#include "payloads.h"

using namespace loramesh;

static Header hdr(PacketType t = PacketType::Data) {
    Header h;
    h.net = 7;
    h.type = t;
    h.role = Role::Node;
    h.device = 0x0102;
    h.seq = 300;
    h.hops = 0;
    return h;
}

static const uint8_t kValue[2] = {0x2C, 0x01};  // 300 секунд

static Command sampleCommand(uint16_t code = CommandCode::SetSendPeriod) {
    Command c;
    c.target = 0x0A0B;
    c.id = 0x1234;
    c.ttlMin = 60;
    c.code = code;
    c.value = kValue;
    c.valueLen = sizeof kValue;
    return c;
}

// Команда собирается в ожидаемые байты и разбирается обратно.
void test_command_roundtrip() {
    uint8_t buf[64];
    const size_t n = encodeCommand(hdr(), sampleCommand(), buf, sizeof buf);
    TEST_ASSERT_EQUAL(7 + 9, n);
    const uint8_t body[9] = {0x0B, 0x0A, 0x34, 0x12, 60, 2, 2, 0x2C, 0x01};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(body, buf + 7, 9);
    TEST_ASSERT_EQUAL(static_cast<int>(PacketType::Command), buf[1] & 0x0F);

    Header h;
    Command c;
    TEST_ASSERT_TRUE(decodeCommand(buf, n, h, c));
    TEST_ASSERT_EQUAL_HEX16(0x0102, h.device);
    TEST_ASSERT_EQUAL_HEX16(0x0A0B, c.target);
    TEST_ASSERT_EQUAL_HEX16(0x1234, c.id);
    TEST_ASSERT_EQUAL(60, c.ttlMin);
    TEST_ASSERT_EQUAL(CommandCode::SetSendPeriod, c.code);
    TEST_ASSERT_EQUAL(2, c.valueLen);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(kValue, c.value, 2);
}

// Команда с длинным кодом (2 байта), без значения, всем.
void test_command_long_code_no_value() {
    Command c;
    c.target = kBroadcast;
    c.id = 1;
    c.code = 1000;
    uint8_t buf[32];
    const size_t n = encodeCommand(hdr(), c, buf, sizeof buf);
    TEST_ASSERT_EQUAL(7 + 8, n);
    Header h;
    Command back;
    TEST_ASSERT_TRUE(decodeCommand(buf, n, h, back));
    TEST_ASSERT_EQUAL(kBroadcast, back.target);
    TEST_ASSERT_EQUAL(1000, back.code);
    TEST_ASSERT_EQUAL(0, back.valueLen);
    TEST_ASSERT_TRUE(back.value == nullptr);
}

// Оборванная на любом байте и с лишним байтом команда не разбирается.
void test_command_rejects_damage() {
    uint8_t buf[64];
    const size_t n = encodeCommand(hdr(), sampleCommand(1000), buf, sizeof buf);
    Header h;
    Command c;
    for (size_t len = 0; len < n; ++len) TEST_ASSERT_FALSE(decodeCommand(buf, len, h, c));
    buf[n] = 0;
    TEST_ASSERT_FALSE(decodeCommand(buf, n + 1, h, c));
    // Пакет другого вида не принимается за команду.
    const size_t t = encodeTimeRequest(hdr(), buf, sizeof buf);
    TEST_ASSERT_FALSE(decodeCommand(buf, t, h, c));
}

// Значение длиннее 255 байт или неверный код - команда не собирается (О-04, Н-16).
void test_command_rejects_bad_input() {
    static uint8_t big[300] = {};
    uint8_t buf[kMaxPacket];
    Command c = sampleCommand();
    c.value = big;
    c.valueLen = 256;
    TEST_ASSERT_EQUAL(0, encodeCommand(hdr(), c, buf, sizeof buf));
    c.valueLen = 255;  // в одну байтовую длину влезает, но в пакет 255 - нет
    TEST_ASSERT_EQUAL(0, encodeCommand(hdr(), c, buf, sizeof buf));
    c.valueLen = kMaxPacket - 7 - 7;  // заголовок 7 + поля команды 7: ровно 255 байт
    TEST_ASSERT_EQUAL(kMaxPacket, encodeCommand(hdr(), c, buf, sizeof buf));
    c = sampleCommand(kMaxCode + 1);
    TEST_ASSERT_EQUAL(0, encodeCommand(hdr(), c, buf, sizeof buf));
    c = sampleCommand();
    c.value = nullptr;  // длина есть, а значения нет
    TEST_ASSERT_EQUAL(0, encodeCommand(hdr(), c, buf, sizeof buf));
    TEST_ASSERT_EQUAL(0, encodeCommand(hdr(), sampleCommand(), buf, 10));  // мало места
}

struct Collected {
    int count = 0;
    uint16_t ids[8] = {};
    uint16_t codes[8] = {};
};

static void collect(const Command& c, void* ctx) {
    Collected* col = static_cast<Collected*>(ctx);
    if (col->count < 8) {
        col->ids[col->count] = c.id;
        col->codes[col->count] = c.code;
    }
    col->count++;
}

static size_t makeAck(uint8_t* out, int commands) {
    Ack a;
    a.ackSeq = 0xBEEF;
    a.unixTime = 1798761600u;  // 01.01.2027
    a.flags = ackflags::PathToGateway | ackflags::TimeExact;
    AckWriter w;
    if (!w.begin(hdr(), a)) return 0;
    const uint16_t codes[3] = {CommandCode::SetSamplePeriod, CommandCode::ReportState, 1000};
    for (int i = 0; i < commands; ++i) {
        Command c = sampleCommand(codes[i]);
        c.id = static_cast<uint16_t>(100 + i);
        if (!w.addCommand(c)) return 0;
    }
    memcpy(out, w.data(), w.size());
    return w.size();
}

// Подтверждение без команд: 14 байт, поля на месте.
void test_ack_without_commands() {
    uint8_t buf[kMaxPacket];
    const size_t n = makeAck(buf, 0);
    TEST_ASSERT_EQUAL(14, n);
    const uint8_t fixed[7] = {0xEF, 0xBE, 0x80, 0xEC, 0x36, 0x6B, 0x05};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(fixed, buf + 7, 7);
    Header h;
    Ack a;
    Collected col;
    TEST_ASSERT_TRUE(decodeAck(buf, n, h, a, collect, &col));
    TEST_ASSERT_EQUAL(static_cast<int>(PacketType::Ack), static_cast<int>(h.type));
    TEST_ASSERT_EQUAL_HEX16(0xBEEF, a.ackSeq);
    TEST_ASSERT_EQUAL_UINT32(1798761600u, a.unixTime);
    TEST_ASSERT_EQUAL_HEX8(ackflags::PathToGateway | ackflags::TimeExact, a.flags);
    TEST_ASSERT_EQUAL(0, a.commands);
    TEST_ASSERT_EQUAL(0, col.count);
}

// Подтверждение с 1 и 3 командами: все команды доходят по порядку.
void test_ack_with_commands() {
    uint8_t buf[kMaxPacket];
    Header h;
    Ack a;

    size_t n = makeAck(buf, 1);
    TEST_ASSERT_EQUAL(14 + 9, n);
    Collected one;
    TEST_ASSERT_TRUE(decodeAck(buf, n, h, a, collect, &one));
    TEST_ASSERT_EQUAL(1, a.commands);
    TEST_ASSERT_EQUAL(1, one.count);
    TEST_ASSERT_EQUAL(100, one.ids[0]);

    n = makeAck(buf, 3);
    TEST_ASSERT_EQUAL(14 + 9 + 9 + 10, n);
    Collected three;
    TEST_ASSERT_TRUE(decodeAck(buf, n, h, a, collect, &three));
    TEST_ASSERT_EQUAL(3, a.commands);
    TEST_ASSERT_EQUAL(3, three.count);
    TEST_ASSERT_EQUAL(102, three.ids[2]);
    TEST_ASSERT_EQUAL(1000, three.codes[2]);
    TEST_ASSERT_TRUE(decodeAck(buf, n, h, a, nullptr, nullptr));  // без обработчика тоже можно
}

// Повреждённое подтверждение отбрасывается целиком: ни одна команда не выполняется.
void test_ack_rejects_damage() {
    uint8_t buf[kMaxPacket];
    const size_t n = makeAck(buf, 3);
    Header h;
    Ack a;
    for (size_t len = 0; len < n; ++len) {
        if (len == 14 || len == 23 || len == 32) continue;  // граница команды: пакет короче, но целый
        Collected col;
        TEST_ASSERT_FALSE(decodeAck(buf, len, h, a, collect, &col));
        TEST_ASSERT_EQUAL(0, col.count);
    }
    buf[n] = 0;
    TEST_ASSERT_FALSE(decodeAck(buf, n + 1, h, a, nullptr, nullptr));  // лишний байт
    makeAck(buf, 0);
    buf[13] = 0x08;  // неизвестная отметка
    TEST_ASSERT_FALSE(decodeAck(buf, 14, h, a, nullptr, nullptr));
}

// В подтверждение не влезает больше 255 байт: лишняя команда не портит пакет.
void test_ack_limit_255() {
    static uint8_t big[200] = {};
    Ack a;
    AckWriter w;
    TEST_ASSERT_TRUE(w.begin(hdr(), a));
    Command c = sampleCommand();
    c.value = big;
    c.valueLen = 200;
    TEST_ASSERT_TRUE(w.addCommand(c));
    const size_t before = w.size();
    TEST_ASSERT_FALSE(w.addCommand(c));
    TEST_ASSERT_EQUAL(before, w.size());
    a.flags = 0x80;
    TEST_ASSERT_FALSE(w.begin(hdr(), a));  // неизвестная отметка
}

// Результат команды: с данными и без.
void test_command_result() {
    const uint8_t state[5] = {200, 1, 2, 3, 4};
    CommandResult r;
    r.commandId = 0x1234;
    r.status = CommandStatus::Done;
    r.data = state;
    r.dataLen = sizeof state;
    uint8_t buf[kMaxPacket];
    const size_t n = encodeCommandResult(hdr(), r, buf, sizeof buf);
    TEST_ASSERT_EQUAL(7 + 4 + 5, n);
    const uint8_t fixed[4] = {0x34, 0x12, 0, 5};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(fixed, buf + 7, 4);
    Header h;
    CommandResult back;
    TEST_ASSERT_TRUE(decodeCommandResult(buf, n, h, back));
    TEST_ASSERT_EQUAL_HEX16(0x1234, back.commandId);
    TEST_ASSERT_EQUAL(0, static_cast<int>(back.status));
    TEST_ASSERT_EQUAL(5, back.dataLen);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(state, back.data, 5);

    for (size_t len = 0; len < n; ++len) TEST_ASSERT_FALSE(decodeCommandResult(buf, len, h, back));
    buf[n] = 0;
    TEST_ASSERT_FALSE(decodeCommandResult(buf, n + 1, h, back));

    CommandResult refuse;
    refuse.commandId = 7;
    refuse.status = CommandStatus::BadValue;
    TEST_ASSERT_EQUAL(11, encodeCommandResult(hdr(), refuse, buf, sizeof buf));
    TEST_ASSERT_TRUE(decodeCommandResult(buf, 11, h, back));
    TEST_ASSERT_EQUAL(static_cast<int>(CommandStatus::BadValue), static_cast<int>(back.status));
    TEST_ASSERT_TRUE(back.data == nullptr);
    buf[9] = 4;  // несуществующий статус
    TEST_ASSERT_FALSE(decodeCommandResult(buf, 11, h, back));

    static uint8_t big[300] = {};
    r.data = big;
    r.dataLen = 256;
    TEST_ASSERT_EQUAL(0, encodeCommandResult(hdr(), r, buf, sizeof buf));
    r.dataLen = 245;  // 7 + 4 + 245 = 256 > 255
    TEST_ASSERT_EQUAL(0, encodeCommandResult(hdr(), r, buf, sizeof buf));
    r.dataLen = 244;
    TEST_ASSERT_EQUAL(kMaxPacket, encodeCommandResult(hdr(), r, buf, sizeof buf));
}

// Запрос времени - ровно заголовок.
void test_time_request() {
    uint8_t buf[16];
    const size_t n = encodeTimeRequest(hdr(PacketType::Data), buf, sizeof buf);
    TEST_ASSERT_EQUAL(7, n);
    TEST_ASSERT_EQUAL(static_cast<int>(PacketType::TimeRequest), buf[1] & 0x0F);
    Header h;
    TEST_ASSERT_TRUE(decodeTimeRequest(buf, 7, h));
    TEST_ASSERT_EQUAL(300, h.seq);
    TEST_ASSERT_FALSE(decodeTimeRequest(buf, 6, h));
    buf[7] = 0;
    TEST_ASSERT_FALSE(decodeTimeRequest(buf, 8, h));
    TEST_ASSERT_EQUAL(0, encodeTimeRequest(hdr(), buf, 6));
}

// Свои данные: текст для табло; длина данных - до конца пакета.
void test_user_data() {
    const char text[] = "Hello";
    UserData u;
    u.target = 0x0042;
    u.channel = 3;
    u.data = reinterpret_cast<const uint8_t*>(text);
    u.dataLen = 5;
    uint8_t buf[kMaxPacket + 8];
    const size_t n = encodeUserData(hdr(), u, buf, sizeof buf);
    TEST_ASSERT_EQUAL(7 + 3 + 5, n);
    Header h;
    UserData back;
    TEST_ASSERT_TRUE(decodeUserData(buf, n, h, back));
    TEST_ASSERT_EQUAL(0x0042, back.target);
    TEST_ASSERT_EQUAL(3, back.channel);
    TEST_ASSERT_EQUAL(5, back.dataLen);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(text, back.data, 5);
    // Обрыв внутри обязательных полей ловится; длину данных задаёт сам радиопакет.
    for (size_t len = 0; len < 10; ++len) TEST_ASSERT_FALSE(decodeUserData(buf, len, h, back));
    TEST_ASSERT_TRUE(decodeUserData(buf, 10, h, back));
    TEST_ASSERT_EQUAL(0, back.dataLen);

    static uint8_t big[300] = {};
    u.data = big;
    u.dataLen = kMaxUserData;
    TEST_ASSERT_EQUAL(kMaxPacket, encodeUserData(hdr(), u, buf, sizeof buf));
    u.dataLen = kMaxUserData + 1;
    TEST_ASSERT_EQUAL(0, encodeUserData(hdr(), u, buf, sizeof buf));
    u.dataLen = 256;
    TEST_ASSERT_EQUAL(0, encodeUserData(hdr(), u, buf, sizeof buf));
    TEST_ASSERT_FALSE(decodeUserData(buf, kMaxPacket + 1, h, back));  // длиннее, чем бывает в LoRa
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_command_roundtrip);
    RUN_TEST(test_command_long_code_no_value);
    RUN_TEST(test_command_rejects_damage);
    RUN_TEST(test_command_rejects_bad_input);
    RUN_TEST(test_ack_without_commands);
    RUN_TEST(test_ack_with_commands);
    RUN_TEST(test_ack_rejects_damage);
    RUN_TEST(test_ack_limit_255);
    RUN_TEST(test_command_result);
    RUN_TEST(test_time_request);
    RUN_TEST(test_user_data);
    return UNITY_END();
}
