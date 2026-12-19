#include "node.h"

namespace loramesh {

namespace {
constexpr uint32_t kExpirePeriodMs = 1000;  // раз в секунду забывать старые пакеты
constexpr int kMaxPerLoop = 8;              // сколько принятых пакетов разобрать за круг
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
    h.role = Role::Node;
    h.device = cfg_.deviceId;
    h.seq = seq_++;
    h.hops = cfg_.initialHops > kMaxHops ? kMaxHops : cfg_.initialHops;
    return h;
}

}  // namespace loramesh
