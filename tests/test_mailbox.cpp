// Проверки почтовых ящиков (mailbox.h): каждое правило отдельно.
// Запуск: tests/run_tests.bat
#include <stdio.h>
#include <string.h>

#include "check.h"

#include "mailbox.h"
#include "payloads.h"

using namespace loramesh;

namespace {

constexpr uint16_t kLeaf = 50;

Command cmd(uint16_t target, uint16_t id, uint8_t ttlMin = 0, uint16_t code = CommandCode::SampleNow,
            const uint8_t* value = nullptr, size_t valueLen = 0) {
    Command c;
    c.target = target;
    c.id = id;
    c.ttlMin = ttlMin;
    c.code = code;
    c.value = value;
    c.valueLen = valueLen;
    return c;
}

// Номера команд, выданных в подтверждение, по порядку.
struct Collected {
    uint16_t ids[32];
    int n = 0;
};

int collect(const Mailbox& box, uint16_t leaf, size_t skip, Collected& out, bool* full = nullptr) {
    AckWriter w;
    Header h;
    h.net = 1;
    h.type = PacketType::Ack;
    h.role = Role::Node;
    h.device = leaf;
    Ack a;
    TEST_ASSERT_TRUE(w.begin(h, a));
    const size_t added = box.fill(leaf, skip, w);
    Header hd;
    Ack got;
    out.n = 0;
    TEST_ASSERT_TRUE(decodeAck(w.data(), w.size(), hd, got,
                               [](const Command& c, void* ctx) {
                                   Collected& o = *static_cast<Collected*>(ctx);
                                   o.ids[o.n++] = c.id;
                               },
                               &out));
    TEST_ASSERT_EQUAL(added, got.commands);
    if (full != nullptr) *full = w.size() > kMaxPacket - 20;
    return static_cast<int>(added);
}

}  // namespace

// Р-06: соседом-листом становятся без регистрации - по первому пакету.
void test_neighbor_learned_from_packet() {
    Mailbox box{Config()};
    TEST_ASSERT_FALSE(box.isNeighbor(kLeaf));
    box.heard(kLeaf, 1000);
    TEST_ASSERT_TRUE(box.isNeighbor(kLeaf));
    TEST_ASSERT_EQUAL(1, box.neighbors());
    box.heard(kLeaf, 2000);  // второй раз - тот же сосед
    TEST_ASSERT_EQUAL(1, box.neighbors());
}

// Н-12: команда устройству, которое не сосед-лист, в ящик не кладётся.
void test_not_neighbor_not_stored() {
    Mailbox box{Config()};
    TEST_ASSERT_TRUE(box.put(cmd(kLeaf, 1), 0) == Mailbox::PutResult::NotNeighbor);
    TEST_ASSERT_EQUAL(0, box.total());
    box.heard(kLeaf, 0);
    TEST_ASSERT_TRUE(box.put(cmd(77, 2), 0) == Mailbox::PutResult::NotNeighbor);
    TEST_ASSERT_TRUE(box.put(cmd(kBroadcast, 3), 0) == Mailbox::PutResult::Stored);
    Mailbox empty{Config()};
    TEST_ASSERT_TRUE(empty.put(cmd(kBroadcast, 3), 0) == Mailbox::PutResult::NotNeighbor);
    TEST_ASSERT_EQUAL(0, empty.total());
}

