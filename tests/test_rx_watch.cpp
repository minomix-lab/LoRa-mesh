// Проверки «идёт ли приём» (rx_watch.h). Запуск: tests/run_tests.bat
#include "check.h"

#include "rx_watch.h"

using namespace loramesh;

static const uint32_t kPre = 205, kPkt = 2100;

// Тихо - не занято; начало пакета и заголовок - занято до конца пакета.
void test_packet_in_progress() {
    RxWatch w;
    TEST_ASSERT_FALSE(w.receiving(0, false, false, kPre, kPkt));
    TEST_ASSERT_TRUE(w.receiving(10, true, false, kPre, kPkt));
    TEST_ASSERT_TRUE(w.receiving(200, true, false, kPre, kPkt));
    TEST_ASSERT_TRUE(w.receiving(210, true, true, kPre, kPkt));   // отсчёт заново - от заголовка
    TEST_ASSERT_TRUE(w.receiving(2300, true, true, kPre, kPkt));
}

// Начало послышалось из шума: заголовка нет - скоро перестаём верить.
void test_false_preamble_expires() {
    RxWatch w;
    TEST_ASSERT_TRUE(w.receiving(1000, true, false, kPre, kPkt));
    TEST_ASSERT_FALSE(w.receiving(1000 + kPre, true, false, kPre, kPkt));
    TEST_ASSERT_FALSE(w.receiving(9000, true, false, kPre, kPkt));
}

// Пакет оборвался: отметка заголовка не держит канал занятым вечно.
void test_stuck_header_expires() {
    RxWatch w;
    TEST_ASSERT_TRUE(w.receiving(1000, true, true, kPre, kPkt));
    TEST_ASSERT_FALSE(w.receiving(1000 + kPkt, true, true, kPre, kPkt));
}

// Прочитали пакет, сразу начался следующий: отсчёт у него свой.
void test_reset_between_packets() {
    RxWatch w;
    TEST_ASSERT_TRUE(w.receiving(0, true, true, kPre, kPkt));
    w.reset();
    TEST_ASSERT_TRUE(w.receiving(5000, true, true, kPre, kPkt));
}

// Счётчик миллисекунд перешёл через 0 (49,7 суток).
void test_clock_wrap() {
    RxWatch w;
    TEST_ASSERT_TRUE(w.receiving(0xFFFFFFF0u, true, false, kPre, kPkt));
    TEST_ASSERT_TRUE(w.receiving(50, true, false, kPre, kPkt));
    TEST_ASSERT_FALSE(w.receiving(300, true, false, kPre, kPkt));
}

// SF10, 125 кГц: символ 8,192 мс, 25 символов - 205 мс; SF7 - 26 мс.
void test_preamble_header_time() {
    TEST_ASSERT_EQUAL(205, preambleHeaderMs(10, 125.0f, 8));
    TEST_ASSERT_EQUAL(26, preambleHeaderMs(7, 125.0f, 8));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_packet_in_progress);
    RUN_TEST(test_false_preamble_expires);
    RUN_TEST(test_stuck_header_expires);
    RUN_TEST(test_reset_between_packets);
    RUN_TEST(test_clock_wrap);
    RUN_TEST(test_preamble_header_time);
    return UNITY_END();
}
