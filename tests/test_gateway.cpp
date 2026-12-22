// Проверки шлюза (gateway.h): узел - шлюз - заглушка сервера.
// Запуск: tests/run_tests.bat
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "fakes.h"

#include "gateway.h"
#include "node.h"
#include "payloads.h"

using namespace loramesh;
using namespace fake;

namespace {

// Заглушка сервера: запоминает запросы, отвечает заданными кодами.
class FakeServer : public IServerLink {
public:
    bool online = true;
    int uplinkCode = 200;
    int downlinkCode = 200;
    uint32_t unixTime = 0;
    char downlinkBody[2048] = "{\"packets\":[]}";

    int posts = 0;
    int gets = 0;
    // Медленный сервер: каждый запрос двигает время (радио в это время молчит).
    FakeTime* time = nullptr;
    uint32_t delayMs = 0;
    const Forwarder* fwd = nullptr;  // чья очередь смотреть при запросе
    int postsWithAckPending = 0;     // запросов, когда подтверждение ещё ждало
    char lastPost[Uplink::kJsonSize] = {};
    char lastQuery[256] = {};

    bool connected() override { return online; }
    int postUplink(const char* json, size_t len) override {
        ++posts;
        if (fwd != nullptr && fwd->hasOwn(PacketType::Ack)) ++postsWithAckPending;
        if (time != nullptr) time->ms += delayMs;
        if (len >= sizeof(lastPost)) len = sizeof(lastPost) - 1;
        memcpy(lastPost, json, len);
        lastPost[len] = 0;
        return uplinkCode;
    }
    int getDownlink(const char* path, char* out, size_t cap, size_t& outLen) override {
        ++gets;
        if (time != nullptr) time->ms += delayMs;
        snprintf(lastQuery, sizeof(lastQuery), "%s", path);
        outLen = strlen(downlinkBody);
        if (outLen >= cap) outLen = cap - 1;
        memcpy(out, downlinkBody, outLen);
        out[outLen] = 0;
        return downlinkCode;
    }
    uint32_t serverUnixTime() override { return unixTime; }
    const char* name() const override { return "заглушка"; }
};

// Узел 0 (датчик) и шлюз 1 слышат друг друга.
struct Bench {
    FakeTime t;
    FakeMedium medium{t};
    FakeClock clock0{t, 11}, clock1{t, 22};
    FakeRadio radio0{medium, 0}, radio1{medium, 1};
    Config cfg0, cfg1;
    Node* node0;
    Node* gwNode;
    FakeServer server;
    Uplink* uplink;
    DownlinkParser* parser;
    Gateway* gw;
    uint32_t gotAtSensor = 0;   // сколько новых пакетов принял узел 0
    PacketType lastAtSensor = PacketType::Data;

    Bench() {
        medium.link(0, 1, -50);
        cfg0.deviceId = 7;
        cfg0.timeRequestOnStart = false;  // проверка ниже повторяет номер прошлого пакета
        cfg1.deviceId = 1;
        node0 = new Node(cfg0, clock0, radio0);
        gwNode = new Node(cfg1, clock1, radio1);
        uplink = new Uplink(cfg1);
        parser = new DownlinkParser();
        gw = new Gateway(cfg1, clock1, *gwNode, server, *uplink, *parser);
        node0->begin();
        gwNode->begin();
        gw->begin();
        gwNode->onPacket([](const ReceivedPacket& p, void* c) {
            static_cast<Bench*>(c)->gw->onReceived(p);
        }, this);
        node0->onPacket([](const ReceivedPacket& p, void* c) {
            Bench* b = static_cast<Bench*>(c);
            if (p.result == RxResult::Queued || p.result == RxResult::LastHop) {
                ++b->gotAtSensor;
                b->lastAtSensor = p.header.type;
            }
        }, this);
    }
    ~Bench() {
        delete gw;
        delete parser;
        delete uplink;
        delete gwNode;
        delete node0;
    }

    void run(uint32_t ms) {
        for (uint32_t k = 0; k < ms; ++k) {
            ++t.ms;
            medium.tick();
            node0->loop();
            gwNode->loop();
            gw->loop();
        }
    }

