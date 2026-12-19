#include "node.h"

#include "payloads.h"

namespace loramesh {

namespace {
constexpr uint32_t kExpirePeriodMs = 1000;  // раз в секунду забывать старые пакеты
constexpr int kMaxPerLoop = 8;              // сколько принятых пакетов разобрать за круг
constexpr int16_t kWeakRssi = -120;         // слабее - как -120
constexpr int16_t kStrongRssi = -30;        // сильнее - как -30
}  // namespace

Node::Node(const Config& cfg, IClock& clock, IRadio& radio)
    : cfg_(cfg), clock_(clock), radio_(radio), fwd_(cfg, clock, radio) {}

void Node::begin() {
    seq_ = static_cast<uint16_t>(clock_.random(65536));
    lastExpireMs_ = clock_.nowMs();
}

void Node::loop() {
    uint8_t buf[kMaxPacket];
    for (int k = 0; k < kMaxPerLoop; ++k) {
        size_t len = sizeof(buf);
        int16_t rssi = 0;
        float snr = 0;
        if (!radio_.receive(buf, len, rssi, snr)) break;
        ++stats_.radioPackets;
        stats_.lastRssi = rssi;
        stats_.lastSnr = snr;
        if (filter_ != nullptr && !filter_(buf, len, rssi, filterCtx_)) {
            ++stats_.filtered;
            continue;
        }
        ReceivedPacket p{buf, len, Header(), rssi, snr, RxResult::Malformed};
        p.result = fwd_.onReceive(buf, len, rssi, &p.header);
        handlePacket(p);
        if (handler_ != nullptr) handler_(p, handlerCtx_);
    }

    fwd_.loop();

    const uint32_t now = clock_.nowMs();
    if (now - lastExpireMs_ >= kExpirePeriodMs) {
        lastExpireMs_ = now;
        fwd_.dedup().expire(now);
    }
}

Header Node::newHeader(PacketType type) {
    Header h;
    h.net = cfg_.netId;
    h.type = type;
    h.role = role_;
    h.device = cfg_.deviceId;
    h.seq = seq_++;
    h.hops = cfg_.initialHops > kMaxHops ? kMaxHops : cfg_.initialHops;
    return h;
}

void Node::setUnixTime(uint32_t unixSec) {
    if (unixSec == 0) return;
    unixBase_ = unixSec;
    timeBaseMs_ = clock_.nowMs();
    timeSet_ = true;
}

uint32_t Node::unixTime() {
    if (!timeSet_) return 0;
    return unixBase_ + (clock_.nowMs() - timeBaseMs_) / 1000;
}

bool Node::hasGatewayPath() {
    if (role_ == Role::Gateway) return true;
    return heardBeacon_ && clock_.nowMs() - lastBeaconMs_ < cfg_.beaconPeriodMs;
}

// То, что узел делает с пакетом сам, кроме затопления.
void Node::handlePacket(const ReceivedPacket& p) {
    if (p.result == RxResult::Foreign || p.result == RxResult::Malformed) return;
    switch (p.header.type) {
        case PacketType::Beacon: {
            // Маяк (и его повтор от другого соседа) значит «шлюз в сети есть».
            // Шлюз свой маяк, вернувшийся от соседей, не считает.
            if (role_ == Role::Gateway) return;
            Beacon b;
            if (!decodeBeacon(p.data, p.len, b)) return;
            heardBeacon_ = true;
            lastBeaconMs_ = clock_.nowMs();
            ++stats_.beacons;
            setUnixTime(b.unixTime);
            return;
        }
        case PacketType::Data:
            answerLeaf(p);
            return;
        case PacketType::Ack:
            hearAck(p);
            return;
        default:
            return;
    }
}

void Node::answerLeaf(const ReceivedPacket& p) {
    const Header& h = p.header;
    if (h.role != Role::Leaf || (h.flags & flags::NeedAck) == 0) return;
    // Копию, которую передал дальше другой узел, лист мог и не слышать от нас:
    // отвечают только те, кто слышит сам лист (счётчик прыжков не тронут).
    const uint8_t first = cfg_.initialHops > kMaxHops ? kMaxHops : cfg_.initialHops;
    if (h.hops != first) return;

    const uint32_t now = clock_.nowMs();
    Header ah;
    ah.net = cfg_.netId;
    ah.type = PacketType::Ack;
    ah.role = role_;
    ah.device = h.device;  // адресат - лист
    ah.seq = seq_++;
    ah.hops = 0;           // только напрямую
    Ack a;
    a.ackSeq = h.seq;
    a.unixTime = unixTime();
    if (timeSet_) {
        a.flags |= ackflags::TimeExact;
        ah.flags |= flags::TimeExact;
    }
    if (hasGatewayPath()) a.flags |= ackflags::PathToGateway;
    AckWriter w;
    if (!w.begin(ah, a)) return;
    const uint32_t pause = replyPauseMs(p.rssi);
    if (!fwd_.sendOwn(w.data(), w.size(), pause)) return;
    ++stats_.leafAcks;

    // Запомнить, чтобы отменить, если раньше ответит другой сосед (Э-03).
    // Место - свободное, иначе то, что забывается раньше всех.
    size_t slot = 0;
    for (size_t i = 0; i < kPendingAcks; ++i) {
        if (!pending_[i].used || static_cast<int32_t>(now - pending_[i].untilMs) >= 0) {
            slot = i;
            break;
        }
        if (static_cast<int32_t>(pending_[i].untilMs - pending_[slot].untilMs) < 0) slot = i;
    }
    PendingAck& e = pending_[slot];
    e.used = true;
    e.leaf = h.device;
    e.leafSeq = h.seq;
    e.ackSeq = ah.seq;
    e.untilMs = now + pause + cfg_.ackWaitMs;
}

void Node::hearAck(const ReceivedPacket& p) {
    Header h;
    Ack a;
    if (!decodeAck(p.data, p.len, h, a, nullptr, nullptr)) return;
    const uint32_t now = clock_.nowMs();
    for (PendingAck& e : pending_) {
        if (!e.used) continue;
        if (static_cast<int32_t>(now - e.untilMs) >= 0) {
            e.used = false;
            continue;
        }
        if (e.leaf != h.device || e.leafSeq != a.ackSeq || e.ackSeq == h.seq) continue;
        // Другой сосед уже ответил листу на этот пакет - наш ответ лишний.
        if (fwd_.cancelOwn(e.leaf, e.ackSeq, PacketType::Ack)) ++stats_.leafAcksCancelled;
        e.used = false;
    }
}

// Пауза перед ответом листу: от 0 до t_отв / 4. Кто слышит лист сильнее,
// ждёт меньше (наоборот, чем при передаче дальше): его ответ лист услышит
// вернее. Половина окна - по силе сигнала, половина - случайная, чтобы два
// соседа с одинаковым сигналом не заговорили вместе.
uint32_t Node::replyPauseMs(int16_t rssi) {
    const uint32_t window = cfg_.ackWaitMs / 4;
    const uint32_t half = window / 2;
    int32_t s = rssi;
    if (s < kWeakRssi) s = kWeakRssi;
    if (s > kStrongRssi) s = kStrongRssi;
    const uint32_t weakness = static_cast<uint32_t>(kStrongRssi - s);  // 0..90
    const uint32_t span = static_cast<uint32_t>(kStrongRssi - kWeakRssi);
    return half * weakness / span + clock_.random(window - half + 1);
}

}  // namespace loramesh
