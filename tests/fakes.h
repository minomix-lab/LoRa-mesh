// Заглушки железа для проверок на компьютере (интерфейсы из platform.h).
//   FakeTime    - общее время всех узлов, двигается вручную;
//   FakeClock   - часы и случайные числа одного узла;
//   FakeMedium  - общий «эфир»: кто кого слышит и с какой силой сигнала;
//                 две передачи, перекрывшиеся по времени, портят друг друга
//                 у того, кто слышит обе (и у того, кто сам в это время говорил);
//   FakeRadio   - радио одного узла поверх эфира;
//   FakeStorage - память во сне в массиве.
#pragma once

#include <stdint.h>
#include <string.h>

#include "packet.h"
#include "platform.h"

namespace fake {

using namespace loramesh;

struct FakeTime {
    uint32_t ms = 0;
};

class FakeClock : public IClock {
public:
    explicit FakeClock(FakeTime& t, uint32_t seed = 1) : t_(t), state_(seed ? seed : 1) {}
    uint32_t nowMs() override { return t_.ms; }
    uint32_t random(uint32_t max) override {
        if (max == 0) return 0;
        if (fixed_ >= 0) return static_cast<uint32_t>(fixed_) < max ? static_cast<uint32_t>(fixed_) : max - 1;
        state_ = state_ * 1664525u + 1013904223u;  // простой генератор
        return (state_ >> 8) % max;
    }
    // Всегда отдавать это число (обрезанное до max - 1); -1 - снова случайные.
    void setFixedRandom(int32_t v) { fixed_ = v; }

private:
    FakeTime& t_;
    uint32_t state_;
    int32_t fixed_ = -1;
};

class FakeRadio;

class FakeMedium {
public:
    static constexpr int kMaxNodes = 64;  // симуляция сети (T3) - до 50 устройств
    static constexpr int kMaxTx = 256;
    static constexpr int16_t kNoLink = INT16_MIN;

    explicit FakeMedium(FakeTime& t) : t_(t) {
        for (auto& row : rssi_)
            for (int16_t& v : row) v = kNoLink;
    }

    // Узлы a и b слышат друг друга с силой сигнала rssi.
    void link(int a, int b, int16_t rssi = -60) {
        rssi_[a][b] = rssi;
        rssi_[b][a] = rssi;
    }
    // Узел to перестаёт слышать узел from (в одну сторону; link вернёт связь).
    void cut(int to, int from) { rssi_[to][from] = kNoLink; }
    bool hears(int to, int from) const { return rssi_[to][from] != kNoLink; }

    // Время в эфире: как у SF7 125 кГц, грубо - 30 мс + 1,6 мс на байт.
    // airScale - во сколько раз дольше (6 - примерно SF10 для дальности);
    // проверка, поменявшая его, возвращает 1.
    static inline uint32_t airScale = 1;
    static uint32_t airTimeMs(size_t len) {
        return (30 + static_cast<uint32_t>(len) * 16 / 10) * airScale;
    }

    void attach(int id, FakeRadio* r) { radios_[id] = r; }
    FakeTime& time() { return t_; }

    int transmit(int from, const uint8_t* data, size_t len);
    bool busyFor(int node) const;
    // Раздать передачи, которые закончились к текущему времени.
    void tick();
    // Нет передач, которые ещё не розданы (симуляция может прыгнуть во времени).
    bool idle() const {
        for (const Tx& x : log_)
            if (x.used && !x.delivered) return false;
        return true;
    }

    // Каждый приём теряется с такой вероятностью (проценты; помехи, T3).
    uint32_t lossPercent = 0;
    uint32_t lossSeed = 12345;
    uint32_t noiseLost = 0;      // сколько приёмов потеряно так

    uint32_t transmissions = 0;  // всего передач
    uint32_t collisions = 0;     // сколько раз приёмник потерял пакет из-за наложения
    uint32_t txBy[kMaxNodes] = {};
    uint8_t last[kMaxPacket] = {};  // последний переданный пакет (любым узлом)
    size_t lastLen = 0;

private:
    struct Tx {
        bool used, delivered;
        int from;
        uint32_t start, end;
        uint8_t data[kMaxPacket];
        size_t len;
    };
    static bool overlap(const Tx& a, const Tx& b) {
        return static_cast<int32_t>(a.start - b.end) < 0 && static_cast<int32_t>(b.start - a.end) < 0;
    }

    bool noise() {
        if (lossPercent == 0) return false;
        lossSeed = lossSeed * 1664525u + 1013904223u;
        return (lossSeed >> 8) % 100 < lossPercent;
    }

    FakeTime& t_;
    int16_t rssi_[kMaxNodes][kMaxNodes];
    FakeRadio* radios_[kMaxNodes] = {};
    Tx log_[kMaxTx] = {};
};

class FakeRadio : public IRadio {
public:
    FakeRadio(FakeMedium& m, int id) : m_(m), id_(id) { m.attach(id, this); }

