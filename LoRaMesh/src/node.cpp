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
    : cfg_(cfg),
      clock_(clock),
      radio_(radio),
      fwd_(cfg, clock, radio),
      time_(cfg_, clock, cfg.awakeClockDriftPpm),
      mailbox_(cfg) {}

void Node::begin() {
    seq_ = static_cast<uint16_t>(clock_.random(65536));
    lastExpireMs_ = clock_.nowMs();
    lastUptimeMs_ = lastExpireMs_;
    // Т-08: без времени - один раз спросить соседей, после случайной паузы.
    timeRequestPending_ = cfg_.timeRequestOnStart && !time_.exact();
    timeRequestAtMs_ = lastExpireMs_ + clock_.random(cfg_.timeRequestDelayMaxMs + 1);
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

    if (timeRequestPending_ && static_cast<int32_t>(clock_.nowMs() - timeRequestAtMs_) >= 0)
        sendTimeRequest();

    fwd_.loop();

    const uint32_t now = clock_.nowMs();
    uptimeMs_ += now - lastUptimeMs_;
    lastUptimeMs_ = now;
    if (now - lastExpireMs_ >= kExpirePeriodMs) {
        lastExpireMs_ = now;
        fwd_.dedup().expire(now);
        mailbox_.expire(now);
        // Маяк устарел - забыть сразу: через 2^32 мс (49,7 суток) разность
        // времён снова стала бы малой и «путь к шлюзу» ожил бы (В-12).
        if (heardBeacon_ && now - lastBeaconMs_ >= cfg_.beaconPeriodMs) heardBeacon_ = false;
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

void Node::setUnixTime(uint32_t unixSec, TimeQuality q) {
    if (time_.offer(unixSec, q) == Timekeeper::Offer::Accepted) timeRequestPending_ = false;
}

uint32_t Node::unixTime() { return time_.exact() ? time_.nowSec() : 0; }

void Node::sendTimeRequest() {
    timeRequestPending_ = false;
    if (time_.exact() || role_ == Role::Gateway) return;  // время уже есть
    Header h = newHeader(PacketType::TimeRequest);
    h.hops = 0;  // только соседям, дальше не передаётся
    uint8_t buf[kHeaderSize];
    if (encodeTimeRequest(h, buf, sizeof(buf)) == 0) return;
    if (!fwd_.sendOwn(buf, sizeof(buf), 0)) return;
    timeRequestSeq_ = h.seq;
    ++stats_.timeRequests;
}

bool Node::hasGatewayPath() {
    if (role_ == Role::Gateway) return true;
    return heardBeacon_ && clock_.nowMs() - lastBeaconMs_ < cfg_.beaconPeriodMs;
}

// То, что узел делает с пакетом сам, кроме затопления.
void Node::handlePacket(const ReceivedPacket& p) {
    if (p.result == RxResult::Foreign || p.result == RxResult::Malformed) return;
    const bool fresh = p.result != RxResult::Duplicate;
    // Р-06: лист, услышанный напрямую (счётчик прыжков не тронут), -
    // сосед-лист; ему можно держать команды в ящике.
    const uint8_t first = cfg_.initialHops > kMaxHops ? kMaxHops : cfg_.initialHops;
    if (p.header.type != PacketType::Beacon && p.header.role == Role::Leaf && p.header.hops == first) {
        const bool known = mailbox_.isNeighbor(p.header.device);
        mailbox_.heard(p.header.device, clock_.nowMs());
        if (!known) notify(NodeEvent::NewLeaf, p.header.device);
    }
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
            if (time_.offer(b.unixTime, TimeQuality::Network, radio_.airTimeMs(p.len)) ==
                Timekeeper::Offer::Accepted) {
                ++stats_.timeAccepted;
                timeRequestPending_ = false;
            }
            return;
        }
        case PacketType::TimeRequest:
            answerTimeRequest(p);
            return;
        case PacketType::Data:
            answerLeaf(p);
            return;
        case PacketType::Ack:
            hearAck(p);
            return;
        case PacketType::Command:
            if (fresh) handleCommand(p.data, p.len);
            return;
        case PacketType::CommandResult:
            handleResult(p.data, p.len);  // сначала убрать из ящика - в ответ не попадёт
            answerLeaf(p);                // лист ждёт подтверждение и результата
            return;
        case PacketType::UserData:
            if (fresh) handleUserData(p.data, p.len);
            return;
        default:
            return;
    }
}

