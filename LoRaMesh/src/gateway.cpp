#include "gateway.h"

#include <stdio.h>
#include <string.h>

namespace loramesh {

namespace {

// Дней от 1970-01-01 до даты (алгоритм Говарда Хиннанта «days_from_civil»,
// общественное достояние).
int32_t daysFromCivil(int32_t y, uint32_t m, uint32_t d) {
    y -= m <= 2;
    const int32_t era = (y >= 0 ? y : y - 399) / 400;
    const uint32_t yoe = static_cast<uint32_t>(y - era * 400);
    const uint32_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int32_t>(doe) - 719468;
}

}  // namespace

uint32_t parseHttpDate(const char* s) {
    // "Sat, 19 Dec 2026 21:00:00 GMT"
    static const char* kMonths = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char* comma = strchr(s, ',');
    if (comma == nullptr) return 0;
    int day = 0, year = 0, hh = 0, mm = 0, ss = 0;
    char mon[4] = {};
    if (sscanf(comma + 1, " %d %3s %d %d:%d:%d", &day, mon, &year, &hh, &mm, &ss) != 6) return 0;
    const char* found = strstr(kMonths, mon);
    if (found == nullptr || strlen(mon) != 3) return 0;
    const uint32_t month = static_cast<uint32_t>((found - kMonths) / 3 + 1);
    const int32_t days = daysFromCivil(year, month, static_cast<uint32_t>(day));
    if (days < 0) return 0;
    return static_cast<uint32_t>(days) * 86400UL + hh * 3600UL + mm * 60UL + ss;
}

bool goesToServer(PacketType type) {
    return type == PacketType::Data || type == PacketType::CommandResult ||
           type == PacketType::UserData;
}

Gateway::Gateway(const Config& cfg, IClock& clock, Node& node, IServerLink& link,
                 Uplink& uplink, DownlinkParser& parser)
    : cfg_(cfg), clock_(clock), node_(node), link_(link), uplink_(uplink), parser_(parser),
      pollRetry_(cfg.retryMinMs, cfg.retryMaxMs) {
    json_[0] = 0;
    query_[0] = 0;
    reply_[0] = 0;
}

void Gateway::begin() {
    node_.setRole(Role::Gateway);
    // Свои результаты команд узел шлюза отдаёт сюда: в эфир и на сервер.
    node_.setOwnSink([](const uint8_t* d, size_t n, void* c) {
        return static_cast<Gateway*>(c)->sendOwn(d, n);
    }, this);
    // Команда 6 шлюзу: перезагружаться, когда очередь на сервер пуста
    // (результат команды дошёл до сервера) и сервер узнал, какие его
    // пакеты ушли в эфир (отметки уходят со следующим опросом).
    node_.setRebootGuard([](void* c) {
        Gateway& g = *static_cast<Gateway*>(c);
        return g.uplink().size() == 0 && g.uplink().statusCount() == 0;
    }, this);
    polledOnce_ = false;
    restartNotice_ = true;
    pollRetry_.success();
    silent_ = false;
    serverLost_ = false;
}

void Gateway::setUnixTime(uint32_t unixSec) {
    if (unixSec == 0) return;
    const bool first = !timeSet_;
    unixBase_ = unixSec;
    baseMs_ = clock_.nowMs();
    timeSet_ = true;
    uplink_.fillTimes(unixSec, baseMs_);  // Т-10
    node_.setUnixTime(unixSec);  // узел кладёт это время в подтверждения листам
    if (first) {
        beaconDue_ = true;  // Т-01: маяк сразу, как только узнали время
        notify(GatewayEvent::TimeSet, static_cast<int32_t>(unixSec));
    }
}

uint32_t Gateway::unixTime() {
    if (!timeSet_) return 0;
    // Сдвигать точку отсчёта: иначе через 2^32 мс (49,7 суток) разность
    // millis обнулится и часы шлюза уйдут на 49 суток назад.
    const uint32_t sec = (clock_.nowMs() - baseMs_) / 1000;
    unixBase_ += sec;
    baseMs_ += sec * 1000;
    return unixBase_;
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

void Gateway::serverAnswer(int code) {
    // Ответил хоть что-то, кроме «сервер сломан» (5xx), - связь есть.
    if (code <= 0 || code >= 500) {
        serverSilent();
        return;
    }
    if (!silent_) return;
    silent_ = false;
    if (!serverLost_) return;
    answersSinceMs_ = clock_.nowMs();
    notify(GatewayEvent::ServerAnswers, static_cast<int32_t>(cfg_.roleSwitchDelayMs / 1000));
}

void Gateway::serverSilent() {
    const uint32_t now = clock_.nowMs();
    if (!silent_) {
        silent_ = true;
        silentSinceMs_ = now;
    }
    if (serverLost_ || now - silentSinceMs_ < cfg_.roleSwitchDelayMs) return;
    serverLost_ = true;  // Р-01: дальше работает как обычный сетевой узел
    node_.setRole(Role::Node);
    notify(GatewayEvent::ServerLost, static_cast<int32_t>((now - silentSinceMs_) / 1000));
}

bool Gateway::sendUplink(uint32_t now) {
    const size_t len = uplink_.buildJson(cfg_.deviceId, now, json_, sizeof(json_));
    if (len == 0) return true;
    const int code = link_.postUplink(json_, len);
    serverAnswer(code);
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
            return false;
    }
    return true;
}

void Gateway::poll(uint32_t now) {
    polledOnce_ = true;
    lastPollMs_ = now;
    if (uplink_.buildDownlinkQuery(cfg_.deviceId, query_, sizeof(query_), restartNotice_) == 0) return;
    size_t outLen = 0;
    reply_[0] = 0;
    const int code = link_.getDownlink(query_, reply_, sizeof(reply_), outLen);
    uplink_.onDownlinkResponse(code);
    serverAnswer(code);
    if (code >= 200 && code < 300) pollRetry_.success();
    else pollRetry_.fail(clock_.nowMs());
    // Отметка «перезапустился» - пока сервер её не принял (первый опрос мог не дойти).
    if (code >= 200 && code < 300) restartNotice_ = false;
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
        // Свой пакет из эфира узел не услышит: команду себе или соседу-листу
        // (ящик шлюза, схема «лист - шлюз») - отдать ему сразу.
        node_.takeServerPacket(p.data, p.len);
        uplink_.addStatus(p.id, true);
        ++stats_.downlinkAir;
        notify(GatewayEvent::DownlinkToAir, p.id);
    }
}

