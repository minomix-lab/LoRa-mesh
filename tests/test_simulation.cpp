// T3. Большая симуляция сети: случайная сеть листов, узлов и шлюзов,
// заглушка сервера в памяти, часы модельного времени, потери в эфире,
// перезагрузки, обрыв связи шлюза с сервером, команды каждому листу.
//
// Итоговые правила (инварианты), которые должны держаться всегда:
// 1. каждый замер дошёл до сервера, или лежит в памяти листа, или стёрт
//    листом при переполнении буфера (он это считает), или был принят
//    шлюзом и пропал у него (обрыв дольше t_оч, перезагрузка шлюза) -
//    необъяснённых пропаж нет;
// 2. ни один узел не превысил долю эфира D за любой час;
// 3. ни один узел не передал дальше один и тот же пакет дважды;
// 4. каждая команда выполнена листом не больше одного раза.
// И цифры для защиты: доля доставленных замеров, передач на замер,
// наибольшая доля эфира у узла.
//
// Запуск: tests/run_tests.bat - короткий вариант (20 устройств, 6 часов,
// 3 зерна). Полный (20-50 устройств, сутки, 10 зёрен):
//   test_simulation.exe full        (собрать с -O2, идёт около получаса)
//   test_simulation.exe one <зерно> <устройств> <часов> [keep]
//   (keep - листы копят замеры без шлюза, keepWithoutGateway)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <map>
#include <set>
#include <vector>

#include "check.h"
#include "fakes.h"

#include "gateway.h"
#include "leaf.h"
#include "leaf_state.h"
#include "node.h"
#include "payloads.h"
#include "uplink.h"

using namespace loramesh;
using namespace fake;

namespace {

constexpr uint32_t kUnix = 1800000000UL;
constexpr uint16_t kCodes[] = {1, 2};
constexpr uint8_t kWidths[] = {2, 2};
constexpr uint16_t kUserCommand = 64;      // команда разработчика: лист её считает
constexpr uint32_t kRetryMs = 30 * 60000;  // t_хран: сервер повторяет команду без результата
constexpr uint32_t kSilentGatewayMs = 2 * 60000;  // шлюз столько не спрашивал - он не работает
constexpr uint32_t kHourMs = 3600000UL;

uint32_t g_rng = 1;
uint32_t rnd() {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}
uint32_t rnd(uint32_t n) { return n ? rnd() % n : 0; }

uint8_t widthOf(uint16_t code) { return code == 1 || code == 2 ? 2 : 0; }

struct Sim;

// Радио, которое запоминает каждую передачу: доля эфира и передачи дальше.
class SimRadio : public FakeRadio {
public:
    SimRadio(FakeMedium& m, int id, Sim& sim) : FakeRadio(m, id), id_(id), sim_(sim) {}
    int send(const uint8_t* data, size_t len) override;

private:
    int id_;
    Sim& sim_;
};

enum class Kind : uint8_t { Leaf, Node, Gateway };

struct SimCommand {
    uint16_t id;
    bool done = false;
    bool handed = false;
    uint32_t handedMs = 0;
    int gateway = -1;
};

// Заглушка сервера: принимает пакеты, отсеивает повторы по (устройство,
// номер пакета), выдаёт команды не больше 4 за опрос, повторяет через
// t_хран и сразу - при отметке «шлюз перезапустился» (D4). Команду отдаёт
// шлюзу, через который устройство было слышно последним: до других может
// быть больше H_нач прыжков (зерно 3: 23 команды без результата из 276).
class SimServer : public IServerLink {
public:
    explicit SimServer(Sim& sim) : sim_(sim) {}
    bool connected() override;
    int postUplink(const char* json, size_t len) override;
    int getDownlink(const char* path, char* out, size_t cap, size_t& outLen) override;
    uint32_t serverUnixTime() override;
    const char* name() const override { return "сим"; }

