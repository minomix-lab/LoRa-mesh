// Проверки памяти листа во сне (leaf_state.h). Запуск: tests/run_tests.bat
#include "check.h"
#include "fakes.h"

#include "leaf_state.h"

using namespace loramesh;
using fake::FakeClock;
using fake::FakeStorage;
using fake::FakeTime;

static LeafMeasurement sample(uint32_t time, int32_t v0) {
    LeafMeasurement m;
    m.time = time;
    m.value[0] = v0;
    m.value[1] = -v0;
    m.present = 0x3;  // есть первые два датчика
    m.flags = LeafMeasurement::TimeExact;
    return m;
}

static bool sameMeasurement(const LeafMeasurement& a, const LeafMeasurement& b) {
    if (a.time != b.time || a.present != b.present || a.flags != b.flags) return false;
    for (size_t i = 0; i < LeafState::kSensors; ++i)
        if (a.value[i] != b.value[i]) return false;
    return true;
}

// Состояние помещается в память во сне ESP32 (RtcStorage::kCapacity = 3072).
void test_fits_rtc_memory() {
    TEST_ASSERT_TRUE(LeafState::kStoredSize <= 3072);
}

// Первое включение: памяти нет - чистое состояние, номер пакета случайный.
void test_first_start_is_empty() {
    FakeTime t;
    FakeClock clock(t);
    clock.setFixedRandom(12345);
    FakeStorage st;
    Config cfg;
    LeafState s;
    TEST_ASSERT_TRUE(s.load(st, clock, cfg) == LeafState::LoadResult::Empty);
    TEST_ASSERT_EQUAL(12345, s.peekSeq());
    TEST_ASSERT_EQUAL(0, s.count());
    TEST_ASSERT_EQUAL(0, s.commandCount());
    TEST_ASSERT_EQUAL_UINT32(cfg.measurePeriodMs, s.measurePeriodMs());
    TEST_ASSERT_EQUAL_UINT32(cfg.sendPeriodMs, s.sendPeriodMs());
    TEST_ASSERT_EQUAL_UINT32(0, s.lastSendSec());
}

// Сохранить - загрузить: всё то же самое.
void test_save_load_same() {
    FakeTime t;
    FakeClock clock(t);
    FakeStorage st;
    Config cfg;
    LeafState a;
    a.reset(clock, cfg);
    const uint16_t codes[2] = {1, 300};
    const uint8_t widths[2] = {2, 4};
    TEST_ASSERT_TRUE(a.setSensors(codes, widths, 2));
    for (int i = 0; i < 5; ++i) a.push(sample(1000 + i * 60, 2300 + i));
    a.rememberCommand(7);
    a.rememberCommand(9);
    a.setMeasurePeriodMs(10000);
    a.setSendPeriodMs(60000);
    a.setLastSendSec(1790000000UL);
    a.takeSeq();
    a.save(st);

    LeafState b;
    TEST_ASSERT_TRUE(b.load(st, clock, cfg) == LeafState::LoadResult::Restored);
    TEST_ASSERT_EQUAL(a.peekSeq(), b.peekSeq());
    TEST_ASSERT_EQUAL(5, b.count());
    for (size_t i = 0; i < 5; ++i) TEST_ASSERT_TRUE(sameMeasurement(a.at(i), b.at(i)));
    TEST_ASSERT_EQUAL(2, b.sensorCount());
    TEST_ASSERT_EQUAL(300, b.sensorCode(1));
    TEST_ASSERT_EQUAL(4, b.sensorWidth(1));
    TEST_ASSERT_TRUE(b.commandDone(7));
    TEST_ASSERT_TRUE(b.commandDone(9));
    TEST_ASSERT_FALSE(b.commandDone(8));
    TEST_ASSERT_EQUAL_UINT32(10000, b.measurePeriodMs());
    TEST_ASSERT_EQUAL_UINT32(60000, b.sendPeriodMs());
    TEST_ASSERT_EQUAL_UINT32(1790000000UL, b.lastSendSec());
}

