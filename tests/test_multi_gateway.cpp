// Усложнённый показ (пример MultiGateway): три платы, каждая - узел или шлюз,
// смотря по тому, отвечает ли ей сервер. Плюс лист и узел без сервера (матрица).
// Все слышат всех, свои замеры шлют все три. Запуск: tests/run_tests.bat
#include <stdio.h>
#include <string.h>

#include <map>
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

constexpr uint32_t kUnix = 1800000000UL;
constexpr uint16_t kCodes[] = {1};
constexpr uint8_t kWidths[] = {2};
constexpr int kGw = 3;       // платы 1..3
constexpr int kMatrix = 4;   // только узел
constexpr uint32_t kRetryMs = 60000;

// Один сервер на все шлюзы: повторы пакетов отсеивает, команду выдаёт тому,
// кто первый спросил, и повторяет, пока нет результата.
struct Server {
    FakeTime& t;
    std::set<uint32_t> seen;           // устройство и номер пакета
    std::map<uint16_t, int> results;   // номер команды - сколько разных результатов
    int copies = 0;
    struct Cmd { uint16_t target, id; uint32_t handedMs; bool handed; };
    std::map<uint16_t, Cmd> cmds;
    uint16_t seq = 1;

    void queue(uint16_t target, uint16_t id) { cmds[id] = {target, id, 0, false}; }
    bool has(uint16_t dev, uint16_t s) const { return seen.count(uint32_t(dev) << 16 | s) != 0; }
};

struct Link : IServerLink {
    Server* s = nullptr;
    bool up = true;
    bool dropReply = false;  // запрос дошёл, ответ пропал вместе с Wi-Fi
    bool connected() override { return up; }
    int postUplink(const char* json, size_t) override {
        for (const char* p = strstr(json, "\"data\""); p != nullptr; p = strstr(p + 1, "\"data\"")) {
            const char* b = p + 8;
            uint8_t buf[kMaxPacket];
            const int n = base64::decode(b, static_cast<size_t>(strchr(b, '"') - b), buf, sizeof buf);
            Header h;
            if (n <= 0 || !decodeHeader(buf, static_cast<size_t>(n), h)) continue;
            if (!s->seen.insert(uint32_t(h.device) << 16 | h.seq).second) {
                ++s->copies;
                continue;
            }
            CommandResult r;
            if (decodeCommandResult(buf, static_cast<size_t>(n), h, r)) {
                ++s->results[r.commandId];
                s->cmds.erase(r.commandId);
            }
        }
        return dropReply ? -1 : 200;
    }
    int getDownlink(const char*, char* out, size_t cap, size_t& outLen) override {
        size_t pos = static_cast<size_t>(snprintf(out, cap, "{\"packets\":["));
        int n = 0;
        for (auto& e : s->cmds) {
            Server::Cmd& c = e.second;
            if (n >= 4 || (c.handed && s->t.ms - c.handedMs < kRetryMs)) continue;
            c.handed = true;
            c.handedMs = s->t.ms;
            Header h;
            h.type = PacketType::Command;
            h.net = Config().netId;
            h.role = Role::Gateway;
            h.device = 0xFFFE;
            h.seq = s->seq++;
            h.hops = 4;
            Command cmd;
            cmd.target = c.target;
            cmd.id = c.id;
            cmd.ttlMin = 1;
            cmd.code = 70;
            uint8_t pkt[kMaxPacket];
            char b64[400];
            base64::encode(pkt, encodeCommand(h, cmd, pkt, sizeof pkt), b64, sizeof b64);
            pos += static_cast<size_t>(snprintf(out + pos, cap - pos, "%s{\"id\":%u,\"data\":\"%s\"}", n++ ? "," : "", c.id, b64));
        }
        pos += static_cast<size_t>(snprintf(out + pos, cap - pos, "]}"));
        outLen = pos;
        if (dropReply) {
            out[0] = 0;
            outLen = 0;
            return -1;
        }
        return 200;
    }
    uint32_t serverUnixTime() override { return kUnix + s->t.ms / 1000; }
    const char* name() const override { return "модель"; }
};

