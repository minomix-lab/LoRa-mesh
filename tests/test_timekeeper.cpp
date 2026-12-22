// Проверки времени (timekeeper.h, правила времени в node и leaf):
// по одной на каждый сценарий Т-01..Т-08 и З-09, плюс правила Timekeeper.
// Т-01 и Т-02 со стороны шлюза - ещё и в test_gateway.cpp
// (test_time_from_server_and_beacon, test_http_date).
// Запуск: tests/run_tests.bat
#include <string.h>

#include "check.h"
#include "fakes.h"

#include "leaf.h"
#include "node.h"
#include "payloads.h"
#include "timekeeper.h"

using namespace loramesh;
using namespace fake;

namespace {

constexpr uint32_t kUnix = 1800000000UL;  // 15.01.2027
constexpr uint16_t kCodes[] = {1, 2};
constexpr uint8_t kWidths[] = {2, 2};

// Маяк от шлюза с временем t.
size_t makeBeacon(uint32_t t, uint8_t* buf) {
    Beacon b;
    b.net = Config().netId;
    b.hops = 3;
    b.unixTime = t;
    return encodeBeacon(b, buf, kMaxPacket);
}

// Лист 0 и сосед 1 в общем эфире (как в test_leaf, короче).
struct LeafBench {
    FakeTime t;
    FakeMedium medium{t};
    FakeClock leafClock{t, 3}, nodeClock{t, 4};
    FakeRadio leafRadio{medium, 0}, nodeRadio{medium, 1};
    FakeStorage storage;
    Config cfg, nodeCfg;
    Leaf* leaf = nullptr;
    Node* node = nullptr;
    uint32_t events[16] = {};  // сколько раз было событие LeafEvent
    uint32_t lastDetail[16] = {};

    explicit LeafBench(bool nodeTime = true) {
        medium.link(0, 1, -60);
        cfg.deviceId = 50;
        cfg.measurePeriodMs = 60000;
        nodeCfg.deviceId = 2;
        nodeCfg.timeRequestOnStart = false;
        node = new Node(nodeCfg, nodeClock, nodeRadio);
        node->begin();
        node->setRole(Role::Gateway);
        if (nodeTime) node->setUnixTime(kUnix);
        newLeaf();
    }
    ~LeafBench() {
        delete node;
        delete leaf;
    }
    void newLeaf() {
        delete leaf;
        leaf = new Leaf(cfg, leafClock, leafRadio, storage);
        leaf->setListener(
            [](LeafEvent e, uint32_t d, void* c) {
                LeafBench* b = static_cast<LeafBench*>(c);
                ++b->events[static_cast<int>(e)];
                b->lastDetail[static_cast<int>(e)] = d;
            },
            this);
    }
    int count(LeafEvent e) const { return static_cast<int>(events[static_cast<int>(e)]); }
    void wake(uint32_t nowSec, bool exact) {
        newLeaf();
        leaf->begin(nowSec, exact, ResetReason::DeepSleep);
        leaf->setSensors(kCodes, kWidths, 2);
    }
    void measure() {
        const int32_t v[2] = {2300, 5000};
        leaf->addMeasurement(v);
    }
    void step() {
        ++t.ms;
        medium.tick();
        node->loop();
        if (leaf != nullptr && leaf->running()) leaf->loop();
    }
    SessionResult session() {
        if (!leaf->startSession()) return leaf->result();
        for (int k = 0; k < 20000 && leaf->running(); ++k) step();
        for (int k = 0; k < 1000; ++k) step();
        return leaf->result();
    }
};

// Несколько сетевых узлов в эфире, все слышат всех.
struct NodeBench {
    FakeTime t;
    FakeMedium medium{t};
    FakeClock* clock[4] = {};
    FakeRadio* radio[4] = {};
    Node* node[4] = {};
    int n;
    explicit NodeBench(int count, bool timeRequest = true) : n(count) {
        for (int i = 0; i < n; ++i) {
            Config c;
            c.deviceId = static_cast<uint16_t>(10 + i);
            c.timeRequestOnStart = timeRequest;
            clock[i] = new FakeClock(t, 100 + 13 * i);
            radio[i] = new FakeRadio(medium, i);
            node[i] = new Node(c, *clock[i], *radio[i]);
        }
        for (int i = 0; i < n; ++i)
            for (int j = i + 1; j < n; ++j) medium.link(i, j, -70);
    }
    ~NodeBench() {
        for (int i = 0; i < n; ++i) {
            delete node[i];
            delete radio[i];
            delete clock[i];
        }
    }
    void run(uint32_t ms) {
        for (uint32_t k = 0; k < ms; ++k) {
            ++t.ms;
            medium.tick();
            for (int i = 0; i < n; ++i) node[i]->loop();
        }
    }
};

}  // namespace

