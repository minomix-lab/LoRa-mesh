// Проверки формата пакета. Запуск на компьютере: tests/run_tests.bat
#include <string.h>
#include "check.h"

#include "config.h"
#include "packet.h"
#include "platform.h"

using namespace loramesh;


static Header sampleHeader() {
    Header h;
    h.net = 7;
    h.type = PacketType::Data;
    h.role = Role::Leaf;
    h.device = 0x1234;
    h.seq = 0xBEEF;
    h.hops = 5;
    h.flags = flags::NeedAck | flags::TimeExact;
    return h;
}

// Заголовок собирается в 7 байт и разбирается обратно без потерь.
void test_header_roundtrip() {
    uint8_t buf[16];
    TEST_ASSERT_EQUAL(7, encodeHeader(sampleHeader(), buf, sizeof buf));
    const uint8_t expected[7] = {7, 0x02, 0x34, 0x12, 0xEF, 0xBE, 0x35};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, buf, 7);

    Header back;
    TEST_ASSERT_TRUE(decodeHeader(buf, 7, back));
    TEST_ASSERT_EQUAL(7, back.net);
    TEST_ASSERT_EQUAL(static_cast<int>(PacketType::Data), static_cast<int>(back.type));
    TEST_ASSERT_EQUAL(static_cast<int>(Role::Leaf), static_cast<int>(back.role));
    TEST_ASSERT_EQUAL_HEX16(0x1234, back.device);
    TEST_ASSERT_EQUAL_HEX16(0xBEEF, back.seq);
    TEST_ASSERT_EQUAL(5, back.hops);
    TEST_ASSERT_EQUAL_HEX8(flags::NeedAck | flags::TimeExact, back.flags);
}

// Плохие заголовки не собираются и не разбираются.
void test_header_rejects_bad_input() {
    uint8_t buf[16];
    Header h = sampleHeader();
    TEST_ASSERT_EQUAL(0, encodeHeader(h, buf, 6));  // мало места
    h.hops = 16;
    TEST_ASSERT_EQUAL(0, encodeHeader(h, buf, sizeof buf));  // счётчик > 15
    h = sampleHeader();
    h.type = PacketType::Beacon;
    TEST_ASSERT_EQUAL(0, encodeHeader(h, buf, sizeof buf));  // маяк - отдельный вид

    Header out;
    TEST_ASSERT_FALSE(decodeHeader(buf, 6, out));  // оборванный пакет
    encodeHeader(sampleHeader(), buf, sizeof buf);
    buf[1] = 0x0F;  // несуществующий вид
    TEST_ASSERT_FALSE(decodeHeader(buf, 7, out));
}

// При передаче дальше меняется только счётчик прыжков.
void test_set_hops_changes_only_counter() {
    uint8_t buf[16];
    encodeHeader(sampleHeader(), buf, sizeof buf);
    uint8_t before[7];
    memcpy(before, buf, 7);
    TEST_ASSERT_TRUE(setHops(buf, 7, 4));
    Header back;
    decodeHeader(buf, 7, back);
    TEST_ASSERT_EQUAL(4, back.hops);
    TEST_ASSERT_EQUAL_HEX8(flags::NeedAck | flags::TimeExact, back.flags);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(before, buf, 6);  // первые 6 байт те же
}

// Короткий маяк: 7 байт, время читается обратно.
void test_beacon_roundtrip() {
    uint8_t buf[8];
    Beacon b;
    b.net = 7;
    b.hops = 3;
    b.unixTime = 1797588000u;  // 2026-12-18
    TEST_ASSERT_EQUAL(7, encodeBeacon(b, buf, sizeof buf));
    Beacon back;
    TEST_ASSERT_TRUE(decodeBeacon(buf, 7, back));
    TEST_ASSERT_EQUAL(3, back.hops);
    TEST_ASSERT_EQUAL_UINT32(1797588000u, back.unixTime);
    Header h;
    TEST_ASSERT_FALSE(decodeHeader(buf, 7, h));  // маяк не путается с обычным пакетом
    TEST_ASSERT_TRUE(setHops(buf, 7, 2));
    decodeBeacon(buf, 7, back);
    TEST_ASSERT_EQUAL(2, back.hops);
}