struct Stand {
    FakeTime t;
    FakeMedium medium{t};
    Server server{t, {}, {}, 0, {}, 1};
    FakeClock* clock[5];
    FakeRadio* radio[5];
    Node* node[5] = {};
    Link link[5];
    Uplink* up[5] = {};
    DownlinkParser* parser[5] = {};
    Gateway* gw[5] = {};
    FakeStorage storage;
    Leaf* leaf;
    std::set<uint32_t> sent;           // свои замеры плат 1..3
    std::map<uint16_t, int> executed;  // номер команды - сколько раз выполнена
    uint32_t leafDueMs = 0, ownDueMs[5] = {};
    int leafSessions = 0, leafDelivered = 0;

    explicit Stand(uint32_t seed, uint8_t onlineMask) {
        Config lc;
        lc.deviceId = 50;
        clock[0] = new FakeClock(t, 3 + seed);
        radio[0] = new FakeRadio(medium, 0);
        leaf = new Leaf(lc, *clock[0], *radio[0], storage);
        auto run = [](const Command& c, CommandReply&, void* ctx) {
            ++static_cast<Stand*>(ctx)->executed[c.id];
            return true;
        };
        leaf->onCommand(run, this);
        for (int i = 1; i <= kMatrix; ++i) {
            Config cfg;
            cfg.deviceId = static_cast<uint16_t>(i);
            cfg.pollPeriodMs = 5000;
            clock[i] = new FakeClock(t, 500 + 31 * i + 1000 * seed);
            radio[i] = new FakeRadio(medium, i);
            node[i] = new Node(cfg, *clock[i], *radio[i]);
            node[i]->begin();
            node[i]->onCommand(run, this);
            if (i > kGw) continue;
            link[i].s = &server;
            link[i].up = online(onlineMask, i);
            up[i] = new Uplink(cfg);
            parser[i] = new DownlinkParser();
            gw[i] = new Gateway(cfg, *clock[i], *node[i], link[i], *up[i], *parser[i]);
            gw[i]->begin();
            node[i]->onPacket([](const ReceivedPacket& p, void* c) { static_cast<Gateway*>(c)->onReceived(p); }, gw[i]);
            ownDueMs[i] = 5000 + 7000 * i;
        }
        for (int a = 0; a <= kMatrix; ++a)
            for (int b = a + 1; b <= kMatrix; ++b) medium.link(a, b, -60);
    }
    ~Stand() {
        for (int i = 1; i <= kMatrix; ++i) {
            delete gw[i];
            delete parser[i];
            delete up[i];
            delete node[i];
        }
        delete leaf;
        for (int i = 0; i <= kMatrix; ++i) {
            delete radio[i];
            delete clock[i];
        }
    }
    static bool online(uint8_t mask, int i) { return (mask >> (i - 1)) & 1; }
    void setOnline(uint8_t mask) {
        for (int i = 1; i <= kGw; ++i) link[i].up = online(mask, i);
    }
    void ownMeasurement(int i) {
        const Header h = node[i]->newHeader(PacketType::Data);
        DataPacketWriter w;
        w.begin(h, kBatteryMains, 0, 30, 1);
        const int32_t v = static_cast<int32_t>(t.ms / 1000 % 30000);
        w.addSensor(1, 2, &v);
        if (gw[i]->sendOwn(w.data(), w.size())) sent.insert(uint32_t(i) << 16 | h.seq);
    }
    void run(uint32_t ms) {
        for (uint32_t k = 0; k < ms; ++k) {
            ++t.ms;
            medium.tick();
            for (int i = 1; i <= kMatrix; ++i) node[i]->loop();
            for (int i = 1; i <= kGw; ++i) {
                gw[i]->loop();
                if (static_cast<int32_t>(t.ms - ownDueMs[i]) >= 0) {
                    ownDueMs[i] = t.ms + 30000;
                    ownMeasurement(i);
                }
            }
            if (leaf->running()) {
                leaf->loop();
                if (!leaf->running() && leaf->result() == SessionResult::Delivered) ++leafDelivered;
            } else if (static_cast<int32_t>(t.ms - leafDueMs) >= 0) {
                leafDueMs = t.ms + 30000;
                leaf->begin(30, false, ResetReason::DeepSleep);
                leaf->setSensors(kCodes, kWidths, 1);
                const int32_t v[1] = {2200};
                leaf->addMeasurement(v);
                if (leaf->startSession()) ++leafSessions;
            }
        }
    }
    size_t missing() const {
        size_t n = 0;
        for (uint32_t id : sent) n += server.seen.count(id) == 0;
        return n;
    }
};

}  // namespace

