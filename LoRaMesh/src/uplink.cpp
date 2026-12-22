// Обмен шлюза с сервером. Описание - в uplink.h.
#include "uplink.h"

#include <string.h>

// ArduinoJson (github.com/bblanchon/ArduinoJson, автор Benoit Blanchon,
// лицензия MIT) - только для разбора ответа сервера. Запрос на сервер
// пишется своим кодом: он простой, а так не нужна память под документ.
#include <ArduinoJson.h>

namespace loramesh {

// ===================== Base64 =====================
// Написано по описанию RFC 4648, раздел 4.
namespace base64 {

static const char kAlphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t encode(const uint8_t* in, size_t n, char* out, size_t cap) {
    const size_t need = encodedLength(n);
    if (out == nullptr || cap < need + 1 || (in == nullptr && n > 0)) return 0;
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        // До трёх байт - 24 бита - четыре знака по 6 бит.
        const uint32_t b0 = in[i];
        const uint32_t b1 = i + 1 < n ? in[i + 1] : 0;
        const uint32_t b2 = i + 2 < n ? in[i + 2] : 0;
        const uint32_t v = (b0 << 16) | (b1 << 8) | b2;
        out[o++] = kAlphabet[(v >> 18) & 0x3F];
        out[o++] = kAlphabet[(v >> 12) & 0x3F];
        out[o++] = i + 1 < n ? kAlphabet[(v >> 6) & 0x3F] : '=';
        out[o++] = i + 2 < n ? kAlphabet[v & 0x3F] : '=';
    }
    out[o] = '\0';
    return o;
}

// Значение знака 0-63 или -1 для чужого знака.
static int value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

int decode(const char* in, size_t len, uint8_t* out, size_t cap) {
    if (len % 4 != 0 || (in == nullptr && len > 0)) return -1;
    size_t o = 0;
    for (size_t i = 0; i < len; i += 4) {
        const bool last = i + 4 == len;
        // «=» допустим только в последней четвёрке: «xx==» или «xxx=».
        int pad = 0;
        if (last && in[i + 3] == '=') pad = (in[i + 2] == '=') ? 2 : 1;
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k) {
            int d = 0;
            if (k < 4 - pad) {
                d = value(in[i + k]);
                if (d < 0) return -1;
            }
            v = (v << 6) | static_cast<uint32_t>(d);
        }
        const size_t bytes = 3 - static_cast<size_t>(pad);
        if (o + bytes > cap) return -1;
        out[o++] = static_cast<uint8_t>(v >> 16);
        if (bytes > 1) out[o++] = static_cast<uint8_t>(v >> 8);
        if (bytes > 2) out[o++] = static_cast<uint8_t>(v);
    }
    return static_cast<int>(o);
}

}  // namespace base64

// ===================== Пауза повтора =====================
void RetryBackoff::fail(uint32_t nowMs) {
    // 1, 2, 4, 8... секунды (при t_повт.мин = 1 с), но не больше t_повт.макс.
    if (failures_ == 0) {
        delayMs_ = minMs_;
    } else {
        delayMs_ = (delayMs_ > maxMs_ / 2) ? maxMs_ : delayMs_ * 2;
    }
    if (delayMs_ > maxMs_) delayMs_ = maxMs_;
    if (failures_ < 0xFFFFFFFFu) ++failures_;
    lastFailMs_ = nowMs;
}

// ===================== Запись JSON =====================
namespace {

// Пишет текст в буфер; не влезло - ok = false, дальше ничего не пишет.
struct Writer {
    char* out;
    size_t cap;
    size_t len = 0;
    bool ok = true;

    Writer(char* o, size_t c) : out(o), cap(c) {}

