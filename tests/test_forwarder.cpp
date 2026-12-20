// Проверки затопления (forwarder.h) и учёта доли эфира (airtime.h).
// Каждое правило - отдельно. Запуск: tests/run_tests.bat
#include "check.h"
#include "fakes.h"

#include "forwarder.h"
#include "payloads.h"

using namespace loramesh;
using namespace fake;

namespace {

// Один узел (номер 0) в эфире; узел 1 только слушает его передачи.
struct Bench {
    FakeTime t;
    FakeMedium medium{t};
    FakeClock clock{t, 7};
    FakeRadio radio{medium, 0};
    FakeRadio listener{medium, 1};
    Config cfg;
    Forwarder* fwd = nullptr;

    explicit Bench(const Config& c = Config()) : cfg(c) {
        medium.link(0, 1);
        fwd = new Forwarder(cfg, clock, radio);
    }
    ~Bench() { delete fwd; }

    // Прокрутить время на ms, вызывая круг узла каждую миллисекунду.
    void run(uint32_t ms) {
        for (uint32_t i = 0; i < ms; ++i) {
            ++t.ms;
            medium.tick();
            fwd->loop();
        }
    }
};

// Пакет «запрос времени» (только заголовок) от устройства device.
size_t makePacket(uint8_t* buf, uint16_t device, uint16_t seq, uint8_t hops, uint8_t net = 1) {
    Header h;
    h.net = net;
    h.type = PacketType::TimeRequest;
    h.role = Role::Node;
    h.device = device;
    h.seq = seq;
    h.hops = hops;
    return encodeTimeRequest(h, buf, kMaxPacket);
}

size_t makeOwnData(uint8_t* buf, uint16_t device, uint16_t seq) {
    Header h;
    h.net = 1;
    h.type = PacketType::UserData;
    h.role = Role::Node;
    h.device = device;
    h.seq = seq;
    h.hops = 4;
    const uint8_t bytes[3] = {1, 2, 3};
    UserData u;
    u.data = bytes;
    u.dataLen = 3;
    return encodeUserData(h, u, buf, kMaxPacket);
}

}  // namespace

// ---------- Доля эфира ----------

// 10 % от часа - 360 с; пока не израсходовано, передавать можно.
void test_airtime_budget() {
    Airtime a(10);
    TEST_ASSERT_EQUAL_UINT32(360000, a.budget());
    TEST_ASSERT_TRUE(a.canSend(0, 1000));
    a.record(0, 359000);
    TEST_ASSERT_EQUAL_UINT32(359000, a.used(10));
    TEST_ASSERT_TRUE(a.canSend(10, 1000));
    TEST_ASSERT_FALSE(a.canSend(10, 1001));
    TEST_ASSERT_EQUAL_UINT32(Airtime::kNever, a.waitMs(10, 400000));
}

// Окно скользит: израсходованное уходит через час, ждать - до ухода корзины.
void test_airtime_sliding_window() {
    Airtime a(10);
    a.record(0, 200000);           // минута 0
    a.record(5 * 60000, 160000);   // минута 5
    TEST_ASSERT_FALSE(a.canSend(10 * 60000, 1000));
    // Первая корзина уходит в 60:00 - через 50 минут.
    TEST_ASSERT_EQUAL_UINT32(50 * 60000UL, a.waitMs(10 * 60000, 1000));
    TEST_ASSERT_TRUE(a.canSend(60 * 60000UL, 1000));
    TEST_ASSERT_EQUAL_UINT32(160000, a.used(60 * 60000UL));
    TEST_ASSERT_EQUAL_UINT32(0, a.used(66 * 60000UL));
}

// Переход millis через 2^32 не ломает учёт.
void test_airtime_millis_wrap() {
    Airtime a(10);
    const uint32_t start = 0xFFFFFFFFUL - 30000;
    a.record(start, 360000);
    TEST_ASSERT_FALSE(a.canSend(start + 60000, 1));  // уже после перехода через 0
    TEST_ASSERT_TRUE(a.canSend(start + 3600000UL, 1));
}

