// Проверки команд (commands.h и выполнение в leaf.cpp, node.cpp, gateway.cpp):
// каждое правило отдельно, сценарии Н-01..Н-15, и полный путь в сети
// заглушек: заглушка сервера -> шлюз -> узел -> ящик -> лист в
// подтверждении -> результат -> сервер.
// Запуск: tests/run_tests.bat
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "fakes.h"

#include "commands.h"
#include "gateway.h"
#include "leaf.h"
#include "node.h"
#include "payloads.h"
#include "uplink.h"

using namespace loramesh;
using namespace fake;

namespace {

constexpr uint32_t kUnix = 1800000000UL;
constexpr uint16_t kCodes[] = {1, 2};  // температура, влажность
constexpr uint8_t kWidths[] = {2, 2};
constexpr uint16_t kLeafId = 50;
constexpr uint16_t kServerDevice = 999;  // номер «сервера» в заголовке команды

uint16_t g_seq = 100;

// Пакет команды, как его собирает сервер.
size_t commandPacket(uint8_t* buf, uint16_t target, uint16_t id, uint16_t code,
                     const uint8_t* value = nullptr, size_t valueLen = 0, uint8_t ttlMin = 0) {
    Header h;
    h.net = 1;
    h.type = PacketType::Command;
    h.role = Role::Gateway;
    h.device = kServerDevice;
    h.seq = g_seq++;  // каждая выдача - новый номер пакета, номер команды тот же
    h.hops = 4;
    Command c;
    c.target = target;
    c.id = id;
    c.ttlMin = ttlMin;
    c.code = code;
    c.value = value;
    c.valueLen = valueLen;
    return encodeCommand(h, c, buf, kMaxPacket);
}

Command makeCommand(uint16_t code, const uint8_t* value, size_t len) {
    Command c;
    c.code = code;
    c.value = value;
    c.valueLen = len;
    return c;
}

// Результаты команд, услышанные соседом.
struct Results {
    int n = 0;
    uint16_t id[16];
    CommandStatus status[16];
    uint8_t data[16][kMaxResultData];
    size_t len[16];
    uint16_t from[16];

    void add(const uint8_t* p, size_t len_) {
        Header h;
        CommandResult r;
        if (!decodeCommandResult(p, len_, h, r) || n >= 16) return;
        id[n] = r.commandId;
        status[n] = r.status;
        len[n] = r.dataLen;
        from[n] = h.device;
        if (r.dataLen <= kMaxResultData) memcpy(data[n], r.data, r.dataLen);
        ++n;
    }
};

// Лист 0 и сосед 1 (шлюз: путь к шлюзу есть, время точное).
struct Bench {
    FakeTime t;
    FakeMedium medium{t};
    FakeClock leafClock{t, 5}, nodeClock{t, 9};
    FakeRadio leafRadio{medium, 0}, nodeRadio{medium, 1};
    FakeStorage storage;
    Config leafCfg, nodeCfg;
    Leaf* leaf = nullptr;
    Node* node = nullptr;
    Results heard;  // что сосед услышал от листа
    int handlerCalls = 0;

    explicit Bench(bool gatewayPath = true, bool keepWithoutGateway = false) {
        medium.link(0, 1, -60);
        leafCfg.deviceId = kLeafId;
        leafCfg.keepWithoutGateway = keepWithoutGateway;
        nodeCfg.deviceId = 2;
        leaf = new Leaf(leafCfg, leafClock, leafRadio, storage);
        node = new Node(nodeCfg, nodeClock, nodeRadio);
        node->begin();
        if (gatewayPath) node->setRole(Role::Gateway);
        node->setUnixTime(kUnix);
        node->onPacket([](const ReceivedPacket& p, void* c) {
            if (p.header.type == PacketType::CommandResult && p.result != RxResult::Duplicate)
                static_cast<Results*>(c)->add(p.data, p.len);
        }, &heard);
        node->mailbox().heard(kLeafId, 0);  // лист - уже известный сосед (Р-06)
    }
    ~Bench() {
        delete node;
        delete leaf;
    }
    void wake(uint32_t nowSec = 1000) {
        leaf->begin(nowSec, false, ResetReason::DeepSleep);
        leaf->setSensors(kCodes, kWidths, 2);
    }
    void measure() {
        const int32_t v[2] = {2200, 4500};
        leaf->addMeasurement(v);
    }
    // Команда пришла узлу с сервера (как у шлюза).
    void command(uint16_t target, uint16_t id, uint16_t code, const uint8_t* value = nullptr,
                 size_t len = 0) {
        uint8_t buf[kMaxPacket];
        const size_t n = commandPacket(buf, target, id, code, value, len);
        TEST_ASSERT_TRUE(node->takeServerPacket(buf, n));
    }
    void step() {
        ++t.ms;
        medium.tick();
        node->loop();
        if (leaf->running()) leaf->loop();
    }
    void run(uint32_t ms) {
        for (uint32_t k = 0; k < ms; ++k) step();
    }
    // Проснуться, замерить, отправить - и дослушать хвост в эфире.
    SessionResult session() {
        wake();
        measure();
        if (!leaf->startSession()) return leaf->result();
        for (uint32_t k = 0; k < 20000 && leaf->running(); ++k) step();
        run(2000);
        return leaf->result();
    }
};

const uint8_t k120[] = {120, 0};

}  // namespace

// --- Разбор значений (commands.h) ---

void test_read_uint_le() {
    const uint8_t v[5] = {0x01, 0x02, 0x03, 0x04, 0x05};
    uint32_t x = 0;
    TEST_ASSERT_TRUE(readUintLE(v, 1, x));
    TEST_ASSERT_EQUAL_UINT32(0x01, x);
    TEST_ASSERT_TRUE(readUintLE(v, 2, x));
    TEST_ASSERT_EQUAL_UINT32(0x0201, x);
    TEST_ASSERT_TRUE(readUintLE(v, 4, x));
    TEST_ASSERT_EQUAL_UINT32(0x04030201UL, x);
    TEST_ASSERT_FALSE(readUintLE(v, 0, x));
    TEST_ASSERT_FALSE(readUintLE(v, 5, x));
    TEST_ASSERT_FALSE(readUintLE(nullptr, 2, x));
}

// Н-07: период вне 10 с - сутки, пустой или длиннее 4 байт - неверный.
void test_period_limits() {
    uint32_t sec = 0;
    const uint8_t p9[] = {9}, p10[] = {10}, p0[] = {0};
    const uint8_t day[] = {0x80, 0x51, 0x01, 0x00};      // 86400
    const uint8_t dayPlus[] = {0x81, 0x51, 0x01, 0x00};  // 86401
    const uint8_t five[] = {10, 0, 0, 0, 0};
    TEST_ASSERT_FALSE(commandPeriodSec(makeCommand(2, p0, 1), sec));
    TEST_ASSERT_FALSE(commandPeriodSec(makeCommand(2, p9, 1), sec));
    TEST_ASSERT_TRUE(commandPeriodSec(makeCommand(2, p10, 1), sec));
    TEST_ASSERT_EQUAL(10, sec);
    TEST_ASSERT_TRUE(commandPeriodSec(makeCommand(2, day, 4), sec));
    TEST_ASSERT_EQUAL(86400, sec);
    TEST_ASSERT_FALSE(commandPeriodSec(makeCommand(2, dayPlus, 4), sec));
    TEST_ASSERT_FALSE(commandPeriodSec(makeCommand(2, nullptr, 0), sec));
    TEST_ASSERT_FALSE(commandPeriodSec(makeCommand(2, five, 5), sec));
    const uint8_t p15[] = {15};  // Н-18: не кратно 10 с
    TEST_ASSERT_FALSE(commandPeriodSec(makeCommand(2, p15, 1), sec));
}