// Коды датчиков: до 127 - один байт, дальше - два, больше 32767 - нельзя.
void test_codes_one_or_two_bytes() {
    uint8_t buf[4];
    uint16_t code = 0;
    TEST_ASSERT_EQUAL(1, writeCode(5, buf, sizeof buf));
    TEST_ASSERT_EQUAL(1, readCode(buf, 1, code));
    TEST_ASSERT_EQUAL(5, code);

    TEST_ASSERT_EQUAL(1, writeCode(127, buf, sizeof buf));
    TEST_ASSERT_EQUAL(2, writeCode(128, buf, sizeof buf));
    TEST_ASSERT_EQUAL(2, readCode(buf, 2, code));
    TEST_ASSERT_EQUAL(128, code);

    TEST_ASSERT_EQUAL(2, writeCode(32767, buf, sizeof buf));
    readCode(buf, 2, code);
    TEST_ASSERT_EQUAL(32767, code);

    TEST_ASSERT_EQUAL(0, writeCode(32768, buf, sizeof buf));
    TEST_ASSERT_EQUAL(0, writeCode(300, buf, 1));  // не влезло
    TEST_ASSERT_EQUAL(0, readCode(buf, 1, code));  // оборванный двухбайтовый код
}

// Пример из заметки: 3 датчика по 2 байта, 5 замеров = 48 байт.
static uint8_t width2(uint16_t code) { return code <= 7 ? 2 : 0; }

struct Collected {
    int count = 0;
    uint16_t codes[32];
    uint32_t raws[32];
};
static void collect(uint16_t code, uint8_t, uint32_t raw, void* ctx) {
    Collected* c = static_cast<Collected*>(ctx);
    c->codes[c->count] = code;
    c->raws[c->count] = raw;
    c->count++;
}

void test_data_packet_example_48_bytes() {
    DataPacketWriter w;
    TEST_ASSERT_TRUE(w.begin(sampleHeader(), 200, 1797588000u, 60, 5));
    const int32_t temp[5] = {2345, 2350, 2348, -120, 0};  // сотые градуса
    const int32_t hum[5] = {5500, 5510, 5520, 5530, 5540};
    const int32_t pres[5] = {10132, 10131, 10130, 10129, 10128};
    TEST_ASSERT_TRUE(w.addSensor(1, 2, temp));
    TEST_ASSERT_TRUE(w.addSensor(2, 2, hum));
    TEST_ASSERT_TRUE(w.addSensor(3, 2, pres));
    TEST_ASSERT_EQUAL(48, w.size());

    DataSummary sum;
    Collected c;
    TEST_ASSERT_TRUE(decodeData(w.data(), w.size(), width2, sum, collect, &c));
    TEST_ASSERT_EQUAL(200, sum.battery);
    TEST_ASSERT_EQUAL_UINT32(1797588000u, sum.firstSampleTime);
    TEST_ASSERT_EQUAL(60, sum.periodSec);
    TEST_ASSERT_EQUAL(5, sum.samples);
    TEST_ASSERT_EQUAL(3, sum.sensors);
    TEST_ASSERT_EQUAL(15, c.count);
    TEST_ASSERT_EQUAL(2345, c.raws[0]);
    TEST_ASSERT_EQUAL(static_cast<int16_t>(-120), static_cast<int16_t>(c.raws[3]));
    TEST_ASSERT_EQUAL(3, c.codes[14]);
    TEST_ASSERT_EQUAL(10128, c.raws[14]);
}

// Повреждённые пакеты замеров отвергаются.
void test_data_packet_rejects_damage() {
    DataPacketWriter w;
    w.begin(sampleHeader(), 200, 1797588000u, 60, 5);
    const int32_t v[5] = {1, 2, 3, 4, 5};
    w.addSensor(1, 2, v);
    DataSummary sum;
    TEST_ASSERT_FALSE(decodeData(w.data(), w.size() - 1, width2, sum, nullptr, nullptr));  // оборван
    uint8_t longer[64];
    memcpy(longer, w.data(), w.size());
    longer[w.size()] = 0;
    TEST_ASSERT_FALSE(decodeData(longer, w.size() + 1, width2, sum, nullptr, nullptr));  // лишний байт
    uint8_t unknown[64];
    memcpy(unknown, w.data(), w.size());
    unknown[kHeaderSize + kDataFixedSize] = 50;  // код, которого сервер не знает
    TEST_ASSERT_FALSE(decodeData(unknown, w.size(), width2, sum, nullptr, nullptr));
}