bool Node::takeServerPacket(const uint8_t* data, size_t len) {
    Header h;
    if (!decodeHeader(data, len, h) || h.net != cfg_.netId) return false;
    if (h.type == PacketType::Command) {
        Header hd;
        Command c;
        if (!decodeCommand(data, len, hd, c)) return false;
        handleCommand(data, len);
        return true;
    }
    if (h.type == PacketType::UserData) {
        Header hd;
        UserData u;
        if (!decodeUserData(data, len, hd, u)) return false;
        handleUserData(data, len);
        return true;
    }
    return false;
}

// Команда по сети: себе - выполнить (Н-01), соседу-листу - в ящик (Н-02).
void Node::handleCommand(const uint8_t* data, size_t len) {
    Header h;
    Command c;
    if (!decodeCommand(data, len, h, c)) return;
    if (c.target == cfg_.deviceId) fwd_.sendOnce(h);  // дошла: дальше - один раз, соседу в ответ
    if (commandFor(c, cfg_.deviceId)) executeOwn(c);
    if (c.target == cfg_.deviceId) return;
    const uint32_t detailId = static_cast<uint32_t>(c.id) << 16;
    switch (mailbox_.put(c, clock_.nowMs())) {
        case Mailbox::PutResult::Stored:
        case Mailbox::PutResult::Evicted:
        case Mailbox::PutResult::Refreshed:
            notify(NodeEvent::MailStored, c.target | detailId);
            break;
        case Mailbox::PutResult::NotNeighbor:
            // Команду «всем» без соседей-листов не о чем и сообщать.
            if (c.target != kBroadcast) notify(NodeEvent::MailNotNeighbor, c.target | detailId);
            break;
        case Mailbox::PutResult::TooBig:
            break;
    }
}

// Результат команды: если это лист из ящика - команда ему больше не нужна.
void Node::handleResult(const uint8_t* data, size_t len) {
    Header h;
    CommandResult r;
    if (!decodeCommandResult(data, len, h, r)) return;
    if (role_ == Role::Gateway) fwd_.sendOnce(h);  // результат дошёл до шлюза
    if (h.role != Role::Leaf) return;
    if (mailbox_.remove(h.device, r.commandId))
        notify(NodeEvent::MailDone, h.device | (static_cast<uint32_t>(r.commandId) << 16));
}

void Node::handleUserData(const uint8_t* data, size_t len) {
    Header h;
    UserData u;
    if (!decodeUserData(data, len, h, u)) return;
    if (u.target != cfg_.deviceId && u.target != kBroadcast) return;
    if (h.device == cfg_.deviceId) return;  // своё
    ++stats_.userData;
    notify(NodeEvent::UserData, u.channel);
    if (userHandler_ != nullptr) userHandler_(u, h, userCtx_);
}

void Node::executeOwn(const Command& c) {
    CommandReply reply;
    CommandStatus prev = CommandStatus::Done;
    if (done_.find(c.id, prev)) {  // Н-05
        reply.status = prev;
        if (c.code == CommandCode::ReportState && prev == CommandStatus::Done) {
            uint8_t b[kStateReportSize];
            reply.set(b, encodeStateReport(stateReport(), b, sizeof b));
        }
        ++stats_.commandRepeats;
        notify(NodeEvent::CommandRepeat, c.id);
        sendResult(c.id, reply);
        return;
    }
    const bool handled = cmdHandler_ != nullptr && cmdHandler_(c, reply, cmdCtx_);
    if (!handled) {
        reply = CommandReply();
        switch (c.code) {
            case CommandCode::ReportState:
                if (c.valueLen != 0) {
                    reply.status = CommandStatus::BadValue;
                    break;
                }
                {
                    uint8_t b[kStateReportSize];
                    reply.set(b, encodeStateReport(stateReport(), b, sizeof b));
                }
                break;
            case CommandCode::Reboot:
                if (c.valueLen != 0) {
                    reply.status = CommandStatus::BadValue;
                    break;
                }
                rebootRequested_ = true;
                rebootAtMs_ = clock_.nowMs() + kRebootDelayMs;
                notify(NodeEvent::Reboot, c.id);
                break;
            default:
                // Периоды, датчики и «опросить сейчас» - дело программы узла:
                // сама библиотека у узла замеров не ведёт (Н-08).
                reply.status = CommandStatus::UnknownCode;
                break;
        }
    }
    // «Занято» - не окончательный ответ: повтор от сервера выполнится заново.
    if (reply.status != CommandStatus::Busy) done_.remember(c.id, reply.status);
    ++stats_.commands;
    notify(NodeEvent::CommandDone, c.id | (static_cast<uint32_t>(reply.status) << 16));
    sendResult(c.id, reply);
}

