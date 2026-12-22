// Проверки сети из нескольких сетевых узлов (node.h): пакет растекается
// по общему «эфиру» (tests/fakes.h). Вторая часть - лист в сети: лист -
// узел - шлюз - заглушка сервера (leaf.h, gateway.h).
// Запуск: tests/run_tests.bat
#include <stdio.h>
#include <string.h>

#include <set>

#include "check.h"
#include "fakes.h"

#include "gateway.h"
#include "leaf.h"
#include "node.h"
#include "payloads.h"

using namespace loramesh;
using namespace fake;

namespace {

constexpr int kMax = FakeMedium::kMaxNodes;

// Сеть из n узлов: у каждого свои часы (своя случайность), радио и круг узла.
struct Net {
    FakeTime t;
    FakeMedium medium{t};
    int n;
    FakeClock* clock[kMax] = {};
    FakeRadio* radio[kMax] = {};
    Node* node[kMax] = {};
    Forwarder* fwd[kMax] = {};
    uint32_t got[kMax] = {};  // сколько раз узел принял пакет впервые

    struct Ctx {
        Net* net;
        int id;
    } ctx[kMax];

    explicit Net(int count, const Config& base = Config(), bool timeRequests = false) : n(count) {
        for (int i = 0; i < n; ++i) {
            Config cfg = base;
            cfg.deviceId = static_cast<uint16_t>(100 + i);
            // Здесь проверяется затопление: запрос времени при включении
            // (Т-08) добавил бы лишние передачи. Он проверяется отдельно.
            if (!timeRequests) cfg.timeRequestOnStart = false;
            clock[i] = new FakeClock(t, 1000 + 77 * i);
            radio[i] = new FakeRadio(medium, i);
            node[i] = new Node(cfg, *clock[i], *radio[i]);
            node[i]->begin();
            fwd[i] = &node[i]->forwarder();
            ctx[i] = {this, i};
            node[i]->onPacket(
                [](const ReceivedPacket& p, void* c) {
                    Ctx* x = static_cast<Ctx*>(c);
                    if (p.result == RxResult::Queued || p.result == RxResult::LastHop ||
                        p.result == RxResult::QueueFull)
                        ++x->net->got[x->id];
                },
                &ctx[i]);
        }
    }
    ~Net() {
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

    // Узел from отправляет свой пакет со счётчиком прыжков hops.
    void sendFrom(int from, uint8_t hops) {
        Header h = node[from]->newHeader(PacketType::TimeRequest);
        h.hops = hops;
        uint8_t buf[kMaxPacket];
        const size_t len = encodeTimeRequest(h, buf, sizeof(buf));
        node[from]->send(buf, len);
    }
};

}  // namespace

// Цепочка A-B-C-D: пакет от A доходит до D, каждый узел передал ровно 1 раз.
void test_chain_each_node_sends_once() {
    Net net(4);
    net.medium.link(0, 1);
    net.medium.link(1, 2);
    net.medium.link(2, 3);
    net.sendFrom(0, 4);
    net.run(5000);
    TEST_ASSERT_EQUAL(1, net.got[3]);
    for (int i = 0; i < 4; ++i) TEST_ASSERT_EQUAL(1, net.medium.txBy[i]);
    TEST_ASSERT_EQUAL(0, net.medium.collisions);
}

// Сетка 3x3 (соседи по горизонтали и вертикали): все получили пакет
// из угла, всего передач не больше 9.
void test_grid_3x3_all_receive() {
    Net net(9);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            const int i = r * 3 + c;
            if (c < 2) net.medium.link(i, i + 1, -70);
            if (r < 2) net.medium.link(i, i + 3, -70);
        }
    net.sendFrom(0, 4);
    net.run(10000);
    for (int i = 1; i < 9; ++i) TEST_ASSERT_EQUAL(1, net.got[i]);
    TEST_ASSERT_TRUE(net.medium.transmissions <= 9);
    for (int i = 0; i < 9; ++i) TEST_ASSERT_TRUE(net.medium.txBy[i] <= 1);
}