    void ch(char c) {
        if (!ok || len + 1 >= cap) { ok = false; return; }  // место для нуля
        out[len++] = c;
    }
    void str(const char* s) {
        while (*s) ch(*s++);
    }
    void num(int32_t v) {
        char tmp[12];
        int n = 0;
        uint32_t u = v < 0 ? 0u - static_cast<uint32_t>(v) : static_cast<uint32_t>(v);
        do { tmp[n++] = static_cast<char>('0' + u % 10); u /= 10; } while (u);
        if (v < 0) ch('-');
        while (n) ch(tmp[--n]);
    }
    void digits(uint32_t v, int width) {  // число с ведущими нулями
        char tmp[10];
        for (int i = width - 1; i >= 0; --i) { tmp[i] = static_cast<char>('0' + v % 10); v /= 10; }
        for (int i = 0; i < width; ++i) ch(tmp[i]);
    }
    // Число с одним знаком после точки: 7.5, -12.0.
    void tenths(float f) {
        if (!(f == f)) f = 0;  // не число - ноль
        if (f > 999.9f) f = 999.9f;
        if (f < -999.9f) f = -999.9f;
        int32_t t = static_cast<int32_t>(f * 10 + (f < 0 ? -0.5f : 0.5f));
        if (t < 0) { ch('-'); t = -t; }
        num(t / 10);
        ch('.');
        ch(static_cast<char>('0' + t % 10));
    }
    // Время UNIX в виде "2026-12-18T10:05:00Z"; 0 - null.
    void isoTime(uint32_t unixSec) {
        if (unixSec == 0) { str("null"); return; }
        const uint32_t days = unixSec / 86400, secs = unixSec % 86400;
        // Дата из числа дней с 1970-01-01: алгоритм civil_from_days
        // Говарда Хиннанта (howardhinnant.github.io/date_algorithms.html,
        // свободное использование).
        const uint32_t z = days + 719468;
        const uint32_t era = z / 146097;
        const uint32_t doe = z - era * 146097;
        const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
        const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        const uint32_t mp = (5 * doy + 2) / 153;
        const uint32_t d = doy - (153 * mp + 2) / 5 + 1;
        const uint32_t m = mp < 10 ? mp + 3 : mp - 9;
        const uint32_t y = yoe + era * 400 + (m <= 2 ? 1 : 0);
        ch('"');
        digits(y, 4); ch('-'); digits(m, 2); ch('-'); digits(d, 2);
        ch('T');
        digits(secs / 3600, 2); ch(':'); digits(secs / 60 % 60, 2); ch(':'); digits(secs % 60, 2);
        str("Z\"");
    }
    void b64(const uint8_t* data, size_t n) {
        char tmp[base64::encodedLength(kMaxPacket) + 1];
        if (n > kMaxPacket) { ok = false; return; }
        base64::encode(data, n, tmp, sizeof(tmp));
        str(tmp);
    }
};

}  // namespace

// ===================== Очередь =====================
Uplink::Uplink(const Config& cfg)
    : keepMs_(cfg.uplinkKeepMs), retry_(cfg.retryMinMs, cfg.retryMaxMs) {}

bool Uplink::push(const uint8_t* data, size_t len, int16_t rssi, float snr,
                  uint32_t unixSec, uint32_t nowMs) {
    if (data == nullptr || len == 0 || len > kMaxPacket) return false;
    if (count_ == kCapacity) {  // В-13: стираем самый старый
        popFront();
        ++overflow_;
        if (batchPackets_ > 0) --batchPackets_;
    }
    Item& it = items_[(head_ + count_) % kCapacity];
    it.id = nextId_++;
    it.rxMs = nowMs;
    it.unixSec = unixSec;
    it.snr = snr;
    it.rssi = rssi;
    it.len = static_cast<uint8_t>(len);
    memcpy(it.data, data, len);
    ++count_;
    return true;
}

void Uplink::fillTimes(uint32_t unixSec, uint32_t nowMs) {
    for (size_t i = 0; i < count_; ++i) {
        Item& it = at(i);
        const uint32_t ago = static_cast<uint32_t>(nowMs - it.rxMs) / 1000;
        if (it.unixSec == 0 && ago < unixSec) it.unixSec = unixSec - ago;
    }
}

void Uplink::expire(uint32_t nowMs) {
    // Пакеты лежат по порядку приёма: старые - в начале.
    while (count_ > 0 && static_cast<uint32_t>(nowMs - at(0).rxMs) >= keepMs_) {
        popFront();
        ++expired_;
        if (batchPackets_ > 0) --batchPackets_;
    }
}