// ---------- Правила затопления ----------

// Э-01: пакет чужой сети выбрасывается и не передаётся.
void test_foreign_net_dropped() {
    Bench b;
    uint8_t p[kMaxPacket];
    const size_t n = makePacket(p, 5, 1, 4, 2);
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::Foreign);
    b.run(1000);
    TEST_ASSERT_EQUAL(0, b.radio.sent);
    TEST_ASSERT_EQUAL(1, b.fwd->stats().foreign);
}

// В-18: оборванный, лишний байт, мусор во втором байте - выбрасываются.
void test_malformed_dropped() {
    Bench b;
    uint8_t p[kMaxPacket];
    size_t n = makePacket(p, 5, 1, 4);
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n - 1, -60) == RxResult::Malformed);
    p[n] = 0;
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n + 1, -60) == RxResult::Malformed);
    uint8_t junk[7] = {1, 0xFF, 0, 0, 0, 0, 4};
    TEST_ASSERT_TRUE(b.fwd->onReceive(junk, 7, -60) == RxResult::Malformed);
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, 0, -60) == RxResult::Malformed);
    b.run(1000);
    TEST_ASSERT_EQUAL(0, b.radio.sent);
    TEST_ASSERT_EQUAL(4, b.fwd->stats().malformed);
}

// В-07: новый пакет передаётся один раз после паузы, счётчик прыжков меньше на 1.
void test_new_packet_forwarded_after_pause() {
    Bench b;
    uint8_t p[kMaxPacket];
    const size_t n = makePacket(p, 5, 10, 4);
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::Queued);
    b.run(b.cfg.forwardDelayMinMs - 1);
    TEST_ASSERT_EQUAL(0, b.radio.sent);  // пауза не меньше t_пауз.мин
    b.run(b.cfg.forwardDelayMaxMs + 200);
    TEST_ASSERT_EQUAL(1, b.radio.sent);
    TEST_ASSERT_EQUAL(1, b.listener.received);
    uint8_t got[kMaxPacket];
    size_t len = sizeof(got);
    int16_t rssi;
    float snr;
    TEST_ASSERT_TRUE(b.listener.receive(got, len, rssi, snr));
    Header h;
    TEST_ASSERT_TRUE(decodeHeader(got, len, h));
    TEST_ASSERT_EQUAL(3, h.hops);
    TEST_ASSERT_EQUAL(5, h.device);
    TEST_ASSERT_EQUAL(10, h.seq);
    TEST_ASSERT_EQUAL(1, b.fwd->stats().forwarded);
}

// В-09: пришёл со счётчиком 1 или 0 - принят, но дальше не передаётся.
void test_last_hop_not_forwarded() {
    Bench b;
    uint8_t p[kMaxPacket];
    size_t n = makePacket(p, 5, 1, 1);
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::LastHop);
    n = makePacket(p, 5, 2, 0);
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::LastHop);
    b.run(1000);
    TEST_ASSERT_EQUAL(0, b.radio.sent);
    TEST_ASSERT_EQUAL(2, b.fwd->stats().lastHop);
}

// В-08: повтор (в том числе с другим счётчиком прыжков) не передаётся второй раз.
void test_duplicate_not_forwarded() {
    Bench b;
    uint8_t p[kMaxPacket];
    size_t n = makePacket(p, 5, 1, 4);
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::Queued);
    n = makePacket(p, 5, 1, 3);
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::Duplicate);
    b.run(1000);
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::Duplicate);
    b.run(1000);
    TEST_ASSERT_EQUAL(1, b.radio.sent);
    TEST_ASSERT_EQUAL(2, b.fwd->stats().duplicates);
}