// --- Правила Timekeeper ---

void test_year_start_and_drift() {
    TEST_ASSERT_EQUAL_UINT32(0, yearStartUnix(1970));
    TEST_ASSERT_EQUAL_UINT32(946684800UL, yearStartUnix(2000));
    TEST_ASSERT_EQUAL_UINT32(1767225600UL, yearStartUnix(2026));
    TEST_ASSERT_EQUAL_UINT32(1798761600UL, yearStartUnix(2027));
    TEST_ASSERT_FALSE(validUnixTime(0, 2026));
    TEST_ASSERT_FALSE(validUnixTime(1767225599UL, 2026));
    TEST_ASSERT_TRUE(validUnixTime(1767225600UL, 2026));
    TEST_ASSERT_EQUAL_UINT32(36, driftErrorSec(3600, 10000));    // 1 % от часа
    TEST_ASSERT_EQUAL_UINT32(1, driftErrorSec(1, 1));            // вверх
    TEST_ASSERT_EQUAL_UINT32(0, driftErrorSec(0, 10000));
    TEST_ASSERT_EQUAL_UINT32(4294967UL, driftErrorSec(0xFFFFFFFFUL / 1000, 1000000));  // 100 %, без переполнения
}

// Источник лучше или такой же - принимается, хуже - нет; передача и
// полсекунды добавляются.
void test_quality_order_and_transit() {
    FakeTime t;
    FakeClock clock(t);
    Config cfg;
    Timekeeper tk(cfg, clock, 50);
    TEST_ASSERT_FALSE(tk.exact());
    TEST_ASSERT_EQUAL_UINT32(0, tk.nowSec());
    TEST_ASSERT_TRUE(tk.offer(kUnix, TimeQuality::Network, 600) == Timekeeper::Offer::Accepted);
    TEST_ASSERT_EQUAL_UINT32(kUnix + 1, tk.nowSec());  // 600 мс передачи + 500 мс
    TEST_ASSERT_TRUE(tk.quality() == TimeQuality::Network);
    TEST_ASSERT_TRUE(tk.offer(kUnix + 100, TimeQuality::Internet) == Timekeeper::Offer::Accepted);
    TEST_ASSERT_EQUAL(99, tk.lastCorrectionSec());
    TEST_ASSERT_TRUE(tk.offer(kUnix + 200, TimeQuality::Network) == Timekeeper::Offer::Worse);
    TEST_ASSERT_EQUAL_UINT32(kUnix + 100, tk.nowSec());
    t.ms += 5000;
    TEST_ASSERT_EQUAL_UINT32(kUnix + 105, tk.nowSec());
    // Переход millis через 2^32 не ломает часы.
    t.ms = 0xFFFFF000UL;
    const uint32_t before = tk.nowSec();
    t.ms += 0x2000;  // через ноль
    TEST_ASSERT_EQUAL_UINT32(before + 8, tk.nowSec());
}