// Цепочка из 5 узлов при H_нач = 2: пакет проходит только 2 прыжка.
void test_hops_limit() {
    Net net(5);
    for (int i = 0; i < 4; ++i) net.medium.link(i, i + 1);
    net.sendFrom(0, 2);
    net.run(5000);
    TEST_ASSERT_EQUAL(1, net.got[1]);
    TEST_ASSERT_EQUAL(1, net.got[2]);
    TEST_ASSERT_EQUAL(0, net.got[3]);
    TEST_ASSERT_EQUAL(0, net.got[4]);
    TEST_ASSERT_EQUAL(0, net.medium.txBy[2]);  // узел 2 получил с последним прыжком
}

// Доля эфира у среднего узла исчерпана: передача откладывается
// и уходит, когда освобождается, пакет всё равно доходит.
void test_airtime_exhausted_defers() {
    Net net(3);
    net.medium.link(0, 1);
    net.medium.link(1, 2);
    net.fwd[1]->airtime().record(0, net.fwd[1]->airtime().budget());
    net.t.ms = 59 * 60000UL;  // израсходованное уйдёт в 60:00
    net.sendFrom(0, 4);
    net.run(30000);
    TEST_ASSERT_EQUAL(1, net.got[1]);
    TEST_ASSERT_EQUAL(0, net.got[2]);  // узел 1 молчит
    TEST_ASSERT_TRUE(net.fwd[1]->stats().airtimeDeferred >= 1);
    net.run(32000);
    TEST_ASSERT_EQUAL(1, net.got[2]);
    TEST_ASSERT_EQUAL(1, net.fwd[1]->stats().forwarded);
}

// Столкновение: B и C одновременно передают пакет A, у общего соседа D
// обе передачи портятся. Но E слышал B и передаёт позже - D получает от E.
//   A - B - E
//   |   |   |
//   C - D --+
void test_collision_other_path() {
    enum { A, B, C, D, E };
    Net net(5);
    net.medium.link(A, B, -60);
    net.medium.link(A, C, -60);
    net.medium.link(B, D, -60);
    net.medium.link(C, D, -60);
    net.medium.link(B, E, -60);
    net.medium.link(E, D, -60);
    // B и C услышат A одинаково и выберут одну паузу - заговорят вместе.
    net.clock[B]->setFixedRandom(100);
    net.clock[C]->setFixedRandom(100);
    net.clock[E]->setFixedRandom(1000000);  // E ждёт дольше всех
    net.sendFrom(A, 4);
    net.run(5000);
    TEST_ASSERT_TRUE(net.medium.collisions >= 1);
    TEST_ASSERT_EQUAL(1, net.got[D]);
    TEST_ASSERT_EQUAL(1, net.medium.txBy[E]);
}

// Как ручная проверка 3: три платы на одном столе слышат друг друга, но
// плата 3 в режиме «стою далеко» не слышит пакеты прямо от отправителя.
// Пакет 1 доходит до 3 через 2; номера пакетов узла идут подряд.
void test_desk_check_with_far_filter() {
    Net net(3);
    net.medium.link(0, 1);
    net.medium.link(1, 2);
    net.medium.link(0, 2);
    net.node[2]->setRxFilter(
        [](const uint8_t* data, size_t len, int16_t, void*) {
            Header h;
            return !decodeHeader(data, len, h) || h.hops < Config().initialHops;
        },
        nullptr);
    const Header h1 = net.node[0]->newHeader(PacketType::Data);
    const Header h2 = net.node[0]->newHeader(PacketType::Data);
    TEST_ASSERT_EQUAL(100, h1.device);
    TEST_ASSERT_EQUAL(static_cast<uint16_t>(h1.seq + 1), h2.seq);
    TEST_ASSERT_EQUAL(Config().initialHops, h1.hops);
    TEST_ASSERT_TRUE(h1.role == Role::Node);

    net.sendFrom(0, Config().initialHops);
    net.run(5000);
    TEST_ASSERT_EQUAL(1, net.got[2]);
    TEST_ASSERT_TRUE(net.node[2]->stats().filtered >= 1);
    TEST_ASSERT_EQUAL(1, net.fwd[1]->stats().forwarded);
    TEST_ASSERT_TRUE(net.node[1]->stats().radioPackets >= 2);  // пакет 1 и передача 3
}