// Свой пакет, переданный соседом обратно, - повтор.
void test_own_packet_echo_is_duplicate() {
    Bench b;
    uint8_t p[kMaxPacket];
    const size_t n = makeOwnData(p, 9, 1);
    TEST_ASSERT_TRUE(b.fwd->sendOwn(p, n));
    b.run(100);
    TEST_ASSERT_EQUAL(1, b.fwd->stats().ownSent);
    setHops(p, n, 3);
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::Duplicate);
    b.run(1000);
    TEST_ASSERT_EQUAL(1, b.radio.sent);
}

// Правило 5 (В-08): при suppressCopies = 2 две копии от соседей за паузу
// отменяют передачу; при 0 (по умолчанию) - не отменяют.
void test_suppress_copies() {
    Config c;
    c.suppressCopies = 2;
    Bench b(c);
    b.clock.setFixedRandom(1000000);  // самая длинная пауза
    uint8_t p[kMaxPacket];
    const size_t n = makePacket(p, 5, 1, 4);
    b.fwd->onReceive(p, n, -40);
    b.fwd->onReceive(p, n, -40);  // первая копия соседа - ещё передаём
    TEST_ASSERT_EQUAL(1, b.fwd->queued());
    b.fwd->onReceive(p, n, -40);  // вторая - отмена
    TEST_ASSERT_EQUAL(0, b.fwd->queued());
    TEST_ASSERT_EQUAL(1, b.fwd->stats().cancelled);
    b.run(1000);
    TEST_ASSERT_EQUAL(0, b.radio.sent);

    Bench d;  // по умолчанию правило выключено
    d.fwd->onReceive(p, n, -40);
    d.fwd->onReceive(p, n, -40);
    d.fwd->onReceive(p, n, -40);
    d.run(1000);
    TEST_ASSERT_EQUAL(1, d.radio.sent);
}

// Правило 4: кто слышал пакет слабее, ждёт меньше.
void test_weak_signal_shorter_pause() {
    uint8_t p[kMaxPacket];
    const size_t n = makePacket(p, 5, 1, 4);
    uint32_t sentAt[2] = {0, 0};
    const int16_t rssi[2] = {-125, -30};
    for (int k = 0; k < 2; ++k) {
        Bench b;
        b.clock.setFixedRandom(1000000);  // самая длинная пауза в своём окне
        b.fwd->onReceive(p, n, rssi[k]);
        for (uint32_t i = 0; i < 1000 && b.radio.sent == 0; ++i) b.run(1);
        sentAt[k] = b.t.ms;
    }
    const Config c;
    const uint32_t range = c.forwardDelayMaxMs - c.forwardDelayMinMs;
    TEST_ASSERT_TRUE(sentAt[0] <= c.forwardDelayMinMs + range / 4);  // слабый - короткое окно
    TEST_ASSERT_TRUE(sentAt[1] >= c.forwardDelayMaxMs);              // сильный - всё окно
    TEST_ASSERT_TRUE(sentAt[0] < sentAt[1]);
}

// В-05: канал занят - ждём и проверяем снова; передача всё же уходит.
void test_channel_busy_retry() {
    Bench b;
    b.radio.forceBusy = 2;
    uint8_t p[kMaxPacket];
    const size_t n = makePacket(p, 5, 1, 4);
    b.fwd->onReceive(p, n, -60);
    b.run(3000);
    TEST_ASSERT_EQUAL(1, b.radio.sent);
    TEST_ASSERT_EQUAL(2, b.fwd->stats().channelBusy);
    TEST_ASSERT_EQUAL(0, b.fwd->stats().cadGaveUp);
}

