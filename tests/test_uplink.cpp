// Проверки обмена шлюза с сервером (uplink.h). Запуск: tests/run_tests.bat
#include "check.h"

#include "uplink.h"

using namespace loramesh;

static char json[Uplink::kJsonSize];

// Пакет из заметки: сеть 1, замеры, лист, устройство 3, номер 4626...
static const uint8_t kSample[] = {0x01, 0x02, 0x00, 0x03, 0x04, 0x12, 0x01};
// 2026-12-18T10:05:00Z
static const uint32_t kSampleTime = 1797588300UL;

static void encodeStr(const char* in, char* out, size_t cap) {
    base64::encode(reinterpret_cast<const uint8_t*>(in), strlen(in), out, cap);
}

// Base64 на примерах из RFC 4648 (раздел 10) и на байтах 0 и 255.
void test_base64_known_examples() {
    char out[16];
    encodeStr("", out, sizeof(out));       TEST_ASSERT_EQUAL_STRING("", out);
    encodeStr("f", out, sizeof(out));      TEST_ASSERT_EQUAL_STRING("Zg==", out);
    encodeStr("fo", out, sizeof(out));     TEST_ASSERT_EQUAL_STRING("Zm8=", out);
    encodeStr("foo", out, sizeof(out));    TEST_ASSERT_EQUAL_STRING("Zm9v", out);
    encodeStr("foob", out, sizeof(out));   TEST_ASSERT_EQUAL_STRING("Zm9vYg==", out);
    encodeStr("fooba", out, sizeof(out));  TEST_ASSERT_EQUAL_STRING("Zm9vYmE=", out);
    encodeStr("foobar", out, sizeof(out)); TEST_ASSERT_EQUAL_STRING("Zm9vYmFy", out);
    const uint8_t bin[] = {0x00, 0xFF, 0x10};
    TEST_ASSERT_EQUAL(4, base64::encode(bin, 3, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("AP8Q", out);
    TEST_ASSERT_EQUAL(12, base64::encode(kSample, sizeof(kSample), out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("AQIAAwQSAQ==", out);
    // 48 байт - 64 знака (пример из заметки).
    TEST_ASSERT_EQUAL(64, base64::encodedLength(48));
    TEST_ASSERT_EQUAL(340, base64::encodedLength(kMaxPacket));

    uint8_t back[8];
    TEST_ASSERT_EQUAL(6, base64::decode("Zm9vYmFy", 8, back, sizeof(back)));
    TEST_ASSERT_EQUAL_UINT8_ARRAY("foobar", back, 6);
    TEST_ASSERT_EQUAL(1, base64::decode("Zg==", 4, back, sizeof(back)));
    TEST_ASSERT_EQUAL('f', back[0]);
    TEST_ASSERT_EQUAL(0, base64::decode("", 0, back, sizeof(back)));
}

// Туда и обратно - те же байты, для всех длин до 255.
void test_base64_round_trip() {
    uint8_t in[kMaxPacket], back[kMaxPacket];
    char text[base64::encodedLength(kMaxPacket) + 1];
    for (size_t i = 0; i < kMaxPacket; ++i) in[i] = static_cast<uint8_t>(i * 37 + 11);
    for (size_t n = 0; n <= kMaxPacket; ++n) {
        const size_t len = base64::encode(in, n, text, sizeof(text));
        TEST_ASSERT_EQUAL(base64::encodedLength(n), len);
        TEST_ASSERT_EQUAL((int)n, base64::decode(text, len, back, sizeof(back)));
        TEST_ASSERT_EQUAL_UINT8_ARRAY(in, back, n);
    }
}

// Испорченный текст и нехватка места - ошибка.
void test_base64_errors() {
    uint8_t out[8];
    TEST_ASSERT_EQUAL(-1, base64::decode("Zg=", 3, out, sizeof(out)));         // длина не кратна 4
    TEST_ASSERT_EQUAL(-1, base64::decode("Zm9!", 4, out, sizeof(out)));        // чужой знак
    TEST_ASSERT_EQUAL(-1, base64::decode("Zm9 ", 4, out, sizeof(out)));        // пробел
    TEST_ASSERT_EQUAL(-1, base64::decode("Zg==Zm9v", 8, out, sizeof(out)));    // «=» в середине
    TEST_ASSERT_EQUAL(-1, base64::decode("Zm=v", 4, out, sizeof(out)));        // «=» не в конце
    TEST_ASSERT_EQUAL(-1, base64::decode("Z===", 4, out, sizeof(out)));        // три «=»
    TEST_ASSERT_EQUAL(-1, base64::decode("Zm9vYmFy", 8, out, 5));             // не влезает
    char small[4];
    TEST_ASSERT_EQUAL(0, base64::encode(kSample, 3, small, sizeof(small)));    // нет места для нуля
}

// Запрос на сервер совпадает с образцом из заметки.
void test_json_matches_sample() {
    Uplink u;
    TEST_ASSERT_TRUE(u.push(kSample, sizeof(kSample), -87, 7.5f, kSampleTime, 1000));
    const size_t n = u.buildJson(1, 1000, json, sizeof(json));
    const char* expected =
        "{\"gateway\":1,\"source\":\"lora\",\"packets\":[{\"received_at\":\"2026-12-18T10:05:00Z\","
        "\"rssi\":-87,\"snr\":7.5,\"data\":\"AQIAAwQSAQ==\"}]}";
    TEST_ASSERT_EQUAL_STRING(expected, json);
    TEST_ASSERT_EQUAL(strlen(expected), n);
}

// Время неизвестно - null; дробная и отрицательная сила сигнала;
// високосный день.
void test_json_details() {
    Uplink u;
    u.push(kSample, 1, -120, -12.34f, 0, 0);
    u.push(kSample, 2, 0, 0.0f, 951868799UL, 0);  // 2000-02-29T23:59:59Z
    u.push(kSample, 3, -5, -0.04f, 86400, 0);       // 1970-01-02T00:00:00Z
    u.addStatus(17, true);  // отметки в POST не идут
    u.buildJson(65535, 0, json, sizeof(json));
    const char* expected =
        "{\"gateway\":65535,\"source\":\"lora\",\"packets\":["
        "{\"received_at\":null,\"rssi\":-120,\"snr\":-12.3,\"data\":\"AQ==\"},"
        "{\"received_at\":\"2000-02-29T23:59:59Z\",\"rssi\":0,\"snr\":0.0,\"data\":\"AQI=\"},"
        "{\"received_at\":\"1970-01-02T00:00:00Z\",\"rssi\":-5,\"snr\":0.0,\"data\":\"AQIA\"}]}";
    TEST_ASSERT_EQUAL_STRING(expected, json);

    // Пустая очередь - отправлять нечего.
    Uplink e;
    TEST_ASSERT_FALSE(e.hasWork());
    TEST_ASSERT_FALSE(e.readyToSend(0));
}

// Самый большой запрос помещается в kJsonSize; мал буфер - 0.
void test_json_buffer_size() {
    Uplink u;
    uint8_t big[kMaxPacket] = {};
    for (size_t i = 0; i < Uplink::kBatch + 3; ++i)
        u.push(big, kMaxPacket, -32768, -999.9f, 4000000000UL, 0);
    const size_t n = u.buildJson(65535, 0, json, sizeof(json));
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(n < sizeof(json));
    char small[40];
    TEST_ASSERT_EQUAL(0, u.buildJson(1, 0, small, sizeof(small)));
    TEST_ASSERT_EQUAL(0, small[0]);
    // Пустой или длинный пакет в очередь не берётся.
    TEST_ASSERT_FALSE(u.push(big, 0, 0, 0, 0, 0));
    TEST_ASSERT_FALSE(u.push(big, kMaxPacket + 1, 0, 0, 0, 0));
    TEST_ASSERT_FALSE(u.push(nullptr, 5, 0, 0, 0, 0));
}

// Переполнение стирает самые старые пакеты (В-13); в запрос идут
// самые старые из оставшихся, не больше kBatch.
void test_overflow_evicts_oldest() {
    Uplink u;
    uint8_t p[kHeaderSize] = {1, 2, 0, 0, 0, 0, 0};
    for (size_t i = 0; i < Uplink::kCapacity + 2; ++i) {
        p[4] = static_cast<uint8_t>(i);  // номер пакета - для узнавания
        u.push(p, sizeof(p), -50, 5.0f, 0, static_cast<uint32_t>(i));
    }
    TEST_ASSERT_EQUAL(Uplink::kCapacity, u.size());
    TEST_ASSERT_EQUAL(2, u.overflowCount());
    u.buildJson(1, 100, json, sizeof(json));
    // Первый в запросе - пакет номер 2: base64 от {1,2,0,0,2,0,0} = "AQIAAAIAAA==".
    TEST_ASSERT_TRUE(strstr(json, "\"packets\":[{\"received_at\":null,\"rssi\":-50,\"snr\":5.0,"
                                  "\"data\":\"AQIAAAIAAA==\"}") != nullptr);
    size_t inJson = 0;
    for (const char* s = json; (s = strstr(s, "\"data\"")) != nullptr; ++s) ++inJson;
    TEST_ASSERT_EQUAL(Uplink::kBatch, inJson);
    TEST_ASSERT_EQUAL(UplinkOutcome::Accepted, u.onResponse(200, 100));
    TEST_ASSERT_EQUAL(Uplink::kCapacity - Uplink::kBatch, u.size());
    TEST_ASSERT_EQUAL(Uplink::kBatch, u.sentCount());
}

// Пакеты старше t_оч стираются, в том числе при переходе millis через 2^32.
void test_expire_after_keep_time() {
    Config cfg;
    const uint32_t keep = cfg.uplinkKeepMs;  // t_оч = 20 мин
    Uplink u(cfg);
    const uint32_t t0 = 0xFFFFFFFFu - 5 * 60000UL;  // за 5 мин до перехода
    u.push(kSample, sizeof(kSample), 0, 0, 0, t0);
    u.push(kSample, sizeof(kSample), 0, 0, 0, t0 + 10 * 60000UL);
    u.expire(t0 + keep - 1);
    TEST_ASSERT_EQUAL(2, u.size());
    u.expire(t0 + keep);
    TEST_ASSERT_EQUAL(1, u.size());
    TEST_ASSERT_EQUAL(1, u.expiredCount());
    // buildJson сам стирает просроченные.
    TEST_ASSERT_TRUE(u.buildJson(1, t0 + 10 * 60000UL + keep, json, sizeof(json)) > 0);
    TEST_ASSERT_EQUAL(0, u.size());
    TEST_ASSERT_EQUAL_STRING("{\"gateway\":1,\"source\":\"lora\",\"packets\":[]}", json);
}

// Паузы повтора: 1, 2, 4... с, не больше t_повт.макс; удача сбрасывает.
void test_retry_pause_sequence() {
    Config cfg;  // t_повт.мин = 1 с, t_повт.макс = 60 с
    RetryBackoff r(cfg.retryMinMs, cfg.retryMaxMs);
    TEST_ASSERT_TRUE(r.ready(0));
    const uint32_t expected[] = {1000, 2000, 4000, 8000, 16000, 32000, 60000, 60000, 60000};
    uint32_t now = 0;
    for (uint32_t e : expected) {
        r.fail(now);
        TEST_ASSERT_EQUAL_UINT32(e, r.delayMs());
        TEST_ASSERT_FALSE(r.ready(now + e - 1));
        TEST_ASSERT_TRUE(r.ready(now + e));
        now += e;
    }
    TEST_ASSERT_EQUAL(9, r.failures());
    r.success();
    TEST_ASSERT_TRUE(r.ready(now));
    r.fail(now);
    TEST_ASSERT_EQUAL_UINT32(1000, r.delayMs());
    // Пауза, не кратная двум: 3, 6, ... 48, 50.
    RetryBackoff odd(3000, 50000);
    const uint32_t odds[] = {3000, 6000, 12000, 24000, 48000, 50000};
    for (uint32_t e : odds) {
        odd.fail(0);
        TEST_ASSERT_EQUAL_UINT32(e, odd.delayMs());
    }
}

// Ответы сервера: 2xx - убрать, 4xx - выбросить (В-14), нет ответа
// и 5xx - оставить и повторить после паузы (В-15).
void test_server_responses() {
    Uplink u;
    for (int i = 0; i < 3; ++i) u.push(kSample, sizeof(kSample), 0, 0, 0, 0);
    TEST_ASSERT_TRUE(u.readyToSend(0));

    u.buildJson(1, 0, json, sizeof(json));
    TEST_ASSERT_EQUAL(UplinkOutcome::Retry, u.onResponse(0, 0));  // нет связи
    TEST_ASSERT_EQUAL(3, u.size());
    TEST_ASSERT_FALSE(u.readyToSend(999));
    TEST_ASSERT_TRUE(u.readyToSend(1000));

    u.buildJson(1, 1000, json, sizeof(json));
    TEST_ASSERT_EQUAL(UplinkOutcome::Retry, u.onResponse(503, 1000));  // сбой сервера
    TEST_ASSERT_FALSE(u.readyToSend(2999));
    TEST_ASSERT_TRUE(u.readyToSend(3000));
    u.buildJson(1, 3000, json, sizeof(json));
    TEST_ASSERT_EQUAL(UplinkOutcome::Retry, u.onResponse(-1, 3000));
    u.buildJson(1, 7000, json, sizeof(json));
    TEST_ASSERT_EQUAL(UplinkOutcome::Retry, u.onResponse(408, 7000));  // сервер не дождался
    TEST_ASSERT_EQUAL(3, u.size());
    TEST_ASSERT_EQUAL(4, u.failureCount());

    // Пока шёл запрос, пришёл новый пакет: он не уходит вместе с принятыми.
    u.buildJson(1, 20000, json, sizeof(json));
    u.push(kSample, sizeof(kSample), 0, 0, 0, 20000);
    TEST_ASSERT_EQUAL(UplinkOutcome::Accepted, u.onResponse(201, 20000));
    TEST_ASSERT_EQUAL(1, u.size());
    TEST_ASSERT_EQUAL(3, u.sentCount());
    TEST_ASSERT_TRUE(u.readyToSend(20000));  // пауза сброшена

    u.buildJson(1, 20000, json, sizeof(json));
    TEST_ASSERT_EQUAL(UplinkOutcome::Rejected, u.onResponse(400, 20000));
    TEST_ASSERT_EQUAL(0, u.size());
    TEST_ASSERT_EQUAL(1, u.rejectedCount());
    TEST_ASSERT_FALSE(u.hasWork());

    // Ответ без запроса ничего не стирает.
    u.push(kSample, sizeof(kSample), 0, 0, 0, 20000);
    TEST_ASSERT_EQUAL(UplinkOutcome::Accepted, u.onResponse(200, 20000));
    TEST_ASSERT_EQUAL(1, u.size());
}

// Адрес опроса GET /downlink с отметками; отметок больше kMaxStatuses -
// забывается самая старая; без ответа сервера отметки остаются.
void test_downlink_query_and_statuses() {
    Uplink u;
    static char q[Uplink::kQuerySize];
    TEST_ASSERT_TRUE(u.buildDownlinkQuery(1, q, sizeof(q)) > 0);
    TEST_ASSERT_EQUAL_STRING("/downlink?gateway=1", q);
    u.addStatus(17, true);
    u.addStatus(19, false);
    u.addStatus(18, true);
    TEST_ASSERT_FALSE(u.addStatus(-1, false));  // без номера - не запоминается
    TEST_ASSERT_EQUAL(3, u.statusCount());
    const size_t n = u.buildDownlinkQuery(1, q, sizeof(q));
    TEST_ASSERT_EQUAL_STRING("/downlink?gateway=1&sent=17,18&rejected=19", q);
    TEST_ASSERT_EQUAL(strlen(q), n);
    u.onDownlinkResponse(-1);  // нет ответа - отметки остались
    TEST_ASSERT_EQUAL(3, u.statusCount());
    u.buildDownlinkQuery(1, q, sizeof(q));
    u.onDownlinkResponse(503);  // сбой сервера - тоже остались
    TEST_ASSERT_EQUAL(3, u.statusCount());
    u.buildDownlinkQuery(1, q, sizeof(q));
    u.addStatus(20, false);  // пришла после опроса - не стирается
    u.onDownlinkResponse(200);
    TEST_ASSERT_EQUAL(1, u.statusCount());
    u.buildDownlinkQuery(65535, q, sizeof(q));
    TEST_ASSERT_EQUAL_STRING("/downlink?gateway=65535&rejected=20", q);
    u.onDownlinkResponse(400);  // сервер не принимает - забыть
    TEST_ASSERT_EQUAL(0, u.statusCount());

    // Переполнение и самый длинный адрес.
    for (size_t i = 0; i < Uplink::kMaxStatuses; ++i)
        TEST_ASSERT_TRUE(u.addStatus(2147483647 - static_cast<int32_t>(i), true));
    TEST_ASSERT_FALSE(u.addStatus(100, false));
    TEST_ASSERT_EQUAL(Uplink::kMaxStatuses, u.statusCount());
    TEST_ASSERT_TRUE(u.buildDownlinkQuery(65535, q, sizeof(q)) > 0);
    TEST_ASSERT_TRUE(strstr(q, "sent=2147483646,") != nullptr);  // старейшая забыта
    TEST_ASSERT_TRUE(strstr(q, "2147483647") == nullptr);
    TEST_ASSERT_TRUE(strstr(q, "&rejected=100") != nullptr);
    // Самый длинный адрес с отметкой «перезапустился» (D4) тоже влезает.
    TEST_ASSERT_TRUE(u.buildDownlinkQuery(65535, q, sizeof(q), true) > 0);
    TEST_ASSERT_TRUE(strstr(q, "&rejected=100&restarted=1") != nullptr);
    char small[20];
    TEST_ASSERT_EQUAL(0, u.buildDownlinkQuery(1, small, sizeof(small)));
    // Отметки не влияют на очередь пакетов.
    TEST_ASSERT_FALSE(u.hasWork());
}

// Ответ сервера с 0, 1 и 2 пакетами.
void test_downlink_0_1_2_packets() {
    static DownlinkParser parser;
    static Downlink d;
    const char* zero = "{\"packets\":[]}";
    TEST_ASSERT_TRUE(parser.parse(zero, strlen(zero), d));
    TEST_ASSERT_EQUAL(0, d.count);

    // Команда: сеть 1, команда от шлюза, устройство 5, номер 7, прыжки 3, байт 0x2a.
    const uint8_t cmd[] = {0x01, 0x24, 0x05, 0x00, 0x07, 0x00, 0x03, 0x2a};
    const char* one = "{ \"packets\": [ { \"id\": 17, \"data\": \"ASQFAAcAAyo=\" } ] }";
    TEST_ASSERT_TRUE(parser.parse(one, strlen(one), d));
    TEST_ASSERT_EQUAL(1, d.count);
    TEST_ASSERT_EQUAL(17, d.packets[0].id);
    TEST_ASSERT_TRUE(d.packets[0].valid);
    TEST_ASSERT_EQUAL(sizeof(cmd), d.packets[0].len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(cmd, d.packets[0].data, sizeof(cmd));

    const char* two =
        "{\"packets\":[{\"id\":1,\"data\":\"ASQFAAcAAyo=\"},"
        "{\"data\":\"AQIAAwQSAQ==\",\"id\":2,\"extra\":true}],\"more\":0}";
    TEST_ASSERT_TRUE(parser.parse(two, strlen(two), d));
    TEST_ASSERT_EQUAL(2, d.count);
    TEST_ASSERT_EQUAL(1, d.packets[0].id);
    TEST_ASSERT_EQUAL(2, d.packets[1].id);
    TEST_ASSERT_TRUE(d.packets[1].valid);
    TEST_ASSERT_EQUAL(sizeof(kSample), d.packets[1].len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(kSample, d.packets[1].data, sizeof(kSample));

    // Длина задана явно: лишнее после неё не читается.
    char cut[64];
    snprintf(cut, sizeof(cut), "%s#####", zero);
    TEST_ASSERT_TRUE(parser.parse(cut, strlen(zero), d));
}

// Испорченный ответ - false; испорченный пакет - valid = false (Н-17);
// пакетов больше, чем помещается, - лишние пропущены.
void test_downlink_broken() {
    static DownlinkParser parser;
    static Downlink d;
    const char* bad[] = {"", "not json", "{\"packets\":[", "{}", "{\"packets\":5}", "[1,2]"};
    for (const char* s : bad) TEST_ASSERT_FALSE(parser.parse(s, strlen(s), d));
    TEST_ASSERT_FALSE(parser.parse(nullptr, 0, d));

    const char* mixed =
        "{\"packets\":["
        "{\"id\":1,\"data\":\"AS!FAAcAAyo=\"},"  // чужой знак в base64
        "{\"id\":2,\"data\":\"AQID\"},"          // 3 байта: короче заголовка
        "{\"id\":3,\"data\":\"AQ8AAAAAAA==\"},"  // вид пакета 15: заголовок неверный
        "{\"data\":\"ASQFAAcAAyo=\"},"           // нет номера
        "{\"id\":5,\"data\":\"ASQFAAcAAyo=\"},"  // целый, но шестой - не помещается
        "{\"id\":6,\"data\":42}]}";
    TEST_ASSERT_TRUE(parser.parse(mixed, strlen(mixed), d));
    TEST_ASSERT_EQUAL(Downlink::kMax, d.count);
    TEST_ASSERT_EQUAL(6 - Downlink::kMax, d.skipped);
    TEST_ASSERT_EQUAL(1, d.packets[0].id);
    TEST_ASSERT_FALSE(d.packets[0].valid);
    TEST_ASSERT_EQUAL(2, d.packets[1].id);
    TEST_ASSERT_FALSE(d.packets[1].valid);
    TEST_ASSERT_FALSE(d.packets[2].valid);
    TEST_ASSERT_EQUAL(-1, d.packets[3].id);
    TEST_ASSERT_FALSE(d.packets[3].valid);

    // Пакет длиннее 255 байт (344 знака base64 = 258 байт) - неверная длина.
    static char longJson[512];
    char* p = longJson;
    const char* head = "{\"packets\":[{\"id\":7,\"data\":\"";
    memcpy(p, head, strlen(head));
    p += strlen(head);
    for (int i = 0; i < 344; ++i) *p++ = 'A';
    memcpy(p, "\"}]}", 5);
    TEST_ASSERT_TRUE(parser.parse(longJson, strlen(longJson), d));
    TEST_ASSERT_EQUAL(1, d.count);
    TEST_ASSERT_EQUAL(7, d.packets[0].id);
    TEST_ASSERT_FALSE(d.packets[0].valid);

    // Разбор повторяется много раз - память не кончается.
    const char* one = "{\"packets\":[{\"id\":17,\"data\":\"ASQFAAcAAyo=\"}]}";
    bool allOk = true;
    for (int i = 0; i < 1000; ++i) allOk = allOk && parser.parse(one, strlen(one), d) && d.packets[0].valid;
    TEST_ASSERT_TRUE(allOk);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_base64_known_examples);
    RUN_TEST(test_base64_round_trip);
    RUN_TEST(test_base64_errors);
    RUN_TEST(test_json_matches_sample);
    RUN_TEST(test_json_details);
    RUN_TEST(test_json_buffer_size);
    RUN_TEST(test_overflow_evicts_oldest);
    RUN_TEST(test_expire_after_keep_time);
    RUN_TEST(test_retry_pause_sequence);
    RUN_TEST(test_server_responses);
    RUN_TEST(test_downlink_query_and_statuses);
    RUN_TEST(test_downlink_0_1_2_packets);
    RUN_TEST(test_downlink_broken);
    return UNITY_END();
}