bool Uplink::addStatus(int32_t id, bool sent) {
    if (id < 0) return false;  // без номера сообщать нечего
    bool fit = true;
    if (statusCount_ == kMaxStatuses) {  // забыть самую старую отметку
        memmove(&statuses_[0], &statuses_[1], sizeof(Status) * (kMaxStatuses - 1));
        --statusCount_;
        if (reported_ > 0) --reported_;
        fit = false;
    }
    statuses_[statusCount_++] = {id, sent};
    return fit;
}

size_t Uplink::buildJson(uint16_t gatewayId, uint32_t nowMs, char* out, size_t cap) {
    expire(nowMs);
    batchPackets_ = 0;
    if (out == nullptr || cap == 0) return 0;
    Writer w(out, cap);
    w.str("{\"gateway\":");
    w.num(gatewayId);
    // Пометка «пакеты пришли из сети LoRa» (заметка «Шлюз сети»): у сервера
    // могут быть и другие источники данных.
    w.str(",\"source\":\"lora\",\"packets\":[");
    const size_t n = count_ < kBatch ? count_ : kBatch;
    for (size_t i = 0; i < n; ++i) {
        const Item& it = at(i);
        if (i) w.ch(',');
        w.str("{\"received_at\":");
        w.isoTime(it.unixSec);
        w.str(",\"rssi\":");
        w.num(it.rssi);
        w.str(",\"snr\":");
        w.tenths(it.snr);
        w.str(",\"data\":\"");
        w.b64(it.data, it.len);
        w.str("\"}");
    }
    w.str("]}");
    if (!w.ok) {
        out[0] = '\0';
        return 0;
    }
    out[w.len] = '\0';
    batchPackets_ = n;
    batchLastId_ = n > 0 ? at(n - 1).id : 0;
    return w.len;
}

size_t Uplink::buildDownlinkQuery(uint16_t gatewayId, char* out, size_t cap, bool restarted) {
    reported_ = 0;
    if (out == nullptr || cap == 0) return 0;
    Writer w(out, cap);
    w.str("/downlink?gateway=");
    w.num(gatewayId);
    // Сначала все «sent», потом все «rejected»: номера через запятую.
    for (int pass = 0; pass < 2; ++pass) {
        const bool sent = pass == 0;
        bool first = true;
        for (size_t i = 0; i < statusCount_; ++i) {
            if (statuses_[i].sent != sent) continue;
            if (first) w.str(sent ? "&sent=" : "&rejected=");
            else w.ch(',');
            first = false;
            w.num(statuses_[i].id);
        }
    }
    if (restarted) w.str("&restarted=1");
    if (!w.ok) {
        out[0] = '\0';
        return 0;
    }
    out[w.len] = '\0';
    reported_ = statusCount_;
    return w.len;
}

void Uplink::onDownlinkResponse(int httpCode) {
    // 2xx - сервер узнал об отметках, их можно забыть. 4xx - сервер их не
    // принимает, повтор не поможет (как В-14). Нет ответа, 5xx, 408, 429 -
    // отметки уйдут со следующим опросом.
    const bool done = (httpCode >= 200 && httpCode < 300) ||
                      (httpCode >= 400 && httpCode < 500 && httpCode != 408 && httpCode != 429);
    if (done) {
        if (reported_ > statusCount_) reported_ = statusCount_;
        memmove(&statuses_[0], &statuses_[reported_],
                sizeof(Status) * (statusCount_ - reported_));
        statusCount_ -= reported_;
    }
    reported_ = 0;
}

void Uplink::dropBatch() {
    // Убрать из начала очереди то, что ушло в запросе (номера не дальше
    // batchLastId_: часть могла уже стереться по сроку или переполнению).
    while (batchPackets_ > 0 && count_ > 0 &&
           static_cast<int32_t>(batchLastId_ - at(0).id) >= 0) {
        popFront();
        --batchPackets_;
    }
    batchPackets_ = 0;
}