// В-05: после N_CAD занятых проверок подряд передача откладывается надолго.
void test_channel_busy_gives_up() {
    Bench b;
    b.clock.setFixedRandom(0);  // все короткие паузы - t_пауз.мин
    b.radio.forceBusy = b.cfg.cadAttempts;
    uint8_t p[kMaxPacket];
    const size_t n = makePacket(p, 5, 1, 4);
    b.fwd->onReceive(p, n, -60);
    // N_CAD проверок через t_пауз.мин, затем долгая пауза t_пауз.макс * N_CAD.
    const uint32_t lastCheck = b.cfg.forwardDelayMinMs * b.cfg.cadAttempts;
    const uint32_t longPause = b.cfg.forwardDelayMaxMs * b.cfg.cadAttempts;
    b.run(lastCheck + longPause - 1);
    TEST_ASSERT_EQUAL(b.cfg.cadAttempts, b.radio.cadChecks);
    TEST_ASSERT_EQUAL(1, b.fwd->stats().cadGaveUp);
    TEST_ASSERT_EQUAL(0, b.radio.sent);
    b.run(1);
    TEST_ASSERT_EQUAL(1, b.radio.sent);  // в следующий раз канал свободен
}

// В-06, Э-04: доля эфира исчерпана - передача откладывается и уходит,
// когда освободится; чужой пакет уходит раньше своего.
void test_airtime_deferral_and_priority() {
    Bench b;
    b.fwd->airtime().record(0, b.fwd->airtime().budget());  // весь час израсходован
    b.t.ms = 59 * 60000UL;  // корзина уйдёт через минуту
    uint8_t own[kMaxPacket], other[kMaxPacket];
    const size_t no = makeOwnData(own, 9, 1);
    const size_t nf = makePacket(other, 5, 1, 4);
    TEST_ASSERT_TRUE(b.fwd->sendOwn(own, no));
    b.fwd->onReceive(other, nf, -60);
    b.run(30000);
    TEST_ASSERT_EQUAL(0, b.radio.sent);
    TEST_ASSERT_TRUE(b.fwd->stats().airtimeDeferred >= 1);
    b.run(31000);
    TEST_ASSERT_EQUAL(2, b.radio.sent);
    uint8_t got[kMaxPacket];
    size_t len = sizeof(got);
    int16_t rssi;
    float snr;
    TEST_ASSERT_TRUE(b.listener.receive(got, len, rssi, snr));
    Header h;
    decodeHeader(got, len, h);
    TEST_ASSERT_TRUE(h.type == PacketType::TimeRequest);  // первым ушёл чужой
}

// Пакет, пролежавший в очереди t_пам, выбрасывается: соседи его уже забыли.
void test_queued_packet_expires() {
    Config c;
    c.airtimePercent = 1;
    Bench b(c);
    b.fwd->airtime().record(0, b.fwd->airtime().budget());
    uint8_t p[kMaxPacket];
    const size_t n = makePacket(p, 5, 1, 4);
    b.fwd->onReceive(p, n, -60);
    b.run(c.dedupMemoryMs + 1000);
    TEST_ASSERT_EQUAL(0, b.radio.sent);
    TEST_ASSERT_EQUAL(1, b.fwd->stats().expired);
    TEST_ASSERT_EQUAL(0, b.fwd->queued());
}

// Очередь полна - новый пакет не ставится, счётчик растёт.
void test_queue_full() {
    Bench b;
    uint8_t p[kMaxPacket];
    for (uint16_t i = 0; i < Forwarder::kQueueSize; ++i) {
        const size_t n = makePacket(p, 5, i, 4);
        TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::Queued);
    }
    const size_t n = makePacket(p, 5, 100, 4);
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::QueueFull);
    TEST_ASSERT_EQUAL(1, b.fwd->stats().queueFull);
    // Проверка кода (21.12): непоставленный пакет не запомнен как услышанный -
    // когда очередь освободилась, его повтор (лист не получил ответа) - новый
    // и уходит дальше, а не отбрасывается как копия.
    b.run(20000);
    TEST_ASSERT_EQUAL(0, b.fwd->queued());
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::Queued);
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::Duplicate);
}