void Node::sendResult(uint16_t id, const CommandReply& reply) {
    Header h = newHeader(PacketType::CommandResult);
    CommandResult r;
    r.commandId = id;
    r.status = reply.status;
    r.data = reply.len > 0 ? reply.data : nullptr;
    r.dataLen = reply.len;
    uint8_t buf[kMaxPacket];
    const size_t n = encodeCommandResult(h, r, buf, sizeof buf);
    if (n == 0) return;
    const bool ok = ownSink_ != nullptr ? ownSink_(buf, n, ownSinkCtx_) : fwd_.sendOwn(buf, n, 0);
    if (ok) ++stats_.results;
}

bool Node::rebootDue() {
    if (!rebootRequested_) return false;
    const uint32_t now = clock_.nowMs();
    const int32_t past = static_cast<int32_t>(now - rebootAtMs_);
    if (past < 0) return false;
    if (static_cast<uint32_t>(past) >= kRebootMaxWaitMs) return true;
    if (fwd_.hasOwn(PacketType::CommandResult)) return false;
    return rebootGuard_ == nullptr || rebootGuard_(rebootGuardCtx_);
}

StateReport Node::stateReport() {
    StateReport s;
    s.role = role_;
    s.batteryMv = cfg_.readBatteryMv != nullptr ? cfg_.readBatteryMv() : 0;
    const uint32_t now = clock_.nowMs();
    s.uptimeSec = static_cast<uint32_t>((uptimeMs_ + (now - lastUptimeMs_)) / 1000);
    s.resets = kResetsUnknown;
    const Forwarder::Stats& f = fwd_.stats();
    s.sent = f.forwarded + f.ownSent;
    s.lost = f.queueFull + f.expired;
    s.buffered = static_cast<uint16_t>(fwd_.queued());
    return s;
}

// Ответ листу на его пакет замеров или результат команды.
void Node::answerLeaf(const ReceivedPacket& p) {
    const Header& h = p.header;
    if (h.role != Role::Leaf || (h.flags & flags::NeedAck) == 0) return;
    // Копию, которую передал дальше другой узел, лист мог и не слышать от нас:
    // отвечают только те, кто слышит сам лист (счётчик прыжков не тронут).
    const uint8_t first = cfg_.initialHops > kMaxHops ? kMaxHops : cfg_.initialHops;
    if (h.hops != first) return;

    // Команды из ящика - только в ответ на замеры: в ответ на результат
    // они бы ушли второй раз (лист их уже получил, результаты ещё в пути).
    if (queueAck(h.device, h.seq, p.rssi, h.type == PacketType::Data)) ++stats_.leafAcks;
}

// Ответ на запрос времени (Т-08): только услышанный напрямую и только
// если своё время точное.
void Node::answerTimeRequest(const ReceivedPacket& p) {
    if (p.header.hops != 0 || p.header.device == cfg_.deviceId || !time_.exact()) return;
    if (queueAck(p.header.device, p.header.seq, p.rssi, false)) ++stats_.timeReplies;
}

