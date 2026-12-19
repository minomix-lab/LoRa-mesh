// Маленький набор проверок без сторонних библиотек.
// Имена как в библиотеке Unity, чтобы проверки было легко перенести.
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace check {
inline int& failures() { static int f = 0; return f; }
inline int& total() { static int t = 0; return t; }
inline bool& currentFailed() { static bool b = false; return b; }
inline void fail(const char* file, int line, const char* what) {
    printf("    ОШИБКА %s:%d: %s\n", file, line, what);
    currentFailed() = true;
}
}  // namespace check

#define CHECK_(cond, text) \
    do { if (!(cond)) check::fail(__FILE__, __LINE__, text); } while (0)

#define TEST_ASSERT_TRUE(c) CHECK_((c), "ожидалось «да»: " #c)
#define TEST_ASSERT_FALSE(c) CHECK_(!(c), "ожидалось «нет»: " #c)
#define TEST_ASSERT_EQUAL(exp, act) \
    CHECK_((long long)(exp) == (long long)(act), "не равно: " #exp " и " #act)
#define TEST_ASSERT_EQUAL_HEX8(e, a) TEST_ASSERT_EQUAL((uint8_t)(e), (uint8_t)(a))
#define TEST_ASSERT_EQUAL_HEX16(e, a) TEST_ASSERT_EQUAL((uint16_t)(e), (uint16_t)(a))
#define TEST_ASSERT_EQUAL_UINT32(e, a) TEST_ASSERT_EQUAL((uint32_t)(e), (uint32_t)(a))
#define TEST_ASSERT_EQUAL_UINT8_ARRAY(e, a, n) \
    CHECK_(memcmp((e), (a), (n)) == 0, "байты различаются: " #e " и " #a)
#define TEST_ASSERT_EQUAL_STRING(e, a) \
    CHECK_(strcmp((e), (a)) == 0, "строки различаются: " #e " и " #a)

#define UNITY_BEGIN() (printf("Проверки:\n"), 0)
#define RUN_TEST(fn)                                                   \
    do {                                                               \
        check::currentFailed() = false;                                \
        check::total()++;                                              \
        fn();                                                          \
        if (check::currentFailed()) check::failures()++;               \
        printf("  %s %s\n", check::currentFailed() ? "[НЕТ]" : "[ОК] ", #fn); \
    } while (0)
#define UNITY_END()                                                            \
    (printf("Итог: %d из %d прошли\n", check::total() - check::failures(),    \
            check::total()),                                                   \
     check::failures() == 0 ? 0 : 1)