    int currentGateway = -1;  // кто сейчас спрашивает (для «перезапустился»)

private:
    Sim& sim_;
    bool otherGateway(uint16_t device, uint32_t now) const;
    uint16_t seq_ = 1;
    std::map<uint16_t, int> via_;         // устройство -> шлюз, принёсший его последний пакет
    std::map<int, uint32_t> lastPollMs_;  // шлюз -> когда он последний раз спрашивал
};

struct Device {
    Kind kind;
    uint16_t id;     // номер устройства в сети
    int index;       // номер в эфире
    SimRadio* radio = nullptr;
    FakeClock* clock = nullptr;
    Config cfg;
    // Узел и шлюз.
    Node* node = nullptr;
    Uplink* uplink = nullptr;
    DownlinkParser* parser = nullptr;
    Gateway* gw = nullptr;
    // Лист.
    FakeStorage storage;
    Leaf* leaf = nullptr;
    uint32_t wakeMs = 0;
    uint32_t rtcBase = 0;  // часы листа во сне: unix = rtcBase + t/1000
    bool rtcExact = false;
    bool nextResetOther = true;  // первое включение
    uint16_t counter = 0;        // номер следующего замера (он же значение датчика 1)
    std::vector<SimCommand> commands;
    std::map<uint16_t, int> executed;  // номер команды -> сколько раз выполнена
    // Учёт.
    std::vector<std::pair<uint32_t, uint32_t>> tx;  // (начало, длительность) за последний час
    std::set<uint64_t> forwarded;
    uint32_t lostByGatewayReboot = 0;
    std::set<uint16_t> s0;          // замеры в памяти в начале сеанса
    bool inSession = false;
    std::set<uint16_t> ackedIds;    // стёрты листом после подтверждения соседа
    std::set<uint16_t> droppedIds;  // стёрты листом при переполнении буфера
};

std::set<uint16_t> ids(const LeafState& st) {
    std::set<uint16_t> r;
    for (size_t i = 0; i < st.count(); ++i) r.insert(static_cast<uint16_t>(st.at(i).value[0]));
    return r;
}

struct Totals {
    uint32_t made = 0, delivered = 0, buffered = 0, leafLost = 0, lostAtGateway = 0, unexplained = 0;
    uint32_t lostInMesh = 0;  // сосед подтвердил листу, но до шлюза пакет не дошёл (потери в эфире)
    uint32_t measurementCopies = 0;  // замер пришёл на сервер второй раз (лист не получил ответ)
    uint32_t transmissions = 0, forwardTwice = 0, cmdTwice = 0, cmdIssued = 0, cmdDone = 0;
    double maxAirPercent = 0;
};

struct Params {
    uint32_t seed = 1;
    int devices = 20;
    uint32_t hours = 6;
    bool harsh = true;  // перезагрузки шлюза и обрыв на час
    bool keep = false;  // keepWithoutGateway у листов
};

struct Sim {
    Params prm;
    FakeTime t;
    FakeMedium medium{t};
    SimServer server{*this};
    std::vector<Device> dev;
    // Сервер.
    std::set<uint32_t> seenPackets;                 // (устройство << 16) | номер
    std::map<uint16_t, std::set<uint16_t>> got;     // лист -> номера замеров на сервере
    std::map<uint16_t, std::set<uint16_t>> tookByGw;// лист -> замеры, принятые каким-то шлюзом
    uint32_t outageFrom = 0, outageTo = 0;
    Totals tot;

    explicit Sim(const Params& p) : prm(p) { dev.reserve(static_cast<size_t>(p.devices)); }
    ~Sim() {
        for (Device& d : dev) {
            delete d.leaf;
            delete d.gw;
            delete d.parser;
            delete d.uplink;
            delete d.node;
            delete d.radio;
            delete d.clock;
        }
    }

    void addDevice(int index, Kind kind) {
        Device d;
        d.kind = kind;
        d.index = index;
        d.id = static_cast<uint16_t>(100 + index);
        d.cfg.deviceId = d.id;
        d.cfg.keepWithoutGateway = prm.keep;
        dev.push_back(d);
    }