// Испорченный байт (сбой, просадка) - чистое состояние со случайным номером (З-08).
void test_corrupted_byte_gives_clean_state() {
    FakeTime t;
    FakeClock clock(t);
    FakeStorage st;
    Config cfg;
    LeafState a;
    clock.setFixedRandom(100);
    a.reset(clock, cfg);
    for (int i = 0; i < 3; ++i) a.push(sample(i, i));
    a.rememberCommand(5);
    a.save(st);

    // Портим по очереди байты в разных местах: каждый раз - Corrupted.
    const size_t places[] = {3, 20, LeafState::kStoredSize / 2, LeafState::kStoredSize - 4};
    for (size_t p : places) {
        LeafState fresh;
        st.raw()[p] ^= 0x10;
        clock.setFixedRandom(4321);
        const LeafState::LoadResult r = fresh.load(st, clock, cfg);
        TEST_ASSERT_TRUE(r == LeafState::LoadResult::Corrupted);
        TEST_ASSERT_EQUAL(0, fresh.count());
        TEST_ASSERT_FALSE(fresh.commandDone(5));
        TEST_ASSERT_EQUAL(4321, fresh.peekSeq());  // не 100 и не 0
        st.raw()[p] ^= 0x10;  // вернуть
    }
    LeafState ok;
    TEST_ASSERT_TRUE(ok.load(st, clock, cfg) == LeafState::LoadResult::Restored);
    TEST_ASSERT_EQUAL(3, ok.count());
}

// Номер пакета после сбоя каждый раз начинается с разного места.
void test_random_seq_differs() {
    FakeTime t;
    FakeClock c1(t, 1), c2(t, 2);
    FakeStorage st;
    Config cfg;
    LeafState a, b;
    a.load(st, c1, cfg);
    b.load(st, c2, cfg);
    TEST_ASSERT_TRUE(a.peekSeq() != b.peekSeq());
}

// Записано другой версией библиотеки - чистое состояние.
void test_other_version_gives_clean_state() {
    FakeTime t;
    FakeClock clock(t);
    FakeStorage st;
    Config cfg;
    LeafState a;
    a.reset(clock, cfg);
    a.push(sample(1, 1));
    a.save(st);
    // Версия - первые 2 байта (младший первым).
    st.raw()[0] = static_cast<uint8_t>(LeafState::kVersion + 1);
    st.raw()[1] = 0;
    LeafState b;
    TEST_ASSERT_TRUE(b.load(st, clock, cfg) == LeafState::LoadResult::OtherVersion);
    TEST_ASSERT_EQUAL(0, b.count());
}

// Буфер переполнен - вытесняется самый старый замер (В-03), потери считаются.
void test_overflow_evicts_oldest() {
    FakeTime t;
    FakeClock clock(t);
    Config cfg;
    LeafState s;
    s.reset(clock, cfg);
    const size_t n = LeafState::kBufferSize;
    for (size_t i = 0; i < n; ++i) TEST_ASSERT_TRUE(s.push(sample(static_cast<uint32_t>(i), 0)));
    TEST_ASSERT_TRUE(s.full());
    TEST_ASSERT_EQUAL(0, s.lostCount());
    TEST_ASSERT_FALSE(s.push(sample(static_cast<uint32_t>(n), 0)));
    TEST_ASSERT_FALSE(s.push(sample(static_cast<uint32_t>(n + 1), 0)));
    TEST_ASSERT_EQUAL(n, s.count());
    TEST_ASSERT_EQUAL(2, s.lostCount());
    TEST_ASSERT_EQUAL_UINT32(2, s.at(0).time);          // 0 и 1 вытеснены
    TEST_ASSERT_EQUAL_UINT32(n + 1, s.at(n - 1).time);  // новейший - последний
}