// Н-02: команда соседу-листу кладётся в его ящик и выдаётся в подтверждение.
void test_store_and_fill() {
    Mailbox box{Config()};
    box.heard(kLeaf, 0);
    const uint8_t v[2] = {0x78, 0x00};  // 120
    TEST_ASSERT_TRUE(box.put(cmd(kLeaf, 7, 0, CommandCode::SetSendPeriod, v, 2), 0) ==
                     Mailbox::PutResult::Stored);
    TEST_ASSERT_EQUAL(1, box.pending(kLeaf));
    Collected got;
    TEST_ASSERT_EQUAL(1, collect(box, kLeaf, 0, got));
    TEST_ASSERT_EQUAL(7, got.ids[0]);
    // Значение команды доходит без изменений.
    AckWriter w;
    Header h;
    h.net = 1;
    h.device = kLeaf;
    w.begin(h, Ack());
    box.fill(kLeaf, 0, w);
    Header hd;
    Ack a;
    struct Seen { Command c; uint8_t v[4]; } seen{};
    decodeAck(w.data(), w.size(), hd, a,
              [](const Command& c, void* ctx) {
                  Seen& s = *static_cast<Seen*>(ctx);
                  s.c = c;
                  memcpy(s.v, c.value, c.valueLen);
              },
              &seen);
    TEST_ASSERT_EQUAL(CommandCode::SetSendPeriod, seen.c.code);
    TEST_ASSERT_EQUAL(kLeaf, seen.c.target);
    TEST_ASSERT_EQUAL(2, seen.c.valueLen);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(v, seen.v, 2);
    // Выдача не стирает: команда лежит, пока не услышан результат.
    TEST_ASSERT_EQUAL(1, box.pending(kLeaf));
}

// Результат команды услышан - команда удалена из ящика.
void test_remove_on_result() {
    Mailbox box{Config()};
    box.heard(kLeaf, 0);
    box.put(cmd(kLeaf, 1), 0);
    box.put(cmd(kLeaf, 2), 0);
    TEST_ASSERT_FALSE(box.remove(kLeaf, 9));
    TEST_ASSERT_FALSE(box.remove(51, 1));  // чужой лист
    TEST_ASSERT_TRUE(box.remove(kLeaf, 1));
    TEST_ASSERT_EQUAL(1, box.pending(kLeaf));
    TEST_ASSERT_EQUAL(1, box.stats().delivered);
    Collected got;
    collect(box, kLeaf, 0, got);
    TEST_ASSERT_EQUAL(2, got.ids[0]);
}

// Н-13: ящик полон (N_ящ) - новая команда вытесняет самую старую.
void test_full_box_evicts_oldest() {
    Mailbox box{Config()};
    box.heard(kLeaf, 0);
    for (uint16_t id = 1; id <= Mailbox::kPerLeaf; ++id)
        TEST_ASSERT_TRUE(box.put(cmd(kLeaf, id), id) == Mailbox::PutResult::Stored);
    TEST_ASSERT_TRUE(box.put(cmd(kLeaf, 100), 50) == Mailbox::PutResult::Evicted);
    TEST_ASSERT_EQUAL(Mailbox::kPerLeaf, box.pending(kLeaf));
    TEST_ASSERT_EQUAL(1, box.stats().evicted);
    Collected got;
    collect(box, kLeaf, 0, got);
    TEST_ASSERT_EQUAL(2, got.ids[0]);  // первая (1) вытеснена
    TEST_ASSERT_EQUAL(100, got.ids[got.n - 1]);
}

// Общее место кончилось - вытесняется самая старая команда узла.
void test_pool_full_evicts_oldest_overall() {
    Mailbox box{Config()};
    const size_t leaves = Mailbox::kSlots / Mailbox::kPerLeaf;
    for (size_t l = 0; l < leaves; ++l) box.heard(static_cast<uint16_t>(100 + l), 0);
    box.heard(999, 0);
    uint16_t id = 1;
    for (size_t l = 0; l < leaves; ++l)
        for (size_t k = 0; k < Mailbox::kPerLeaf; ++k) box.put(cmd(static_cast<uint16_t>(100 + l), id++), 0);
    TEST_ASSERT_EQUAL(Mailbox::kSlots, box.total());
    TEST_ASSERT_TRUE(box.put(cmd(999, 500), 0) == Mailbox::PutResult::Evicted);
    TEST_ASSERT_EQUAL(Mailbox::kSlots, box.total());
    TEST_ASSERT_EQUAL(Mailbox::kPerLeaf - 1, box.pending(100));  // у первого листа - минус самая старая
    TEST_ASSERT_EQUAL(1, box.pending(999));
}

