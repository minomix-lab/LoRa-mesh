// Затопление: каждый сетевой узел один раз передаёт дальше каждый новый
// пакет сети. Пять правил - заметка «О выборе маршрутизации»:
//   1. помнить услышанное (таблица повторов, dedup.h);
//   2. повтор не передавать;
//   3. счётчик прыжков: передавая дальше, уменьшить на 1; пришёл с 0 или 1 -
//      дальше не передавать (В-09);
//   4. перед передачей - случайная пауза от t_пауз.мин до t_пауз.макс,
//      кто слышал пакет слабее (стоит дальше), ждёт меньше (В-07);
//   5. услышал за паузу K_отм копий от соседей - свою передачу отменить
//      (выключено, пока suppressCopies = 0; В-08).
// Перед передачей - проверка канала (В-05) и доли эфира (В-06, Э-04).
//
// Время, случайные числа и радио - только через platform.h, поэтому
// файл без Arduino.h и проверяется на компьютере.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "airtime.h"
#include "config.h"
#include "dedup.h"
#include "packet.h"
#include "platform.h"

namespace loramesh {

// Что стало с принятым пакетом.
enum class RxResult : uint8_t {
    Foreign,    // чужая сеть - выброшен (Э-01)
    Malformed,  // не разбирается - выброшен (В-18)
    Duplicate,  // уже слышали - не передаём (В-08)
    LastHop,    // новый, но счётчик прыжков кончился - не передаём (В-09)
    Queued,     // новый, ждёт паузу и будет передан дальше (В-07)
    QueueFull,  // новый, но очередь передач полна - не передаём
};

// События для программы (печать, счётчики).
enum class ForwardEvent : uint8_t {
    Forwarded,        // чужой пакет передан дальше
    OwnSent,          // свой пакет передан
    Repeated,         // повтор на участке: сосед не передал пакет дальше
    Cancelled,        // передача отменена: соседи уже передали K_отм раз
    ChannelBusy,      // канал занят, попробуем после паузы
    CadGaveUp,        // канал занят N_CAD раз подряд, передача отложена надолго
    AirtimeDeferred,  // доля эфира исчерпана, передача отложена
    Expired,          // пакет пролежал в очереди t_пам и выброшен
    QueueFull,        // очередь полна, пакет не поставлен
    TxError,          // радио не смогло передать
};

class Forwarder {
public:
    static constexpr size_t kQueueSize = Config::forwardQueueSize;

    struct Stats {
        uint32_t received = 0;    // всего пакетов отдано в onReceive
        uint32_t foreign = 0;     // чужая сеть
        uint32_t malformed = 0;   // странные
        uint32_t duplicates = 0;  // повторы
        uint32_t lastHop = 0;     // кончился счётчик прыжков
        uint32_t forwarded = 0;   // передано дальше
        uint32_t ownSent = 0;     // своих передано
        uint32_t cancelled = 0;   // отменено по правилу 5
        uint32_t channelBusy = 0; // раз канал был занят
        uint32_t cadGaveUp = 0;   // раз сдались после N_CAD проверок
        uint32_t airtimeDeferred = 0;
        uint32_t expired = 0;
        uint32_t queueFull = 0;
        uint32_t txErrors = 0;
        uint32_t hopRetries = 0;  // повторов на участке
    };

    using Listener = void (*)(ForwardEvent e, const Header& h, void* ctx);

    Forwarder(const Config& cfg, IClock& clock, IRadio& radio);

    void setListener(Listener fn, void* ctx) { listener_ = fn; listenerCtx_ = ctx; }

    // Пакет принят радио. rssi - сила сигнала, по ней выбирается пауза.
    // header (если не nullptr) получает заголовок разобранного пакета;
    // у маяка: type = Beacon, net, hops, device = 0.
    RxResult onReceive(const uint8_t* buf, size_t len, int16_t rssi, Header* header = nullptr);

    // Поставить в очередь свой пакет (замеры, подтверждение...).
    // Он запоминается в таблице повторов, чтобы не передать его снова,
    // когда соседи передадут его дальше. Свои пакеты уступают чужим,
    // когда кончается доля эфира. false - пакет неверный или очередь полна.
    bool sendOwn(const uint8_t* buf, size_t len, uint32_t delayMs = 0);

    // Снять из очереди свой ещё не переданный пакет (узел услышал, что
    // листу уже ответил другой сосед, Э-03). false - такого в очереди нет:
    // он уже передан или его не было.
    bool cancelOwn(uint16_t device, uint16_t seq, PacketType type);

    // Этот пакет передать дальше только один раз, без повторов на участке:
    // он уже дошёл (команда - мне, результат - шлюзу), подтверждать его некому.
    void sendOnce(const Header& h);

    // Вызывать как можно чаще: передаёт из очереди то, чему пора.
    // true - в этот раз что-то передано.
    bool loop();

    size_t queued() const;
    // Ждёт ли в очереди свой пакет такого вида (например, подтверждение
    // листу). Шлюз по нему откладывает долгий разговор с сервером.
    bool hasOwn(PacketType type) const;
    const Stats& stats() const { return stats_; }
    Airtime& airtime() { return airtime_; }
    DedupTable& dedup() { return dedup_; }

private:
    struct Entry {
        uint8_t data[kMaxPacket];
        uint8_t len;
        bool used;
        bool own;
        uint8_t cadTries;
        uint8_t retriesLeft;  // повторов на участке (hopRetries)
        bool sent;            // уже передан, ждём, что сосед передаст дальше
        uint16_t device, seq;
        uint8_t type;
        uint32_t dueMs;    // когда передать
        uint32_t addedMs;  // когда поставлен
    };

    static bool due(uint32_t nowMs, uint32_t atMs) {
        return static_cast<int32_t>(nowMs - atMs) >= 0;
    }
    bool parse(const uint8_t* buf, size_t len, Header& h) const;
    int freeSlot() const;
    uint8_t retriesFor(const Header& h) const;
    int pick(uint32_t nowMs) const;
    uint32_t pauseFor(int16_t rssi);
    uint32_t randomBetween(uint32_t lo, uint32_t hi);
    void notify(ForwardEvent e, const Entry& entry);
    void notify(ForwardEvent e, const Header& h);

    Config cfg_;
    IClock& clock_;
    IRadio& radio_;
    DedupTable dedup_;
    Airtime airtime_;
    Entry queue_[kQueueSize] = {};
    Stats stats_;
    uint32_t txEndMs_ = 0;  // до этого времени радио ещё передаёт
    bool txActive_ = false;
    Listener listener_ = nullptr;
    void* listenerCtx_ = nullptr;
};

}  // namespace loramesh