// --- Лист в сети ---

namespace {

constexpr uint32_t kServerTime = 1798000000UL;  // время заглушки сервера
constexpr uint16_t kCodes[] = {1, 2};
constexpr uint8_t kWidths[] = {2, 2};

// Заглушка сервера: всё принимает, считает пакеты и значения первого датчика.
class FakeServer : public IServerLink {
public:
    int posts = 0;
    int packets = 0;  // сколько пакетов пришло во всех POST /uplink
    bool online = true;
    std::set<uint32_t> values;
    bool connected() override { return online; }
    int postUplink(const char* json, size_t) override {
        ++posts;
        for (const char* p = strstr(json, "\"data\""); p != nullptr; p = strstr(p + 1, "\"data\"")) {
            ++packets;
            const char* s = p + 8;  // после "data":"
            uint8_t buf[kMaxPacket];
            const int n = base64::decode(s, static_cast<size_t>(strchr(s, '"') - s), buf, sizeof(buf));
            DataSummary d;
            if (n > 0)
                decodeData(buf, static_cast<size_t>(n), [](uint16_t) -> uint8_t { return 2; }, d,
                           [](uint16_t code, uint8_t, uint32_t raw, void* c) {
                               if (code == 1) static_cast<std::set<uint32_t>*>(c)->insert(raw);
                           }, &values);
        }
        return 200;
    }
    int getDownlink(const char*, char* out, size_t cap, size_t& outLen) override {
        outLen = static_cast<size_t>(snprintf(out, cap, "{\"packets\":[]}"));
        return 200;
    }
    uint32_t serverUnixTime() override { return kServerTime; }
    const char* name() const override { return "заглушка"; }
};

// Лист 0, сетевые узлы 1..nodes, шлюз - последний (если есть).
struct LeafNet {
    FakeTime t;
    FakeMedium medium{t};
    int nodes;
    bool withGateway;
    FakeClock* clock[kMax] = {};
    FakeRadio* radio[kMax] = {};
    Node* node[kMax] = {};
    FakeStorage storage;
    Leaf* leaf = nullptr;
    FakeServer server;
    Uplink* uplink = nullptr;
    DownlinkParser* parser = nullptr;
    Gateway* gw = nullptr;

    LeafNet(int nodeCount, bool gateway, const Config& leafBase = Config())
        : nodes(nodeCount), withGateway(gateway) {
        Config lc = leafBase;
        lc.deviceId = 50;
        clock[0] = new FakeClock(t, 3);
        radio[0] = new FakeRadio(medium, 0);
        leaf = new Leaf(lc, *clock[0], *radio[0], storage);
        for (int i = 1; i <= nodes; ++i) {
            Config cfg;
            cfg.deviceId = static_cast<uint16_t>(i);
            clock[i] = new FakeClock(t, 500 + 31 * i);
            radio[i] = new FakeRadio(medium, i);
            node[i] = new Node(cfg, *clock[i], *radio[i]);
            node[i]->begin();
        }
        if (withGateway) {
            Config cfg;
            cfg.deviceId = static_cast<uint16_t>(nodes);
            uplink = new Uplink(cfg);
            parser = new DownlinkParser();
            gw = new Gateway(cfg, *clock[nodes], *node[nodes], server, *uplink, *parser);
            gw->begin();
            node[nodes]->onPacket([](const ReceivedPacket& p, void* c) {
                static_cast<Gateway*>(c)->onReceived(p);
            }, gw);
        }
    }
    ~LeafNet() {
        delete gw;
        delete parser;
        delete uplink;
        for (int i = 1; i <= nodes; ++i) delete node[i];
        delete leaf;
        for (int i = 0; i <= nodes; ++i) {
            delete radio[i];
            delete clock[i];
        }
    }