// Назад - только после трёх согласных источников; вперёд - сразу.
void test_backward_needs_votes() {
    FakeTime t;
    FakeClock clock(t);
    Config cfg;
    Timekeeper tk(cfg, clock, 50);
    tk.offer(kUnix, TimeQuality::Network);
    TEST_ASSERT_TRUE(tk.offer(kUnix - 1000, TimeQuality::Network) == Timekeeper::Offer::WaitBackward);
    TEST_ASSERT_TRUE(tk.offer(kUnix - 500, TimeQuality::Network) == Timekeeper::Offer::WaitBackward);  // не согласен
    t.ms += 10000;
    TEST_ASSERT_TRUE(tk.offer(kUnix - 490, TimeQuality::Network) == Timekeeper::Offer::WaitBackward);
    TEST_ASSERT_TRUE(tk.offer(kUnix - 490, TimeQuality::Network) == Timekeeper::Offer::Accepted);
    TEST_ASSERT_EQUAL_UINT32(kUnix - 490, tk.nowSec());
    // Назад на 1-2 с - сразу (обычная поправка).
    TEST_ASSERT_TRUE(tk.offer(kUnix - 492, TimeQuality::Network) == Timekeeper::Offer::Accepted);
    // Вперёд - сразу.
    TEST_ASSERT_TRUE(tk.offer(kUnix + 5000, TimeQuality::Network) == Timekeeper::Offer::Accepted);
    // Из интернета - верим и назад.
    TEST_ASSERT_TRUE(tk.offer(kUnix, TimeQuality::Internet) == Timekeeper::Offer::Accepted);
}

// --- Сценарии ---

// Т-01: шлюз узнал время - маяк; сетевой узел подводит по нему часы, а
// лист получает это время в подтверждении от узла.
void test_T01_beacon_time_reaches_leaf() {
    LeafBench b(false);  // у соседа пока нет времени
    b.node->setRole(Role::Node);
    uint8_t buf[kMaxPacket];
    const size_t len = makeBeacon(kUnix, buf);
    b.nodeRadio.deliver(buf, len, -60);
    b.step();
    TEST_ASSERT_TRUE(b.node->hasTime());
    TEST_ASSERT_TRUE(b.node->time().quality() == TimeQuality::Network);
    TEST_ASSERT_TRUE(b.node->hasGatewayPath());
    b.wake(1000, false);
    b.measure();
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_TRUE(b.leaf->timeExact());
    const uint32_t now = b.leaf->nowSec();
    TEST_ASSERT_TRUE(now >= kUnix && now <= kUnix + 30);
}

// Т-02: службы времени нет - время сервера (уровень «из интернета»).
void test_T02_server_time_is_internet_quality() {
    FakeTime t;
    FakeClock clock(t);
    FakeMedium medium(t);
    FakeRadio radio(medium, 0);
    Config cfg;
    cfg.timeRequestOnStart = false;
    Node node(cfg, clock, radio);
    node.begin();
    node.setUnixTime(kUnix);  // так делает шлюз со временем сервера
    TEST_ASSERT_TRUE(node.time().quality() == TimeQuality::Internet);
    // Маяк другого шлюза (по сети) уже не перебивает.
    uint8_t buf[kMaxPacket];
    const size_t len = makeBeacon(kUnix + 500, buf);
    radio.deliver(buf, len, -60);
    node.loop();
    TEST_ASSERT_TRUE(node.unixTime() < kUnix + 10);
}

// Т-03 и З-09: точного времени нет - замеры уходят как «секунд назад»,
// без отметки «время точное»; лист работает как обычно.
void test_T03_no_time_relative() {
    LeafBench b(false);
    b.wake(1000, false);
    b.measure();
    b.t.ms += 30000;
    TEST_ASSERT_TRUE(b.leaf->startSession());
    b.step();  // собрал пакет
    b.step();  // передал
    // Пакет в эфире: флаг «время точное» снят, время - 30 с назад.
    TEST_ASSERT_TRUE(b.medium.lastLen > 0);
    Header h;
    TEST_ASSERT_TRUE(decodeHeader(b.medium.last, b.medium.lastLen, h));
    TEST_ASSERT_TRUE((h.flags & flags::TimeExact) == 0);
    const uint8_t* p = b.medium.last + kHeaderSize + 1;
    const uint32_t ago = p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
    TEST_ASSERT_EQUAL_UINT32(30, ago);
    for (int k = 0; k < 20000 && b.leaf->running(); ++k) b.step();
    TEST_ASSERT_TRUE(b.leaf->result() == SessionResult::Delivered);  // З-09: работа идёт
    TEST_ASSERT_FALSE(b.leaf->timeExact());
}