    bool begin() override {
        ++begins;
        return true;
    }
    int send(const uint8_t* data, size_t len) override {
        ++sent;
        if (failSends > 0) {
            --failSends;
            return -1;
        }
        const int rc = m_.transmit(id_, data, len);
        // Настоящее радио иногда возвращается из send много позже конца
        // передачи (проверка 5а: до 1 с после пробуждения радио).
        m_.time().ms += sendBlockMs;
        return rc;
    }
    int channelBusy() override {
        ++cadChecks;
        if (forceBusy > 0) {
            --forceBusy;
            return radio_status::Busy;
        }
        if (count_ > 0) return radio_status::Busy;  // принятый пакет ещё не забран (platform.h)
        return m_.busyFor(id_) ? radio_status::Busy : radio_status::Free;
    }
    bool receive(uint8_t* buf, size_t& len, int16_t& rssi, float& snr) override {
        if (count_ == 0) return false;
        Rx& r = inbox_[head_];
        if (r.len > len) r.len = len;
        memcpy(buf, r.data, r.len);
        len = r.len;
        rssi = r.rssi;
        snr = 8.0f;
        head_ = (head_ + 1) % kInbox;
        --count_;
        return true;
    }
    uint32_t airTimeMs(size_t len) override { return FakeMedium::airTimeMs(len); }
    void sleep() override { ++sleeps; }

    // Эфир кладёт сюда принятый пакет.
    void deliver(const uint8_t* data, size_t len, int16_t rssi) {
        if (count_ == kInbox) return;  // очередь приёма полна - пакет потерян
        Rx& r = inbox_[(head_ + count_) % kInbox];
        memcpy(r.data, data, len);
        r.len = len;
        r.rssi = rssi;
        ++count_;
        ++received;
    }

    int forceBusy = 0;   // столько раз подряд сказать «канал занят»
    int failSends = 0;   // столько раз подряд вернуть ошибку передачи
    uint32_t sendBlockMs = 0;  // на столько send задерживает возврат
    uint32_t sent = 0;
    uint32_t received = 0;
    uint32_t cadChecks = 0;
    uint32_t begins = 0;  // сколько раз радио включали
    uint32_t sleeps = 0;  // сколько раз усыпляли

private:
    static constexpr size_t kInbox = 8;
    struct Rx {
        uint8_t data[kMaxPacket];
        size_t len;
        int16_t rssi;
    };
    FakeMedium& m_;
    int id_;
    Rx inbox_[kInbox] = {};
    size_t head_ = 0, count_ = 0;
};

inline int FakeMedium::transmit(int from, const uint8_t* data, size_t len) {
    // Место - первая свободная запись или самая старая разданная.
    int slot = -1;
    for (int i = 0; i < kMaxTx; ++i) {
        if (!log_[i].used || (log_[i].delivered && static_cast<int32_t>(t_.ms - log_[i].end) > 10000)) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return -1;
    if (len <= kMaxPacket) {
        memcpy(last, data, len);
        lastLen = len;
    }
    Tx& x = log_[slot];
    x.used = true;
    x.delivered = false;
    x.from = from;
    x.start = t_.ms;
    x.end = t_.ms + airTimeMs(len);
    memcpy(x.data, data, len);
    x.len = len;
    ++transmissions;
    ++txBy[from];
    return 0;
}

inline bool FakeMedium::busyFor(int node) const {
    for (const Tx& x : log_) {
        if (x.used && hears(node, x.from) && static_cast<int32_t>(t_.ms - x.start) >= 0 &&
            static_cast<int32_t>(t_.ms - x.end) < 0)
            return true;
    }
    return false;
}

inline void FakeMedium::tick() {
    for (Tx& x : log_) {
        if (!x.used || x.delivered || static_cast<int32_t>(t_.ms - x.end) < 0) continue;
        x.delivered = true;
        for (int r = 0; r < kMaxNodes; ++r) {
            if (r == x.from || radios_[r] == nullptr || !hears(r, x.from)) continue;
            bool lost = false;
            for (const Tx& y : log_) {
                if (&y == &x || !y.used || !overlap(x, y)) continue;
                if (y.from == r || hears(r, y.from)) {  // сам говорил или слышит обе
                    lost = true;
                    break;
                }
            }
            if (lost) {
                ++collisions;
            } else if (noise()) {
                ++noiseLost;
            } else {
                radios_[r]->deliver(x.data, x.len, rssi_[r][x.from]);
            }
        }
    }
}

class FakeStorage : public IStorage {
public:
    bool load(void* data, size_t size) override {
        if (!has_ || size > sizeof(mem_)) return false;
        memcpy(data, mem_, size);
        return true;
    }
    void save(const void* data, size_t size) override {
        if (size > sizeof(mem_)) return;
        memcpy(mem_, data, size);
        has_ = true;
    }

    // Сохранённые байты: проверки портят их, чтобы изобразить сбой.
    uint8_t* raw() { return mem_; }

private:
    uint8_t mem_[3072] = {};  // как RtcStorage::kCapacity на ESP32
    bool has_ = false;
};

}  // namespace fake