void test_sensor_value() {
    uint16_t code = 0;
    bool on = true;
    const uint8_t off2[] = {2, 0};
    const uint8_t on300[] = {0x81, 0x2C, 1};  // код 300 - два байта
    const uint8_t bad[] = {2, 2};
    const uint8_t extra[] = {2, 1, 0};
    TEST_ASSERT_TRUE(commandSensor(makeCommand(3, off2, 2), code, on));
    TEST_ASSERT_EQUAL(2, code);
    TEST_ASSERT_FALSE(on);
    TEST_ASSERT_TRUE(commandSensor(makeCommand(3, on300, 3), code, on));
    TEST_ASSERT_EQUAL(300, code);
    TEST_ASSERT_TRUE(on);
    TEST_ASSERT_FALSE(commandSensor(makeCommand(3, bad, 2), code, on));
    TEST_ASSERT_FALSE(commandSensor(makeCommand(3, extra, 3), code, on));
    TEST_ASSERT_FALSE(commandSensor(makeCommand(3, off2, 1), code, on));
}

void test_state_report_roundtrip() {
    StateReport s;
    s.role = Role::Leaf;
    s.batteryMv = 3700;
    s.uptimeSec = 123456;
    s.resets = 3;
    s.sent = 1000;
    s.lost = 7;
    s.buffered = 12;
    s.measurePeriodSec = 60;
    s.sendPeriodSec = 300;
    uint8_t b[kStateReportSize + 1];
    TEST_ASSERT_EQUAL(kStateReportSize, encodeStateReport(s, b, sizeof b));
    TEST_ASSERT_EQUAL(0, encodeStateReport(s, b, kStateReportSize - 1));
    StateReport d;
    TEST_ASSERT_TRUE(decodeStateReport(b, kStateReportSize, d));
    TEST_ASSERT_EQUAL(3700, d.batteryMv);
    TEST_ASSERT_EQUAL_UINT32(123456, d.uptimeSec);
    TEST_ASSERT_EQUAL(3, d.resets);
    TEST_ASSERT_EQUAL_UINT32(1000, d.sent);
    TEST_ASSERT_EQUAL_UINT32(7, d.lost);
    TEST_ASSERT_EQUAL(12, d.buffered);
    TEST_ASSERT_EQUAL_UINT32(300, d.sendPeriodSec);
    TEST_ASSERT_FALSE(decodeStateReport(b, kStateReportSize - 1, d));  // оборван
    b[0] = 9;
    TEST_ASSERT_FALSE(decodeStateReport(b, kStateReportSize, d));  // другая версия
}

// N_ком: помнит последние номера, самый старый забывается; статус хранится.
void test_command_memory() {
    CommandMemory m;
    for (uint16_t id = 1; id <= CommandMemory::kSize; ++id) m.remember(id, CommandStatus::Done);
    m.remember(5, CommandStatus::BadValue);  // тот же номер - только статус
    CommandStatus st;
    TEST_ASSERT_TRUE(m.find(5, st));
    TEST_ASSERT_TRUE(st == CommandStatus::BadValue);
    m.remember(1000, CommandStatus::Done);
    TEST_ASSERT_FALSE(m.find(1, st));  // самый старый забыт
    TEST_ASSERT_TRUE(m.find(1000, st));
    TEST_ASSERT_EQUAL(CommandMemory::kSize, m.count());
}

// --- Лист ---

// Н-02, Н-10: команда «период отправки 120 с» из ящика соседа в
// подтверждении: лист выполнил, результат «выполнено» услышан соседом,
// команда ушла из ящика; новый период хранится в памяти во сне.
void test_leaf_send_period_command() {
    Bench b;
    b.command(kLeafId, 17, CommandCode::SetSendPeriod, k120, 2);
    TEST_ASSERT_EQUAL(1, b.node->mailbox().pending(kLeafId));
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(1, b.leaf->stats().commands);
    TEST_ASSERT_EQUAL(1, b.leaf->stats().results);
    TEST_ASSERT_EQUAL_UINT32(120000, b.leaf->sendPeriodMs());
    TEST_ASSERT_EQUAL(1, b.heard.n);
    TEST_ASSERT_EQUAL(17, b.heard.id[0]);
    TEST_ASSERT_TRUE(b.heard.status[0] == CommandStatus::Done);
    TEST_ASSERT_EQUAL(kLeafId, b.heard.from[0]);
    TEST_ASSERT_EQUAL(0, b.node->mailbox().pending(kLeafId));  // результат услышан - ящик пуст
    TEST_ASSERT_EQUAL(1, b.node->stats().mailToLeaf);

    // Перезагрузка из сна: период сохранился (Н-10).
    b.leaf->end();
    Leaf again(b.leafCfg, b.leafClock, b.leafRadio, b.storage);
    again.begin(2000, false, ResetReason::DeepSleep);
    TEST_ASSERT_EQUAL_UINT32(120000, again.sendPeriodMs());
}

// Н-10: новый период замеров - следующий замер не позже, чем через него.
void test_leaf_measure_period_command() {
    Bench b;
    const uint8_t v30[] = {30};
    b.command(kLeafId, 18, CommandCode::SetSamplePeriod, v30, 1);
    b.session();  // замер в 1000 с: следующий был бы в 1060
    TEST_ASSERT_EQUAL_UINT32(30000, b.leaf->measurePeriodMs());
    const uint32_t now = b.leaf->nowSec();
    TEST_ASSERT_TRUE(b.leaf->nextMeasureSec() <= now + 30);
}

// Н-07: неверное значение - не выполняется, статус «неверное значение».
void test_leaf_bad_value() {
    Bench b;
    const uint8_t zero[] = {0};
    b.command(kLeafId, 19, CommandCode::SetSendPeriod, zero, 1);
    b.session();
    TEST_ASSERT_EQUAL(1, b.heard.n);
    TEST_ASSERT_TRUE(b.heard.status[0] == CommandStatus::BadValue);
    TEST_ASSERT_EQUAL_UINT32(Config().sendPeriodMs, b.leaf->sendPeriodMs());
}