// Подтверждение соседу to на его пакет toSeq: время узла, «путь к шлюзу»,
// команды из ящика (withMail), пауза по силе сигнала; запоминается, чтобы
// отменить по Э-03. Команды не влезли в одно подтверждение - следом ещё
// (до kMaxAckParts) с отметкой «есть ещё» у всех, кроме последнего (Н-06).
bool Node::queueAck(uint16_t to, uint16_t toSeq, int16_t rssi, bool withMail) {
    const uint32_t now = clock_.nowMs();
    const uint32_t pause = replyPauseMs(rssi);
    const size_t mail = withMail ? mailbox_.pending(to) : 0;
    // Первое подтверждение должно целиком прийти, пока лист слушает t_отв:
    // длинные команды - в следующих частях, их лист ждёт дольше (Н-06).
    size_t firstLimit = kHeaderSize + kAckFixedSize;
    const uint32_t budget = cfg_.ackWaitMs > pause + kAckMarginMs ? cfg_.ackWaitMs - pause - kAckMarginMs : 0;
    for (size_t len = kMaxPacket; len > firstLimit; --len) {
        if (radio_.airTimeMs(len) <= budget) {
            firstLimit = len;
            break;
        }
    }
    const uint16_t firstSeq = seq_;
    size_t given = 0;
    uint8_t parts = 0;
    while (parts < kMaxAckParts) {
        Header ah;
        ah.net = cfg_.netId;
        ah.type = PacketType::Ack;
        ah.role = role_;
        ah.device = to;  // адресат
        ah.seq = seq_;
        ah.hops = 0;     // только напрямую
        Ack a;
        a.ackSeq = toSeq;
        a.unixTime = unixTime();
        if (a.unixTime != 0) {
            a.flags |= ackflags::TimeExact;
            ah.flags |= flags::TimeExact;
        }
        if (hasGatewayPath()) a.flags |= ackflags::PathToGateway;
        AckWriter w;
        if (!w.begin(ah, a)) break;
        if (parts == 0) w.setLimit(firstLimit);
        const size_t added = mail > given ? mailbox_.fill(to, given, w) : 0;
        given += added;
        // Первое может уйти и совсем без команд (не влезли в окно); в
        // следующих (полный размер) хоть одна команда влезает всегда.
        const bool more = given < mail && (added > 0 || parts == 0) && parts + 1 < kMaxAckParts;
        if (more) w.setFlags(a.flags | ackflags::MoreCommands);
        // Части - одна за другой: у каждой следующей срок на 1 мс позже.
        if (!fwd_.sendOwn(w.data(), w.size(), pause + parts)) break;
        ++seq_;
        ++parts;
        if (!more) break;
    }
    if (parts == 0) return false;
    if (given > 0) {
        stats_.mailToLeaf += static_cast<uint32_t>(given);
        notify(NodeEvent::MailToLeaf, to | (static_cast<uint32_t>(given) << 16));
    }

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
    e.leaf = to;
    e.leafSeq = toSeq;
    e.ackSeq = firstSeq;
    e.parts = parts;
    e.withMail = given > 0;
    e.untilMs = now + pause + cfg_.ackWaitMs + (parts - 1) * radio_.airTimeMs(kMaxPacket);
    return true;
}

void Node::hearAck(const ReceivedPacket& p) {
    Header h;
    Ack a;
    if (!decodeAck(p.data, p.len, h, a, nullptr, nullptr)) return;
    // Ответ на наш запрос времени (Т-08).
    if (h.device == cfg_.deviceId && a.ackSeq == timeRequestSeq_ && stats_.timeRequests > 0 &&
        a.unixTime != 0 && (a.flags & ackflags::TimeExact) != 0) {
        if (time_.offer(a.unixTime, TimeQuality::Network, radio_.airTimeMs(p.len)) ==
            Timekeeper::Offer::Accepted)
            ++stats_.timeAccepted;
    }
    const uint32_t now = clock_.nowMs();
    for (PendingAck& e : pending_) {
        if (!e.used) continue;
        if (static_cast<int32_t>(now - e.untilMs) >= 0) {
            e.used = false;
            continue;
        }
        if (e.leaf != h.device || e.leafSeq != a.ackSeq) continue;
        if (static_cast<uint16_t>(h.seq - e.ackSeq) < e.parts) continue;  // это наш же ответ
        // Наш ответ несёт команды из ящика, а услышанный - нет (у того соседа
        // ящик пуст): свой не отменять, иначе лист не получит команды.
        if (e.withMail && a.commands == 0) continue;
        // Другой сосед уже ответил листу на этот пакет - наш ответ лишний.
        bool cancelled = false;
        for (uint8_t k = 0; k < e.parts; ++k)
            cancelled |= fwd_.cancelOwn(e.leaf, static_cast<uint16_t>(e.ackSeq + k), PacketType::Ack);
        if (cancelled) ++stats_.leafAcksCancelled;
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
