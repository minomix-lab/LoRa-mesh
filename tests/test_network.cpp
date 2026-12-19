// Проверки сети из нескольких сетевых узлов (node.h): пакет растекается
// по общему «эфиру» (tests/fakes.h). Запуск: tests/run_tests.bat
#include "check.h"
#include "fakes.h"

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

    explicit Net(int count, const Config& base = Config()) : n(count) {
        for (int i = 0; i < n; ++i) {
            Config cfg = base;
            cfg.deviceId = static_cast<uint16_t>(100 + i);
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

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_chain_each_node_sends_once);
    RUN_TEST(test_grid_3x3_all_receive);
    RUN_TEST(test_hops_limit);
    RUN_TEST(test_airtime_exhausted_defers);
    RUN_TEST(test_collision_other_path);
    RUN_TEST(test_desk_check_with_far_filter);
    return UNITY_END();
}