UplinkOutcome Uplink::onResponse(int httpCode, uint32_t nowMs) {
    if (httpCode >= 200 && httpCode < 300) {
        sent_ += static_cast<uint32_t>(batchPackets_);
        dropBatch();
        retry_.success();
        return UplinkOutcome::Accepted;
    }
    // 4xx - сервер говорит «данные неправильные»: повтор не поможет (В-14).
    // Кроме 408 (сервер не дождался) и 429 (просит подождать) - это сбой связи.
    if (httpCode >= 400 && httpCode < 500 && httpCode != 408 && httpCode != 429) {
        rejected_ += static_cast<uint32_t>(batchPackets_);
        dropBatch();
        retry_.success();
        return UplinkOutcome::Rejected;
    }
    // Нет ответа, 5xx и всё прочее - повторить позже (В-15).
    ++failed_;
    retry_.fail(nowMs);
    batchPackets_ = 0;
    return UplinkOutcome::Retry;
}

// ===================== Разбор ответа сервера =====================
namespace {

// Выдаёт ArduinoJson память из массива по порядку, без кучи. Перед
// каждым блоком - его размер, чтобы reallocate знал, сколько копировать.
// Освобождается всё сразу: массив начинается заново при каждом разборе.
class PoolAllocator : public ArduinoJson::Allocator {
public:
    PoolAllocator(uint8_t* buf, size_t size) : buf_(buf), size_(size) {}

    void* allocate(size_t n) override {
        const size_t need = kHead + align(n);
        if (n == 0 || need < n || used_ + need > size_) return nullptr;
        uint8_t* block = buf_ + used_;
        memcpy(block, &n, sizeof(n));
        last_ = used_;
        used_ += need;
        return block + kHead;
    }
    void deallocate(void* p) override {
        // Возвращаем место, только если это последний блок.
        if (p != nullptr && p == buf_ + last_ + kHead) {
            used_ = last_;
            last_ = kNone;
        }
    }
    void* reallocate(void* p, size_t n) override {
        if (p == nullptr) return allocate(n);
        uint8_t* block = static_cast<uint8_t*>(p) - kHead;
        if (block == buf_ + last_) {  // последний блок растёт на месте
            const size_t need = kHead + align(n);
            if (need < n || last_ + need > size_) return nullptr;
            memcpy(block, &n, sizeof(n));
            used_ = last_ + need;
            return p;
        }
        size_t old;
        memcpy(&old, block, sizeof(old));
        void* q = allocate(n);
        if (q != nullptr) memcpy(q, p, old < n ? old : n);
        return q;
    }

private:
    static constexpr size_t kHead = 8;  // размер блока, выровнено на 8
    static constexpr size_t kNone = static_cast<size_t>(-1);
    static size_t align(size_t n) { return (n + 7) & ~static_cast<size_t>(7); }

    uint8_t* buf_;
    size_t size_;
    size_t used_ = 0;
    size_t last_ = kNone;
};

// Целы ли байты пакета с сервера: длина от маяка (7) до kMaxPacket
// и заголовок читается (Н-17).
bool packetLooksValid(const uint8_t* data, size_t len) {
    if (len < kHeaderSize || len > kMaxPacket) return false;
    Header h;
    Beacon b;
    return decodeHeader(data, len, h) || decodeBeacon(data, len, b);
}

}  // namespace

bool DownlinkParser::parse(const char* json, size_t len, Downlink& out) {
    out.count = 0;
    out.skipped = 0;
    if (json == nullptr) return false;
    PoolAllocator pool(pool_, sizeof(pool_));
    JsonDocument doc(&pool);
    if (deserializeJson(doc, json, len) != DeserializationError::Ok) return false;
    JsonArray packets = doc["packets"].as<JsonArray>();
    if (packets.isNull()) return false;
    for (JsonVariant v : packets) {
        if (out.count == Downlink::kMax) {
            ++out.skipped;
            continue;
        }
        DownlinkPacket& p = out.packets[out.count++];
        p.id = -1;
        p.valid = false;
        p.len = 0;
        JsonVariant id = v["id"];
        if (id.is<int32_t>()) p.id = id.as<int32_t>();
        JsonVariant data = v["data"];
        if (!data.is<const char*>()) continue;
        const char* text = data.as<const char*>();
        const int n = base64::decode(text, strlen(text), p.data, sizeof(p.data));
        if (n < 0) continue;
        p.len = static_cast<uint8_t>(n);
        p.valid = p.id >= 0 && packetLooksValid(p.data, p.len);
    }
    return true;
}

}  // namespace loramesh