// Маяк передаётся дальше один раз, узнаётся по времени внутри.
void test_beacon_forwarded_once() {
    Bench b;
    Beacon bc;
    bc.net = 1;
    bc.hops = 3;
    bc.unixTime = 1798000000UL;
    uint8_t p[kMaxPacket];
    const size_t n = encodeBeacon(bc, p, sizeof(p));
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::Queued);
    TEST_ASSERT_TRUE(b.fwd->onReceive(p, n, -60) == RxResult::Duplicate);
    b.run(1000);
    TEST_ASSERT_EQUAL(1, b.radio.sent);
}

// События доходят до программы.
void test_listener_events() {
    Bench b;
    struct Log {
        int forwarded = 0;
        uint16_t device = 0;
    } log;
    b.fwd->setListener(
        [](ForwardEvent e, const Header& h, void* ctx) {
            Log* l = static_cast<Log*>(ctx);
            if (e == ForwardEvent::Forwarded) {
                ++l->forwarded;
                l->device = h.device;
            }
        },
        &log);
    uint8_t p[kMaxPacket];
    const size_t n = makePacket(p, 42, 1, 4);
    b.fwd->onReceive(p, n, -60);
    b.run(1000);
    TEST_ASSERT_EQUAL(1, log.forwarded);
    TEST_ASSERT_EQUAL(42, log.device);
}

// T1: перерыв в передачах дольше часа - окно доли эфира пустое; clear() забывает всё.
void test_airtime_long_gap_and_clear() {
    Airtime a(10);
    a.record(0, 300000);
    TEST_ASSERT_EQUAL_UINT32(300000, a.used(1000));
    TEST_ASSERT_EQUAL_UINT32(0, a.used(2 * 3600000UL));  // перерыв два часа
    a.record(2 * 3600000UL, 5000);
    TEST_ASSERT_EQUAL_UINT32(5000, a.used(2 * 3600000UL + 10));
    a.clear();
    TEST_ASSERT_EQUAL_UINT32(0, a.used(2 * 3600000UL + 20));
    TEST_ASSERT_TRUE(a.canSend(2 * 3600000UL + 20, 360000));
}

// T1: радио отказало при передаче своего пакета - ошибка сосчитана,
// пакет выброшен без повтора (повторяет тот, кто ждёт подтверждения).
void test_radio_send_error_counted() {
    Bench b;
    uint8_t p[kMaxPacket];
    const size_t n = makeOwnData(p, 9, 1);
    b.radio.failSends = 1;
    TEST_ASSERT_TRUE(b.fwd->sendOwn(p, n, 0));
    b.run(5000);
    TEST_ASSERT_EQUAL(1, b.fwd->stats().txErrors);
    TEST_ASSERT_EQUAL(0, b.fwd->queued());
    TEST_ASSERT_EQUAL(0, b.listener.received);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_airtime_budget);
    RUN_TEST(test_airtime_sliding_window);
    RUN_TEST(test_airtime_millis_wrap);
    RUN_TEST(test_foreign_net_dropped);
    RUN_TEST(test_malformed_dropped);
    RUN_TEST(test_new_packet_forwarded_after_pause);
    RUN_TEST(test_last_hop_not_forwarded);
    RUN_TEST(test_duplicate_not_forwarded);
    RUN_TEST(test_own_packet_echo_is_duplicate);
    RUN_TEST(test_suppress_copies);
    RUN_TEST(test_weak_signal_shorter_pause);
    RUN_TEST(test_channel_busy_retry);
    RUN_TEST(test_channel_busy_gives_up);
    RUN_TEST(test_airtime_deferral_and_priority);
    RUN_TEST(test_queued_packet_expires);
    RUN_TEST(test_queue_full);
    RUN_TEST(test_beacon_forwarded_once);
    RUN_TEST(test_listener_events);
    RUN_TEST(test_airtime_long_gap_and_clear);
    RUN_TEST(test_radio_send_error_counted);
    return UNITY_END();
}
