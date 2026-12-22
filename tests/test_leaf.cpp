// Проверки сеанса связи листа (leaf.h): лист и один сосед в общем «эфире»
// (tests/fakes.h). Сеть из нескольких узлов со шлюзом - в test_network.cpp.
// Запуск: tests/run_tests.bat
#include <string.h>

#include "check.h"
#include "fakes.h"

#include "leaf.h"
#include "node.h"
#include "payloads.h"

using namespace loramesh;
using namespace fake;

namespace {

constexpr uint32_t kUnix = 1800000000UL;  // точное время у соседа (2027 год)
constexpr uint16_t kCodes[] = {1, 2};       // температура, влажность
constexpr uint8_t kWidths[] = {2, 2};

uint16_t g_batteryMv = 0;
uint16_t readBattery() { return g_batteryMv; }

uint8_t widthOf(uint16_t code) { return code <= 5 ? 2 : (code <= 6 ? 1 : 2); }

// Что сосед услышал от листа.
struct Heard {
    int dataPackets = 0;       // новых пакетов замеров
    int duplicates = 0;        // повторов
    uint8_t last[kMaxPacket];  // последний новый пакет замеров
    size_t lastLen = 0;
    int samples = 0;           // замеров во всех новых пакетах
};

// Лист 0 и сосед 1 (сетевой узел) слышат друг друга.
struct Bench {
    FakeTime t;
    FakeMedium medium{t};
    FakeClock leafClock{t, 5}, nodeClock{t, 9};
    FakeRadio leafRadio{medium, 0}, nodeRadio{medium, 1};
    FakeStorage storage;
    Config leafCfg, nodeCfg;
    Leaf* leaf = nullptr;
    Node* node = nullptr;
    Heard heard;

    explicit Bench(const Config& leafBase = Config(), bool gatewayPath = true, bool nodeTime = true)
        : leafCfg(leafBase) {
        medium.link(0, 1, -60);
        leafCfg.deviceId = 50;
        nodeCfg.deviceId = 2;
        leaf = new Leaf(leafCfg, leafClock, leafRadio, storage);
        node = new Node(nodeCfg, nodeClock, nodeRadio);
        node->begin();
        if (gatewayPath) node->setRole(Role::Gateway);  // шлюз: путь к шлюзу есть
        if (nodeTime) node->setUnixTime(kUnix);
        node->onPacket([](const ReceivedPacket& p, void* c) {
            Heard& h = *static_cast<Heard*>(c);
            if (p.header.type != PacketType::Data) return;
            if (p.result == RxResult::Duplicate) {
                ++h.duplicates;
                return;
            }
            ++h.dataPackets;
            memcpy(h.last, p.data, p.len);
            h.lastLen = p.len;
            h.samples += p.data[kHeaderSize + 6];
        }, &heard);
    }
    ~Bench() {
        delete node;
        delete leaf;
    }

    // Пробуждение листа с датчиками; время по своим часам.
    void wake(uint32_t nowSec = 1000, bool exact = false, ResetReason r = ResetReason::DeepSleep) {
        leaf->begin(nowSec, exact, r);
        leaf->setSensors(kCodes, kWidths, 2);
    }
    // n замеров через step секунд (часы двигаются сами).
    void measure(int n, uint32_t stepSec = 60) {
        for (int i = 0; i < n; ++i) {
            if (i > 0) t.ms += stepSec * 1000;
            const int32_t v[2] = {2300 + i, 5000 + i};
            leaf->addMeasurement(v);
        }
    }
    // Сеанс до конца, не дольше limitMs.
    SessionResult session(uint32_t limitMs = 20000) {
        if (!leaf->startSession()) return leaf->result();
        for (uint32_t k = 0; k < limitMs && leaf->running(); ++k) step();
        run(1000);  // соседу дать закончить свои передачи
        return leaf->result();
    }
    void step() {
        ++t.ms;
        medium.tick();
        node->loop();
        if (leaf != nullptr && leaf->running()) leaf->loop();
    }
    void run(uint32_t ms) {
        for (uint32_t k = 0; k < ms; ++k) step();
    }
};

}  // namespace

// В-19: «нет значения» - одни единицы; настоящее такое значение - на 1 меньше.
void test_no_value_encoding() {
    TEST_ASSERT_EQUAL_UINT32(0xFF, noValueRaw(1));
    TEST_ASSERT_EQUAL_UINT32(0xFFFF, noValueRaw(2));
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFF, noValueRaw(3));
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFUL, noValueRaw(4));
    TEST_ASSERT_TRUE(isNoValue(0xFFFF, 2));
    TEST_ASSERT_FALSE(isNoValue(0xFFFE, 2));

    Header h;
    h.net = 1;
    h.device = 50;
    DataPacketWriter w;
    TEST_ASSERT_TRUE(w.begin(h, 200, 1000, 60, 3));
    const int32_t v[3] = {2345, -1, 777};
    const bool present[3] = {true, true, false};
    TEST_ASSERT_TRUE(w.addSensor(1, 2, v, present));
    const uint8_t* d = w.data() + kHeaderSize + kDataFixedSize + 1;  // после кода датчика
    TEST_ASSERT_EQUAL_HEX8(0x29, d[0]);  // 2345 = 0x0929
    TEST_ASSERT_EQUAL_HEX8(0x09, d[1]);
    TEST_ASSERT_EQUAL_HEX8(0xFE, d[2]);  // -1 ушло как -2
    TEST_ASSERT_EQUAL_HEX8(0xFF, d[3]);
    TEST_ASSERT_EQUAL_HEX8(0xFF, d[4]);  // нет значения
    TEST_ASSERT_EQUAL_HEX8(0xFF, d[5]);
}

