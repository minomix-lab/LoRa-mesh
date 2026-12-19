// Проверки таблицы повторов (dedup.h). Запуск: tests/run_tests.bat
#include "check.h"

#include "dedup.h"

using namespace loramesh;

static const uint32_t kMem = 10 * 60000UL;  // t_пам по умолчанию

// Первый раз - новый, дальше - повтор, копии считаются.
void test_new_then_repeat() {
    DedupTable t(kMem);
    DedupTable::Result r = t.mark(5, 100, PacketType::Data, 1000);
    TEST_ASSERT_TRUE(r.isNew);
    TEST_ASSERT_EQUAL(1, r.copies);
    r = t.mark(5, 100, PacketType::Data, 1200);
    TEST_ASSERT_FALSE(r.isNew);
    TEST_ASSERT_EQUAL(2, r.copies);
    r = t.mark(5, 100, PacketType::Data, 1300);
    TEST_ASSERT_EQUAL(3, r.copies);
    TEST_ASSERT_TRUE(t.seen(5, 100, PacketType::Data, 1300));
    TEST_ASSERT_EQUAL(1, t.count());
}

// Другое устройство, другой номер или другой вид - это другой пакет.
void test_key_fields_differ() {
    DedupTable t(kMem);
    t.mark(5, 100, PacketType::Data, 0);
    TEST_ASSERT_TRUE(t.mark(6, 100, PacketType::Data, 0).isNew);
    TEST_ASSERT_TRUE(t.mark(5, 101, PacketType::Data, 0).isNew);
    TEST_ASSERT_TRUE(t.mark(5, 100, PacketType::Ack, 0).isNew);
    TEST_ASSERT_EQUAL(4, t.count());
}

// Номера 65535 и 0 различаются: после круга счётчика номеров пакет новый (В-16).
void test_seq_wrap_65535_and_0() {
    DedupTable t(kMem);
    TEST_ASSERT_TRUE(t.mark(5, 65535, PacketType::Data, 0).isNew);
    TEST_ASSERT_TRUE(t.mark(5, 0, PacketType::Data, 10).isNew);
    TEST_ASSERT_FALSE(t.mark(5, 65535, PacketType::Data, 20).isNew);
}

// Один пакет с разным счётчиком прыжков - повтор: счётчик не входит в ключ.
void test_hops_not_in_key() {
    DedupTable t(kMem);
    Header h;
    h.device = 9;
    h.seq = 42;
    h.hops = 5;
    TEST_ASSERT_TRUE(t.mark(h, 0).isNew);
    h.hops = 4;  // тот же пакет, переданный соседом дальше
    TEST_ASSERT_FALSE(t.mark(h, 50).isNew);
}

// Через t_пам запись забыта, и пакет снова считается новым.
void test_forgotten_after_memory_time() {
    DedupTable t(kMem);
    t.mark(5, 100, PacketType::Data, 1000);
    TEST_ASSERT_FALSE(t.mark(5, 100, PacketType::Data, 1000 + kMem - 1).isNew);
    TEST_ASSERT_FALSE(t.seen(5, 100, PacketType::Data, 1000 + kMem));
    TEST_ASSERT_TRUE(t.mark(5, 100, PacketType::Data, 1000 + kMem).isNew);
    t.expire(1000 + 2 * kMem);
    TEST_ASSERT_EQUAL(0, t.count());
}

// При переполнении вытесняется самый старый пакет, остальные помнятся.
void test_overflow_evicts_oldest() {
    DedupTable t(kMem);
    const uint16_t n = static_cast<uint16_t>(DedupTable::kSize);
    for (uint16_t i = 0; i < n; ++i) t.mark(1, i, PacketType::Data, i);
    TEST_ASSERT_EQUAL(DedupTable::kSize, t.count());
    t.mark(1, n, PacketType::Data, n);  // ещё один - места нет
    TEST_ASSERT_EQUAL(DedupTable::kSize, t.count());
    TEST_ASSERT_FALSE(t.seen(1, 0, PacketType::Data, n));  // самый старый забыт
    TEST_ASSERT_TRUE(t.seen(1, 1, PacketType::Data, n));
    TEST_ASSERT_TRUE(t.seen(1, n, PacketType::Data, n));
    TEST_ASSERT_TRUE(t.seen(1, n - 1, PacketType::Data, n));
}

// Переход millis через 2^32 (раз в 49 дней) не ломает возраст записи.
void test_millis_wraparound() {
    DedupTable t(kMem);
    const uint32_t before = 0xFFFFFFFFu - 1000;  // за секунду до перехода
    t.mark(5, 7, PacketType::Data, before);
    TEST_ASSERT_FALSE(t.mark(5, 7, PacketType::Data, 2000).isNew);  // прошло 3 с
    TEST_ASSERT_TRUE(t.seen(5, 7, PacketType::Data, before + kMem - 1));
    TEST_ASSERT_FALSE(t.seen(5, 7, PacketType::Data, before + kMem));
}

// Счётчик копий не переполняется, clear забывает всё.
void test_copies_saturate_and_clear() {
    DedupTable t(kMem);
    DedupTable::Result r = {true, 0};
    for (int i = 0; i < 300; ++i) r = t.mark(5, 1, PacketType::Data, 0);
    TEST_ASSERT_EQUAL(255, r.copies);
    t.clear();
    TEST_ASSERT_EQUAL(0, t.count());
    TEST_ASSERT_TRUE(t.mark(5, 1, PacketType::Data, 0).isNew);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_new_then_repeat);
    RUN_TEST(test_key_fields_differ);
    RUN_TEST(test_seq_wrap_65535_and_0);
    RUN_TEST(test_hops_not_in_key);
    RUN_TEST(test_forgotten_after_memory_time);
    RUN_TEST(test_overflow_evicts_oldest);
    RUN_TEST(test_millis_wraparound);
    RUN_TEST(test_copies_saturate_and_clear);
    return UNITY_END();
}