    // --- Сеть: случайные места, связь по расстоянию ---
    bool build() {
        const int n = prm.devices;
        const int gateways = n >= 30 ? 2 : 1;
        const int nodes = n * 2 / 5;
        std::vector<int> x(n), y(n);
        const int area = 1000, range = 330;
        auto near = [&](int a, int b) {
            const int dx = x[a] - x[b], dy = y[a] - y[b];
            return dx * dx + dy * dy <= range * range;
        };
        for (int attempt = 0; attempt < 2000; ++attempt) {
            for (int i = 0; i < n; ++i) {
                x[i] = static_cast<int>(rnd(area));
                y[i] = static_cast<int>(rnd(area));
            }
            // Узлы и шлюзы (первые gateways + nodes) должны дотягиваться до
            // шлюза не больше чем за 3 прыжка; каждый лист - слышать узел или шлюз.
            std::vector<int> depth(n, -1);
            std::vector<int> queue;
            for (int g = 0; g < gateways; ++g) {
                depth[g] = 0;
                queue.push_back(g);
            }
            for (size_t q = 0; q < queue.size(); ++q) {
                const int a = queue[q];
                for (int b = 0; b < gateways + nodes; ++b)
                    if (depth[b] < 0 && near(a, b)) {
                        depth[b] = depth[a] + 1;
                        queue.push_back(b);
                    }
            }
            bool ok = true;
            for (int i = 0; i < gateways + nodes && ok; ++i) ok = depth[i] >= 0 && depth[i] <= 3;
            for (int i = gateways + nodes; i < n && ok; ++i) {
                bool heard = false;
                for (int b = 0; b < gateways + nodes; ++b) heard = heard || (near(i, b) && depth[b] <= 2);
                ok = heard;
            }
            if (!ok) continue;
            for (int i = 0; i < n; ++i)
                addDevice(i, i < gateways ? Kind::Gateway : i < gateways + nodes ? Kind::Node : Kind::Leaf);
            for (int a = 0; a < n; ++a)
                for (int b = a + 1; b < n; ++b)
                    if (near(a, b)) {
                        const int dx = x[a] - x[b], dy = y[a] - y[b];
                        const int d2 = dx * dx + dy * dy;
                        medium.link(a, b, static_cast<int16_t>(-50 - 70 * d2 / (range * range)));
                    }
            return true;
        }
        return false;
    }

    void startInfra(Device& d) {
        d.node = new Node(d.cfg, *d.clock, *d.radio);
        d.node->begin();
        if (d.kind == Kind::Gateway) {
            d.uplink = new Uplink(d.cfg);
            d.parser = new DownlinkParser();
            d.gw = new Gateway(d.cfg, *d.clock, *d.node, server, *d.uplink, *d.parser);
            d.gw->begin();
            d.node->onPacket(&Sim::gatewayPacket, &d);
            if (!outage()) d.gw->setUnixTime(kUnix + t.ms / 1000);  // NTP
        }
    }
    static void gatewayPacket(const ReceivedPacket& p, void* c);

    void stopInfra(Device& d) {
        delete d.gw;
        delete d.parser;
        delete d.uplink;
        delete d.node;
        d.gw = nullptr;
        d.parser = nullptr;
        d.uplink = nullptr;
        d.node = nullptr;
    }

    void start() {
        for (Device& d : dev) {
            d.clock = new FakeClock(t, rnd() | 1);
            d.radio = new SimRadio(medium, d.index, *this);
            if (d.kind != Kind::Leaf) {
                startInfra(d);
            } else {
                d.wakeMs = rnd(60000);
                d.rtcBase = 1000 + rnd(100000);  // свои часы, не UNIX
            }
        }
        g_sim = this;
    }

    bool outage() const { return t.ms >= outageFrom && t.ms < outageTo; }