    void sensorSends() {
        Header h = node0->newHeader(PacketType::UserData);
        const uint8_t payload[] = {1, 2, 3};
        UserData u;
        u.data = payload;
        u.dataLen = sizeof(payload);
        uint8_t buf[kMaxPacket];
        const size_t len = encodeUserData(h, u, buf, sizeof(buf));
        node0->send(buf, len);
    }
};

// Пакет замеров листа с отметкой «нужно подтверждение».
size_t leafPacket(Node& n, uint8_t* buf) {
    n.setRole(Role::Leaf);
    Header h = n.newHeader(PacketType::Data);
    h.flags |= flags::NeedAck;
    DataPacketWriter w;
    const int32_t v[1] = {2300};
    w.begin(h, 255, 0, 60, 1);
    w.addSensor(1, 2, v);
    memcpy(buf, w.data(), w.size());
    return w.size();
}

// Команда от сервера в base64 - как её прислала бы заглушка.
void commandJson(char* out, size_t cap, int32_t id, uint16_t target) {
    Header h;
    h.net = Config().netId;
    h.type = PacketType::Command;
    h.role = Role::Gateway;
    h.device = 0;
    h.seq = 500;
    h.hops = 4;
    Command c;
    c.target = target;
    c.id = static_cast<uint16_t>(id);
    c.code = CommandCode::ReportState;
    uint8_t buf[kMaxPacket];
    const size_t len = encodeCommand(h, c, buf, sizeof(buf));
    char b64[400];
    base64::encode(buf, len, b64, sizeof(b64));
    snprintf(out, cap, "{\"packets\":[{\"id\":%ld,\"data\":\"%s\"}]}", static_cast<long>(id), b64);
}

}  // namespace

// Новый пакет из эфира уходит на сервер, роль в своих пакетах - «шлюз».
void test_packet_reaches_server() {
    Bench b;
    TEST_ASSERT_TRUE(b.gwNode->newHeader(PacketType::Data).role == Role::Gateway);
    b.sensorSends();
    b.run(3000);
    TEST_ASSERT_EQUAL(1, b.gw->stats().queued);
    TEST_ASSERT_EQUAL(1, b.server.posts);
    TEST_ASSERT_EQUAL(1, b.gw->stats().uplinkOk);
    TEST_ASSERT_EQUAL(0, static_cast<int>(b.uplink->size()));
    TEST_ASSERT_TRUE(strstr(b.server.lastPost, "\"gateway\":1") != nullptr);
    TEST_ASSERT_TRUE(strstr(b.server.lastPost, "\"rssi\":-50") != nullptr);
    // Времени нет - received_at пустое.
    TEST_ASSERT_TRUE(strstr(b.server.lastPost, "\"received_at\":null") != nullptr);
}

// Проверка 5а (20.12): сервер отвечает секунду, а лист ждёт подтверждения
// всего t_отв. Шлюз сначала передаёт подтверждение листу, потом идёт к
// серверу; подтверждение доходит до листа быстрее t_отв.
void test_ack_before_slow_server() {
    Bench b;
    b.run(100);  // первый опрос сервера позади
    b.server.time = &b.t;
    b.server.delayMs = 1000;
    b.server.fwd = &b.gwNode->forwarder();
    uint8_t buf[kMaxPacket];
    const size_t len = leafPacket(*b.node0, buf);
    b.node0->send(buf, len);
    for (int k = 0; k < 5000 && b.server.posts == 0; ++k) b.run(1);
    TEST_ASSERT_EQUAL(1, b.server.posts);
    TEST_ASSERT_EQUAL(0, b.server.postsWithAckPending);
    TEST_ASSERT_TRUE(b.gw->stats().deferred >= 1);
    TEST_ASSERT_EQUAL(1, b.gwNode->stats().leafAcks);
    TEST_ASSERT_TRUE(b.gwNode->forwardStats().ownSent >= 1);
}