// Замеры дошли, сосед подтвердил: замеры стёрты, часы подведены, время
// замеров переведено на точное (В-01).
void test_ack_erases_and_sets_time() {
    Bench b;
    b.wake(1000, false);
    b.measure(3);  // по своим часам: 1000, 1060, 1120
    TEST_ASSERT_TRUE(b.leaf->sendDue());  // ещё ни разу не отправлял
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(0, b.leaf->state().count());
    TEST_ASSERT_EQUAL(1, b.heard.dataPackets);
    TEST_ASSERT_EQUAL(3, b.heard.samples);
    TEST_ASSERT_EQUAL(1, b.leaf->stats().transmissions);
    TEST_ASSERT_EQUAL(3, b.leaf->stats().measurementsSent);
    TEST_ASSERT_EQUAL(1, b.leafRadio.begins);
    TEST_ASSERT_TRUE(b.leaf->timeExact());
    TEST_ASSERT_TRUE(b.leaf->timeChanged());
    const uint32_t now = b.leaf->nowSec();
    const uint32_t nodeNow = b.node->unixTime();  // kUnix + 2 минуты замеров
    TEST_ASSERT_TRUE(now + 1 >= nodeNow && now <= nodeNow + 1);

    // В пакете без точного времени - «секунд назад» первого замера, шаг 60 с.
    Header h;
    TEST_ASSERT_TRUE(decodeHeader(b.heard.last, b.heard.lastLen, h));
    TEST_ASSERT_TRUE(h.role == Role::Leaf);
    TEST_ASSERT_TRUE((h.flags & flags::NeedAck) != 0);
    TEST_ASSERT_TRUE((h.flags & flags::TimeExact) == 0);
    DataSummary s;
    TEST_ASSERT_TRUE(decodeData(b.heard.last, b.heard.lastLen, widthOf, s, nullptr, nullptr));
    TEST_ASSERT_EQUAL(120, s.firstSampleTime);
    TEST_ASSERT_EQUAL(60, s.periodSec);
    TEST_ASSERT_EQUAL(3, s.samples);
    TEST_ASSERT_EQUAL(2, s.sensors);
    TEST_ASSERT_EQUAL(kBatteryUnknown, s.battery);  // функции заряда нет (П-04)

    // Следующие замеры - уже с точным временем.
    b.leaf->end();
    TEST_ASSERT_EQUAL(1, b.leafRadio.sleeps);
    b.measure(1);
    TEST_ASSERT_TRUE((b.leaf->state().at(0).flags & LeafMeasurement::TimeExact) != 0);
}

// Подтверждение без пути к шлюзу: с keepWithoutGateway замеры остаются
// (В-12); по умолчанию (выключен, Р1) - стираются.
void test_no_gateway_keeps_measurements() {
    {
        Config c;
        c.keepWithoutGateway = true;
        Bench b(c, false);
        b.wake();
        b.measure(2);
        TEST_ASSERT_TRUE(b.session() == SessionResult::KeptNoGateway);
        TEST_ASSERT_EQUAL(2, b.leaf->state().count());
        TEST_ASSERT_EQUAL(1, b.leaf->stats().acked);
        TEST_ASSERT_TRUE(b.leaf->timeExact());  // часы подведены всё равно
        // Время оставленных замеров переведено на точное.
        TEST_ASSERT_TRUE(b.leaf->state().at(0).time >= kUnix - 120);
        TEST_ASSERT_TRUE((b.leaf->state().at(0).flags & LeafMeasurement::TimeExact) != 0);
    }
    {
        Bench b(Config(), false);
        b.wake();
        b.measure(2);
        TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
        TEST_ASSERT_EQUAL(0, b.leaf->state().count());
    }
}