// Сервер повторил ту же команду: не дублируется, срок продлён.
void test_repeat_refreshes() {
    Config cfg;
    Mailbox box{cfg};
    box.heard(kLeaf, 0);
    box.put(cmd(kLeaf, 5), 0);
    TEST_ASSERT_TRUE(box.put(cmd(kLeaf, 5), cfg.mailboxKeepMs - 1000) == Mailbox::PutResult::Refreshed);
    TEST_ASSERT_EQUAL(1, box.pending(kLeaf));
    box.expire(cfg.mailboxKeepMs + 1000);  // от первой - срок вышел, от повтора - нет
    TEST_ASSERT_EQUAL(1, box.pending(kLeaf));
}

// Н-03: срок хранения - из команды, а если там 0 - t_хран.
void test_ttl_from_command_or_default() {
    Config cfg;
    Mailbox box{cfg};
    box.heard(kLeaf, 0);
    box.put(cmd(kLeaf, 1, 2), 0);  // 2 минуты
    box.put(cmd(kLeaf, 2, 0), 0);  // t_хран (30 мин)
    box.expire(2 * 60000 - 1);
    TEST_ASSERT_EQUAL(2, box.pending(kLeaf));
    box.expire(2 * 60000);
    TEST_ASSERT_EQUAL(1, box.pending(kLeaf));
    TEST_ASSERT_EQUAL(1, box.stats().expired);
    box.expire(cfg.mailboxKeepMs - 1);
    TEST_ASSERT_EQUAL(1, box.pending(kLeaf));
    box.expire(cfg.mailboxKeepMs);
    TEST_ASSERT_EQUAL(0, box.pending(kLeaf));
}

// Срок считается правильно и через переход millis через 2^32.
void test_ttl_across_millis_wrap() {
    Mailbox box{Config()};
    const uint32_t start = 0xFFFFFFFFUL - 30000;
    box.heard(kLeaf, start);
    box.put(cmd(kLeaf, 1, 1), start);  // 1 минута
    box.expire(start + 59000);  // уже после перехода через 0
    TEST_ASSERT_EQUAL(1, box.pending(kLeaf));
    box.expire(start + 60000);
    TEST_ASSERT_EQUAL(0, box.pending(kLeaf));
}

// Р-07: лист молчит t_сосед - забыт, его ящик стёрт.
void test_neighbor_forgotten_box_cleared() {
    Config cfg;
    Mailbox box{cfg};
    box.heard(kLeaf, 0);
    box.put(cmd(kLeaf, 1, 255), 0);
    box.heard(kLeaf, 1000);
    box.expire(1000 + cfg.neighborForgetMs - 1);
    TEST_ASSERT_TRUE(box.isNeighbor(kLeaf));
    // Команда на 255 мин к этому времени стёрта по сроку; кладём свежую.
    box.put(cmd(kLeaf, 2, 0), 1000 + cfg.neighborForgetMs - 1000);
    box.expire(1000 + cfg.neighborForgetMs);
    TEST_ASSERT_FALSE(box.isNeighbor(kLeaf));
    TEST_ASSERT_EQUAL(0, box.total());
    TEST_ASSERT_EQUAL(1, box.stats().forgotten);
    TEST_ASSERT_TRUE(box.put(cmd(kLeaf, 3), 0) == Mailbox::PutResult::NotNeighbor);
}

// Таблица соседей полна: новый лист вытесняет того, кого не слышали дольше всех.
void test_neighbor_table_full() {
    Mailbox box{Config()};
    for (size_t i = 0; i < Mailbox::kLeaves; ++i) box.heard(static_cast<uint16_t>(100 + i), 1000 + i);
    box.heard(100, 5000);  // 100 - снова слышен, давнее всех теперь 101
    box.put(cmd(101, 1), 5000);
    box.heard(999, 6000);
    TEST_ASSERT_TRUE(box.isNeighbor(999));
    TEST_ASSERT_TRUE(box.isNeighbor(100));
    TEST_ASSERT_FALSE(box.isNeighbor(101));
    TEST_ASSERT_EQUAL(0, box.pending(101));
    TEST_ASSERT_EQUAL(Mailbox::kLeaves, box.neighbors());
}