// Подтверждения листам идут одно за другим - сервер всё равно не ждёт
// дольше kMaxDeferMs.
void test_defer_has_limit() {
    Bench b;
    b.run(100);
    b.server.fwd = &b.gwNode->forwarder();
    b.server.online = false;
    b.sensorSends();
    b.run(3000);  // пакет в очереди на сервер
    // В очереди передач «вечное» подтверждение: эфир занят, передать нельзя.
    Header ah;
    ah.type = PacketType::Ack;
    ah.device = 9;
    ah.seq = 1;
    ah.hops = 0;
    Ack a;
    AckWriter w;
    TEST_ASSERT_TRUE(w.begin(ah, a));
    b.gwNode->forwarder().sendOwn(w.data(), w.size(), 100000);
    b.server.online = true;
    b.run(Gateway::kMaxDeferMs - 100);
    TEST_ASSERT_EQUAL(0, b.server.posts);
    b.run(200);
    TEST_ASSERT_EQUAL(1, b.server.posts);
}

// В-11: тот же пакет, услышанный снова, второй раз на сервер не идёт.
void test_repeat_not_sent_twice() {
    Bench b;
    b.sensorSends();
    b.run(3000);
    // Узел 0 передаёт копию того же пакета (как будто его повторил сосед).
    uint8_t buf[kMaxPacket];
    Header h = b.node0->newHeader(PacketType::UserData);
    h.seq = static_cast<uint16_t>(h.seq - 1);  // тот же номер, что у первого
    UserData u;
    const uint8_t payload[] = {1, 2, 3};
    u.data = payload;
    u.dataLen = sizeof(payload);
    const size_t len = encodeUserData(h, u, buf, sizeof(buf));
    b.radio0.send(buf, len);
    b.run(3000);
    TEST_ASSERT_EQUAL(1, b.gw->stats().queued);
    TEST_ASSERT_EQUAL(1, b.server.posts);
}

// Сервер недоступен: пакет ждёт в очереди и уходит, когда связь вернулась.
void test_offline_then_online() {
    Bench b;
    b.server.online = false;
    b.sensorSends();
    b.run(3000);
    TEST_ASSERT_EQUAL(0, b.server.posts);
    TEST_ASSERT_EQUAL(1, static_cast<int>(b.uplink->size()));
    b.server.online = true;
    b.run(100);
    TEST_ASSERT_EQUAL(1, b.server.posts);
    TEST_ASSERT_EQUAL(0, static_cast<int>(b.uplink->size()));
}

// В-15: ошибка сервера - повтор через паузу; В-14: 400 - пачка выброшена.
void test_retry_and_reject() {
    Bench b;
    b.server.uplinkCode = 503;
    b.sensorSends();
    for (int k = 0; k < 3000 && b.server.posts == 0; ++k) b.run(1);
    TEST_ASSERT_EQUAL(1, b.server.posts);
    TEST_ASSERT_EQUAL(1, static_cast<int>(b.uplink->size()));
    b.run(900);
    TEST_ASSERT_EQUAL(1, b.server.posts);  // пауза t_повт.мин ещё не прошла
    b.server.uplinkCode = 400;
    b.run(200);
    TEST_ASSERT_EQUAL(2, b.server.posts);
    TEST_ASSERT_EQUAL(0, static_cast<int>(b.uplink->size()));
    TEST_ASSERT_EQUAL(2, b.gw->stats().uplinkFail);
}

// Опрос раз в T_опр: команда с сервера уходит в эфир и доходит до узла,
// в следующем опросе шлюз сообщает «sent».
void test_downlink_to_air_and_report() {
    Bench b;
    commandJson(b.server.downlinkBody, sizeof(b.server.downlinkBody), 17, 7);
    b.run(10);
    TEST_ASSERT_EQUAL(1, b.server.gets);
    TEST_ASSERT_EQUAL_STRING("/downlink?gateway=1&restarted=1", b.server.lastQuery);
    TEST_ASSERT_EQUAL(1, b.gw->stats().downlinkAir);
    strcpy(b.server.downlinkBody, "{\"packets\":[]}");
    b.run(3000);
    TEST_ASSERT_EQUAL(1, b.gotAtSensor);
    TEST_ASSERT_TRUE(b.lastAtSensor == PacketType::Command);
    b.run(Config().pollPeriodMs);
    TEST_ASSERT_EQUAL(2, b.server.gets);
    TEST_ASSERT_EQUAL_STRING("/downlink?gateway=1&sent=17", b.server.lastQuery);
}