// В-21: замеры копились без шлюза, путь появился - за сеанс уходит не
// больше N_порц пакетов, остальное в следующих; ни один замер не пропал и
// не ушёл дважды. Без keepWithoutGateway ограничения нет.
void test_backlog_goes_in_portions() {
    for (int keep = 0; keep < 2; ++keep) {
        Config c;
        c.keepWithoutGateway = keep != 0;
        Bench b(c, false);
        b.wake();
        // 6 замеров с разрывами по 50 минут (шаг не влезает в пакет) - 6 пакетов.
        for (int i = 0; i < 6; ++i) {
            b.measure(1);
            b.t.ms += 3000000;
        }
        if (!c.keepWithoutGateway) {
            TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
            TEST_ASSERT_EQUAL(6, b.heard.dataPackets);
            TEST_ASSERT_EQUAL(0, b.leaf->state().count());
            continue;
        }
        TEST_ASSERT_TRUE(b.session() == SessionResult::KeptNoGateway);
        TEST_ASSERT_EQUAL(6, b.leaf->state().count());
        const int before = b.heard.dataPackets;
        b.node->setRole(Role::Gateway);  // путь появился
        for (int s = 1; s <= 3; ++s) {
            TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
            TEST_ASSERT_EQUAL(before + s * Config().backlogPackets, b.heard.dataPackets);
            TEST_ASSERT_EQUAL(6 - s * Config().backlogPackets, b.leaf->state().count());
        }
        TEST_ASSERT_EQUAL(6, b.leaf->stats().measurementsSent);
        TEST_ASSERT_TRUE(b.leaf->startSession() == false);  // больше нечего
    }
}

// Никто не отвечает: N_попыт передач с паузами, замеры остаются (В-02).
void test_no_answer_retries() {
    Bench b;
    b.medium.cut(1, 0);  // сосед не слышит лист
    b.wake();
    b.measure(2);
    TEST_ASSERT_TRUE(b.session() == SessionResult::NoAck);
    TEST_ASSERT_EQUAL(Config().sendAttempts, b.leaf->stats().transmissions);
    TEST_ASSERT_EQUAL(Config().sendAttempts - 1, b.leaf->stats().retries);
    TEST_ASSERT_EQUAL(1, b.leaf->stats().noAck);
    TEST_ASSERT_EQUAL(2, b.leaf->state().count());
    TEST_ASSERT_EQUAL(Config().sendAttempts, b.leafRadio.cadChecks);
}