    void step() {
        ++t.ms;
        medium.tick();
        for (int i = 1; i <= nodes; ++i) node[i]->loop();
        if (gw != nullptr) gw->loop();
        if (leaf->running()) leaf->loop();
    }
    void run(uint32_t ms) {
        for (uint32_t k = 0; k < ms; ++k) step();
    }
    // Лист проснулся (время по своим часам) и сделал n замеров через минуту.
    void wakeAndMeasure(int n) {
        leaf->begin(100, false, ResetReason::DeepSleep);
        leaf->setSensors(kCodes, kWidths, 2);
        for (int i = 0; i < n; ++i) {
            if (i > 0) t.ms += 60000;
            const int32_t v[2] = {2200 + i, 4500 + i};
            leaf->addMeasurement(v);
        }
    }
    SessionResult session() {
        if (!leaf->startSession()) return leaf->result();
        for (int k = 0; k < 20000 && leaf->running(); ++k) step();
        return leaf->result();
    }
    uint32_t acksSent(int i) const {
        return node[i]->stats().leafAcks - node[i]->stats().leafAcksCancelled;
    }
};

}  // namespace

// Лист - узел - шлюз - сервер: замеры дошли до сервера и стёрты у листа,
// время листа - от сервера через маяк и подтверждение.
void test_leaf_node_gateway() {
    LeafNet net(2, true);
    net.medium.link(0, 1, -70);  // лист - узел
    net.medium.link(1, 2, -70);  // узел - шлюз
    net.run(3000);  // шлюз узнал время у сервера и разослал маяк
    TEST_ASSERT_TRUE(net.node[1]->hasGatewayPath());
    TEST_ASSERT_TRUE(net.node[1]->hasTime());

    net.wakeAndMeasure(3);
    TEST_ASSERT_TRUE(net.session() == SessionResult::Delivered);
    net.run(5000);
    TEST_ASSERT_EQUAL(0, net.leaf->state().count());
    TEST_ASSERT_TRUE(net.leaf->timeExact());
    TEST_ASSERT_TRUE(net.leaf->nowSec() >= kServerTime);
    TEST_ASSERT_EQUAL(1, net.gw->stats().queued);
    TEST_ASSERT_EQUAL(1, net.server.packets);
    TEST_ASSERT_EQUAL(1, net.acksSent(1));
    TEST_ASSERT_EQUAL(0, net.node[2]->stats().leafAcks);  // шлюз листа не слышит
}