// Н-17: испорченный пакет с сервера в эфир не идёт, сервер узнаёт «rejected».
void test_bad_downlink_rejected() {
    Bench b;
    strcpy(b.server.downlinkBody, "{\"packets\":[{\"id\":5,\"data\":\"!!!\"}]}");
    b.run(10);
    TEST_ASSERT_EQUAL(1, b.gw->stats().downlinkBad);
    TEST_ASSERT_EQUAL(0, b.gw->stats().downlinkAir);
    strcpy(b.server.downlinkBody, "{\"packets\":[]}");
    b.run(3000);
    TEST_ASSERT_EQUAL(0, b.gotAtSensor);
    b.run(Config().pollPeriodMs);
    TEST_ASSERT_EQUAL_STRING("/downlink?gateway=1&rejected=5", b.server.lastQuery);
}

// Т-02 и Т-01: времени нет, сервер его сообщил - шлюз ставит часы и сразу
// рассылает маяк; следующий маяк - через T_мая.
void test_time_from_server_and_beacon() {
    Bench b;
    b.server.unixTime = 1798000000;
    b.run(10);
    TEST_ASSERT_TRUE(b.gw->hasTime());
    b.run(3000);
    TEST_ASSERT_EQUAL(1, b.gw->stats().beacons);
    TEST_ASSERT_EQUAL(1, b.gotAtSensor);
    TEST_ASSERT_TRUE(b.lastAtSensor == PacketType::Beacon);
    const uint32_t t = b.gw->unixTime();
    TEST_ASSERT_TRUE(t >= 1798000003 && t <= 1798000004);
    // Пакет с известным временем приёма.
    b.sensorSends();
    b.run(3000);
    TEST_ASSERT_TRUE(strstr(b.server.lastPost, "\"received_at\":\"20") != nullptr);
}

// Точное время из интернета важнее времени сервера.
void test_ntp_wins_over_server_time() {
    Bench b;
    b.gw->setUnixTime(1798000000);
    b.server.unixTime = 1700000000;
    b.run(10);
    TEST_ASSERT_TRUE(b.gw->unixTime() >= 1798000000);
}

// Подтверждения, маяки и запросы времени на сервер не идут.
void test_only_server_types() {
    TEST_ASSERT_TRUE(goesToServer(PacketType::Data));
    TEST_ASSERT_TRUE(goesToServer(PacketType::CommandResult));
    TEST_ASSERT_TRUE(goesToServer(PacketType::UserData));
    TEST_ASSERT_FALSE(goesToServer(PacketType::Beacon));
    TEST_ASSERT_FALSE(goesToServer(PacketType::Ack));
    TEST_ASSERT_FALSE(goesToServer(PacketType::Command));
    TEST_ASSERT_FALSE(goesToServer(PacketType::TimeRequest));
}

// Т-02: время из заголовка Date ответа сервера.
void test_http_date() {
    TEST_ASSERT_EQUAL_UINT32(1797714000UL, parseHttpDate("Sat, 19 Dec 2026 21:00:00 GMT"));
    TEST_ASSERT_EQUAL_UINT32(1835395201UL, parseHttpDate("Tue, 29 Feb 2028 00:00:01 GMT"));
    TEST_ASSERT_EQUAL_UINT32(0, parseHttpDate("вчера"));
    TEST_ASSERT_EQUAL_UINT32(0, parseHttpDate("Sat, 19 Xyz 2026 21:00:00 GMT"));
}

// D4: отметка «перезапустился» - в первом опросе после включения; не дошла
// до сервера (нет ответа, сбой) - повторяется, принята - больше не ставится;
// новый begin() (перезагрузка) - снова.
void test_restart_notice() {
    Bench b;
    b.server.downlinkCode = 503;
    b.run(10);
    TEST_ASSERT_EQUAL(1, b.server.gets);
    TEST_ASSERT_EQUAL_STRING("/downlink?gateway=1&restarted=1", b.server.lastQuery);
    b.run(Config().retryMinMs);
    TEST_ASSERT_EQUAL(2, b.server.gets);
    TEST_ASSERT_EQUAL_STRING("/downlink?gateway=1&restarted=1", b.server.lastQuery);
    b.server.downlinkCode = 200;
    b.run(2 * Config().retryMinMs);
    TEST_ASSERT_EQUAL(3, b.server.gets);
    TEST_ASSERT_EQUAL_STRING("/downlink?gateway=1&restarted=1", b.server.lastQuery);
    b.run(Config().pollPeriodMs);
    TEST_ASSERT_EQUAL(4, b.server.gets);
    TEST_ASSERT_EQUAL_STRING("/downlink?gateway=1", b.server.lastQuery);
    b.gw->begin();
    b.run(10);
    TEST_ASSERT_EQUAL(5, b.server.gets);
    TEST_ASSERT_EQUAL_STRING("/downlink?gateway=1&restarted=1", b.server.lastQuery);
}

