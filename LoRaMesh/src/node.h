// Круг работы сетевого узла (заметка «Алгоритмы работы узлов»):
// принять всё, что пришло по радио, отдать затоплению (forwarder.h),
// передать из очереди то, чему пора. Шлюз позже добавит сюда отправку
// на сервер, почтовые ящики - хранение команд для листов.
//
// Файл без Arduino.h: проверяется на компьютере.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "config.h"
#include "forwarder.h"
#include "packet.h"
#include "platform.h"

namespace loramesh {

// Принятый пакет - для программы разработчика.
struct ReceivedPacket {
    const uint8_t* data;  // байты пакета как пришли (живут до конца вызова)
    size_t len;
    Header header;        // заголовок (верен, если result не Foreign и не Malformed)
    int16_t rssi;         // сила сигнала, дБм
    float snr;            // сигнал/шум, дБ
    RxResult result;      // что с пакетом сделало затопление
};

class Node {
public:
    struct Stats {
        uint32_t radioPackets = 0;  // всего принято радио
        uint32_t filtered = 0;      // отброшено фильтром проверки
        int16_t lastRssi = 0;       // сила последнего сигнала (Э-05)
        float lastSnr = 0;
    };

    using PacketHandler = void (*)(const ReceivedPacket& p, void* ctx);
    // Фильтр для проверок на столе: false - сделать вид, что пакет не слышен.
    using RxFilter = bool (*)(const uint8_t* data, size_t len, int16_t rssi, void* ctx);

    Node(const Config& cfg, IClock& clock, IRadio& radio);

    // Номер следующего пакета начинается со случайного места, чтобы после
    // перезагрузки не совпасть со старыми пакетами, которые соседи ещё помнят.
    void begin();
    // Вызывать как можно чаще из loop() скетча.
    void loop();

    void onPacket(PacketHandler fn, void* ctx = nullptr) { handler_ = fn; handlerCtx_ = ctx; }
    void onForwardEvent(Forwarder::Listener fn, void* ctx = nullptr) { fwd_.setListener(fn, ctx); }
    void setRxFilter(RxFilter fn, void* ctx = nullptr) { filter_ = fn; filterCtx_ = ctx; }

    // Роль в заголовках своих пакетов (по умолчанию «сетевой узел»).
    void setRole(Role r) { role_ = r; }
    Role role() const { return role_; }

    // Заголовок своего нового пакета: сеть, номер устройства, следующий
    // номер пакета, роль, H_нач прыжков.
    Header newHeader(PacketType type);
    // Отправить свой пакет (после проверки канала и доли эфира).
    bool send(const uint8_t* data, size_t len, uint32_t delayMs = 0) {
        return fwd_.sendOwn(data, len, delayMs);
    }

    const Stats& stats() const { return stats_; }
    const Forwarder::Stats& forwardStats() const { return fwd_.stats(); }
    Forwarder& forwarder() { return fwd_; }
    const Config& config() const { return cfg_; }

private:
    Config cfg_;
    IClock& clock_;
    IRadio& radio_;
    Forwarder fwd_;
    Stats stats_;
    uint16_t seq_ = 0;
    Role role_ = Role::Node;
    uint32_t lastExpireMs_ = 0;
    PacketHandler handler_ = nullptr;
    void* handlerCtx_ = nullptr;
    RxFilter filter_ = nullptr;
    void* filterCtx_ = nullptr;
};

}  // namespace loramesh