// Т-04: микросхема часов - сеть её не трогает при малом расхождении и
// подводит при расхождении больше Δt_доп.
void test_T04_rtc_chip() {
    LeafBench b;
    b.wake(kUnix + 60, true);  // микросхема спешит на минуту - допустимо
    b.leaf->setTimeSource(TimeQuality::Rtc);
    b.measure();
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_FALSE(b.leaf->timeChanged());
    TEST_ASSERT_EQUAL(0, b.count(LeafEvent::TimeSet));

    b.wake(kUnix + 3600, true);  // спешит на час - больше Δt_доп = 5 мин
    b.leaf->setTimeSource(TimeQuality::Rtc);
    b.measure();
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_TRUE(b.leaf->timeChanged());  // скетч переставит микросхему
    const uint32_t now = b.leaf->nowSec();
    TEST_ASSERT_TRUE(now >= kUnix && now <= kUnix + 60);
}

// Т-05: время раньше Y_мин (села батарейка микросхемы) - неточное.
void test_T05_before_min_year() {
    LeafBench b;
    b.wake(946684800UL, true);  // 2000 год, «точное»
    TEST_ASSERT_FALSE(b.leaf->timeExact());
    TEST_ASSERT_EQUAL(1, b.count(LeafEvent::TimeInvalid));
    b.measure();
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_TRUE(b.leaf->timeExact());  // время пришло из сети
    // И узел не принимает сбитое время из маяка.
    FakeTime t;
    FakeClock clock(t);
    Config cfg;
    Timekeeper tk(cfg, clock, 50);
    TEST_ASSERT_TRUE(tk.offer(1700000000UL, TimeQuality::Network) == Timekeeper::Offer::Invalid);
    TEST_ASSERT_FALSE(tk.set(1700000000UL, TimeQuality::Rtc));
    TEST_ASSERT_FALSE(tk.exact());
}

// Т-06: часы пришлось подвести больше чем на t_зад - время замеров с
// прошлой подводки пересчитано по прямой, расписание сдвинуто.
void test_T06_big_correction_recomputes() {
    LeafBench b;
    b.cfg.keepWithoutGateway = true;  // замеры должны остаться в буфере
    b.newLeaf();
    b.wake(kUnix, true);
    b.leaf->state().setLastSyncSec(kUnix);  // подводили только что
    // Часы платы «убежали»: через 1000 с по своим часам они спешат на 100 с.
    b.measure();                 // kUnix: ошибка 0
    b.t.ms += 500000;
    b.measure();                 // kUnix+500: ошибка ~50
    b.t.ms += 500000;            // свои kUnix+1000, на самом деле kUnix+900
    b.node->setUnixTime(kUnix + 900 - static_cast<uint32_t>(b.t.ms / 1000));  // узел знает правду
    const uint32_t nextMeasure = b.leaf->nextMeasureSec();
    b.medium.cut(0, 1);  // подтверждение придёт, а пакет не уйдёт на сервер - замеры останутся
    b.medium.cut(1, 0);
    // Подтверждение вручную, чтобы замеры остались в буфере.
    TEST_ASSERT_TRUE(b.leaf->startSession());
    b.step();
    b.step();
    const uint16_t seq = static_cast<uint16_t>(b.leaf->state().peekSeq() - 1);
    Header h;
    h.net = 1;
    h.type = PacketType::Ack;
    h.role = Role::Node;
    h.device = 50;
    Ack a;
    a.ackSeq = seq;
    a.unixTime = kUnix + 900;
    a.flags = ackflags::TimeExact;  // пути к шлюзу нет: замеры остаются (В-12)
    AckWriter w;
    TEST_ASSERT_TRUE(w.begin(h, a));
    b.leafRadio.deliver(w.data(), w.size(), -50);
    b.step();
    TEST_ASSERT_EQUAL(1, b.count(LeafEvent::TimeJump));
    TEST_ASSERT_TRUE(b.lastDetail[static_cast<int>(LeafEvent::TimeJump)] >= 99);
    TEST_ASSERT_EQUAL(2, b.leaf->state().count());
    TEST_ASSERT_EQUAL_UINT32(kUnix, b.leaf->state().at(0).time);  // сразу после подводки - без поправки
    const uint32_t t1 = b.leaf->state().at(1).time;
    TEST_ASSERT_TRUE(t1 >= kUnix + 449 && t1 <= kUnix + 451);  // 500 - 50
    TEST_ASSERT_TRUE(b.leaf->nextMeasureSec() + 99 <= nextMeasure);  // расписание сдвинуто назад
    TEST_ASSERT_EQUAL_UINT32(kUnix + 900, b.leaf->state().lastSyncSec());
}