// Р-08: сервера нет дольше t_зад - «пути нет» и без маяка; ответил - снова
// шлюз, пропущенный маяк уходит. Короткий сбой ничего не меняет.
void test_no_server_no_path() {
    for (int kind = 0; kind < 2; ++kind) {  // нет Wi-Fi; Wi-Fi есть, сервер молчит
        Bench b;
        b.run(100);
        const auto broken = [&](bool on) {
            if (kind == 0) b.server.online = !on;
            else b.server.downlinkCode = on ? -1 : 200;
        };
        broken(true);
        b.run(Config().pollPeriodMs + 10000);
        broken(false);
        b.run(Config().retryMaxMs);
        TEST_ASSERT_TRUE(b.gw->isGateway());  // сбой короче t_зад

        broken(true);
        b.run(Config().pollPeriodMs + Config().roleSwitchDelayMs + 100);
        TEST_ASSERT_FALSE(b.gw->isGateway());
        TEST_ASSERT_FALSE(b.gwNode->hasGatewayPath());
        b.gw->setUnixTime(1798000000);  // время есть (NTP), но маяка нет
        b.run(3000);
        TEST_ASSERT_EQUAL(0, b.gw->stats().beacons);

        broken(false);
        b.run(Config().retryMaxMs + Config().roleSwitchDelayMs);
        TEST_ASSERT_TRUE(b.gw->isGateway());
        TEST_ASSERT_TRUE(b.gwNode->hasGatewayPath());
        TEST_ASSERT_EQUAL(1, b.gw->stats().beacons);
    }
}

// В-23: сервер молчит - опросы через 1, 2, 4... 60 с, а не каждые T_опр;
// ответил - снова обычный период.
// Р-01...Р-03: шлюз без сервера - сетевой узел, с сервером - снова шлюз.
void test_role_switch() {
    const uint32_t hold = Config().roleSwitchDelayMs;
    Bench b;
    b.gw->setUnixTime(1798000000);
    b.run(3000);
    const auto role = [&]() { return b.gwNode->newHeader(PacketType::Data).role; };
    TEST_ASSERT_TRUE(role() == Role::Gateway);
    const uint32_t beacons = b.gw->stats().beacons;

    b.server.online = false;
    b.run(hold - 1000);
    TEST_ASSERT_TRUE(role() == Role::Gateway);
    b.run(2000);
    TEST_ASSERT_TRUE(role() == Role::Node);  // Р-01
    TEST_ASSERT_FALSE(b.gwNode->hasGatewayPath());

    // Работает как узел: чужой пакет передаёт дальше.
    const uint32_t forwarded = b.gwNode->forwardStats().forwarded;
    b.sensorSends();
    b.run(3000);
    TEST_ASSERT_EQUAL(forwarded + 1, b.gwNode->forwardStats().forwarded);

    // Р-03: связь появляется на время короче t_зад - роль не меняется.
    for (int i = 0; i < 5; ++i) {
        b.server.online = true;
        b.run(hold - 2000);
        TEST_ASSERT_TRUE(role() == Role::Node);
        b.server.online = false;
        b.run(2000);
        TEST_ASSERT_TRUE(role() == Role::Node);
    }
    TEST_ASSERT_EQUAL(beacons, b.gw->stats().beacons);

    // Маяк другого шлюза: путь есть, хотя сам шлюзом быть перестал.
    Beacon bc;
    bc.net = Config().netId;
    bc.hops = 1;
    bc.unixTime = b.gw->unixTime();
    uint8_t buf[kBeaconSize];
    TEST_ASSERT_TRUE(encodeBeacon(bc, buf, sizeof(buf)) != 0);
    b.node0->send(buf, sizeof(buf));
    b.run(3000);
    TEST_ASSERT_TRUE(b.gwNode->hasGatewayPath());

    b.server.online = true;
    b.run(hold - 1000);
    TEST_ASSERT_TRUE(role() == Role::Node);
    b.run(5000);
    TEST_ASSERT_TRUE(role() == Role::Gateway);  // Р-02
    TEST_ASSERT_EQUAL(beacons + 1, b.gw->stats().beacons);
    TEST_ASSERT_EQUAL(0, b.uplink->size());     // пакет, принятый в роли узла, дошёл
    TEST_ASSERT_TRUE(b.server.posts > 0);

    // Дрожание у шлюза - тоже без смены роли.
    for (int i = 0; i < 5; ++i) {
        b.server.online = false;
        b.run(hold - 2000);
        b.server.online = true;
        b.run(Config().pollPeriodMs + 2000);
        TEST_ASSERT_TRUE(role() == Role::Gateway);
    }
}