// Н-18 и Э-08: период замеров больше 2550 с, период не кратный 10 с и период
// отправки короче T_отпр.мин - «неверное значение», прежний период цел.
void test_leaf_period_rules() {
    struct Case { uint16_t code; uint16_t sec; bool ok; };
    const uint32_t least = Bench().leaf->minSendPeriodSec();
    TEST_ASSERT_EQUAL(14, least);  // 3 × 438 мс / 10 % у заглушки радио
    const Case cases[] = {
        {CommandCode::SetSamplePeriod, 2550, true},  {CommandCode::SetSamplePeriod, 2560, false},
        {CommandCode::SetSamplePeriod, 65, false},   {CommandCode::SetSamplePeriod, 10, true},
        {CommandCode::SetSendPeriod, 125, false},    {CommandCode::SetSendPeriod, 10, false},
        {CommandCode::SetSendPeriod, 20, true},      {CommandCode::SetSendPeriod, 3600, true},
    };
    uint16_t id = 300;
    for (const Case& k : cases) {
        Bench b;
        const uint8_t v[] = {static_cast<uint8_t>(k.sec), static_cast<uint8_t>(k.sec >> 8)};
        const bool sample = k.code == CommandCode::SetSamplePeriod;
        const uint32_t was = sample ? Config().measurePeriodMs : Config().sendPeriodMs;
        b.command(kLeafId, id++, k.code, v, 2);
        b.session();
        TEST_ASSERT_EQUAL(1, b.heard.n);
        TEST_ASSERT_TRUE(b.heard.status[0] == (k.ok ? CommandStatus::Done : CommandStatus::BadValue));
        const uint32_t now = sample ? b.leaf->measurePeriodMs() : b.leaf->sendPeriodMs();
        TEST_ASSERT_EQUAL_UINT32(k.ok ? k.sec * 1000UL : was, now);
    }
    // SF10 (передачи дольше) - и наименьший период длиннее.
    FakeMedium::airScale = 5;
    TEST_ASSERT_EQUAL(66, Bench().leaf->minSendPeriodSec());
    FakeMedium::airScale = 1;
}

// Н-08: неизвестная команда - «не поддерживается»; команда разработчика
// без программы - тоже.
void test_leaf_unknown_code() {
    Bench b;
    b.command(kLeafId, 20, 20);
    b.command(kLeafId, 21, 70);
    b.session();
    TEST_ASSERT_EQUAL(2, b.heard.n);
    TEST_ASSERT_TRUE(b.heard.status[0] == CommandStatus::UnknownCode);
    TEST_ASSERT_TRUE(b.heard.status[1] == CommandStatus::UnknownCode);
}