// От 0 до 3 шлюзов: роли ровно у тех, кому отвечает сервер; замеры доходят,
// если есть хоть один шлюз; команды каждому устройству выполнены один раз.
void test_any_set_of_gateways() {
    for (uint8_t mask = 0; mask < 8; ++mask) {
        Stand s(mask + 1, mask);
        s.run(70000);
        for (int i = 1; i <= kGw; ++i) TEST_ASSERT_EQUAL(Stand::online(mask, i), s.gw[i]->isGateway());
        for (uint16_t dev : {1, 2, 3, 4, 50}) s.server.queue(dev, static_cast<uint16_t>(100 + dev));
        s.run(mask == 0 ? 110000 : 200000);
        if (mask == 0) {
            TEST_ASSERT_EQUAL(0, s.server.seen.size());
            TEST_ASSERT_EQUAL(5, s.server.cmds.size());
            s.setOnline(2);  // появился один - накопленное дошло
            s.run(200000);
        }
        s.run(10000);
        printf("  маска %u: своих %u, не дошло %u, копий отсеяно %d, лист %d из %d\n", mask, (unsigned)s.sent.size(),
               (unsigned)s.missing(), s.server.copies, s.leafDelivered, s.leafSessions);
        TEST_ASSERT_TRUE(s.missing() <= 1);  // последний мог ещё ехать
        TEST_ASSERT_EQUAL(0, s.server.cmds.size());
        for (uint16_t dev : {1, 2, 3, 4, 50}) TEST_ASSERT_EQUAL(1, s.executed[static_cast<uint16_t>(100 + dev)]);
    }
}

// Без единого шлюза 8 минут: очередь платы (N_шл) полна, пропало только самое
// старое - последние пакеты всех плат после возвращения сервера дошли.
void test_long_blackout_loses_only_oldest() {
    Stand s(11, 0);
    s.run(480000);
    s.setOnline(1);
    s.run(150000);
    TEST_ASSERT_TRUE(s.missing() > 0);
    for (int i = 1; i <= kGw; ++i) {
        bool seen = false;  // после первого дошедшего пакета платы пропусков нет
        for (uint32_t id : s.sent) {
            if (static_cast<int>(id >> 16) != i) continue;
            const bool got = s.server.seen.count(id) != 0;
            if (seen && id != *s.sent.rbegin()) TEST_ASSERT_TRUE(got);
            seen = seen || got;
        }
        TEST_ASSERT_TRUE(seen);
    }
}

// Шлюзы меняются каждые 10-100 секунд, иногда пропадают все, иногда рвутся
// посреди ответа сервера. В конце все на связи: всё дошло, команды по разу.
void test_gateways_flap() {
    for (uint32_t seed = 1; seed <= 3; ++seed) {
        Stand s(seed, 7);
        uint32_t r = seed * 2654435761u;
        uint16_t id = 1;
        for (int k = 0; k < 40; ++k) {
            r ^= r << 13; r ^= r >> 17; r ^= r << 5;
            s.setOnline(static_cast<uint8_t>(r % 8));
            for (int i = 1; i <= kGw; ++i) s.link[i].dropReply = (r >> (8 + 2 * i)) % 4 == 0;
            static const uint16_t kDevs[] = {1, 2, 3, 4, 50};
            s.server.queue(kDevs[k % 5], id++);
            s.run(10000 + (r >> 8) % 90000);
        }
        s.setOnline(7);
        for (int i = 1; i <= kGw; ++i) s.link[i].dropReply = false;
        s.run(400000);
        int twice = 0;
        for (auto& e : s.executed) twice += e.second != 1;
        printf("  зерно %u: своих %u, не дошло %u, команд %u, не один раз %d, ждут %u, лист %d из %d\n", (unsigned)seed,
               (unsigned)s.sent.size(), (unsigned)s.missing(), (unsigned)s.executed.size(), twice,
               (unsigned)s.server.cmds.size(), s.leafDelivered, s.leafSessions);
        TEST_ASSERT_TRUE(s.missing() * 100 <= s.sent.size() * 5);  // цель - не больше 5 %
        TEST_ASSERT_EQUAL(0, twice);
        TEST_ASSERT_EQUAL(40, s.executed.size());
        TEST_ASSERT_EQUAL(0, s.server.cmds.size());
        for (int i = 1; i <= kGw; ++i) TEST_ASSERT_TRUE(s.gw[i]->isGateway());
    }
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_any_set_of_gateways);
    RUN_TEST(test_long_blackout_loses_only_oldest);
    RUN_TEST(test_gateways_flap);
    return UNITY_END();
}
