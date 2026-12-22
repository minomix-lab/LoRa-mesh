// Обмен шлюза с сервером: очередь пакетов на сервер, запись в base64
// и JSON, повторы при сбоях, разбор пакетов с сервера.
// Формат - заметка «Протокол обмена шлюза с сервером»:
//   POST /uplink   {"gateway":1,"source":"lora","packets":[{"received_at":"2026-12-18T10:05:00Z",
//                   "rssi":-87,"snr":7.5,"data":"<base64>"}]}
//                  ответ 200 {"accepted":n,"duplicates":n,"bad":n}
//   GET /downlink?gateway=1&sent=17,18&rejected=19
//                  (sent / rejected - что стало с прошлыми пакетами сервера,
//                   номера через запятую; нет отметок - без них)
//                  ответ {"packets":[{"id":17,"data":"<base64>"}]}
// Так договорено с заглушкой сервера (задача B3).
// Шлюз байты пакетов не разбирает: только перекладывает их между эфиром
// и сервером.
//
// Сценарии: В-13 (нет связи - копить, переполнение - стирать старейшие),
// В-14 (ответ 4xx «данные неправильные» - выбросить), В-15 (нет ответа
// или 5xx - повторить, пауза 1, 2, 4... до t_повт.макс), Н-17 (испорченный
// пакет с сервера - в эфир не отдавать, сообщить «rejected»).
//
// Сами запросы HTTP делает шлюз на плате (gateway_net); здесь только
// логика, поэтому файл без Arduino.h и проверяется на компьютере.
// Время - числом nowMs (millis), без обращения к часам.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "config.h"
#include "packet.h"

namespace loramesh {

// --- Base64: запись любых байтов буквами (RFC 4648, с «=» в конце) ---
namespace base64 {

// Сколько знаков займут n байт (без завершающего нуля).
constexpr size_t encodedLength(size_t n) { return (n + 2) / 3 * 4; }

// Записывает n байт в out знаками base64 и ставит завершающий ноль.
// Возвращает число знаков или 0, если в out меньше encodedLength(n) + 1.
size_t encode(const uint8_t* in, size_t n, char* out, size_t cap);

// Читает base64 из len знаков. Возвращает число байт или -1, если текст
// испорчен (чужие знаки, длина не кратна 4, «=» не в конце) или байтов
// больше, чем cap.
int decode(const char* in, size_t len, uint8_t* out, size_t cap);

}  // namespace base64

// --- Пауза перед повтором: t_повт.мин, вдвое каждый раз, до t_повт.макс ---
class RetryBackoff {
public:
    RetryBackoff(uint32_t minMs, uint32_t maxMs) : minMs_(minMs), maxMs_(maxMs) {}

    // Можно ли пробовать сейчас.
    bool ready(uint32_t nowMs) const {
        return failures_ == 0 || static_cast<uint32_t>(nowMs - lastFailMs_) >= delayMs_;
    }
    // Попытка не удалась: следующая - не раньше чем через delayMs().
    void fail(uint32_t nowMs);
    // Удалось: снова можно сразу, пауза сброшена.
    void success() { failures_ = 0; delayMs_ = 0; }

    uint32_t delayMs() const { return delayMs_; }     // текущая пауза (0 - нет)
    uint32_t failures() const { return failures_; }   // неудач подряд

private:
    uint32_t minMs_, maxMs_;
    uint32_t delayMs_ = 0;
    uint32_t failures_ = 0;
    uint32_t lastFailMs_ = 0;
};

// Чем кончился запрос POST /uplink.
enum class UplinkOutcome : uint8_t {
    Accepted,  // 2xx: сервер взял, пакеты убраны из очереди
    Rejected,  // 4xx: «данные неправильные», пакеты выброшены (В-14)
    Retry,     // нет ответа, 5xx и прочее: повторить позже (В-15)
};

// Очередь пакетов шлюза на сервер.
class Uplink {
public:
    static constexpr size_t kCapacity = Config::uplinkQueueSize;
    static constexpr size_t kBatch = Config::uplinkBatchSize;
    // О скольких пакетах с сервера шлюз может помнить «sent» / «rejected».
    static constexpr size_t kMaxStatuses = Config::downlinkMaxPackets * 2;
    // Размер буфера, в который гарантированно помещается любой запрос.
    static constexpr size_t kJsonSize =
        64 + kBatch * (96 + base64::encodedLength(kMaxPacket));
    // Размер буфера для адреса опроса GET /downlink со всеми отметками.
    static constexpr size_t kQuerySize = 64 + kMaxStatuses * 12;

    explicit Uplink(const Config& cfg = Config());

    // Положить пакет из эфира. unixSec - время приёма по точным часам
    // (0 - время неизвестно, в JSON будет null). Очередь полна - стирается
    // самый старый пакет (В-13). false - пакет пустой или длиннее kMaxPacket.
    bool push(const uint8_t* data, size_t len, int16_t rssi, float snr,
              uint32_t unixSec, uint32_t nowMs);

    // Стало известно точное время (Т-10): дописать время приёма пакетам,
    // которые пришли раньше. unixSec - сейчас по точным часам.
    void fillTimes(uint32_t unixSec, uint32_t nowMs);