    // --- Лист: одно пробуждение, как в скетче Leaf ---
    void wake(Device& d) {
        d.leaf = new Leaf(d.cfg, *d.clock, *d.radio, d.storage);
        d.leaf->onCommand(&Sim::leafCommand, &d);
        const ResetReason why = d.nextResetOther ? ResetReason::Other : ResetReason::DeepSleep;
        d.nextResetOther = false;
        d.leaf->begin(d.rtcBase + t.ms / 1000, d.rtcExact, why);
        d.leaf->setSensors(kCodes, kWidths, 2);
        if (d.leaf->measureDue()) {
            std::set<uint16_t> before = ids(d.leaf->state());
            before.insert(d.counter);
            const int32_t v[2] = {d.counter, d.id};
            d.leaf->addMeasurement(v);
            ++d.counter;
            ++tot.made;
            const std::set<uint16_t> after = ids(d.leaf->state());
            for (uint16_t k : before)
                if (!after.count(k)) d.droppedIds.insert(k);  // буфер полон - стёрт самый старый
        }
        d.inSession = d.leaf->sendDue() && d.leaf->startSession();
        if (d.inSession) d.s0 = ids(d.leaf->state());
        else finishWake(d);
    }
    std::map<int, int> results;
    void finishWake(Device& d) {
        if (getenv("SIMDBG")) ++results[static_cast<int>(d.leaf->result())];
        if (d.inSession) noteAcked(d, ids(d.leaf->state()));
        d.inSession = false;
        if (d.leaf->timeChanged()) {
            d.rtcBase = d.leaf->nowSec() - t.ms / 1000;
            d.rtcExact = d.leaf->timeExact();
        }
        d.leaf->end();
        d.wakeMs = t.ms + d.leaf->sleepMs();
        delete d.leaf;
        d.leaf = nullptr;
    }
    // Сброс посреди сеанса (просела батарея): без end(), память во сне - как есть.
    void noteAcked(Device& d, const std::set<uint16_t>& now) {
        for (uint16_t k : d.s0)
            if (!now.count(k)) d.ackedIds.insert(k);
    }
    void brownout(Device& d) {
        LeafState st;  // что уцелело в памяти во сне
        FakeClock c(t);
        st.load(d.storage, c, d.cfg);
        noteAcked(d, ids(st));
        d.inSession = false;
        delete d.leaf;
        d.leaf = nullptr;
        d.nextResetOther = true;
        d.rtcExact = false;
        d.wakeMs = t.ms + 2000;
    }
    static bool leafCommand(const loramesh::Command& c, CommandReply& r, void* ctx) {
        Device& d = *static_cast<Device*>(ctx);
        if (c.code != kUserCommand) return false;
        ++d.executed[c.id];
        r.status = CommandStatus::Done;
        return true;
    }

    // --- Модельное время ---
    bool busy() const {
        if (!medium.idle()) return true;
        for (const Device& d : dev) {
            if (d.leaf != nullptr) return true;
            if (d.node != nullptr && d.node->forwarder().queued() > 0) return true;
        }
        return false;
    }
    void stepDevices() {
        medium.tick();
        for (Device& d : dev) {
            if (d.node != nullptr) {
                d.node->loop();
                if (d.gw != nullptr) {
                    server.currentGateway = d.index;
                    d.gw->loop();
                }
            }
            if (d.kind == Kind::Leaf) {
                if (d.leaf != nullptr) {
                    if (d.leaf->loop() != SessionResult::Running) finishWake(d);
                } else if (static_cast<int32_t>(t.ms - d.wakeMs) >= 0) {
                    wake(d);
                }
            }
        }
    }
    uint32_t nextWake() const {
        uint32_t best = 1000;
        for (const Device& d : dev)
            if (d.kind == Kind::Leaf && d.leaf == nullptr) {
                const int32_t dt = static_cast<int32_t>(d.wakeMs - t.ms);
                if (dt < static_cast<int32_t>(best)) best = dt > 1 ? static_cast<uint32_t>(dt) : 1;
            }
        return best;
    }