// Т-07: лист долго без подводки - часы могли уйти больше Δt_доп: время
// неточное, замеры как «секунд назад»; подтверждение возвращает точность.
void test_T07_stale_clock() {
    LeafBench b;
    b.wake(kUnix, true);
    b.leaf->state().setLastSyncSec(kUnix);
    b.leaf->end();
    // Через 8 ч при 1 % ухода ошибка 288 с - ещё допустимо (5 мин).
    b.wake(kUnix + 8 * 3600, true);
    TEST_ASSERT_TRUE(b.leaf->timeExact());
    b.leaf->end();
    // Через 9 ч - 324 с: уже нет.
    b.wake(kUnix + 9 * 3600, true);
    TEST_ASSERT_FALSE(b.leaf->timeExact());
    TEST_ASSERT_EQUAL(1, b.count(LeafEvent::TimeStale));
    TEST_ASSERT_EQUAL_UINT32(324, b.lastDetail[static_cast<int>(LeafEvent::TimeStale)]);
    b.measure();
    TEST_ASSERT_TRUE((b.leaf->state().at(0).flags & LeafMeasurement::TimeExact) == 0);
    TEST_ASSERT_TRUE(b.session() == SessionResult::Delivered);
    TEST_ASSERT_TRUE(b.leaf->timeExact());
}

// Т-08: узел включился без времени - один запрос соседям; отвечает один
// сосед с точным временем (второй, услышав ответ, свой отменяет).
void test_T08_time_request_on_start() {
    NodeBench b(3);
    b.node[1]->setUnixTime(kUnix);  // у двух соседей время есть
    b.node[2]->setUnixTime(kUnix);
    for (int i = 0; i < 3; ++i) b.node[i]->begin();
    b.run(5000);
    TEST_ASSERT_TRUE(b.node[0]->hasTime());
    TEST_ASSERT_TRUE(b.node[0]->time().quality() == TimeQuality::Network);
    const uint32_t now = b.node[0]->unixTime();
    TEST_ASSERT_TRUE(now >= kUnix + 1 && now <= kUnix + 6);
    TEST_ASSERT_EQUAL(1, b.node[0]->stats().timeRequests);
    TEST_ASSERT_EQUAL(0, b.node[1]->stats().timeRequests);  // у них время было
    const uint32_t replies = b.node[1]->stats().timeReplies + b.node[2]->stats().timeReplies;
    const uint32_t cancelled = b.node[1]->stats().leafAcksCancelled + b.node[2]->stats().leafAcksCancelled;
    TEST_ASSERT_TRUE(replies >= 1);
    TEST_ASSERT_TRUE(replies - cancelled == 1);  // в эфир ушёл один ответ
    // Больше запросов не будет (один раз).
    b.run(60000);
    TEST_ASSERT_EQUAL(1, b.node[0]->stats().timeRequests);
}