// Пакет не может превысить 255 байт: лишний датчик не добавляется, пакет цел.
void test_data_packet_limit_255() {
    DataPacketWriter w;
    TEST_ASSERT_TRUE(w.begin(sampleHeader(), 200, 0, 60, 39));
    int32_t v[39] = {0};
    TEST_ASSERT_TRUE(w.addSensor(1, 2, v));
    TEST_ASSERT_TRUE(w.addSensor(2, 2, v));
    TEST_ASSERT_TRUE(w.addSensor(3, 2, v));  // 39 замеров трёх датчиков влезают
    const size_t size = w.size();
    TEST_ASSERT_TRUE(size <= 255);
    TEST_ASSERT_FALSE(w.addSensor(4, 2, v));  // четвёртый уже нет
    TEST_ASSERT_EQUAL(size, w.size());
    DataSummary sum;
    TEST_ASSERT_TRUE(decodeData(w.data(), w.size(), width2, sum, nullptr, nullptr));
    TEST_ASSERT_EQUAL(3, sum.sensors);
}

// Настройки радио по умолчанию не нарушают закон и совпадают с заметкой
// «Параметры библиотеки» (заодно проверяется, что config.h и platform.h
// собираются без Arduino).
void test_config_defaults_legal() {
    Config c;
    // Весь канал шириной 125 кГц лежит в полосе 868,7-869,2 МГц.
    TEST_ASSERT_TRUE(c.frequencyMHz - c.bandwidthKHz / 2000 >= 868.7f);
    TEST_ASSERT_TRUE(c.frequencyMHz + c.bandwidthKHz / 2000 <= 869.2f);
    TEST_ASSERT_TRUE(c.txPowerDbm <= 14);  // 25 мВт
    TEST_ASSERT_TRUE(c.airtimePercent <= 10);
    TEST_ASSERT_EQUAL(7, c.spreadingFactor);
    TEST_ASSERT_EQUAL(5 * 60000UL, c.sendPeriodMs);  // T_отпр
    TEST_ASSERT_EQUAL(256, Config::dedupSize);       // N_пам
    TEST_ASSERT_EQUAL(16, Config::leafSensors);      // N_дат
    // Одна настройка дальности на всю сеть (ДЛ1).
    applyRange(c, true);
    TEST_ASSERT_EQUAL(10, c.spreadingFactor);
    TEST_ASSERT_EQUAL(14, c.txPowerDbm);
    TEST_ASSERT_EQUAL(2000, c.ackWaitMs);
    applyRange(c, false);
    TEST_ASSERT_EQUAL(Config().spreadingFactor, c.spreadingFactor);
    TEST_ASSERT_EQUAL(-9, c.txPowerDbm);
    TEST_ASSERT_EQUAL(Config().ackWaitMs, c.ackWaitMs);
    TEST_ASSERT_TRUE(c.leafCad);
    TEST_ASSERT_EQUAL(0, c.suppressCopies);
    TEST_ASSERT_FALSE(c.keepWithoutGateway);  // Р1: руководитель 21.12
    // Выводы T3S3 SX1262 - как в описании платы.
    TEST_ASSERT_EQUAL(7, kPinsT3S3.cs);
    TEST_ASSERT_EQUAL(33, kPinsT3S3.dio1);
    TEST_ASSERT_EQUAL(34, kPinsT3S3.busy);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_header_roundtrip);
    RUN_TEST(test_header_rejects_bad_input);
    RUN_TEST(test_set_hops_changes_only_counter);
    RUN_TEST(test_beacon_roundtrip);
    RUN_TEST(test_codes_one_or_two_bytes);
    RUN_TEST(test_data_packet_example_48_bytes);
    RUN_TEST(test_data_packet_rejects_damage);
    RUN_TEST(test_data_packet_limit_255);
    RUN_TEST(test_config_defaults_legal);
    return UNITY_END();
}