// Р3: замеры лежат в настоящей ширине датчиков. Сколько влезает, зависит от
// датчиков; значения (со знаком, «нет значения») и порядок переживают круг
// по буферу и сон.
void test_capacity_by_sensor_width() {
    FakeTime t;
    FakeClock clock(t);
    FakeStorage st;
    Config cfg;
    uint16_t codes[LeafState::kSensors];
    uint8_t widths[LeafState::kSensors];
    for (uint8_t w = 1; w <= 4; ++w) {
        const uint8_t counts[] = {1, 3, 16};
        for (uint8_t n : counts) {
            for (uint8_t i = 0; i < n; ++i) {
                codes[i] = static_cast<uint16_t>(100 + i);
                widths[i] = w;
            }
            LeafState s;
            s.reset(clock, cfg);
            TEST_ASSERT_TRUE(s.setSensors(codes, widths, n));
            size_t want = Config::leafBufferBytes / (5u + static_cast<size_t>(n) * w);
            if (want > LeafState::kBufferSize) want = LeafState::kBufferSize;
            TEST_ASSERT_EQUAL(want, s.capacity());
            const int32_t top = 100 << (8 * (w - 1));  // -1 (одни единицы) не попадается
            const auto value = [&](size_t k, uint8_t i) {
                return static_cast<int32_t>((k + i) % 2 ? -(top - static_cast<int32_t>(k % 50) - i)
                                                        : top - static_cast<int32_t>(k % 50) - i);
            };
            const size_t total = want + 7;  // 7 самых старых вытеснены
            for (size_t k = 0; k < total; ++k) {
                LeafMeasurement m;
                m.time = static_cast<uint32_t>(k);
                m.flags = k % 3 ? LeafMeasurement::TimeExact : 0;
                m.present = 0xFFFF;
                for (uint8_t i = 0; i < n; ++i) m.value[i] = value(k, i);
                if (k % 5 == 0) m.present = 0xFFFE;  // первый датчик не ответил
                s.push(m);
            }
            TEST_ASSERT_TRUE(s.full());
            TEST_ASSERT_EQUAL(7, s.lostCount());
            s.save(st);
            LeafState b;
            TEST_ASSERT_TRUE(b.load(st, clock, cfg) == LeafState::LoadResult::Restored);
            TEST_ASSERT_EQUAL(want, b.count());
            for (size_t j = 0; j < want; ++j) {
                const size_t k = j + 7;
                const LeafMeasurement m = b.at(j);
                TEST_ASSERT_EQUAL_UINT32(k, m.time);
                TEST_ASSERT_TRUE((m.flags != 0) == (k % 3 != 0));
                TEST_ASSERT_TRUE(((m.present & 1u) != 0) == (k % 5 != 0));
                for (uint8_t i = 1; i < n; ++i) TEST_ASSERT_EQUAL(value(k, i), m.value[i]);
            }
        }
    }
}

// Стереть отправленные: уходят самые старые, порядок остальных сохраняется.
void test_drop_oldest() {
    FakeTime t;
    FakeClock clock(t);
    Config cfg;
    LeafState s;
    s.reset(clock, cfg);
    for (uint32_t i = 0; i < 5; ++i) s.push(sample(i, 0));
    s.dropOldest(3);
    TEST_ASSERT_EQUAL(2, s.count());
    TEST_ASSERT_EQUAL_UINT32(3, s.at(0).time);
    s.dropOldest(10);  // больше, чем есть
    TEST_ASSERT_EQUAL(0, s.count());
    s.push(sample(9, 0));
    TEST_ASSERT_EQUAL_UINT32(9, s.at(0).time);
}

// Номер пакета растёт между «снами» и переходит 65535 -> 0.
void test_seq_grows_across_sleeps() {
    FakeTime t;
    FakeClock clock(t);
    clock.setFixedRandom(65534);
    FakeStorage st;
    Config cfg;
    uint16_t got[4];
    for (int sleep = 0; sleep < 4; ++sleep) {
        LeafState s;  // после пробуждения обычная память пуста
        const LeafState::LoadResult r = s.load(st, clock, cfg);
        TEST_ASSERT_TRUE(r == (sleep == 0 ? LeafState::LoadResult::Empty : LeafState::LoadResult::Restored));
        got[sleep] = s.takeSeq();
        s.save(st);
    }
    TEST_ASSERT_EQUAL(65534, got[0]);
    TEST_ASSERT_EQUAL(65535, got[1]);
    TEST_ASSERT_EQUAL(0, got[2]);
    TEST_ASSERT_EQUAL(1, got[3]);
}

// Помнятся последние N_ком номеров выполненных команд, по кругу.
void test_commands_ring() {
    FakeTime t;
    FakeClock clock(t);
    FakeStorage st;
    Config cfg;
    LeafState s;
    s.reset(clock, cfg);
    const size_t n = LeafState::kCommands;
    for (size_t i = 0; i < n; ++i) s.rememberCommand(static_cast<uint16_t>(100 + i));
    s.rememberCommand(100);  // повтор не занимает места
    TEST_ASSERT_EQUAL(n, s.commandCount());
    TEST_ASSERT_TRUE(s.commandDone(100));
    s.rememberCommand(500);  // вытесняет самую старую - 100
    s.save(st);
    LeafState b;
    b.load(st, clock, cfg);
    TEST_ASSERT_FALSE(b.commandDone(100));
    TEST_ASSERT_TRUE(b.commandDone(101));
    TEST_ASSERT_TRUE(b.commandDone(static_cast<uint16_t>(100 + n - 1)));
    TEST_ASSERT_TRUE(b.commandDone(500));
    TEST_ASSERT_EQUAL(n, b.commandCount());
}