// Т-08: никто не знает времени - запрос один, ответов нет, узел работает.
void test_T08_nobody_knows() {
    NodeBench b(2);
    for (int i = 0; i < 2; ++i) b.node[i]->begin();
    b.run(10000);
    TEST_ASSERT_EQUAL(1, b.node[0]->stats().timeRequests);
    TEST_ASSERT_EQUAL(1, b.node[1]->stats().timeRequests);
    TEST_ASSERT_EQUAL(0, b.node[0]->stats().timeReplies + b.node[1]->stats().timeReplies);
    TEST_ASSERT_FALSE(b.node[0]->hasTime());
}

// Запрос времени не передаётся дальше соседей (прыжков 0): цепочка
// 0 - 1 - 2, время у 1 и 2; дальний 2 запрос узла 0 не слышит и не отвечает.
void test_time_request_not_forwarded() {
    NodeBench b(3);
    b.medium.cut(0, 2);
    b.medium.cut(2, 0);
    b.node[1]->setUnixTime(kUnix);
    b.node[2]->setUnixTime(kUnix);
    for (int i = 0; i < 3; ++i) b.node[i]->begin();
    b.run(5000);
    TEST_ASSERT_TRUE(b.node[0]->hasTime());
    TEST_ASSERT_EQUAL(1, b.node[1]->stats().timeReplies);
    TEST_ASSERT_EQUAL(0, b.node[2]->stats().timeReplies);
    TEST_ASSERT_EQUAL(0, b.node[2]->forwardStats().forwarded);
    TEST_ASSERT_EQUAL(0, b.node[1]->forwardStats().forwarded);
}

// T1: время без правил (set), забыть время (clear); у часов без времени
// первое же время из сети принимается сразу; микросхема часов (Rtc)
// уступает сети, только если разошлась больше Δt_доп (Т-04).
void test_set_clear_and_rtc_tolerance() {
    FakeTime t;
    FakeClock clock(t);
    Config cfg;
    Timekeeper tk(cfg, clock, 50);
    TEST_ASSERT_TRUE(tk.set(1800000000UL, TimeQuality::Rtc));
    TEST_ASSERT_EQUAL_UINT32(1800000000UL, tk.nowSec());
    // Сеть в пределах Δt_доп - хуже часов, не принимается.
    TEST_ASSERT_TRUE(tk.offer(1800000000UL + cfg.timeToleranceSec - 1, TimeQuality::Network) ==
                     Timekeeper::Offer::Worse);
    // Дальше Δt_доп - часы сбились, верим сети.
    TEST_ASSERT_TRUE(tk.offer(1800000000UL + cfg.timeToleranceSec + 10, TimeQuality::Network) ==
                     Timekeeper::Offer::Accepted);
    tk.clear();
    TEST_ASSERT_FALSE(tk.exact());
    TEST_ASSERT_EQUAL_UINT32(0, tk.nowSec());
    TEST_ASSERT_TRUE(tk.offer(1800000500UL, TimeQuality::Network) == Timekeeper::Offer::Accepted);
    TEST_ASSERT_TRUE(tk.exact());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_year_start_and_drift);
    RUN_TEST(test_quality_order_and_transit);
    RUN_TEST(test_backward_needs_votes);
    RUN_TEST(test_T01_beacon_time_reaches_leaf);
    RUN_TEST(test_T02_server_time_is_internet_quality);
    RUN_TEST(test_T03_no_time_relative);
    RUN_TEST(test_T04_rtc_chip);
    RUN_TEST(test_T05_before_min_year);
    RUN_TEST(test_T06_big_correction_recomputes);
    RUN_TEST(test_T07_stale_clock);
    RUN_TEST(test_T08_time_request_on_start);
    RUN_TEST(test_T08_nobody_knows);
    RUN_TEST(test_time_request_not_forwarded);
    RUN_TEST(test_set_clear_and_rtc_tolerance);
    return UNITY_END();
}