// Повтор того же пакета - с тем же номером; сосед отвечает на повтор
// снова, но дальше его не передаёт (В-08).
void test_lost_ack_retry_same_seq() {
    Bench b;
    b.medium.cut(0, 1);  // лист не слышит соседа: первое подтверждение пропадёт
    b.wake();
    b.measure(1);
    TEST_ASSERT_TRUE(b.leaf->startSession());
    for (int k = 0; k < 20000 && b.leaf->stats().retries == 0; ++k) b.step();
    TEST_ASSERT_EQUAL(1, b.leaf->stats().retries);
    b.medium.link(0, 1, -60);
    for (int k = 0; k < 20000 && b.leaf->running(); ++k) b.step();
    b.run(1000);
    TEST_ASSERT_TRUE(b.leaf->result() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(2, b.leaf->stats().transmissions);
    TEST_ASSERT_EQUAL(1, b.heard.dataPackets);
    TEST_ASSERT_EQUAL(1, b.heard.duplicates);
    TEST_ASSERT_EQUAL(2, b.node->stats().leafAcks);
    // Дальше сосед передал только первую копию, повтор - нет.
    TEST_ASSERT_EQUAL(1, b.node->forwardStats().forwarded);
}

// Радио вернулось из send на секунду позже конца передачи (проверка 5а,
// 20.12): t_отв считается от возврата, ответ соседа не теряется, лист
// не повторяет пакет.
void test_slow_send_waits_full_ack_time() {
    Bench b;
    b.leafRadio.sendBlockMs = 1000;
    b.wake();
    b.measure(2);
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(1, b.leaf->stats().transmissions);
    TEST_ASSERT_EQUAL(0, b.leaf->stats().retries);
    TEST_ASSERT_EQUAL(0, b.leaf->state().count());
}

// Канал занят N_CAD раз подряд - передача отложена, замеры целы (В-05).
void test_channel_busy_gives_up() {
    Bench b;
    b.wake();
    b.measure(1);
    b.leafRadio.forceBusy = Config().cadAttempts;
    TEST_ASSERT_TRUE(b.session() == SessionResult::ChannelBusy);
    TEST_ASSERT_EQUAL(0, b.leafRadio.sent);
    TEST_ASSERT_EQUAL(Config().cadAttempts, b.leaf->stats().channelBusy);
    TEST_ASSERT_EQUAL(1, b.leaf->state().count());

    // Занят меньше N_CAD раз - дождался и передал.
    Bench b2;
    b2.wake();
    b2.measure(1);
    b2.leafRadio.forceBusy = Config().cadAttempts - 1;
    TEST_ASSERT_TRUE(b2.session() == SessionResult::Delivered);

    // Проверка канала выключена (leafCad = false) - передаёт сразу.
    Config c;
    c.leafCad = false;
    Bench b3(c);
    b3.wake();
    b3.measure(1);
    b3.leafRadio.forceBusy = 100;
    TEST_ASSERT_TRUE(b3.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(0, b3.leafRadio.cadChecks);
}

// Много замеров не влезают в один пакет - несколько пакетов (В-04);
// разрыв во времени замеров тоже начинает новый пакет.
void test_split_into_packets() {
    Bench b;
    b.wake();
    b.measure(60);  // 2 датчика по 2 байта: в пакет влезает (255 - 17) / 4 = 59
    TEST_ASSERT_TRUE(b.leaf->sendDue());  // буфер почти полон
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(2, b.heard.dataPackets);
    TEST_ASSERT_EQUAL(60, b.heard.samples);
    TEST_ASSERT_EQUAL(0, b.leaf->state().count());

    Bench g;
    g.wake();
    g.measure(3);
    g.t.ms += 600000;  // лист не просыпался 10 минут
    g.measure(2);
    TEST_ASSERT_TRUE(g.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(2, g.heard.dataPackets);
    TEST_ASSERT_EQUAL(5, g.heard.samples);
}

// В-20: буфер почти полон - отправка раньше срока, но только если прошлый
// сеанс удался. Без соседей лист пробует раз в T_отпр, а не при каждом замере;
// это помнится и во сне.
void test_full_buffer_waits_after_failure() {
    Config c;
    c.sendPeriodMs = 3600000;  // раз в час, замер раз в минуту
    Bench b(c, true, false);
    b.wake(10000, true);
    b.measure(1);
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_FALSE(b.leaf->state().lastSendFailed());
    // Прошлый сеанс удался: почти полный буфер уходит раньше срока.
    const size_t cap = b.leaf->state().capacity();
    b.leaf->state().setLastSendSec(b.leaf->nowSec());
    int n = 0;
    while (!b.leaf->sendDue() && n < 100) {
        b.t.ms += 1000;
        b.measure(1);
        ++n;
    }
    TEST_ASSERT_EQUAL(cap - cap / 8, n);

    b.medium.cut(1, 0);  // сосед пропал
    TEST_ASSERT_TRUE(b.session() == SessionResult::NoAck);
    TEST_ASSERT_TRUE(b.leaf->state().lastSendFailed());
    b.t.ms += 60000;
    b.measure(1);
    TEST_ASSERT_FALSE(b.leaf->sendDue());  // раньше здесь было «да» при каждом замере
    b.leaf->end();
    Leaf again(b.leafCfg, b.leafClock, b.leafRadio, b.storage);
    const uint32_t now = b.leaf->nowSec();
    again.begin(now, true, ResetReason::DeepSleep);
    TEST_ASSERT_FALSE(again.sendDue());
    again.begin(again.nextSendSec(), true, ResetReason::DeepSleep);
    TEST_ASSERT_TRUE(again.sendDue());  // обычный срок настал
}

// Лист с 16 датчиками (N_дат): замеры доходят все и целыми, пакетами.
void test_sixteen_sensors() {
    Bench b;
    uint16_t codes[16];
    uint8_t widths[16];
    int32_t v[16];
    for (int i = 0; i < 16; ++i) {
        codes[i] = static_cast<uint16_t>(1 + i % 5);  // все по 2 байта (widthOf)
        widths[i] = 2;
        v[i] = 1000 + i;
    }
    b.leaf->begin(1000, false, ResetReason::PowerOn);
    TEST_ASSERT_TRUE(b.leaf->setSensors(codes, widths, 16));
    b.leaf->state().setSensorOn(15, false);  // выключатель и у последнего датчика
    for (int k = 0; k < 10; ++k) {
        if (k) b.t.ms += 60000;
        b.leaf->addMeasurement(v);
    }
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(10, b.heard.samples);
    TEST_ASSERT_EQUAL(2, b.heard.dataPackets);  // по 7 замеров: (255 - 31) / 32
    DataSummary s;
    struct Got { int n = 0, none = 0, bad = 0; } g;
    TEST_ASSERT_TRUE(decodeData(b.heard.last, b.heard.lastLen, widthOf, s,
                                [](uint16_t, uint8_t, uint32_t raw, void* ctx) {
                                    Got& q = *static_cast<Got*>(ctx);
                                    const int sensor = q.n++ / 3;
                                    if (raw == 0xFFFF) ++q.none;
                                    else if (raw != static_cast<uint32_t>(1000 + sensor)) ++q.bad;
                                }, &g));
    TEST_ASSERT_EQUAL(16, s.sensors);
    TEST_ASSERT_EQUAL(48, g.n);
    TEST_ASSERT_EQUAL(3, g.none);
    TEST_ASSERT_EQUAL(0, g.bad);
}

// Заряд: ниже U_крит - радио не включается (П-03); ниже U_низ - отметка
// и периоды вдвое длиннее (П-02); просадка - как ниже U_крит (П-06).
void test_battery() {
    Config c;
    c.readBatteryMv = readBattery;

    g_batteryMv = 3200;  // ниже U_крит 3300
    Bench crit(c);
    crit.wake();
    crit.measure(1);
    TEST_ASSERT_TRUE(crit.leaf->battery() == BatteryState::Critical);
    TEST_ASSERT_FALSE(crit.leaf->startSession());
    TEST_ASSERT_TRUE(crit.leaf->result() == SessionResult::BatteryCritical);
    crit.leaf->end();
    TEST_ASSERT_EQUAL(0, crit.leafRadio.begins);
    TEST_ASSERT_EQUAL(0, crit.leafRadio.sent);
    TEST_ASSERT_EQUAL(0, crit.leafRadio.sleeps);

    g_batteryMv = 3400;  // ниже U_низ 3500
    Bench low(c);
    low.wake();
    TEST_ASSERT_TRUE(low.leaf->battery() == BatteryState::Low);
    TEST_ASSERT_EQUAL(2 * Config().sendPeriodMs, low.leaf->sendPeriodMs());
    TEST_ASSERT_EQUAL(2 * Config().measurePeriodMs, low.leaf->measurePeriodMs());
    low.measure(1);
    TEST_ASSERT_TRUE(low.session() == SessionResult::Delivered);
    Header h;
    TEST_ASSERT_TRUE(decodeHeader(low.heard.last, low.heard.lastLen, h));
    TEST_ASSERT_TRUE((h.flags & flags::LowBattery) != 0);
    const uint8_t level = low.heard.last[kHeaderSize];
    TEST_ASSERT_TRUE(level > 1 && level < 254);

    g_batteryMv = 4000;  // заряд в норме, но перезагрузка из-за просадки
    Bench brown(c);
    brown.wake(1000, false, ResetReason::Brownout);
    brown.measure(1);
    TEST_ASSERT_TRUE(brown.leaf->battery() == BatteryState::Critical);
    TEST_ASSERT_FALSE(brown.leaf->startSession());
    TEST_ASSERT_EQUAL(0, brown.leafRadio.begins);
    // Следующее пробуждение после сна - решает замер.
    brown.wake(1100, false, ResetReason::DeepSleep);
    TEST_ASSERT_TRUE(brown.leaf->battery() == BatteryState::Normal);

    Bench unknown;  // функции заряда нет
    unknown.wake();
    TEST_ASSERT_TRUE(unknown.leaf->battery() == BatteryState::Unknown);
    TEST_ASSERT_EQUAL(kBatteryUnknown, unknown.leaf->batteryLevel());
}

// Время следующей отправки: начало следующего периода T_отпр + t_сдвиг
// (от номера устройства) + t_дрож (Э-06).
void test_next_send_time() {
    Bench b(Config(), true, false);  // у соседа нет времени: часы листа не прыгают
    b.wake(1000, true);
    b.measure(1);
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    const uint32_t last = b.leaf->state().lastSendSec();
    TEST_ASSERT_EQUAL(1000, last);
    const uint32_t period = Config().sendPeriodMs / 1000;  // 300
    const uint32_t jitter = Config().jitterMaxMs / 1000;   // 5
    const uint32_t shift = b.leaf->shiftSec();
    TEST_ASSERT_TRUE(shift < period - jitter);
    const uint32_t next = b.leaf->nextSendSec();
    const uint32_t start = (last / period + 1) * period;  // 1200
    TEST_ASSERT_TRUE(next >= start + shift && next <= start + shift + jitter);
    TEST_ASSERT_TRUE(next - last < 2 * period);

    // До этого времени не пора, после - пора.
    b.measure(1);
    b.t.ms += (next - b.leaf->nowSec() - 1) * 1000;
    TEST_ASSERT_FALSE(b.leaf->sendDue());
    b.t.ms += 2000;
    TEST_ASSERT_TRUE(b.leaf->sendDue());

    // Соседние номера устройств - далёкие сдвиги.
    Config c1, c2;
    c1.deviceId = 1;
    c2.deviceId = 2;
    FakeStorage s1, s2;
    Leaf l1(c1, b.leafClock, b.leafRadio, s1), l2(c2, b.leafClock, b.leafRadio, s2);
    l1.begin(0, true, ResetReason::PowerOn);
    l2.begin(0, true, ResetReason::PowerOn);
    const uint32_t d = l1.shiftSec() > l2.shiftSec() ? l1.shiftSec() - l2.shiftSec()
                                                     : l2.shiftSec() - l1.shiftSec();
    TEST_ASSERT_TRUE(d >= 30);
}

// Память во сне: после «сна» (новый объект) замеры и номер пакета на месте.
void test_survives_sleep() {
    Bench b;
    b.medium.cut(1, 0);
    b.wake();
    b.measure(2);
    TEST_ASSERT_TRUE(b.session() == SessionResult::NoAck);
    const uint16_t seq = b.leaf->state().peekSeq();
    b.leaf->end();

    Leaf again(b.leafCfg, b.leafClock, b.leafRadio, b.storage);
    TEST_ASSERT_TRUE(again.begin(2000, false, ResetReason::DeepSleep) == LeafState::LoadResult::Restored);
    TEST_ASSERT_EQUAL(2, again.state().count());
    TEST_ASSERT_EQUAL(seq, again.state().peekSeq());
    TEST_ASSERT_TRUE(again.state().lastSendSec() != 0);
}

// Подтверждение другому листу или на другой пакет - не наше.
void test_foreign_ack_ignored() {
    Bench b;
    b.medium.cut(1, 0);  // сосед молчит, отвечаем вручную
    b.wake();
    b.measure(1);
    TEST_ASSERT_TRUE(b.leaf->startSession());
    b.step();  // собрал пакет
    b.step();  // передал
    const uint16_t seq = static_cast<uint16_t>(b.leaf->state().peekSeq() - 1);
    Header h;
    h.net = 1;
    h.type = PacketType::Ack;
    h.role = Role::Node;
    h.device = 51;  // другой лист
    h.seq = 7;
    Ack a;
    a.ackSeq = seq;
    a.flags = ackflags::PathToGateway;
    AckWriter w;
    TEST_ASSERT_TRUE(w.begin(h, a));
    b.leafRadio.deliver(w.data(), w.size(), -50);
    h.device = 50;
    a.ackSeq = static_cast<uint16_t>(seq + 1);  // другой пакет
    TEST_ASSERT_TRUE(w.begin(h, a));
    b.leafRadio.deliver(w.data(), w.size(), -50);
    b.step();
    TEST_ASSERT_EQUAL(0, b.leaf->stats().acked);
    TEST_ASSERT_EQUAL(2, b.leaf->stats().foreignPackets);
    a.ackSeq = seq;  // наше
    TEST_ASSERT_TRUE(w.begin(h, a));
    b.leafRadio.deliver(w.data(), w.size(), -50);
    b.step();  // принял подтверждение
    b.step();  // замеров больше нет - сеанс окончен
    TEST_ASSERT_TRUE(b.leaf->result() == SessionResult::Delivered);
}

// Расписание замеров (C3): ровная сетка с шагом T_зам, опоздание
// пробуждения не копится, ранний на 1 с - уже пора, пропуск периода -
// сетка заново, часы ушли назад - пора сразу.
void test_measure_schedule_grid() {
    Config c;
    c.measurePeriodMs = 60000;
    Bench b(c);
    b.wake(1000, true);
    TEST_ASSERT_TRUE(b.leaf->measureDue());  // ещё не мерил
    b.measure(1);
    TEST_ASSERT_EQUAL(1060, b.leaf->nextMeasureSec());
    TEST_ASSERT_FALSE(b.leaf->measureDue());
    b.t.ms += 58000;  // 1058
    TEST_ASSERT_FALSE(b.leaf->measureDue());
    b.t.ms += 1000;  // 1059: проснулся на секунду раньше - уже пора
    TEST_ASSERT_TRUE(b.leaf->measureDue());
    b.measure(1);
    TEST_ASSERT_EQUAL(1120, b.leaf->nextMeasureSec());
    b.t.ms += 64000;  // 1123: опоздал на 3 с - сетка та же
    TEST_ASSERT_TRUE(b.leaf->measureDue());
    b.measure(1);
    TEST_ASSERT_EQUAL(1180, b.leaf->nextMeasureSec());
    b.t.ms += 150000;  // 1273: пропущен целый период - сетка от сейчас
    b.measure(1);
    TEST_ASSERT_EQUAL(1333, b.leaf->nextMeasureSec());

    // После «сна» расписание на месте.
    b.leaf->end();
    Leaf again(b.leafCfg, b.leafClock, b.leafRadio, b.storage);
    again.begin(1300, true, ResetReason::DeepSleep);
    TEST_ASSERT_EQUAL(1333, again.nextMeasureSec());
    TEST_ASSERT_FALSE(again.measureDue());
    // Часы ушли назад больше чем на период - мерить сразу.
    Leaf back(b.leafCfg, b.leafClock, b.leafRadio, b.storage);
    back.begin(100, false, ResetReason::DeepSleep);
    TEST_ASSERT_TRUE(back.measureDue());
}

// Когда просыпаться: к замеру или раньше, если раньше пора отправлять;
// сон в миллисекундах учитывает уже прошедшую долю секунды.
void test_next_wake() {
    Config c;
    c.measurePeriodMs = 600000;  // замер раз в 10 мин
    c.sendPeriodMs = 60000;      // отправка раз в минуту
    Bench b(c, true, false);     // у соседа нет времени: часы не прыгают
    b.wake(1000, true);
    TEST_ASSERT_EQUAL(1001, b.leaf->nextWakeSec());  // ещё не мерил: как можно скорее
    b.measure(1);
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    // Буфер пуст: отправлять нечего - спать до замера.
    TEST_ASSERT_EQUAL(1600, b.leaf->nextWakeSec());
    const uint32_t now = b.leaf->nowSec();
    TEST_ASSERT_TRUE(b.leaf->sleepMs() <= (1600 - now) * 1000);
    TEST_ASSERT_TRUE(b.leaf->sleepMs() > (1600 - now - 1) * 1000);

    // Замер остался неотправленным: проснуться к отправке, она раньше замера.
    b.medium.cut(1, 0);
    b.t.ms += (1600 - now) * 1000;
    b.measure(1);
    TEST_ASSERT_TRUE(b.session() == SessionResult::NoAck);
    const uint32_t send = b.leaf->nextSendSec();
    TEST_ASSERT_TRUE(send < b.leaf->nextMeasureSec());
    TEST_ASSERT_EQUAL(send, b.leaf->nextWakeSec());
    TEST_ASSERT_TRUE(b.leaf->sleepMs() >= 1000);
}

// Часы подвели по подтверждению: расписание замеров переехало на новые
// часы вместе с ними (иначе лист проспал бы годы или мерил без остановки).
void test_time_set_moves_schedule() {
    Config c;
    c.measurePeriodMs = 60000;
    Bench b(c);
    b.wake(1000, false);
    b.measure(1);
    TEST_ASSERT_EQUAL(1060, b.leaf->nextMeasureSec());
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_TRUE(b.leaf->timeExact());
    const uint32_t left = b.leaf->nextMeasureSec() - b.leaf->nowSec();
    TEST_ASSERT_TRUE(left >= 55 && left <= 60);
    TEST_ASSERT_TRUE(b.leaf->nextMeasureSec() > kUnix);
}

// Как пример Leaf на плате: просыпаться по sleepMs(), каждый раз новый
// объект (как после глубокого сна), часы платы ставить после сеанса.
// T_зам = 10 с, T_отпр = 60 с, 10 минут: все замеры дошли ровно один раз,
// время в пакетах точное и с шагом 10 с, лист не просыпался зря.
void test_sleep_cycle_like_example() {
    Config c;
    c.measurePeriodMs = 10000;
    c.sendPeriodMs = 60000;
    Bench b(c);
    delete b.leaf;
    b.leaf = nullptr;

    uint32_t rtcSec = 500, rtcMs = 0;  // часы платы, идут во сне
    bool rtcExact = false;
    int measured = 0, wakes = 0, sessions = 0;
    const uint32_t endMs = 10 * 60000;
    while (b.t.ms < endMs) {
        ++wakes;
        b.leaf = new Leaf(b.leafCfg, b.leafClock, b.leafRadio, b.storage);
        const uint32_t now = rtcSec + (b.t.ms - rtcMs) / 1000;
        b.wake(now, rtcExact, wakes == 1 ? ResetReason::PowerOn : ResetReason::DeepSleep);
        bool didSomething = false;
        if (b.leaf->measureDue()) {
            const int32_t v[2] = {2000 + measured, 5000};
            b.leaf->addMeasurement(v);
            ++measured;
            didSomething = true;
        }
        if (b.leaf->sendDue()) {
            ++sessions;
            b.session();
            didSomething = true;
        }
        TEST_ASSERT_TRUE(didSomething);
        if (b.leaf->timeChanged()) {
            rtcSec = b.leaf->nowSec();
            rtcMs = b.t.ms;
            rtcExact = true;
        }
        const uint32_t sleep = b.leaf->sleepMs();
        // До 11 с: проснулся на секунду раньше сетки - следующий замер через 11 с.
        TEST_ASSERT_TRUE(sleep >= 1000 && sleep <= 11000);
        b.leaf->end();
        delete b.leaf;
        b.leaf = nullptr;
        b.run(sleep);
    }
    TEST_ASSERT_TRUE(rtcExact);
    TEST_ASSERT_TRUE(measured >= 59 && measured <= 61);
    TEST_ASSERT_TRUE(sessions >= 10 && sessions <= 12);
    TEST_ASSERT_EQUAL(0, b.heard.duplicates);
    // Дошло всё, кроме замеров после последней отправки (меньше минуты).
    TEST_ASSERT_TRUE(b.heard.samples <= measured && b.heard.samples >= measured - 7);
    // Последний пакет: точное время, шаг 10 с.
    Header h;
    TEST_ASSERT_TRUE(decodeHeader(b.heard.last, b.heard.lastLen, h));
    TEST_ASSERT_TRUE((h.flags & flags::TimeExact) != 0);
    TEST_ASSERT_EQUAL(1, b.heard.last[kHeaderSize + 5]);  // шаг 1 × 10 с
}

// Проверка кода (21.12): плата сбросилась посреди сеанса (первый пакет
// подтверждён, второй передаётся). Память во сне уцелела - после сброса
// лист не повторяет номер пакета и не теряет замеры: до узла доходят все
// 61 замер новыми пакетами, ни один не отброшен как копия.
void test_reset_mid_session_keeps_seq_and_samples() {
    FakeTime t;
    FakeMedium medium{t};
    FakeClock lc{t, 5}, nc{t, 9};
    FakeRadio lr{medium, 0}, nr{medium, 1};
    FakeStorage st;
    medium.link(0, 1, -60);
    Config lcfg, ncfg;
    lcfg.deviceId = 50;
    ncfg.deviceId = 2;
    Node node(ncfg, nc, nr);
    node.begin();
    node.setRole(Role::Gateway);
    node.setUnixTime(1800000000UL);
    struct Count { int fresh = 0, dup = 0, samples = 0; } c;
    node.onPacket([](const ReceivedPacket& p, void* ctx) {
        Count& k = *static_cast<Count*>(ctx);
        if (p.header.type != PacketType::Data) return;
        if (p.result == RxResult::Duplicate) {
            ++k.dup;
            return;
        }
        ++k.fresh;
        k.samples += p.data[kHeaderSize + 6];  // число замеров в пакете
    }, &c);
    Leaf* leaf = new Leaf(lcfg, lc, lr, st);
    leaf->begin(1000, false, ResetReason::PowerOn);
    leaf->setSensors(kCodes, kWidths, 2);
    for (int i = 0; i < 60; ++i) {
        if (i) t.ms += 60000;
        const int32_t v[2] = {i, i};
        leaf->addMeasurement(v);
    }
    leaf->end();
    leaf->begin(leaf->nowSec(), false, ResetReason::DeepSleep);
    leaf->setSensors(kCodes, kWidths, 2);
    TEST_ASSERT_TRUE(leaf->startSession());
    for (int k = 0; k < 20000 && leaf->stats().acked == 0; ++k) {
        ++t.ms;
        medium.tick();
        node.loop();
        leaf->loop();
    }
    for (int k = 0; k < 2000 && leaf->stats().transmissions < 2; ++k) {
        ++t.ms;
        medium.tick();
        node.loop();
        leaf->loop();
    }
    TEST_ASSERT_EQUAL(1, leaf->stats().acked);
    TEST_ASSERT_EQUAL(2, leaf->stats().transmissions);
    for (int k = 0; k < 3000; ++k) {  // второй пакет долетел, ответа лист уже не ждёт
        ++t.ms;
        medium.tick();
        node.loop();
    }
    delete leaf;  // сброс: оперативная память пропала, память во сне - нет

    Leaf again(lcfg, lc, lr, st);
    TEST_ASSERT_TRUE(again.begin(5000, false, ResetReason::Other) == LeafState::LoadResult::Restored);
    again.setSensors(kCodes, kWidths, 2);
    t.ms += 60000;
    const int32_t v[2] = {99, 99};
    again.addMeasurement(v);
    TEST_ASSERT_TRUE(again.startSession());
    for (int k = 0; k < 40000 && again.running(); ++k) {
        ++t.ms;
        medium.tick();
        node.loop();
        again.loop();
    }
    TEST_ASSERT_TRUE(again.result() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(0, again.state().count());
    TEST_ASSERT_EQUAL(0, c.dup);
    TEST_ASSERT_TRUE(c.samples >= 61);  // второй пакет мог дойти и до сброса
}

// T1: радио отказало при передаче - лист считает ошибку и повторяет;
// замеры доходят со второй попытки.
void test_radio_send_error_retried() {
    Bench b;
    b.wake();
    b.measure(2);
    b.leafRadio.failSends = 1;
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(1, b.leaf->stats().txErrors);
    TEST_ASSERT_EQUAL(0, b.leaf->state().count());
    TEST_ASSERT_EQUAL(2, b.heard.samples);
}

// Проверка 8в (22.12): при T_зам 5 с время в пакете уходило на 5 с, а в
// пакет входило по 2 замера. Период меньше 10 с поднимается до 10 с, и
// накопленное уходит одним пакетом.
void test_min_measure_period() {
    Config c;
    c.measurePeriodMs = 5000;
    Bench b(c);
    b.wake(1000, true);
    for (int i = 0; i < 6; ++i) {
        b.measure(1);
        TEST_ASSERT_EQUAL(1000 + 10 * (i + 1), b.leaf->nextMeasureSec());
        b.t.ms += 10000;
    }
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(1, b.heard.dataPackets);
    TEST_ASSERT_EQUAL(6, b.heard.samples);
}

// Чужой пакет, услышанный между попытками, не забран из радио - канал для
// радио «занят» (platform.h). Лист его забирает и передаёт, а не ждёт зря.
void test_unread_packet_does_not_block() {
    Bench b;
    b.wake(1000, true);
    b.measure(1);
    const uint8_t junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    b.leafRadio.deliver(junk, sizeof junk, -50);
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(0, b.leaf->stats().channelBusy);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_no_value_encoding);
    RUN_TEST(test_ack_erases_and_sets_time);
    RUN_TEST(test_min_measure_period);
    RUN_TEST(test_unread_packet_does_not_block);
    RUN_TEST(test_no_gateway_keeps_measurements);
    RUN_TEST(test_backlog_goes_in_portions);
    RUN_TEST(test_no_answer_retries);
    RUN_TEST(test_lost_ack_retry_same_seq);
    RUN_TEST(test_slow_send_waits_full_ack_time);
    RUN_TEST(test_channel_busy_gives_up);
    RUN_TEST(test_split_into_packets);
    RUN_TEST(test_full_buffer_waits_after_failure);
    RUN_TEST(test_sixteen_sensors);
    RUN_TEST(test_battery);
    RUN_TEST(test_next_send_time);
    RUN_TEST(test_survives_sleep);
    RUN_TEST(test_foreign_ack_ignored);
    RUN_TEST(test_measure_schedule_grid);
    RUN_TEST(test_next_wake);
    RUN_TEST(test_time_set_moves_schedule);
    RUN_TEST(test_sleep_cycle_like_example);
    RUN_TEST(test_reset_mid_session_keeps_seq_and_samples);
    RUN_TEST(test_radio_send_error_retried);
    return UNITY_END();
}