void Gateway::loop() {
    const uint32_t now = clock_.nowMs();
    uplink_.expire(now);

    if (silent_) {
        serverSilent();  // не прошло ли t_зад
    } else if (serverLost_ && now - answersSinceMs_ >= cfg_.roleSwitchDelayMs) {
        serverLost_ = false;  // Р-02: связь держится - снова шлюз
        node_.setRole(Role::Gateway);
        beaconDue_ = true;    // сеть сразу узнаёт, что путь к серверу есть
        notify(GatewayEvent::ServerBack, static_cast<int32_t>((now - answersSinceMs_) / 1000));
    }
    // Пока сервер молчит, маяка нет (Р-08): он обещал бы путь, которого нет.
    if (timeSet_ && !serverLost_ && !silent_ &&
        (beaconDue_ || now - lastBeaconMs_ >= cfg_.beaconPeriodMs)) sendBeacon();

    if (!link_.connected()) {
        serverSilent();
        return;
    }
    // Разговор с сервером ждёт ответа до нескольких секунд, а радио в это
    // время не передаёт. Если в очереди ждёт подтверждение листу, сначала
    // передать его: лист слушает ответ всего t_отв (проверка 5а, 20.12:
    // подтверждение уходило после ответа сервера, лист его уже не ждал и
    // присылал те же замеры снова).
    if (node_.forwarder().hasOwn(PacketType::Ack)) {
        if (!deferring_) {
            deferring_ = true;
            deferSinceMs_ = now;
            ++stats_.deferred;
        }
        if (now - deferSinceMs_ < kMaxDeferMs) return;
    } else {
        deferring_ = false;
    }
    // Сервер не ответил - опрос не сразу, а в следующем круге: между двумя
    // ожиданиями радио успевает принять и передать.
    if (uplink_.readyToSend(now) && !sendUplink(now)) return;
    // Неудачный опрос повторяется через 1, 2, 4... с (В-23), удачный - через T_опр.
    const bool due = pollRetry_.failures() > 0 ? pollRetry_.ready(clock_.nowMs())
                                               : !polledOnce_ || now - lastPollMs_ >= cfg_.pollPeriodMs;
    if (due) poll(clock_.nowMs());
}

}  // namespace loramesh