    // Стереть пакеты, которые ждут дольше t_оч.
    void expire(uint32_t nowMs);

    // Запомнить, что пакет с сервера номер id передан в эфир (sent = true)
    // или отклонён как испорченный (Н-17). Уйдёт в следующем опросе
    // GET /downlink (buildDownlinkQuery). Места нет - забывается самая
    // старая отметка, результат false; id < 0 (номера нет) - не
    // запоминается, false.
    bool addStatus(int32_t id, bool sent);

    // Есть что отправить и пауза повтора прошла.
    bool readyToSend(uint32_t nowMs) const { return hasWork() && retry_.ready(nowMs); }
    bool hasWork() const { return count_ > 0; }

    // Записать тело POST /uplink: самые старые пакеты (до kBatch).
    // Перед этим стирает просроченные (expire). Возвращает длину текста
    // (с завершающим нулём в out) или 0, если cap мал (нужно kJsonSize).
    size_t buildJson(uint16_t gatewayId, uint32_t nowMs, char* out, size_t cap);

    // Ответ сервера на последний buildJson. httpCode - код ответа HTTP,
    // 0 или меньше - ответа нет (нет связи, время вышло).
    UplinkOutcome onResponse(int httpCode, uint32_t nowMs);

    // Записать адрес опроса без сервера: "/downlink?gateway=1&sent=17,18&rejected=19"
    // со всеми накопленными отметками. Шлюз приписывает его к адресу
    // сервера. Возвращает длину или 0, если cap мал (нужно kQuerySize).
    // restarted - дописать "&restarted=1": шлюз только что включился, его
    // почтовый ящик пуст, сервер выдаёт его команды без результата снова (D4).
    size_t buildDownlinkQuery(uint16_t gatewayId, char* out, size_t cap, bool restarted = false);
    // Ответ на этот опрос: 2xx - отметки дошли и забываются; 4xx (кроме
    // 408, 429) - тоже забываются, повтор не поможет; нет ответа и 5xx -
    // уйдут со следующим опросом.
    void onDownlinkResponse(int httpCode);

    size_t size() const { return count_; }            // пакетов в очереди
    size_t statusCount() const { return statusCount_; }
    const RetryBackoff& retry() const { return retry_; }

    // Счётчики для журнала и программы.
    uint32_t sentCount() const { return sent_; }           // принято сервером
    uint32_t overflowCount() const { return overflow_; }   // стёрто при переполнении
    uint32_t expiredCount() const { return expired_; }     // стёрто по сроку t_оч
    uint32_t rejectedCount() const { return rejected_; }   // выброшено после 4xx
    uint32_t failureCount() const { return failed_; }      // неудачных запросов

private:
    struct Item {
        uint32_t id;       // порядковый номер в очереди
        uint32_t rxMs;     // когда принят (millis)
        uint32_t unixSec;  // когда принят по точным часам (0 - неизвестно)
        float snr;
        int16_t rssi;
        uint8_t len;
        uint8_t data[kMaxPacket];
    };
    struct Status {
        int32_t id;
        bool sent;
    };

    Item& at(size_t i) { return items_[(head_ + i) % kCapacity]; }
    const Item& at(size_t i) const { return items_[(head_ + i) % kCapacity]; }
    void popFront() { head_ = (head_ + 1) % kCapacity; --count_; }
    void dropBatch();

    Item items_[kCapacity] = {};
    size_t head_ = 0, count_ = 0;
    uint32_t nextId_ = 0;
    Status statuses_[kMaxStatuses] = {};
    size_t statusCount_ = 0;

    // Что ушло в последнем запросе POST /uplink.
    size_t batchPackets_ = 0;
    uint32_t batchLastId_ = 0;
    // Сколько отметок (с начала списка) ушло в последнем опросе.
    size_t reported_ = 0;

    uint32_t keepMs_;  // t_оч
    RetryBackoff retry_;
    uint32_t sent_ = 0, overflow_ = 0, expired_ = 0, rejected_ = 0, failed_ = 0;
};

// --- Пакеты с сервера (GET /downlink) ---
struct DownlinkPacket {
    int32_t id;   // номер у сервера (-1 - номера нет или он не число)
    bool valid;   // байты целые: можно отдавать в эфир (иначе Н-17)
    uint8_t len;
    uint8_t data[kMaxPacket];
};

struct Downlink {
    static constexpr size_t kMax = Config::downlinkMaxPackets;
    size_t count = 0;    // сколько пакетов в packets
    size_t skipped = 0;  // сколько не поместилось (сервер пришлёт снова)
    DownlinkPacket packets[kMax] = {};
};

// Разбор ответа GET /downlink библиотекой ArduinoJson (автор Benoit
// Blanchon, лицензия MIT). Память для разбора - свой массив, без кучи.
class DownlinkParser {
public:
    // false - ответ не JSON или в нём нет списка "packets": ничего не
    // передавать, спросить снова через T_опр. Пакет с испорченным base64,
    // неверной длиной или заголовком - valid = false (Н-17).
    bool parse(const char* json, size_t len, Downlink& out);

private:
    alignas(8) uint8_t pool_[Config::downlinkJsonPool];
};

}  // namespace loramesh