// Н-11: команда «всем» - в ящик каждого соседа-листа; результат одного
// листа убирает только его копию.
void test_broadcast_each_neighbor() {
    Mailbox box{Config()};
    box.heard(kLeaf, 0);
    box.heard(51, 0);
    TEST_ASSERT_TRUE(box.put(cmd(kBroadcast, 9), 0) == Mailbox::PutResult::Stored);
    TEST_ASSERT_EQUAL(1, box.pending(kLeaf));
    TEST_ASSERT_EQUAL(1, box.pending(51));
    TEST_ASSERT_TRUE(box.remove(kLeaf, 9));
    TEST_ASSERT_EQUAL(0, box.pending(kLeaf));
    TEST_ASSERT_EQUAL(1, box.pending(51));
}

// Н-06: в подтверждение - сколько влезает; остальное - со следующего места.
void test_fill_what_fits_then_rest() {
    Mailbox box{Config()};
    box.heard(kLeaf, 0);
    uint8_t big[100];
    for (size_t i = 0; i < sizeof big; ++i) big[i] = static_cast<uint8_t>(i);
    for (uint16_t id = 1; id <= 4; ++id) box.put(cmd(kLeaf, id, 0, 70, big, sizeof big), 0);
    Collected got;
    const int first = collect(box, kLeaf, 0, got);
    TEST_ASSERT_EQUAL(2, first);  // 2 × 108 байт влезают в 241, третья - нет
    TEST_ASSERT_EQUAL(1, got.ids[0]);
    TEST_ASSERT_EQUAL(2, got.ids[1]);
    const int second = collect(box, kLeaf, static_cast<size_t>(first), got);
    TEST_ASSERT_EQUAL(2, second);
    TEST_ASSERT_EQUAL(3, got.ids[0]);
    TEST_ASSERT_EQUAL(4, got.ids[1]);
    TEST_ASSERT_EQUAL(0, collect(box, kLeaf, 4, got));
}

// Граница: самое длинное значение влезает в подтверждение одно, на 1 байт
// длиннее - не кладётся.
void test_value_size_limit() {
    Mailbox box{Config()};
    box.heard(kLeaf, 0);
    uint8_t v[Mailbox::kMaxValue + 1] = {};
    TEST_ASSERT_TRUE(box.put(cmd(kLeaf, 1, 0, 200, v, Mailbox::kMaxValue + 1), 0) ==
                     Mailbox::PutResult::TooBig);
    TEST_ASSERT_TRUE(box.put(cmd(kLeaf, 2, 0, 200, v, Mailbox::kMaxValue), 0) ==
                     Mailbox::PutResult::Stored);
    Collected got;
    TEST_ASSERT_EQUAL(1, collect(box, kLeaf, 0, got));
}

// Н-14: перезагрузка узла - ящики и соседи пусты.
void test_clear_like_reboot() {
    Mailbox box{Config()};
    box.heard(kLeaf, 0);
    box.put(cmd(kLeaf, 1), 0);
    box.clear();
    TEST_ASSERT_EQUAL(0, box.total());
    TEST_ASSERT_EQUAL(0, box.neighbors());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_neighbor_learned_from_packet);
    RUN_TEST(test_not_neighbor_not_stored);
    RUN_TEST(test_store_and_fill);
    RUN_TEST(test_remove_on_result);
    RUN_TEST(test_full_box_evicts_oldest);
    RUN_TEST(test_pool_full_evicts_oldest_overall);
    RUN_TEST(test_repeat_refreshes);
    RUN_TEST(test_ttl_from_command_or_default);
    RUN_TEST(test_ttl_across_millis_wrap);
    RUN_TEST(test_neighbor_forgotten_box_cleared);
    RUN_TEST(test_neighbor_table_full);
    RUN_TEST(test_broadcast_each_neighbor);
    RUN_TEST(test_fill_what_fits_then_rest);
    RUN_TEST(test_value_size_limit);
    RUN_TEST(test_clear_like_reboot);
    return UNITY_END();
}