// Подтверждение потеряно: лист повторил тот же пакет, узел ответил снова,
// на сервер пакет попал один раз (В-08, В-11).
void test_leaf_lost_ack() {
    LeafNet net(2, true);
    net.medium.link(0, 1, -70);
    net.medium.link(1, 2, -70);
    net.run(3000);
    net.wakeAndMeasure(2);
    const uint32_t forwardedBefore = net.node[1]->forwardStats().forwarded;  // маяк шлюза
    net.medium.cut(0, 1);  // лист не слышит узел: первое подтверждение пропадёт
    TEST_ASSERT_TRUE(net.leaf->startSession());
    for (int k = 0; k < 20000 && net.leaf->stats().retries == 0; ++k) net.step();
    net.medium.link(0, 1, -70);
    for (int k = 0; k < 20000 && net.leaf->running(); ++k) net.step();
    net.run(5000);
    TEST_ASSERT_TRUE(net.leaf->result() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(2, net.leaf->stats().transmissions);
    TEST_ASSERT_EQUAL(2, net.acksSent(1));
    // Пакет листа узел передал дальше один раз, повтор - нет.
    TEST_ASSERT_EQUAL(forwardedBefore + 1, net.node[1]->forwardStats().forwarded);
    TEST_ASSERT_EQUAL(1, net.gw->stats().queued);
    TEST_ASSERT_EQUAL(1, net.server.packets);
}

// Два соседа листа слышат друг друга: ответил один, второй, услышав
// чужое подтверждение, свой ответ отменил (Э-03).
// Лист с включённым «копить без шлюза» (по умолчанию выключено с Р1).
Config keepConfig() {
    Config c;
    c.keepWithoutGateway = true;
    return c;
}

void test_leaf_two_neighbours_one_answers() {
    for (int round = 0; round < 5; ++round) {  // разные сигналы и паузы
        LeafNet net(2, false, keepConfig());
        net.medium.link(0, 1, static_cast<int16_t>(-60 - 10 * round));
        net.medium.link(0, 2, -80);
        net.medium.link(1, 2, -70);
        net.clock[1]->setFixedRandom(round * 7);
        net.wakeAndMeasure(1);
        TEST_ASSERT_TRUE(net.session() == SessionResult::KeptNoGateway);
        net.run(3000);
        TEST_ASSERT_EQUAL(2, net.node[1]->stats().leafAcks + net.node[2]->stats().leafAcks);
        TEST_ASSERT_EQUAL(1, net.acksSent(1) + net.acksSent(2));
        TEST_ASSERT_EQUAL(1, net.leaf->stats().transmissions);
    }
}

// Шлюза в сети нет: сосед отвечает «пути к шлюзу нет», замеры остаются
// у листа (В-12) и уходят позже, когда шлюз появился.
void test_leaf_no_gateway_keeps() {
    LeafNet net(1, false, keepConfig());
    net.medium.link(0, 1, -70);
    net.wakeAndMeasure(3);
    TEST_ASSERT_TRUE(net.session() == SessionResult::KeptNoGateway);
    TEST_ASSERT_EQUAL(3, net.leaf->state().count());
    TEST_ASSERT_FALSE(net.node[1]->hasGatewayPath());

    // Маяк шлюза: теперь путь есть, следующий сеанс стирает замеры.
    Beacon b;
    b.net = 1;
    b.hops = 3;
    b.unixTime = kServerTime;
    uint8_t buf[kBeaconSize];
    encodeBeacon(b, buf, sizeof(buf));
    net.radio[1]->deliver(buf, sizeof(buf), -70);
    net.run(1000);
    TEST_ASSERT_TRUE(net.node[1]->hasGatewayPath());
    TEST_ASSERT_TRUE(net.session() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(0, net.leaf->state().count());

    // Через T_мая без маяков пути снова нет.
    net.t.ms += Config().beaconPeriodMs;
    TEST_ASSERT_FALSE(net.node[1]->hasGatewayPath());
}

// Р4: сервер пропал на 2 часа. Через t_зад шлюз отвечает «пути нет», лист
// (копит без шлюза) держит замеры у себя, а не в очереди шлюза, где они
// стёрлись бы через t_оч = 20 мин; сервер вернулся - дошли все до одного.
// (Пакет, принятый в первую минуту обрыва, шлюз ещё берёт себе.)
void test_two_hour_outage_loses_nothing() {
    LeafNet net(1, true, keepConfig());
    net.medium.link(0, 1, -70);  // лист - шлюз
    net.run(3000);
    net.leaf->begin(100, false, ResetReason::DeepSleep);
    net.leaf->setSensors(kCodes, kWidths, 2);
    int32_t made = 0;
    const auto cycle = [&]() {  // замер и сеанс раз в 5 минут
        for (int k = 0; k < 300; ++k) {
            net.t.ms += 999;
            net.step();
        }
        const int32_t v[2] = {1000 + made++, 1};
        net.leaf->addMeasurement(v);
        const SessionResult r = net.session();
        net.run(3000);
        return r;
    };
    for (int i = 0; i < 3; ++i) TEST_ASSERT_TRUE(cycle() == SessionResult::Delivered);
    net.server.online = false;
    for (int i = 0; i < 24; ++i) TEST_ASSERT_TRUE(cycle() == SessionResult::KeptNoGateway);
    TEST_ASSERT_EQUAL(24, net.leaf->state().count());
    net.server.online = true;
    // Накопленное уходит порциями по 2 пакета за сеанс (В-21).
    for (int i = 0; i < 12; ++i) TEST_ASSERT_TRUE(cycle() == SessionResult::Delivered);
    TEST_ASSERT_EQUAL(0, net.leaf->state().count());
    TEST_ASSERT_EQUAL(0, net.leaf->state().lostCount());
    TEST_ASSERT_EQUAL(made, net.server.values.size());
}

// Заряд ниже U_крит: радио листа не включалось, в эфире тихо (П-03).
void test_leaf_low_battery_silent() {
    Config c;
    c.readBatteryMv = []() -> uint16_t { return 3100; };
    LeafNet net(1, false, c);
    net.medium.link(0, 1, -70);
    net.wakeAndMeasure(2);
    TEST_ASSERT_TRUE(net.session() == SessionResult::BatteryCritical);
    net.leaf->end();
    TEST_ASSERT_EQUAL(0, net.radio[0]->begins);
    TEST_ASSERT_EQUAL(0, net.medium.transmissions);
    TEST_ASSERT_EQUAL(2, net.leaf->state().count());
}

// Проверка кода (21.12): маяк слышали один раз, шлюз пропал. Через 12 ч
// пути к шлюзу нет - и он не «оживает», когда часы платы (millis)
// переходят через 2^32 мс (49,7 суток): иначе лист стёр бы замеры (В-12).
void test_gateway_path_after_millis_wrap() {
    FakeTime t;
    FakeMedium medium{t};
    FakeClock clock{t, 3};
    FakeRadio radio{medium, 0};
    Config cfg;
    cfg.deviceId = 1;
    Node n(cfg, clock, radio);
    n.begin();
    Beacon bc;
    bc.net = cfg.netId;
    bc.hops = 3;
    bc.unixTime = 1800000000UL;
    uint8_t b[kBeaconSize];
    encodeBeacon(bc, b, sizeof b);
    radio.deliver(b, sizeof b, -60);
    n.loop();
    TEST_ASSERT_TRUE(n.hasGatewayPath());
    t.ms += cfg.beaconPeriodMs;
    n.loop();
    TEST_ASSERT_FALSE(n.hasGatewayPath());
    t.ms += 0xFFFFFFFFu - cfg.beaconPeriodMs + 1;  // всего ровно 2^32 мс после маяка
    TEST_ASSERT_FALSE(n.hasGatewayPath());
    n.loop();
    TEST_ASSERT_FALSE(n.hasGatewayPath());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_chain_each_node_sends_once);
    RUN_TEST(test_grid_3x3_all_receive);
    RUN_TEST(test_hops_limit);
    RUN_TEST(test_airtime_exhausted_defers);
    RUN_TEST(test_collision_other_path);
    RUN_TEST(test_desk_check_with_far_filter);
    RUN_TEST(test_leaf_node_gateway);
    RUN_TEST(test_leaf_lost_ack);
    RUN_TEST(test_leaf_two_neighbours_one_answers);
    RUN_TEST(test_leaf_no_gateway_keeps);
    RUN_TEST(test_two_hour_outage_loses_nothing);
    RUN_TEST(test_leaf_low_battery_silent);
    RUN_TEST(test_gateway_path_after_millis_wrap);
    return UNITY_END();
}