    void events() {
        if (!prm.harsh) return;
        // Раз в ~2 часа на устройство - перезагрузка узла; лист - сброс в сеансе.
        for (Device& d : dev) {
            if (d.kind == Kind::Node && rnd(2 * kHourMs) == 0) {
                stopInfra(d);
                d.forwarded.clear();
                startInfra(d);
            }
            if (d.kind == Kind::Leaf && d.leaf != nullptr && rnd(400000) == 0) brownout(d);
        }
        // Шлюз - раз в ~6 часов.
        for (Device& d : dev)
            if (d.kind == Kind::Gateway && rnd(6 * kHourMs) == 0) {
                stopInfra(d);
                d.forwarded.clear();
                startInfra(d);
                ++d.lostByGatewayReboot;
            }
    }

    void issueCommands() {
        for (Device& d : dev)
            if (d.kind == Kind::Leaf) {
                SimCommand c;
                c.id = static_cast<uint16_t>((d.index << 8) | (d.commands.size() & 0xFF));
                d.commands.push_back(c);
                ++tot.cmdIssued;
            }
    }

    void run() {
        const uint32_t end = prm.hours * kHourMs;
        const uint32_t drain = kHourMs;  // в конце час без сбоев: всё, что можно, доходит
        if (prm.harsh) {
            outageFrom = end / 3;
            outageTo = outageFrom + kHourMs;
        } else {
            outageFrom = end / 3;
            outageTo = outageFrom + 5 * 60000;
        }
        uint32_t nextCmd = 10 * 60000;
        while (t.ms < end + drain) {
            if (t.ms >= nextCmd && t.ms < end) {
                issueCommands();
                nextCmd += 2 * kHourMs;
            }
            if (busy()) {
                ++t.ms;
            } else {
                t.ms += nextWake();
            }
            if (t.ms < end) events();
            stepDevices();
        }
    }

    // --- Итог ---
    void check() {
        for (Device& d : dev) {
            if (d.kind != Kind::Leaf) continue;
            LeafState st;
            FakeClock c(t);
            st.load(d.storage, c, d.cfg);
            std::set<uint16_t> buffered;
            for (size_t i = 0; i < st.count(); ++i) buffered.insert(static_cast<uint16_t>(st.at(i).value[0]));
            const std::set<uint16_t>& g = got[d.id];
            const std::set<uint16_t>& took = tookByGw[d.id];
            uint32_t unexplained = 0;
            for (uint16_t k = 0; k < d.counter; ++k) {
                if (g.count(k)) ++tot.delivered;
                else if (buffered.count(k)) ++tot.buffered;
                else if (took.count(k)) ++tot.lostAtGateway;
                else if (d.droppedIds.count(k)) ++tot.leafLost;
                else if (d.ackedIds.count(k)) ++tot.lostInMesh;
                else ++unexplained;
            }
            tot.unexplained += unexplained;
            if (getenv("SIMDBG") && unexplained) {
                printf("leaf %u unexplained:", d.id);
                for (uint16_t k = 0; k < d.counter; ++k)
                    if (!g.count(k) && !buffered.count(k) && !took.count(k) && !d.droppedIds.count(k) && !d.ackedIds.count(k)) printf(" %u", k);
                printf("\n");
            }
            for (auto& e : d.executed) {
                if (e.second > 1) ++tot.cmdTwice;
            }
            for (const SimCommand& c2 : d.commands) tot.cmdDone += c2.done ? 1 : 0;
        }
        tot.transmissions = medium.transmissions;
        if (getenv("SIMDBG")) {
            for (auto& r : results) printf("result %d: %d\n", r.first, r.second);
            int noPath = 0;
            for (Device& d : dev) if (d.node && !d.node->hasGatewayPath()) ++noPath;
            printf("nodes without path: %d\n", noPath);
            for (Device& d : dev) {
                if (d.kind != Kind::Leaf) continue;
                LeafState st; FakeClock c(t); st.load(d.storage, c, d.cfg);
                printf("leaf %u made %u got %zu buf %zu lost %u:", d.id, d.counter, got[d.id].size(), st.count(), st.lostCount());
                int shown = 0;
                for (uint16_t k = 0; k < d.counter && shown < 12; ++k) if (!got[d.id].count(k)) { printf(" %u", k); ++shown; }
                printf("\n");
            }
        }
    }

