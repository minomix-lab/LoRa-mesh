#include "gateway.h"

namespace loramesh {

bool goesToServer(PacketType type) {
    return type == PacketType::Data || type == PacketType::CommandResult ||
           type == PacketType::UserData;
}

Gateway::Gateway(const Config& cfg, IClock& clock, Node& node, IServerLink& link,
                 Uplink& uplink, DownlinkParser& parser)
    : cfg_(cfg), clock_(clock), node_(node), link_(link), uplink_(uplink), parser_(parser) {
    json_[0] = 0;
    query_[0] = 0;
    reply_[0] = 0;
}

void Gateway::begin() {
    node_.setRole(Role::Gateway);
    polledOnce_ = false;
}

void Gateway::setUnixTime(uint32_t unixSec) {
    if (unixSec == 0) return;
    const bool first = !timeSet_;
    unixBase_ = unixSec;
    baseMs_ = clock_.nowMs();
    timeSet_ = true;
    if (first) {
        beaconDue_ = true;  // Т-01: маяк сразу, как только узнали время
        notify(GatewayEvent::TimeSet, static_cast<int32_t>(unixSec));
    }
}

uint32_t Gateway::unixTime() {
    if (!timeSet_) return 0;
    return unixBase_ + (clock_.nowMs() - baseMs_) / 1000;
}

void Gateway::takeServerTime() {
    // Время сервера - только если другого точного времени нет (Т-02).
    if (timeSet_) return;
    setUnixTime(link_.serverUnixTime());
}

void Gateway::onReceived(const ReceivedPacket& p) {
    // Повторы (В-11), чужие и испорченные пакеты на сервер не идут.
    if (p.result == RxResult::Duplicate || p.result == RxResult::Foreign ||
        p.result == RxResult::Malformed)
        return;
    if (!goesToServer(p.header.type)) return;
    if (uplink_.push(p.data, p.len, p.rssi, p.snr, unixTime(), clock_.nowMs())) {
        ++stats_.queued;
        notify(GatewayEvent::Queued, static_cast<int32_t>(uplink_.size()));
    }
}

bool Gateway::sendOwn(const uint8_t* data, size_t len) {
    if (!node_.send(data, len)) return false;
    Header h;
    if (decodeHeader(data, len, h) && goesToServer(h.type) &&
        uplink_.push(data, len, 0, 0.0f, unixTime(), clock_.nowMs())) {
        ++stats_.queued;
        notify(GatewayEvent::Queued, static_cast<int32_t>(uplink_.size()));
    }
    return true;
}

void Gateway::sendBeacon() {
    Beacon b;
    b.net = cfg_.netId;
    b.hops = cfg_.initialHops > kMaxHops ? kMaxHops : cfg_.initialHops;
    b.unixTime = unixTime();
    uint8_t buf[kBeaconSize];
    if (encodeBeacon(b, buf, sizeof(buf)) == 0) return;
    if (!node_.send(buf, sizeof(buf))) return;  // очередь полна - попробуем в следующем круге
    beaconDue_ = false;
    lastBeaconMs_ = clock_.nowMs();
    ++stats_.beacons;
    notify(GatewayEvent::BeaconSent, static_cast<int32_t>(b.unixTime));
}

void Gateway::sendUplink(uint32_t now) {
    const size_t len = uplink_.buildJson(cfg_.deviceId, now, json_, sizeof(json_));
    if (len == 0) return;
    const int code = link_.postUplink(json_, len);
    takeServerTime();
    switch (uplink_.onResponse(code, clock_.nowMs())) {
        case UplinkOutcome::Accepted:
            ++stats_.uplinkOk;
            notify(GatewayEvent::UplinkAccepted, code);
            break;
        case UplinkOutcome::Rejected:
            ++stats_.uplinkFail;
            notify(GatewayEvent::UplinkRejected, code);
            break;
        case UplinkOutcome::Retry:
            ++stats_.uplinkFail;
            notify(GatewayEvent::UplinkFailed, code);
            break;
    }
}

void Gateway::poll(uint32_t now) {
    polledOnce_ = true;
    lastPollMs_ = now;
    if (uplink_.buildDownlinkQuery(cfg_.deviceId, query_, sizeof(query_)) == 0) return;
    size_t outLen = 0;
    reply_[0] = 0;
    const int code = link_.getDownlink(query_, reply_, sizeof(reply_), outLen);
    uplink_.onDownlinkResponse(code);
    takeServerTime();
    ++stats_.polls;
    notify(GatewayEvent::Polled, code);
    if (code < 200 || code >= 300) return;
    if (outLen >= sizeof(reply_)) outLen = sizeof(reply_) - 1;
    if (!parser_.parse(reply_, outLen, downlink_)) return;

    for (size_t i = 0; i < downlink_.count; ++i) {
        const DownlinkPacket& p = downlink_.packets[i];
        if (!p.valid) {
            // Н-17: испорченный пакет в эфир не отдаём и говорим об этом серверу.
            uplink_.addStatus(p.id, false);
            ++stats_.downlinkBad;
            notify(GatewayEvent::DownlinkBad, p.id);
            continue;
        }
        // Очередь передач полна - ничего не сообщаем: сервер пришлёт снова.
        if (!node_.send(p.data, p.len)) continue;
        uplink_.addStatus(p.id, true);
        ++stats_.downlinkAir;
        notify(GatewayEvent::DownlinkToAir, p.id);
    }
}

void Gateway::loop() {
    const uint32_t now = clock_.nowMs();
    uplink_.expire(now);

    if (timeSet_ && (beaconDue_ || now - lastBeaconMs_ >= cfg_.beaconPeriodMs)) sendBeacon();

    if (!link_.connected()) return;
    if (uplink_.readyToSend(now)) sendUplink(now);
    if (!polledOnce_ || now - lastPollMs_ >= cfg_.pollPeriodMs) poll(clock_.nowMs());
}

}  // namespace loramesh