// Н-15: команда разработчика (код от 64) - программа получает байты без
// разбора и сама отвечает статусом и данными.
void test_leaf_user_command_handler() {
    Bench b;
    struct Seen { int calls = 0; uint8_t text[16]; size_t len = 0; } seen;
    b.leaf->onCommand([](const Command& c, CommandReply& reply, void* ctx) {
        if (c.code != 70) return false;
        Seen& s = *static_cast<Seen*>(ctx);
        ++s.calls;
        memcpy(s.text, c.value, c.valueLen);
        s.len = c.valueLen;
        const uint8_t ok[] = {'O', 'K'};
        reply.set(ok, 2);
        return true;
    }, &seen);
    const uint8_t text[] = {'H', 'i', '!'};
    b.command(kLeafId, 22, 70, text, 3);
    b.session();
    TEST_ASSERT_EQUAL(1, seen.calls);
    TEST_ASSERT_EQUAL(3, seen.len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(text, seen.text, 3);
    TEST_ASSERT_EQUAL(1, b.heard.n);
    TEST_ASSERT_TRUE(b.heard.status[0] == CommandStatus::Done);
    TEST_ASSERT_EQUAL(2, b.heard.len[0]);
    TEST_ASSERT_EQUAL('O', b.heard.data[0][0]);
}

// Н-05: та же команда пришла снова (результат потерялся, сервер повторил):
// не выполняется второй раз, результат отправляется снова с тем же статусом.
void test_leaf_repeat_not_executed() {
    Bench b;
    int calls = 0;
    b.leaf->onCommand([](const Command&, CommandReply& reply, void* ctx) {
        ++*static_cast<int*>(ctx);
        reply.status = CommandStatus::Done;
        return true;
    }, &calls);
    b.command(kLeafId, 23, 71);
    b.session();
    TEST_ASSERT_EQUAL(1, calls);
    // Результат «потерялся»: сервер повторил ту же команду новым пакетом.
    b.command(kLeafId, 23, 71);
    TEST_ASSERT_EQUAL(1, b.node->mailbox().pending(kLeafId));
    b.t.ms += 60000;
    b.session();
    TEST_ASSERT_EQUAL(1, calls);  // не выполнена повторно
    TEST_ASSERT_EQUAL(1, b.leaf->stats().commandRepeats);
    TEST_ASSERT_EQUAL(2, b.heard.n);
    TEST_ASSERT_EQUAL(23, b.heard.id[1]);
    TEST_ASSERT_TRUE(b.heard.status[1] == CommandStatus::Done);
}

// Повтор помнит и отказ: неверное значение при повторе - снова «неверное».
void test_leaf_repeat_keeps_status() {
    Bench b;
    const uint8_t zero[] = {0};
    b.command(kLeafId, 24, CommandCode::SetSendPeriod, zero, 1);
    b.session();
    b.command(kLeafId, 24, CommandCode::SetSendPeriod, zero, 1);
    b.t.ms += 60000;
    b.session();
    TEST_ASSERT_EQUAL(2, b.heard.n);
    TEST_ASSERT_TRUE(b.heard.status[1] == CommandStatus::BadValue);
}

// Программа ответила «занято»: номер не запоминается, повтор от сервера
// выполняется заново (а не только повторяет «занято»).
void test_leaf_busy_retried() {
    Bench b;
    int calls = 0;
    b.leaf->onCommand([](const Command&, CommandReply& reply, void* ctx) {
        int& n = *static_cast<int*>(ctx);
        reply.status = ++n == 1 ? CommandStatus::Busy : CommandStatus::Done;
        return true;
    }, &calls);
    b.command(kLeafId, 35, 73);
    b.session();
    b.command(kLeafId, 35, 73);
    b.t.ms += 60000;
    b.session();
    TEST_ASSERT_EQUAL(2, calls);
    TEST_ASSERT_EQUAL(2, b.heard.n);
    TEST_ASSERT_TRUE(b.heard.status[0] == CommandStatus::Busy);
    TEST_ASSERT_TRUE(b.heard.status[1] == CommandStatus::Done);
}

// Команда 3: датчик выключен - его значение уходит как «нет значения»;
// несуществующий датчик - «неверное значение» (Н-07).
void test_leaf_sensor_off() {
    Bench b;
    const uint8_t off2[] = {2, 0};
    const uint8_t off9[] = {9, 0};
    b.command(kLeafId, 25, CommandCode::SensorOnOff, off2, 2);
    b.command(kLeafId, 26, CommandCode::SensorOnOff, off9, 2);
    b.session();
    TEST_ASSERT_TRUE(b.heard.status[0] == CommandStatus::Done);
    TEST_ASSERT_TRUE(b.heard.status[1] == CommandStatus::BadValue);
    TEST_ASSERT_TRUE(b.leaf->sensorOn(0));
    TEST_ASSERT_FALSE(b.leaf->sensorOn(1));
    const int32_t v[2] = {2300, 5000};
    b.leaf->addMeasurement(v);  // скетч всё равно дал значение
    const LeafMeasurement& m = b.leaf->state().at(b.leaf->state().count() - 1);
    TEST_ASSERT_EQUAL(1, m.present);  // есть только датчик 0
    // Включить обратно.
    const uint8_t on2[] = {2, 1};
    b.command(kLeafId, 27, CommandCode::SensorOnOff, on2, 2);
    b.t.ms += 60000;
    b.session();
    TEST_ASSERT_TRUE(b.leaf->sensorOn(1));
}

// Н-09: «опросить сейчас» - при ближайшем пробуждении внеочередной замер,
// и он сразу уходит; сетка замеров не сдвигается.
void test_leaf_sample_now() {
    Bench b;
    b.command(kLeafId, 28, CommandCode::SampleNow);
    b.session();
    TEST_ASSERT_TRUE(b.leaf->state().sampleNow());
    TEST_ASSERT_TRUE(b.leaf->measureDue());
    TEST_ASSERT_EQUAL_UINT32(b.leaf->nowSec() + 1, b.leaf->nextWakeSec());
    const uint32_t grid = b.leaf->nextMeasureSec();
    b.leaf->end();
    b.t.ms += 1000;
    b.leaf->begin(b.leaf->nowSec(), true, ResetReason::DeepSleep);
    TEST_ASSERT_TRUE(b.leaf->measureDue());
    b.measure();
    TEST_ASSERT_FALSE(b.leaf->state().sampleNow());
    TEST_ASSERT_EQUAL_UINT32(grid, b.leaf->nextMeasureSec());
    TEST_ASSERT_TRUE(b.leaf->sendDue());
    TEST_ASSERT_TRUE(b.leaf->startSession());
    TEST_ASSERT_FALSE(b.leaf->state().sendNow());
}

// Команда 5: отчёт о состоянии - заряд, периоды, сколько замеров в памяти.
void test_leaf_report_state() {
    Bench b;
    b.command(kLeafId, 29, CommandCode::ReportState);
    b.session();
    TEST_ASSERT_EQUAL(1, b.heard.n);
    TEST_ASSERT_TRUE(b.heard.status[0] == CommandStatus::Done);
    StateReport s;
    TEST_ASSERT_TRUE(decodeStateReport(b.heard.data[0], b.heard.len[0], s));
    TEST_ASSERT_TRUE(s.role == Role::Leaf);
    TEST_ASSERT_EQUAL_UINT32(Config().measurePeriodMs / 1000, s.measurePeriodSec);
    TEST_ASSERT_EQUAL_UINT32(Config().sendPeriodMs / 1000, s.sendPeriodSec);
    TEST_ASSERT_EQUAL(0, s.resets);
    // Отчёт собран при выполнении: замер этого сеанса уже доставлен.
    TEST_ASSERT_EQUAL_UINT32(1, s.sent);
}

// Счётчик перезагрузок: перезапуск с целой памятью во сне - +1.
void test_leaf_counts_resets() {
    Bench b;
    b.wake();
    b.leaf->end();
    b.leaf->begin(1100, false, ResetReason::Other);  // сброс программы
    b.leaf->end();
    b.leaf->begin(1200, false, ResetReason::DeepSleep);  // обычный сон - не считается
    TEST_ASSERT_EQUAL(1, b.leaf->state().resets());
    TEST_ASSERT_EQUAL_UINT32(200, b.leaf->stateReport().uptimeSec);
}

// Команда 6: перезагрузка - только после того, как результат отправлен.
void test_leaf_reboot_after_result() {
    Bench b;
    b.command(kLeafId, 30, CommandCode::Reboot);
    b.session();
    TEST_ASSERT_TRUE(b.leaf->rebootRequested());
    TEST_ASSERT_EQUAL(1, b.heard.n);
    TEST_ASSERT_EQUAL(0, b.leaf->pendingResults());
    // После перезагрузки (память во сне цела) повтор команды не перезагружает снова.
    b.leaf->end();
    b.leaf->begin(1100, false, ResetReason::Other);
    TEST_ASSERT_FALSE(b.leaf->rebootRequested());
    b.command(kLeafId, 30, CommandCode::Reboot);
    b.t.ms += 60000;
    b.session();
    TEST_ASSERT_FALSE(b.leaf->rebootRequested());
    TEST_ASSERT_EQUAL(2, b.heard.n);
}

// Результат не дошёл до соседа (наложение в эфире): подтверждения нет -
// лист повторяет тот же пакет результата; дошёл - сосед подтвердил.
void test_leaf_result_retry() {
    Bench b;
    int dropped = 0;
    b.node->setRxFilter([](const uint8_t* d, size_t len, int16_t, void* ctx) {
        Header h;
        int& n = *static_cast<int*>(ctx);
        if (decodeHeader(d, len, h) && h.type == PacketType::CommandResult && n == 0) {
            ++n;  // первая передача результата пропала
            return false;
        }
        return true;
    }, &dropped);
    b.command(kLeafId, 33, CommandCode::SampleNow);
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(1, dropped);
    TEST_ASSERT_EQUAL(2, b.leaf->stats().results);  // передан дважды
    TEST_ASSERT_EQUAL(1, b.heard.n);
    TEST_ASSERT_EQUAL(0, b.node->mailbox().pending(kLeafId));
    TEST_ASSERT_EQUAL(0, b.leaf->pendingResults());
}

// Никто не подтверждает результат: после N_попыт он забыт, сеанс
// заканчивается как обычно (сервер повторит команду).
void test_leaf_result_given_up() {
    Bench b;
    b.node->setRxFilter([](const uint8_t* d, size_t len, int16_t, void*) {
        Header h;
        return !(decodeHeader(d, len, h) && h.type == PacketType::CommandResult);
    });
    b.command(kLeafId, 34, CommandCode::SampleNow);
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(Config().sendAttempts, b.leaf->stats().results);
    TEST_ASSERT_EQUAL(0, b.leaf->pendingResults());
    TEST_ASSERT_EQUAL(1, b.node->mailbox().pending(kLeafId));  // осталась в ящике
}

// Н-06: много длинных команд - в одно подтверждение не влезли; сосед шлёт
// следом ещё с отметкой «есть ещё», лист слушает ещё окно и получает все.
void test_leaf_more_commands() {
    Bench b;
    int calls = 0;
    b.leaf->onCommand([](const Command&, CommandReply&, void* ctx) {
        ++*static_cast<int*>(ctx);
        return true;
    }, &calls);
    uint8_t big[100];
    memset(big, 0x5A, sizeof big);
    for (uint16_t id = 40; id < 44; ++id) b.command(kLeafId, id, 72, big, sizeof big);
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(4, calls);
    TEST_ASSERT_EQUAL(4, b.heard.n);
    TEST_ASSERT_EQUAL(4, b.node->stats().mailToLeaf);
    TEST_ASSERT_EQUAL(0, b.node->mailbox().pending(kLeafId));
    TEST_ASSERT_EQUAL(1, b.leaf->stats().transmissions);  // замеры ушли один раз
}

// Н-11: команда «всем» - лист выполняет её тоже.
void test_leaf_broadcast() {
    Bench b;
    b.command(kBroadcast, 31, CommandCode::ReportState);
    b.session();
    TEST_ASSERT_EQUAL(1, b.leaf->stats().commands);
    // Узел сам тоже выполнил её (своё состояние) - результатов в эфире два,
    // но сосед слышит только листа.
    TEST_ASSERT_EQUAL(1, b.node->stats().commands);
    TEST_ASSERT_EQUAL(1, b.heard.n);
}

// Пути к шлюзу нет: замеры остались у листа (В-12), но команды из ящика
// выполнены и результаты отправлены.
void test_leaf_no_gateway_still_runs_commands() {
    Bench b(false, true);  // «копить без шлюза» включён - замер остаётся
    b.command(kLeafId, 32, CommandCode::SetSendPeriod, k120, 2);
    TEST_ASSERT_TRUE(b.session() == SessionResult::KeptNoGateway);
    TEST_ASSERT_EQUAL(1, b.leaf->state().count());
    TEST_ASSERT_EQUAL(1, b.heard.n);
    TEST_ASSERT_EQUAL_UINT32(120000, b.leaf->sendPeriodMs());
}

// --- Сетевой узел ---

// Два узла: 1 получает команды, 2 слушает результаты.
struct NodePair {
    FakeTime t;
    FakeMedium medium{t};
    FakeClock c1{t, 11}, c2{t, 13};
    FakeRadio r1{medium, 1}, r2{medium, 2};
    Config cfg1, cfg2;
    Node* n1;
    Node* n2;
    Results heard;
    NodePair() {
        medium.link(1, 2, -60);
        cfg1.deviceId = 7;
        cfg2.deviceId = 8;
        n1 = new Node(cfg1, c1, r1);
        n2 = new Node(cfg2, c2, r2);
        n1->begin();
        n2->begin();
        n2->onPacket([](const ReceivedPacket& p, void* c) {
            if (p.header.type == PacketType::CommandResult && p.result != RxResult::Duplicate)
                static_cast<Results*>(c)->add(p.data, p.len);
        }, &heard);
    }
    ~NodePair() {
        delete n1;
        delete n2;
    }
    void run(uint32_t ms) {
        for (uint32_t k = 0; k < ms; ++k) {
            ++t.ms;
            medium.tick();
            n1->loop();
            n2->loop();
        }
    }
    // Команда приходит узлу 1 по эфиру от узла 2 (как от соседа).
    void airCommand(uint16_t target, uint16_t id, uint16_t code, const uint8_t* v = nullptr, size_t len = 0) {
        uint8_t buf[kMaxPacket];
        const size_t n = commandPacket(buf, target, id, code, v, len);
        r1.deliver(buf, n, -60);
    }
};

// Н-01: команда стационарному узлу - выполнена сразу, результат по сети;
// Н-05: повтор - не выполнен, результат снова.
void test_node_executes_own_command() {
    NodePair p;
    p.airCommand(7, 50, CommandCode::ReportState);
    p.run(3000);
    TEST_ASSERT_EQUAL(1, p.n1->stats().commands);
    TEST_ASSERT_EQUAL(1, p.heard.n);
    TEST_ASSERT_TRUE(p.heard.status[0] == CommandStatus::Done);
    StateReport s;
    TEST_ASSERT_TRUE(decodeStateReport(p.heard.data[0], p.heard.len[0], s));
    TEST_ASSERT_TRUE(s.role == Role::Node);
    TEST_ASSERT_EQUAL(kResetsUnknown, s.resets);

    p.airCommand(7, 50, CommandCode::ReportState);  // повтор с сервера
    p.run(3000);
    TEST_ASSERT_EQUAL(1, p.n1->stats().commands);
    TEST_ASSERT_EQUAL(1, p.n1->stats().commandRepeats);
    TEST_ASSERT_EQUAL(2, p.heard.n);
    TEST_ASSERT_TRUE(decodeStateReport(p.heard.data[1], p.heard.len[1], s));
    TEST_ASSERT_TRUE(s.uptimeSec >= 3);  // свежий отчёт: узел работает уже 3 с
}

// Команды, которые узлу без программы не по силам, - «не поддерживается»;
// с программой - её ответ. Команда другому - не выполняется.
void test_node_unknown_and_handler() {
    NodePair p;
    p.airCommand(7, 51, CommandCode::SetSendPeriod, k120, 2);
    p.airCommand(99, 52, CommandCode::ReportState);
    p.run(3000);
    TEST_ASSERT_EQUAL(1, p.heard.n);
    TEST_ASSERT_TRUE(p.heard.status[0] == CommandStatus::UnknownCode);

    uint32_t got = 0;
    p.n1->onCommand([](const Command& c, CommandReply&, void* ctx) {
        uint32_t sec = 0;
        if (c.code != CommandCode::SetSendPeriod || !commandPeriodSec(c, sec)) return false;
        *static_cast<uint32_t*>(ctx) = sec;
        return true;
    }, &got);
    p.airCommand(7, 53, CommandCode::SetSendPeriod, k120, 2);
    p.run(3000);
    TEST_ASSERT_EQUAL_UINT32(120, got);
    TEST_ASSERT_TRUE(p.heard.status[1] == CommandStatus::Done);
}

// Команда 6 узлу: «пора перезагружаться» - только когда результат ушёл.
void test_node_reboot_after_result() {
    NodePair p;
    p.airCommand(7, 54, CommandCode::Reboot);
    p.run(20);  // принял, результат ещё в очереди
    TEST_ASSERT_TRUE(p.n1->rebootRequested());
    TEST_ASSERT_FALSE(p.n1->rebootDue());
    p.run(Node::kRebootDelayMs + 1000);
    TEST_ASSERT_EQUAL(1, p.heard.n);
    TEST_ASSERT_TRUE(p.n1->rebootDue());
}

// Перезагрузка ждёт и «охрану» (у шлюза - очередь на сервер), но не дольше
// kRebootMaxWaitMs.
void test_node_reboot_guard() {
    NodePair p;
    p.n1->setRebootGuard([](void*) { return false; });
    p.airCommand(7, 55, CommandCode::Reboot);
    p.run(Node::kRebootDelayMs + 1000);
    TEST_ASSERT_FALSE(p.n1->rebootDue());
    p.run(Node::kRebootMaxWaitMs);
    TEST_ASSERT_TRUE(p.n1->rebootDue());
}

// Н-15: свои данные разработчика этому узлу - программе как есть; чужие - нет.
void test_node_user_data() {
    NodePair p;
    struct Got { int n = 0; uint8_t ch = 0; char text[16] = {}; } got;
    p.n1->onUserData([](const UserData& u, const Header&, void* ctx) {
        Got& g = *static_cast<Got*>(ctx);
        ++g.n;
        g.ch = u.channel;
        memcpy(g.text, u.data, u.dataLen);
    }, &got);
    auto send = [&](uint16_t target, uint8_t channel) {
        Header h;
        h.net = 1;
        h.role = Role::Gateway;
        h.device = kServerDevice;
        h.seq = g_seq++;
        h.hops = 3;
        UserData u;
        u.target = target;
        u.channel = channel;
        u.data = reinterpret_cast<const uint8_t*>("Табло");
        u.dataLen = strlen("Табло");
        uint8_t buf[kMaxPacket];
        p.r1.deliver(buf, encodeUserData(h, u, buf, sizeof buf), -60);
    };
    send(7, 3);
    send(99, 4);
    send(kBroadcast, 5);
    p.run(100);
    TEST_ASSERT_EQUAL(2, got.n);
    TEST_ASSERT_EQUAL(5, got.ch);
    TEST_ASSERT_EQUAL_STRING("Табло", got.text);
}

// Н-12: команда устройству, которого нет, - ящики пусты, результата нет.
void test_node_absent_device() {
    NodePair p;
    p.n1->mailbox().heard(kLeafId, 0);
    p.airCommand(777, 56, CommandCode::ReportState);
    p.run(3000);
    TEST_ASSERT_EQUAL(0, p.n1->mailbox().total());
    TEST_ASSERT_EQUAL(0, p.n2->mailbox().total());
    TEST_ASSERT_EQUAL(0, p.heard.n);
}

// Р-06: узел узнаёт соседа-листа по его пакету замеров, без регистрации;
// листа, услышанного через другой узел, соседом не считает.
void test_node_learns_leaf_from_packet() {
    Bench b;
    b.node->mailbox().clear();
    b.session();
    TEST_ASSERT_TRUE(b.node->mailbox().isNeighbor(kLeafId));

    NodePair p;
    // Пакет листа 60, уже переданный кем-то дальше (прыжков меньше H_нач).
    DataPacketWriter w;
    Header h;
    h.net = 1;
    h.device = 60;
    h.seq = 1;
    h.hops = 2;
    w.begin(h, 255, 0, 60, 1);
    const int32_t v[1] = {1};
    w.addSensor(1, 2, v);
    p.r1.deliver(w.data(), w.size(), -60);
    p.run(10);
    TEST_ASSERT_FALSE(p.n1->mailbox().isNeighbor(60));
}

// --- Сеть заглушек: сервер -> шлюз -> узел -> ящик -> лист -> результат -> сервер ---

namespace {

// Заглушка сервера с очередью команд: отдаёт команду в каждом опросе,
// пока не пришёл её результат (как tools/mock_server.py с паузой повторов 0).
class CommandServer : public IServerLink {
public:
    struct Cmd { uint16_t target, id, code; uint8_t value[8]; size_t len; bool done; };
    Cmd cmds[4];
    int ncmd = 0;
    bool repeat = true;  // отдавать снова, пока нет результата
    int handed = 0;
    int restarts = 0;    // опросов с отметкой «шлюз перезапустился» (D4)
    Results results;     // результаты, дошедшие до сервера

    void add(uint16_t target, uint16_t id, uint16_t code, const uint8_t* v = nullptr, size_t len = 0) {
        Cmd& c = cmds[ncmd++];
        c.target = target;
        c.id = id;
        c.code = code;
        c.len = len;
        if (len > 0) memcpy(c.value, v, len);
        c.done = false;
    }
    bool connected() override { return true; }
    int postUplink(const char* json, size_t) override {
        // Разобрать каждый "data":"<base64>" и найти результаты команд.
        for (const char* p = strstr(json, "\"data\":\""); p != nullptr; p = strstr(p + 1, "\"data\":\"")) {
            const char* s = p + 8;
            const char* e = strchr(s, '"');
            uint8_t buf[kMaxPacket];
            const int n = base64::decode(s, static_cast<size_t>(e - s), buf, sizeof buf);
            if (n <= 0) continue;
            const int before = results.n;
            results.add(buf, static_cast<size_t>(n));
            for (int i = before; i < results.n; ++i)
                for (int k = 0; k < ncmd; ++k)
                    if (cmds[k].id == results.id[i]) cmds[k].done = true;
        }
        return 200;
    }
    int getDownlink(const char* path, char* out, size_t cap, size_t& outLen) override {
        if (strstr(path, "restarted=1") != nullptr) ++restarts;
        size_t pos = static_cast<size_t>(snprintf(out, cap, "{\"packets\":["));
        bool first = true;
        for (int k = 0; k < ncmd; ++k) {
            Cmd& c = cmds[k];
            if (c.done || (!repeat && handed > k)) continue;
            uint8_t pkt[kMaxPacket];
            const size_t n = commandPacket(pkt, c.target, c.id, c.code, c.len ? c.value : nullptr, c.len);
            char b64[400];
            base64::encode(pkt, n, b64, sizeof b64);
            pos += static_cast<size_t>(snprintf(out + pos, cap - pos, "%s{\"id\":%u,\"data\":\"%s\"}",
                                                first ? "" : ",", c.id, b64));
            first = false;
            if (handed <= k) handed = k + 1;
        }
        pos += static_cast<size_t>(snprintf(out + pos, cap - pos, "]}"));
        outLen = pos;
        return 200;
    }
    uint32_t serverUnixTime() override { return kUnix; }
    const char* name() const override { return "заглушка"; }
};

// Лист 0, узел 1, шлюз 2 (или лист 0 и шлюз 1 напрямую - схема 5а).
struct CmdNet {
    FakeTime t;
    FakeMedium medium{t};
    uint32_t seed;
    FakeClock leafClock{t, 3 + seed}, c1{t, 21 + 7 * seed}, c2{t, 23 + 13 * seed};
    FakeRadio leafRadio{medium, 0}, r1{medium, 1}, r2{medium, 2};
    FakeStorage storage;
    Config leafCfg, cfg1, cfg2;
    Leaf* leaf;
    Node* node = nullptr;
    Node* gwNode;
    CommandServer server;
    Uplink* uplink;
    DownlinkParser* parser;
    Gateway* gw;

    explicit CmdNet(bool withNode, uint32_t seed_ = 0, uint32_t ackWaitMs = Config().ackWaitMs)
        : seed(seed_) {
        leafCfg.ackWaitMs = cfg1.ackWaitMs = cfg2.ackWaitMs = ackWaitMs;
        leafCfg.deviceId = kLeafId;
        cfg1.deviceId = 1;
        cfg2.deviceId = 2;
        cfg1.pollPeriodMs = cfg2.pollPeriodMs = 5000;
        leaf = new Leaf(leafCfg, leafClock, leafRadio, storage);
        if (withNode) {
            medium.link(0, 1, -70);
            medium.link(1, 2, -70);
            node = new Node(cfg1, c1, r1);
            node->begin();
            gwNode = new Node(cfg2, c2, r2);
        } else {
            medium.link(0, 1, -70);
            gwNode = new Node(cfg1, c1, r1);
        }
        gwNode->begin();
        const Config& gc = withNode ? cfg2 : cfg1;
        uplink = new Uplink(gc);
        parser = new DownlinkParser();
        gw = new Gateway(gc, withNode ? c2 : c1, *gwNode, server, *uplink, *parser);
        gw->begin();
        gwNode->onPacket([](const ReceivedPacket& p, void* c) { static_cast<Gateway*>(c)->onReceived(p); }, gw);
    }
    ~CmdNet() {
        delete gw;
        delete parser;
        delete uplink;
        delete gwNode;
        delete node;
        delete leaf;
    }
    void step() {
        ++t.ms;
        medium.tick();
        if (node != nullptr) node->loop();
        gwNode->loop();
        gw->loop();
        if (leaf->running()) leaf->loop();
    }
    void run(uint32_t ms) {
        for (uint32_t k = 0; k < ms; ++k) step();
    }
    // Пробуждение листа: замер, отправка, дослушать сеть.
    SessionResult session(uint32_t nowSec) {
        leaf->begin(nowSec, false, ResetReason::DeepSleep);
        leaf->setSensors(kCodes, kWidths, 2);
        const int32_t v[2] = {2100, 4000};
        leaf->addMeasurement(v);
        if (!leaf->startSession()) return leaf->result();
        for (uint32_t k = 0; k < 20000 && leaf->running(); ++k) step();
        run(8000);  // результат идёт до шлюза и на сервер
        return leaf->result();
    }
    // Шлюз перезагрузился (кнопка RST): узел, ящик, очередь - новые и пустые.
    void rebootGateway() {
        const bool withNode = node != nullptr;
        delete gw;
        delete parser;
        delete uplink;
        delete gwNode;
        const Config& gc = withNode ? cfg2 : cfg1;
        IClock& gcl = withNode ? static_cast<IClock&>(c2) : static_cast<IClock&>(c1);
        gwNode = new Node(gc, gcl, withNode ? r2 : r1);
        gwNode->begin();
        uplink = new Uplink(gc);
        parser = new DownlinkParser();
        gw = new Gateway(gc, gcl, *gwNode, server, *uplink, *parser);
        gw->begin();
        gwNode->onPacket([](const ReceivedPacket& p, void* c) { static_cast<Gateway*>(c)->onReceived(p); }, gw);
    }
    Mailbox& neighborBox() { return node != nullptr ? node->mailbox() : gwNode->mailbox(); }
};

}  // namespace

// Полный путь: команда «период отправки 120 с» с сервера доходит до листа
// через ящик узла, лист выполняет, результат «выполнено» приходит на сервер.
void test_net_server_to_leaf_and_back() {
    CmdNet net(true);
    net.run(3000);                // шлюз узнал время, разослал маяк
    net.session(100);             // лист отправил замеры: узел знает соседа (Р-06)
    TEST_ASSERT_TRUE(net.node->mailbox().isNeighbor(kLeafId));
    TEST_ASSERT_FALSE(net.gwNode->mailbox().isNeighbor(kLeafId));  // шлюз листа не слышит

    net.server.add(kLeafId, 1, CommandCode::SetSendPeriod, k120, 2);
    net.run(6000);                // опрос: команда ушла в эфир и легла в ящик узла
    TEST_ASSERT_EQUAL(1, net.node->mailbox().pending(kLeafId));
    TEST_ASSERT_EQUAL(0, net.gwNode->mailbox().total());

    TEST_ASSERT_TRUE(net.session(400) == SessionResult::Delivered);
    TEST_ASSERT_EQUAL_UINT32(120000, net.leaf->sendPeriodMs());
    TEST_ASSERT_EQUAL(0, net.node->mailbox().pending(kLeafId));
    TEST_ASSERT_EQUAL(1, net.server.results.n);
    TEST_ASSERT_EQUAL(1, net.server.results.id[0]);
    TEST_ASSERT_TRUE(net.server.results.status[0] == CommandStatus::Done);
    TEST_ASSERT_EQUAL(kLeafId, net.server.results.from[0]);
}

// Однократность при разных случайных паузах (столкновения в эфире
// случаются по-разному): каждая команда выполнена ровно один раз, на
// сервер пришёл её результат, ящик пуст.
void test_net_exactly_once_many_seeds() {
    for (uint32_t seed = 1; seed <= 20; ++seed) {
        CmdNet net(true, seed);
        int calls = 0;
        net.leaf->onCommand([](const Command&, CommandReply&, void* ctx) {
            ++*static_cast<int*>(ctx);
            return true;
        }, &calls);
        net.run(3000);
        net.session(100);
        net.server.add(kLeafId, 10, 90);
        net.server.add(kLeafId, 11, 91);
        net.run(6000);
        for (uint32_t k = 0; k < 4 && net.server.results.n < 2; ++k) {
            net.session(400 + 300 * k);
            net.run(6000);  // сервер повторяет то, на что нет результата
        }
        TEST_ASSERT_EQUAL(2, calls);
        TEST_ASSERT_TRUE(net.server.results.n >= 2);
        if (calls != 2) printf("    случай %u: выполнено %d\n", seed, calls);
    }
}

// Та же команда второй раз (сервер не получил результат и повторил):
// лист её не выполняет, результат снова приходит на сервер (Н-05).
void test_net_repeat_command() {
    CmdNet net(true);
    net.run(3000);
    net.session(100);
    int calls = 0;
    net.leaf->onCommand([](const Command&, CommandReply&, void* ctx) {
        ++*static_cast<int*>(ctx);
        return true;
    }, &calls);
    net.server.add(kLeafId, 2, 80);
    net.run(6000);
    net.session(400);
    TEST_ASSERT_EQUAL(1, calls);
    TEST_ASSERT_EQUAL(1, net.server.results.n);
    // Сервер «потерял» результат и выдал команду снова.
    net.server.cmds[0].done = false;
    net.run(6000);
    TEST_ASSERT_EQUAL(1, net.node->mailbox().pending(kLeafId));
    net.session(700);
    TEST_ASSERT_EQUAL(1, calls);  // не выполнена второй раз
    TEST_ASSERT_EQUAL(1, net.leaf->stats().commandRepeats);
    TEST_ASSERT_EQUAL(2, net.server.results.n);
    TEST_ASSERT_EQUAL(2, net.server.results.id[1]);
}

// Н-12: команда устройству, которого нет, - расходится по сети, ящики пусты,
// результата нет.
void test_net_absent_device() {
    CmdNet net(true);
    net.run(3000);
    net.session(100);
    net.server.add(777, 3, CommandCode::ReportState);
    net.run(12000);
    TEST_ASSERT_EQUAL(0, net.node->mailbox().total());
    TEST_ASSERT_EQUAL(0, net.gwNode->mailbox().total());
    TEST_ASSERT_EQUAL(0, net.server.results.n);
}

// Схема 5а/6а: лист - шлюз напрямую. Команда с сервера ложится в ящик
// самого шлюза (свой пакет он из эфира не слышит).
void test_net_leaf_gateway_direct() {
    CmdNet net(false);
    net.run(3000);
    net.session(100);
    TEST_ASSERT_TRUE(net.gwNode->mailbox().isNeighbor(kLeafId));
    net.server.add(kLeafId, 4, CommandCode::ReportState);
    net.run(6000);
    TEST_ASSERT_EQUAL(1, net.gwNode->mailbox().pending(kLeafId));
    net.session(400);
    TEST_ASSERT_EQUAL(1, net.server.results.n);
    TEST_ASSERT_EQUAL(4, net.server.results.id[0]);
    StateReport s;
    TEST_ASSERT_TRUE(decodeStateReport(net.server.results.data[0], net.server.results.len[0], s));
    TEST_ASSERT_TRUE(s.role == Role::Leaf);
    TEST_ASSERT_EQUAL(0, net.gwNode->mailbox().pending(kLeafId));
}

// Настройки для проверки дальности (примеры Leaf и Gateway, LONG_RANGE):
// передачи примерно вшестеро дольше (SF10), окно ответа t_отв = 2 с.
// Лист - шлюз напрямую: замеры доходят, команда выполняется ровно один
// раз, результат приходит на сервер - при разных случайных паузах.
void test_net_long_range_sf10() {
    FakeMedium::airScale = 6;
    for (uint32_t seed = 1; seed <= 10; ++seed) {
        CmdNet net(false, seed, 2000);
        int calls = 0;
        net.leaf->onCommand([](const Command&, CommandReply&, void* ctx) {
            ++*static_cast<int*>(ctx);
            return true;
        }, &calls);
        net.run(5000);
        TEST_ASSERT_TRUE(net.session(100) == SessionResult::Delivered);
        TEST_ASSERT_TRUE(net.gwNode->mailbox().isNeighbor(kLeafId));
        net.server.add(kLeafId, 5, 90);
        net.run(6000);
        TEST_ASSERT_EQUAL(1, net.gwNode->mailbox().pending(kLeafId));
        TEST_ASSERT_TRUE(net.session(400) == SessionResult::Delivered);
        TEST_ASSERT_EQUAL(1, calls);
        TEST_ASSERT_EQUAL(1, net.server.results.n);
        TEST_ASSERT_EQUAL(0, net.leaf->stats().retries);  // ответ успел с первой попытки
    }
    FakeMedium::airScale = 1;
}

// Команда самому шлюзу: выполнена, её результат уходит на сервер (Н-01).
void test_net_command_to_gateway() {
    CmdNet net(true);
    net.server.add(2, 5, CommandCode::ReportState);
    net.run(8000);
    TEST_ASSERT_EQUAL(1, net.gwNode->stats().commands);
    TEST_ASSERT_EQUAL(1, net.server.results.n);
    TEST_ASSERT_EQUAL(2, net.server.results.from[0]);
    StateReport s;
    TEST_ASSERT_TRUE(decodeStateReport(net.server.results.data[0], net.server.results.len[0], s));
    TEST_ASSERT_TRUE(s.role == Role::Gateway);
}

// Н-11: команда «всем» - выполняют и узлы, и лист; на сервер приходят
// результаты от каждого.
void test_net_broadcast() {
    CmdNet net(true);
    net.run(3000);
    net.session(100);
    net.server.add(kBroadcast, 6, CommandCode::ReportState);
    net.server.repeat = false;  // один раз: иначе узлы отвечали бы повтором на каждый опрос
    net.run(6000);
    net.session(400);
    bool from[3] = {};
    for (int i = 0; i < net.server.results.n; ++i) {
        const uint16_t d = net.server.results.from[i];
        if (d == kLeafId) from[0] = true;
        if (d == 1) from[1] = true;
        if (d == 2) from[2] = true;
    }
    TEST_ASSERT_TRUE(from[0]);
    TEST_ASSERT_TRUE(from[1]);
    TEST_ASSERT_TRUE(from[2]);
}

// D4, случай из проверки 6а (лист - шлюз напрямую): команда лежала в ящике
// шлюза, шлюз перезагрузился - команда пропала. Пока сервер не повторил,
// лист её не получает; повтор с тем же номером - лист выполняет; ещё один
// повтор - не выполняет второй раз, а повторяет результат (Н-05).
// Перезапущенный шлюз сообщает о себе серверу ровно в одном опросе.
void test_net_gateway_reboot_loses_mailbox() {
    CmdNet net(false);
    net.server.repeat = false;  // как заглушка: повтор только через t_хран
    int calls = 0;
    net.leaf->onCommand([](const Command&, CommandReply&, void* ctx) {
        ++*static_cast<int*>(ctx);
        return true;
    }, &calls);
    net.run(3000);
    net.session(100);
    net.server.add(kLeafId, 39, 90);
    net.run(6000);
    TEST_ASSERT_EQUAL(1, net.gwNode->mailbox().pending(kLeafId));
    TEST_ASSERT_EQUAL(1, net.server.restarts);  // первый опрос после включения

    net.rebootGateway();
    net.run(6000);
    TEST_ASSERT_EQUAL(2, net.server.restarts);
    TEST_ASSERT_EQUAL(0, net.gwNode->mailbox().total());
    net.session(400);  // команды в ящике нет
    TEST_ASSERT_EQUAL(0, calls);
    TEST_ASSERT_EQUAL(0, net.server.results.n);
    TEST_ASSERT_TRUE(net.gwNode->mailbox().isNeighbor(kLeafId));  // лист снова известен

    net.server.handed = 0;  // прошло t_хран: сервер повторяет команду 39
    net.run(6000);
    TEST_ASSERT_EQUAL(1, net.gwNode->mailbox().pending(kLeafId));
    net.session(700);
    TEST_ASSERT_EQUAL(1, calls);
    TEST_ASSERT_EQUAL(1, net.server.results.n);
    TEST_ASSERT_EQUAL(39, net.server.results.id[0]);

    net.server.cmds[0].done = false;  // результат «потерялся», сервер повторил ещё раз
    net.server.handed = 0;
    net.run(6000);
    net.session(1000);
    TEST_ASSERT_EQUAL(1, calls);  // не выполнена второй раз
    TEST_ASSERT_EQUAL(1, net.leaf->stats().commandRepeats);
    TEST_ASSERT_EQUAL(2, net.server.results.n);
    TEST_ASSERT_EQUAL(39, net.server.results.id[1]);
    TEST_ASSERT_EQUAL(2, net.server.restarts);  // отметка не повторялась
}

// T1: названия команд и ответов для печати - у каждого кода своё.
void test_command_names() {
    const char* names[] = {commandName(CommandCode::SetSamplePeriod), commandName(CommandCode::SetSendPeriod),
                           commandName(CommandCode::SensorOnOff), commandName(CommandCode::SampleNow),
                           commandName(CommandCode::ReportState), commandName(CommandCode::Reboot),
                           commandName(CommandCode::FirstUser), commandName(7)};
    for (size_t i = 0; i < 8; ++i)
        for (size_t k = i + 1; k < 8; ++k) TEST_ASSERT_TRUE(strcmp(names[i], names[k]) != 0);
    TEST_ASSERT_EQUAL_STRING("команда разработчика", commandName(500));
    TEST_ASSERT_EQUAL_STRING("неизвестная команда", commandName(63));
    TEST_ASSERT_EQUAL_STRING("выполнена", commandStatusName(CommandStatus::Done));
    TEST_ASSERT_EQUAL_STRING("не поддерживается", commandStatusName(CommandStatus::UnknownCode));
    TEST_ASSERT_EQUAL_STRING("неверное значение", commandStatusName(CommandStatus::BadValue));
    TEST_ASSERT_EQUAL_STRING("занято, повторить позже", commandStatusName(CommandStatus::Busy));
    TEST_ASSERT_EQUAL_STRING("?", commandStatusName(static_cast<CommandStatus>(9)));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_read_uint_le);
    RUN_TEST(test_period_limits);
    RUN_TEST(test_sensor_value);
    RUN_TEST(test_state_report_roundtrip);
    RUN_TEST(test_command_memory);
    RUN_TEST(test_leaf_send_period_command);
    RUN_TEST(test_leaf_measure_period_command);
    RUN_TEST(test_leaf_bad_value);
    RUN_TEST(test_leaf_period_rules);
    RUN_TEST(test_leaf_unknown_code);
    RUN_TEST(test_leaf_user_command_handler);
    RUN_TEST(test_leaf_repeat_not_executed);
    RUN_TEST(test_leaf_repeat_keeps_status);
    RUN_TEST(test_leaf_busy_retried);
    RUN_TEST(test_leaf_sensor_off);
    RUN_TEST(test_leaf_sample_now);
    RUN_TEST(test_leaf_report_state);
    RUN_TEST(test_leaf_counts_resets);
    RUN_TEST(test_leaf_reboot_after_result);
    RUN_TEST(test_leaf_result_retry);
    RUN_TEST(test_leaf_result_given_up);
    RUN_TEST(test_leaf_more_commands);
    RUN_TEST(test_leaf_broadcast);
    RUN_TEST(test_leaf_no_gateway_still_runs_commands);
    RUN_TEST(test_node_executes_own_command);
    RUN_TEST(test_node_unknown_and_handler);
    RUN_TEST(test_node_reboot_after_result);
    RUN_TEST(test_node_reboot_guard);
    RUN_TEST(test_node_user_data);
    RUN_TEST(test_node_absent_device);
    RUN_TEST(test_node_learns_leaf_from_packet);
    RUN_TEST(test_net_server_to_leaf_and_back);
    RUN_TEST(test_net_exactly_once_many_seeds);
    RUN_TEST(test_net_repeat_command);
    RUN_TEST(test_net_absent_device);
    RUN_TEST(test_net_leaf_gateway_direct);
    RUN_TEST(test_net_long_range_sf10);
    RUN_TEST(test_net_command_to_gateway);
    RUN_TEST(test_net_broadcast);
    RUN_TEST(test_net_gateway_reboot_loses_mailbox);
    RUN_TEST(test_command_names);
    return UNITY_END();
}