    static Sim* g_sim;
};
Sim* Sim::g_sim = nullptr;

void Sim::gatewayPacket(const ReceivedPacket& p, void* c) {
    Device& g = *static_cast<Device*>(c);
    const uint32_t before = g.gw->stats().queued;
    g.gw->onReceived(p);
    if (g.gw->stats().queued == before || p.header.type != PacketType::Data) return;
    // Шлюз взял пакет замеров (лист получит «доставлено»): запомнить, какие.
    DataSummary s;
    struct Ctx { std::set<uint16_t>* took; } ctx{&g_sim->tookByGw[p.header.device]};
    decodeData(p.data, p.len, widthOf, s, [](uint16_t code, uint8_t, uint32_t raw, void* x) {
        if (code == 1) static_cast<Ctx*>(x)->took->insert(static_cast<uint16_t>(raw));
    }, &ctx);
}

int SimRadio::send(const uint8_t* data, size_t len) {
    Device& d = sim_.dev[static_cast<size_t>(id_)];
    const uint32_t now = sim_.t.ms;
    const uint32_t air = FakeMedium::airTimeMs(len);
    // Доля эфира за последний час.
    auto& v = d.tx;
    v.erase(v.begin(), std::find_if(v.begin(), v.end(), [&](const std::pair<uint32_t, uint32_t>& e) {
        return now - e.first < kHourMs;
    }));
    v.push_back({now, air});
    uint64_t sum = 0;
    for (auto& e : v) sum += e.second;
    // Смотрим только с конца первого часа: раньше окно неполное.
    if (now >= kHourMs) {
        const double pct = 100.0 * static_cast<double>(sum) / kHourMs;
        if (pct > sim_.tot.maxAirPercent) sim_.tot.maxAirPercent = pct;
    }
    // Передача дальше: пакет чужого устройства.
    Header h;
    if (decodeHeader(data, len, h) && h.device != d.id && d.kind != Kind::Leaf) {
        const uint64_t key = (static_cast<uint64_t>(h.device) << 24) | (static_cast<uint64_t>(h.seq) << 8) |
                             static_cast<uint8_t>(h.type);
        if (!d.forwarded.insert(key).second) ++sim_.tot.forwardTwice;
    }
    return FakeRadio::send(data, len);
}

bool SimServer::connected() { return !sim_.outage(); }

uint32_t SimServer::serverUnixTime() { return kUnix + sim_.t.ms / 1000; }

int SimServer::postUplink(const char* json, size_t) {
    if (sim_.outage()) return -1;
    for (const char* p = strstr(json, "\"data\":\""); p != nullptr; p = strstr(p + 1, "\"data\":\"")) {
        const char* s = p + 8;
        const char* e = strchr(s, '"');
        uint8_t buf[kMaxPacket];
        const int n = base64::decode(s, static_cast<size_t>(e - s), buf, sizeof buf);
        Header h;
        if (n <= 0 || !decodeHeader(buf, static_cast<size_t>(n), h)) continue;
        if (!sim_.seenPackets.insert((static_cast<uint32_t>(h.device) << 16) | h.seq).second) continue;
        via_[h.device] = currentGateway;
        if (h.type == PacketType::Data) {
            DataSummary ds;
            struct Ctx { Sim* sim; uint16_t dev; } ctx{&sim_, h.device};
            decodeData(buf, static_cast<size_t>(n), widthOf, ds, [](uint16_t code, uint8_t, uint32_t raw, void* x) {
                Ctx& c = *static_cast<Ctx*>(x);
                if (code == 1 && !c.sim->got[c.dev].insert(static_cast<uint16_t>(raw)).second)
                    ++c.sim->tot.measurementCopies;
            }, &ctx);
        } else if (h.type == PacketType::CommandResult) {
            CommandResult r;
            if (!decodeCommandResult(buf, static_cast<size_t>(n), h, r)) continue;
            for (Device& d : sim_.dev)
                if (d.id == h.device)
                    for (SimCommand& c : d.commands)
                        if (c.id == r.commandId) c.done = true;
        }
    }
    return 200;
}

// Устройство слышно через другой шлюз, и тот шлюз работает: команда - ему.
bool SimServer::otherGateway(uint16_t device, uint32_t now) const {
    const auto v = via_.find(device);
    if (v == via_.end() || v->second == currentGateway) return false;
    const auto p = lastPollMs_.find(v->second);
    return p != lastPollMs_.end() && now - p->second < kSilentGatewayMs;
}

int SimServer::getDownlink(const char* path, char* out, size_t cap, size_t& outLen) {
    if (sim_.outage()) return -1;
    const bool restarted = strstr(path, "restarted=1") != nullptr;
    const uint32_t now = sim_.t.ms;
    lastPollMs_[currentGateway] = now;
    size_t pos = static_cast<size_t>(snprintf(out, cap, "{\"packets\":["));
    int given = 0;
    for (Device& d : sim_.dev) {
        if (otherGateway(d.id, now)) continue;
        for (SimCommand& c : d.commands) {
            if (given >= 4) break;
            if (c.done) continue;
            const bool again = restarted && c.handed && c.gateway == currentGateway;
            if (c.handed && !again && now - c.handedMs < kRetryMs) continue;
            loramesh::Command cmd;
            cmd.target = d.id;
            cmd.id = c.id;
            cmd.ttlMin = 30;
            cmd.code = kUserCommand;
            Header h;
            h.net = d.cfg.netId;
            h.type = PacketType::Command;
            h.role = Role::Gateway;
            h.device = 0;
            h.seq = seq_++;
            h.hops = d.cfg.initialHops;
            uint8_t pkt[kMaxPacket];
            const size_t n = encodeCommand(h, cmd, pkt, sizeof pkt);
            char b64[400];
            base64::encode(pkt, n, b64, sizeof b64);
            pos += static_cast<size_t>(snprintf(out + pos, cap - pos, "%s{\"id\":%u,\"data\":\"%s\"}",
                                                given ? "," : "", c.id, b64));
            c.handed = true;
            c.handedMs = now;
            c.gateway = currentGateway;
            ++given;
        }
    }
    pos += static_cast<size_t>(snprintf(out + pos, cap - pos, "]}"));
    outLen = pos;
    return 200;
}

Totals simulate(const Params& p, bool print) {
    g_rng = p.seed * 2654435761u + 1;
    Sim sim(p);
    if (!sim.build()) {
        printf("    зерно %u: сеть не построилась\n", p.seed);
        TEST_ASSERT_TRUE(false);
        return Totals();
    }
    sim.medium.lossPercent = 10 + rnd(21);
    sim.medium.lossSeed = rnd() | 1;
    sim.start();
    sim.run();
    sim.check();
    const Totals& t = sim.tot;
    if (print) {
        uint32_t gwLostReboots = 0;
        for (const Device& d : sim.dev) gwLostReboots += d.lostByGatewayReboot;
        printf("    зерно %u: %d устройств, %u ч, потери %u %%%s\n", p.seed, p.devices, p.hours,
               sim.medium.lossPercent, p.harsh ? ", обрыв 1 ч, перезагрузки" : ", обрыв 5 мин");
        printf("      замеров %u: на сервере %u (%.1f %%), в памяти листов %u, стёрто при полном буфере %u,"
               " потеряно в эфире после ответа соседа %u, пропало у шлюза %u, необъяснённых %u,"
               " копий на сервере %u\n",
               t.made, t.delivered, t.made ? 100.0 * t.delivered / t.made : 0.0, t.buffered, t.leafLost,
               t.lostInMesh, t.lostAtGateway, t.unexplained, t.measurementCopies);
        printf("      передач в эфире %u (%.1f на замер), наибольшая доля эфира %.2f %%, перезагрузок шлюза %u\n",
               t.transmissions, t.made ? static_cast<double>(t.transmissions) / t.made : 0.0, t.maxAirPercent,
               gwLostReboots);
        printf("      команд %u: выполнено и подтверждено %u, выполнено дважды %u; передано дальше дважды %u\n",
               t.cmdIssued, t.cmdDone, t.cmdTwice, t.forwardTwice);
    }
    TEST_ASSERT_EQUAL(0, t.unexplained);
    TEST_ASSERT_TRUE(t.maxAirPercent <= Config().airtimePercent + 0.5);  // корзины по минуте
    TEST_ASSERT_EQUAL(0, t.forwardTwice);
    TEST_ASSERT_EQUAL(0, t.cmdTwice);
    if (!p.harsh) TEST_ASSERT_EQUAL(0, t.lostAtGateway);
    return t;
}

}  // namespace

