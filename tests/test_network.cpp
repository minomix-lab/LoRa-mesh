// Проверки сети из нескольких узлов: пакет растекается по общему «эфиру»
// (tests/fakes.h). Запуск: tests/run_tests.bat
#include "check.h"
#include "fakes.h"

#include "forwarder.h"
#include "payloads.h"

using namespace loramesh;
using namespace fake;

namespace {

constexpr int kMax = FakeMedium::kMaxNodes;

// Сеть из n узлов: у каждого свои часы (своя случайность), радио и затопление.
struct Net {
    FakeTime t;
    FakeMedium medium{t};
    int n;
    FakeClock* clock[kMax] = {};
    FakeRadio* radio[kMax] = {};
    Forwarder* fwd[kMax] = {};
    uint32_t got[kMax] = {};  // сколько раз узел принял пакет впервые

    explicit Net(int count, const Config& cfg = Config()) : n(count) {
        for (int i = 0; i < n; ++i) {
            clock[i] = new FakeClock(t, 1000 + 77 * i);
            radio[i] = new FakeRadio(medium, i);
            fwd[i] = new Forwarder(cfg, *clock[i], *radio[i]);
        }
    }
    ~Net() {
        for (int i = 0; i < n; ++i) {
            delete fwd[i];
            delete radio[i];
            delete clock[i];
        }
    }

    void run(uint32_t ms) {
        for (uint32_t k = 0; k < ms; ++k) {
            ++t.ms;
            medium.tick();
            for (int i = 0; i < n; ++i) {
                uint8_t buf[kMaxPacket];
                size_t len = sizeof(buf);
                int16_t rssi;
                float snr;
                while (radio[i]->receive(buf, len, rssi, snr)) {
                    const RxResult r = fwd[i]->onReceive(buf, len, rssi);
                    if (r == RxResult::Queued || r == RxResult::LastHop || r == RxResult::QueueFull)
                        ++got[i];
                    len = sizeof(buf);
                }
                fwd[i]->loop();
            }
        }
    }

    // Узел from отправляет свой пакет со счётчиком прыжков hops.
    void sendFrom(int from, uint16_t seq, uint8_t hops) {
        Header h;
        h.net = 1;
        h.type = PacketType::TimeRequest;
        h.role = Role::Node;
        h.device = static_cast<uint16_t>(100 + from);
        h.seq = seq;
        h.hops = hops;
        uint8_t buf[kMaxPacket];
        const size_t len = encodeTimeRequest(h, buf, sizeof(buf));
        fwd[from]->sendOwn(buf, len);
    }
};

}  // namespace

// Цепочка A-B-C-D: пакет от A доходит до D, каждый узел передал ровно 1 раз.
void test_chain_each_node_sends_once() {
    Net net(4);
    net.medium.link(0, 1);
    net.medium.link(1, 2);
    net.medium.link(2, 3);
    net.sendFrom(0, 1, 4);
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
    net.sendFrom(0, 1, 4);
    net.run(10000);
    for (int i = 1; i < 9; ++i) TEST_ASSERT_EQUAL(1, net.got[i]);
    TEST_ASSERT_TRUE(net.medium.transmissions <= 9);
    for (int i = 0; i < 9; ++i) TEST_ASSERT_TRUE(net.medium.txBy[i] <= 1);
}

// Цепочка из 5 узлов при H_нач = 2: пакет проходит только 2 прыжка.
void test_hops_limit() {
    Net net(5);
    for (int i = 0; i < 4; ++i) net.medium.link(i, i + 1);
    net.sendFrom(0, 1, 2);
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
    net.sendFrom(0, 1, 4);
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
    net.sendFrom(A, 1, 4);
    net.run(5000);
    TEST_ASSERT_TRUE(net.medium.collisions >= 1);
    TEST_ASSERT_EQUAL(1, net.got[D]);
    TEST_ASSERT_EQUAL(1, net.medium.txBy[E]);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_chain_each_node_sends_once);
    RUN_TEST(test_grid_3x3_all_receive);
    RUN_TEST(test_hops_limit);
    RUN_TEST(test_airtime_exhausted_defers);
    RUN_TEST(test_collision_other_path);
    return UNITY_END();
}
