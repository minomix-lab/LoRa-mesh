// Повтор на участке (hopRetries): команда идёт по цепочке
// шлюз 0 - узел 1 - узел 2 - матрица 3, в эфире теряется часть приёмов.
// Запуск: tests/run_tests.bat; таблица для сравнения настроек:
//   test_hop_retry.exe table 6 30   (6 - SF10, 21 - SF12; потери, %)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <vector>

#include "check.h"
#include "fakes.h"

#include "node.h"
#include "payloads.h"

using namespace loramesh;
using namespace fake;

namespace {

struct Chain {
    static constexpr int kMaxN = 5;
    FakeTime t;
    FakeMedium medium{t};
    int n;
    FakeClock* clock[kMaxN];
    FakeRadio* radio[kMaxN];
    Node* node[kMaxN];
    uint32_t shown = 0;    // когда матрица выполнила команду (0 - ещё нет)
    uint32_t executed = 0;
    uint32_t result = 0;   // когда результат пришёл к шлюзу

    Chain(int count, uint8_t hopRetries, uint32_t loss, uint32_t seed) : n(count) {
        medium.lossPercent = loss;
        medium.lossSeed = seed * 7919 + 1;
        for (int i = 0; i < n; ++i) {
            Config c;
            applyRange(c, true);
            c.hopRetries = hopRetries;
            c.timeRequestOnStart = false;
            c.deviceId = static_cast<uint16_t>(10 + i);
            clock[i] = new FakeClock(t, seed * 131 + 77 * i + 1);
            radio[i] = new FakeRadio(medium, i);
            node[i] = new Node(c, *clock[i], *radio[i]);
            node[i]->begin();
            if (i > 0) medium.link(i - 1, i, -100);
        }
        node[0]->setRole(Role::Gateway);
        node[n - 1]->onCommand(
            [](const Command&, CommandReply&, void* x) {
                Chain* c = static_cast<Chain*>(x);
                if (c->shown == 0) c->shown = c->t.ms;
                ++c->executed;
                return true;
            },
            this);
        node[0]->onPacket(
            [](const ReceivedPacket& p, void* x) {
                Chain* c = static_cast<Chain*>(x);
                if (p.header.type == PacketType::CommandResult && c->result == 0) c->result = c->t.ms;
            },
            this);
    }
    ~Chain() {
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
    // Как сервер: та же команда, новый номер пакета.
    void send() {
        Header h = node[0]->newHeader(PacketType::Command);
        Command c;
        c.target = static_cast<uint16_t>(10 + n - 1);
        c.id = 7;
        c.code = 80;
        c.value = reinterpret_cast<const uint8_t*>("room 365");
        c.valueLen = 8;
        uint8_t buf[kMaxPacket];
        node[0]->send(buf, encodeCommand(h, c, buf, sizeof buf));
    }
};

struct Summary {
    int in20 = 0, in60 = 0, confirmed = 0;
    uint32_t median = 0, tx = 0;
};

Summary trial(int n, uint8_t hopRetries, uint32_t loss, int runs, uint32_t serverRetryMs = 20000) {
    Summary s;
    std::vector<uint32_t> at;
    for (int r = 0; r < runs; ++r) {
        Chain c(n, hopRetries, loss, r + 1);
        for (uint32_t t = 0; t < 120000; t += serverRetryMs) {
            if (c.result == 0) c.send();
            c.run(serverRetryMs);
        }
        const uint32_t shown = c.shown ? c.shown : 999999;
        at.push_back(shown);
        s.in20 += shown <= 20000;
        s.in60 += shown <= 60000;
        s.confirmed += c.result != 0;
        s.tx += c.medium.transmissions;
    }
    std::sort(at.begin(), at.end());
    s.median = at[at.size() / 2];
    s.tx /= runs;
    return s;
}

}  // namespace

// Без потерь повторов нет: соседи слышат, что пакет ушёл дальше.
void test_no_loss_no_repeats() {
    Chain c(4, 3, 0, 1);
    c.send();
    c.run(20000);
    TEST_ASSERT_EQUAL(1, c.executed);
    TEST_ASSERT_TRUE(c.result != 0);
    for (int i = 0; i < 4; ++i) TEST_ASSERT_EQUAL(0, c.node[i]->forwarder().stats().hopRetries);
}

// Сосед не слышит: повторов ровно hopRetries, потом место в очереди свободно.
void test_repeats_are_limited() {
    Chain c(2, 3, 100, 1);
    c.send();
    c.run(30000);
    TEST_ASSERT_EQUAL(4, c.medium.txBy[0]);
    TEST_ASSERT_EQUAL(0, c.node[0]->forwarder().queued());
}

// Шлюз услышал результат, а эха команды - нет: команда дошла, повторов нет.
void test_result_stops_repeats() {
    Chain c(2, 3, 0, 1);
    c.send();
    c.run(700);  // команда ушла и принята, матрица отвечает
    TEST_ASSERT_EQUAL(1, c.executed);
    Header h;
    h.net = 1;
    h.type = PacketType::CommandResult;
    h.role = Role::Node;
    h.device = 11;
    h.seq = 999;
    h.hops = 1;  // сам результат шлюз дальше не передаёт
    CommandResult r;
    r.commandId = 7;
    uint8_t buf[kMaxPacket];
    const size_t n = encodeCommandResult(h, r, buf, sizeof buf);
    TEST_ASSERT_EQUAL(1, c.node[0]->forwarder().queued());  // ждёт эха
    c.medium.cut(0, 1);
    c.node[0]->forwarder().onReceive(buf, n, -60);
    c.run(20000);
    TEST_ASSERT_EQUAL(0, c.node[0]->forwarder().stats().hopRetries);
}

// Эфир портит половину приёмов: команда выполнена один раз, хотя пришла не раз.
void test_command_runs_once() {
    for (uint32_t seed = 1; seed <= 20; ++seed) {
        Chain c(4, 3, 40, seed);
        for (int k = 0; k < 4; ++k) {
            c.send();
            c.run(20000);
        }
        TEST_ASSERT_TRUE(c.executed <= 1);
    }
}

// Главное: с повтором на участке текст появляется заметно чаще.
void test_better_delivery_on_bad_links() {
    const Summary off = trial(4, 0, 40, 60), on = trial(4, 3, 40, 60);
    TEST_ASSERT_TRUE(on.in20 > off.in20 + 20);
    TEST_ASSERT_TRUE(on.confirmed >= off.confirmed);
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "table") == 0) {
        // table <6 - SF10, 21 - SF12> <потери, %>: части можно считать одновременно.
        FakeMedium::airScale = argc > 2 ? atoi(argv[2]) : 6;
        const uint32_t loss = argc > 3 ? atoi(argv[3]) : 30;
        const uint32_t again = FakeMedium::airScale == 6 ? 20000 : 60000;
        for (int n = 3; n <= 4; ++n)
            for (uint8_t hr : {0, 3}) {
                const Summary s = trial(n, hr, loss, 100, again);
                printf("air x%-2u boards %d loss %2u%% repeats %u: shown in 20 s %3d%%, in 60 s %3d%%, "
                       "median %6.1f s, confirmed %3d%%, tx %u\n",
                       FakeMedium::airScale, n, loss, hr, s.in20, s.in60, s.median / 1000.0, s.confirmed, s.tx);
            }
        return 0;
    }
    FakeMedium::airScale = 6;
    RUN_TEST(test_no_loss_no_repeats);
    RUN_TEST(test_repeats_are_limited);
    RUN_TEST(test_result_stops_repeats);
    RUN_TEST(test_command_runs_once);
    RUN_TEST(test_better_delivery_on_bad_links);
    return UNITY_END();
}