// Короткий вариант (раздел 3а плана, п. 7): 20 устройств, 6 часов.
void test_short_simulation() {
    for (uint32_t seed = 1; seed <= 3; ++seed) {
        Params p;
        p.seed = seed;
        p.devices = 20;
        p.hours = 6;
        p.harsh = seed != 1;
        simulate(p, true);
    }
}

// Два шлюза, лист рядом со вторым, а от первого - дальше, чем доходит
// пакет (H_нач = 4 прыжка): команды должны доходить через второй.
//   шлюз 0 - узлы 2, 3, 4, 5, 6 - лист 7,  шлюз 1 - узел 6
// Раньше сервер отдавал команду тому шлюзу, который спросил первым, и она
// каждые t_хран снова терялась по дороге от дальнего.
void test_command_goes_through_near_gateway() {
    Params p;
    p.hours = 3;
    p.harsh = false;
    p.devices = 8;
    Sim sim(p);
    for (int i = 0; i < p.devices; ++i) sim.addDevice(i, i < 2 ? Kind::Gateway : i < 7 ? Kind::Node : Kind::Leaf);
    sim.medium.link(0, 2);
    for (int i = 2; i < 7; ++i) sim.medium.link(i, i + 1);
    sim.medium.link(1, 6);
    sim.start();
    sim.run();
    sim.check();
    TEST_ASSERT_EQUAL(2, sim.tot.cmdIssued);
    TEST_ASSERT_EQUAL(2, sim.tot.cmdDone);
    TEST_ASSERT_EQUAL(0, sim.tot.cmdTwice);
}

int main(int argc, char** argv) {
    UNITY_BEGIN();
    if (argc > 1 && strcmp(argv[1], "full") == 0) {
        for (uint32_t seed = 1; seed <= 10; ++seed) {
            Params p;
            p.seed = seed;
            p.devices = 20 + static_cast<int>((seed * 7) % 31);  // 20-50
            p.hours = 24;
            p.harsh = true;
            check::total()++;
            simulate(p, true);
            fflush(stdout);
        }
    } else if (argc > 4 && strcmp(argv[1], "one") == 0) {
        Params p;
        p.seed = static_cast<uint32_t>(atoi(argv[2]));
        p.devices = atoi(argv[3]);
        p.hours = static_cast<uint32_t>(atoi(argv[4]));
        p.harsh = argc <= 5 || strcmp(argv[5], "mild") != 0;
        p.keep = argc > 5 && strcmp(argv[5], "keep") == 0;
        check::total()++;
        simulate(p, true);
    } else {
        RUN_TEST(test_command_goes_through_near_gateway);
        RUN_TEST(test_short_simulation);
    }
    return UNITY_END();
}