void test_poll_backoff() {
    Bench b;
    b.server.downlinkCode = -1;
    b.run(10);
    TEST_ASSERT_EQUAL(1, b.server.gets);
    b.run(1000);
    TEST_ASSERT_EQUAL(2, b.server.gets);
    b.run(2000);
    TEST_ASSERT_EQUAL(3, b.server.gets);
    b.run(4000);
    TEST_ASSERT_EQUAL(4, b.server.gets);
    b.run(600000);  // 8, 16, 32, дальше раз в минуту
    TEST_ASSERT_TRUE(b.server.gets >= 15 && b.server.gets <= 17);
    b.server.downlinkCode = 200;
    b.run(Config().retryMaxMs);
    const int n = b.server.gets;
    b.run(Config().pollPeriodMs * 2);
    TEST_ASSERT_TRUE(b.server.gets >= n + 1 && b.server.gets <= n + 2);
}

// Т-10: пакет принят до того, как шлюз узнал время, - время приёма
// дописывается, когда оно стало известно.
void test_early_packet_gets_time() {
    Bench b;
    b.server.online = false;
    b.sensorSends();
    b.run(3000);
    TEST_ASSERT_EQUAL(1, b.uplink->size());
    b.t.ms += 100000;
    b.gw->setUnixTime(1797714000UL);  // 2026-12-19T21:00:00Z, пакет - около 103 с назад
    b.server.online = true;
    b.run(100);
    TEST_ASSERT_EQUAL(1, b.server.posts);
    TEST_ASSERT_TRUE(strstr(b.server.lastPost, "\"received_at\":\"2026-12-19T20:58:1") != nullptr);
}

// Проверка кода (21.12): часы шлюза не уходят назад, когда millis
// переходит через 2^32 мс (49,7 суток).
void test_unix_time_after_millis_wrap() {
    Bench b;
    b.gw->setUnixTime(1800000000UL);
    b.t.ms += 0xFFFFFFFFu;  // маяк раз в 12 ч всё равно спрашивает время
    TEST_ASSERT_EQUAL_UINT32(1800000000UL + 4294967UL, b.gw->unixTime());
    b.t.ms += 2000;
    TEST_ASSERT_EQUAL_UINT32(1800000000UL + 4294969UL, b.gw->unixTime());
    b.t.ms += 999;  // 4294967,295 + 2 + 0,999 с: доли секунды не теряются
    TEST_ASSERT_EQUAL_UINT32(1800000000UL + 4294970UL, b.gw->unixTime());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_packet_reaches_server);
    RUN_TEST(test_ack_before_slow_server);
    RUN_TEST(test_defer_has_limit);
    RUN_TEST(test_repeat_not_sent_twice);
    RUN_TEST(test_offline_then_online);
    RUN_TEST(test_retry_and_reject);
    RUN_TEST(test_downlink_to_air_and_report);
    RUN_TEST(test_bad_downlink_rejected);
    RUN_TEST(test_time_from_server_and_beacon);
    RUN_TEST(test_ntp_wins_over_server_time);
    RUN_TEST(test_only_server_types);
    RUN_TEST(test_http_date);
    RUN_TEST(test_restart_notice);
    RUN_TEST(test_no_server_no_path);
    RUN_TEST(test_role_switch);
    RUN_TEST(test_poll_backoff);
    RUN_TEST(test_early_packet_gets_time);
    RUN_TEST(test_unix_time_after_millis_wrap);
    return UNITY_END();
}