// Сменился список датчиков - старые замеры стираются и считаются потерянными.
void test_sensors_change_clears_buffer() {
    FakeTime t;
    FakeClock clock(t);
    Config cfg;
    LeafState s;
    s.reset(clock, cfg);
    const uint16_t codes[2] = {1, 2};
    const uint8_t widths[2] = {2, 2};
    TEST_ASSERT_TRUE(s.setSensors(codes, widths, 2));
    s.push(sample(1, 1));
    s.push(sample(2, 2));
    TEST_ASSERT_TRUE(s.setSensors(codes, widths, 2));  // тот же список
    TEST_ASSERT_EQUAL(2, s.count());
    const uint16_t other[2] = {1, 3};
    TEST_ASSERT_TRUE(s.setSensors(other, widths, 2));
    TEST_ASSERT_EQUAL(0, s.count());
    TEST_ASSERT_EQUAL(2, s.lostCount());
    const uint8_t bad[2] = {2, 5};
    TEST_ASSERT_FALSE(s.setSensors(codes, bad, 2));  // ширина 5 - нельзя
    TEST_ASSERT_EQUAL(3, s.sensorCode(1));           // ничего не поменялось
    uint16_t many[LeafState::kSensors + 1] = {};
    uint8_t w[LeafState::kSensors + 1] = {};
    TEST_ASSERT_FALSE(s.setSensors(many, w, static_cast<uint8_t>(LeafState::kSensors + 1)));
}

// T2: память с верной суммой, но периодом, которого не может поставить ни
// настройка, ни команда (0, 1 мс, 49 суток), - испорчена: иначе лист
// просыпался бы каждую секунду или замолчал. Период из настройки (даже
// короче 10 с, как у стенда) и из команды - цел.
void test_impossible_period_is_corrupted() {
    FakeTime t;
    FakeClock clock(t);
    FakeStorage st;
    Config cfg;
    cfg.measurePeriodMs = 5000;  // как у StandLeaf
    const uint32_t bad[] = {0, 1, 9999, 86400001UL, 0xFFFFFFFFUL};
    for (uint32_t v : bad) {
        for (int which = 0; which < 2; ++which) {
            LeafState a;
            a.reset(clock, cfg);
            a.push(sample(1, 1));
            if (which == 0) a.setMeasurePeriodMs(v); else a.setSendPeriodMs(v);
            a.save(st);
            LeafState b;
            TEST_ASSERT_TRUE(b.load(st, clock, cfg) == LeafState::LoadResult::Corrupted);
            TEST_ASSERT_EQUAL(cfg.measurePeriodMs, b.measurePeriodMs());
            TEST_ASSERT_EQUAL(cfg.sendPeriodMs, b.sendPeriodMs());
        }
    }
    const uint32_t good[] = {10000, 120000, 86400000UL};
    for (uint32_t v : good) {
        LeafState a;
        a.reset(clock, cfg);
        a.setMeasurePeriodMs(v);
        a.setSendPeriodMs(v);
        a.save(st);
        LeafState b;
        TEST_ASSERT_TRUE(b.load(st, clock, cfg) == LeafState::LoadResult::Restored);
        TEST_ASSERT_EQUAL(v, b.sendPeriodMs());
    }
    LeafState a;
    a.reset(clock, cfg);  // 5000 мс из настройки
    a.save(st);
    LeafState b;
    TEST_ASSERT_TRUE(b.load(st, clock, cfg) == LeafState::LoadResult::Restored);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_fits_rtc_memory);
    RUN_TEST(test_first_start_is_empty);
    RUN_TEST(test_save_load_same);
    RUN_TEST(test_corrupted_byte_gives_clean_state);
    RUN_TEST(test_random_seq_differs);
    RUN_TEST(test_other_version_gives_clean_state);
    RUN_TEST(test_overflow_evicts_oldest);
    RUN_TEST(test_capacity_by_sensor_width);
    RUN_TEST(test_drop_oldest);
    RUN_TEST(test_seq_grows_across_sleeps);
    RUN_TEST(test_commands_ring);
    RUN_TEST(test_sensors_change_clears_buffer);
    RUN_TEST(test_impossible_period_is_corrupted);
    return UNITY_END();
}
