#include "leaf.h"

#include "payloads.h"

namespace loramesh {

namespace {

// Заряд в пакете: 3,0 В и ниже - 1, 4,2 В (полный литиевый аккумулятор) и
// выше - 254, между ними - по прямой.
constexpr uint16_t kEmptyMv = 3000;
constexpr uint16_t kFullMv = 4200;

// Сколько секунд замер может отстоять от ровной сетки «первый + шаг × номер»,
// чтобы ещё войти в тот же пакет (часы во сне идут не идеально ровно).
// Меньше половины шага (10 с), иначе замер ложится не на своё место.
constexpr uint32_t kGridToleranceSec = 4;

// Чаще мерить нельзя: шаг в пакете - целые десятки секунд. На проверке 8в
// (22.12) при замере раз в 5 с время в панели уходило на 5 с.
constexpr uint32_t kMinMeasurePeriodMs = 10000;

uint16_t roundStep(uint32_t sec) {
    uint32_t s = (sec + 5) / 10 * 10;  // шаг в пакете - по 10 с
    if (s < 10) s = 10;
    if (s > 2550) s = 2550;
    return static_cast<uint16_t>(s);
}

size_t codeLength(uint16_t code) { return code < 128 ? 1 : 2; }

// Перемешать биты числа (из MurmurHash3, общественное достояние).
uint32_t mix(uint32_t x) {
    x ^= x >> 16;
    x *= 0x85EBCA6BUL;
    x ^= x >> 13;
    x *= 0xC2B2AE35UL;
    x ^= x >> 16;
    return x;
}

}  // namespace

Leaf::Leaf(const Config& cfg, IClock& clock, IRadio& radio, IStorage& storage)
    : cfg_(cfg), clock_(clock), radio_(radio), storage_(storage) {}

LeafState::LoadResult Leaf::begin(uint32_t nowSec, bool timeExact, ResetReason reason) {
    const LeafState::LoadResult r = state_.load(storage_, clock_, cfg_);
    if (r != LeafState::LoadResult::Restored)
        state_.setStartSec(nowSec);  // память с чистого листа: отсюда «сколько работает»
    else if (reason != ResetReason::DeepSleep)
        state_.countReset();  // перезагрузка, а память во сне цела (сброс программы, команда 6)
    rebootRequested_ = false;
    clearResults();
    waitMore_ = false;
    endResult_ = SessionResult::Running;
    timeSec_ = nowSec;
    baseMs_ = clock_.nowMs();
    exact_ = timeExact;
    timeChanged_ = false;
    phase_ = Phase::Idle;
    result_ = SessionResult::NothingToSend;
    if (exact_ && !validUnixTime(nowSec, cfg_.minValidYear)) {
        exact_ = false;  // Т-05: часы сбиты (села батарейка микросхемы)
        notify(LeafEvent::TimeInvalid, nowSec);
    } else if (exact_ && source_ != TimeQuality::Rtc && state_.lastSyncSec() != 0) {
        // Т-07: часы платы во сне уходят; давно без подводки - не доверять.
        const uint32_t last = state_.lastSyncSec();
        const uint32_t elapsed = nowSec > last ? nowSec - last : 0;
        const uint32_t err = driftErrorSec(elapsed, cfg_.sleepClockDriftPpm);
        if (err > cfg_.timeToleranceSec) {
            exact_ = false;
            notify(LeafEvent::TimeStale, err);
        }
    }

    batteryMv_ = cfg_.readBatteryMv != nullptr ? cfg_.readBatteryMv() : 0;
    if (reason == ResetReason::Brownout) {
        // П-06: батарея не потянула передачу. В этот раз радио не включаем,
        // даже если заряд в покое выглядит нормальным; в следующее
        // пробуждение решит замер.
        battery_ = BatteryState::Critical;
        notify(LeafEvent::BatteryCritical, 0);
    } else if (batteryMv_ == 0) {
        battery_ = BatteryState::Unknown;  // П-04
        notify(LeafEvent::BatteryUnknown, 0);
    } else if (batteryMv_ < cfg_.criticalBatteryMv) {
        battery_ = BatteryState::Critical;  // П-03
        notify(LeafEvent::BatteryCritical, batteryMv_);
    } else if (batteryMv_ < cfg_.lowBatteryMv) {
        battery_ = BatteryState::Low;  // П-02
        notify(LeafEvent::BatteryLow, batteryMv_);
    } else {
        battery_ = BatteryState::Normal;
    }
    return r;
}

uint8_t Leaf::batteryLevel() const {
    if (battery_ == BatteryState::Unknown || batteryMv_ == 0) return kBatteryUnknown;
    if (batteryMv_ <= kEmptyMv) return 1;
    if (batteryMv_ >= kFullMv) return 254;
    return static_cast<uint8_t>(1 + static_cast<uint32_t>(batteryMv_ - kEmptyMv) * 253 /
                                        (kFullMv - kEmptyMv));
}

uint32_t Leaf::measurePeriodMs() const {
    uint32_t t = state_.measurePeriodMs();
    if (t < kMinMeasurePeriodMs) t = kMinMeasurePeriodMs;
    return battery_ == BatteryState::Low ? t * 2 : t;
}

uint32_t Leaf::sendPeriodMs() const {
    const uint32_t t = state_.sendPeriodMs();
    return battery_ == BatteryState::Low ? t * 2 : t;
}

uint32_t Leaf::minSendPeriodSec() {
    const uint32_t percent = cfg_.airtimePercent;
    if (percent == 0 || percent >= 100) return 0;  // доля не ограничена
    const uint32_t air = cfg_.sendAttempts * radio_.airTimeMs(kMaxPacket);
    return (air * 100 / percent + 999) / 1000;
}

uint32_t Leaf::nowSec() { return timeSec_ + (clock_.nowMs() - baseMs_) / 1000; }

bool Leaf::measureDue() {
    if (state_.sampleNow()) return true;  // Н-09: команда «опросить сейчас»
    const uint32_t next = state_.nextMeasureSec();
    if (next == 0) return true;
    const uint32_t now = nowSec();
    if (now + 1 >= next) return true;
    // Часы ушли назад (например, после перезагрузки без точного времени):
    // ждать больше периода нельзя.
    const uint32_t period = measurePeriodMs() / 1000;
    return next - now > period + 1;
}

uint32_t Leaf::nextWakeSec() {
    const uint32_t now = nowSec();
    uint32_t t = state_.nextMeasureSec();
    if (t == 0 || measureDue()) t = now;
    if (state_.count() > 0) {
        const uint32_t s = nextSendSec();
        if (static_cast<int32_t>(s - t) < 0) t = s;
    }
    if (static_cast<int32_t>(t - now) <= 0) t = now + 1;
    return t;
}

uint32_t Leaf::sleepMs() {
    const uint32_t now = nowSec();
    const uint32_t wake = nextWakeSec();
    // Доля текущей секунды, которая уже прошла по часам листа.
    const uint32_t frac = (clock_.nowMs() - baseMs_) % 1000;
    const uint32_t ms = (wake - now) * 1000 - frac;
    return ms < 1000 ? 1000 : ms;
}

bool Leaf::addMeasurement(const int32_t* values, uint16_t present) {
    const uint32_t now = nowSec();
    uint32_t period = measurePeriodMs() / 1000;
    if (period == 0) period = 1;
    const uint32_t prev = state_.nextMeasureSec();
    // Ровная сетка: замер вовремя (или чуть раньше) - следующий через
    // период от назначенного, иначе - через период от сейчас.
    const int32_t late = static_cast<int32_t>(now - prev);
    const bool onGrid = prev != 0 && late >= -1 && late < static_cast<int32_t>(period);
    uint32_t next = onGrid ? prev + period : now + period;
    if (state_.sampleNow()) {
        // Внеочередной замер (Н-09): сетка остаётся прежней, замер сразу уходит.
        if (prev != 0 && late < -1 && static_cast<uint32_t>(-late) <= period) next = prev;
        state_.setSampleNow(false);
        state_.setSendNow(true);
    }
    if (next == 0) next = 1;  // 0 значит «ещё не мерил»
    state_.setNextMeasureSec(next);

    LeafMeasurement m;
    m.time = now;
    m.flags = exact_ ? LeafMeasurement::TimeExact : 0;
    const uint8_t n = state_.sensorCount();
    for (uint8_t i = 0; i < n; ++i) m.value[i] = values != nullptr ? values[i] : 0;
    // Выключенный командой датчик - «нет значения», что бы ни дал скетч.
    m.present = static_cast<uint16_t>(present & ((1u << n) - 1) & ~static_cast<uint16_t>(state_.sensorsOff()));
    return state_.push(m);
}

// t_сдвиг: номер устройства, умноженный на золотое сечение (дробная часть),
// растянутый на период без t_дрож. Соседние номера получают далёкие сдвиги.
uint32_t Leaf::shiftSec() const {
    uint32_t period = sendPeriodMs() / 1000;
    if (period == 0) period = 1;
    const uint32_t jitter = cfg_.jitterMaxMs / 1000;
    const uint32_t range = period > jitter ? period - jitter : 1;
    const uint32_t frac = (static_cast<uint32_t>(cfg_.deviceId) * 40503UL) & 0xFFFF;  // 40503 = 0,618 × 2^16
    return static_cast<uint32_t>((static_cast<uint64_t>(frac) * range) >> 16);
}

// t_дрож: своя для каждого устройства и периода. Не хранится в памяти:
// считается из номера устройства, номера периода и номера следующего
// пакета (он случайный после сбоя и меняется с каждой отправкой).
uint32_t Leaf::jitterSec(uint32_t periodIndex) const {
    const uint32_t jitter = cfg_.jitterMaxMs / 1000;
    if (jitter == 0) return 0;
    const uint32_t h = mix(cfg_.deviceId * 0x9E3779B1UL ^ mix(periodIndex) ^
                           (static_cast<uint32_t>(state_.peekSeq()) << 7));
    return h % (jitter + 1);
}

uint32_t Leaf::nextSendSec() {
    const uint32_t last = state_.lastSendSec();
    if (last == 0) return nowSec();  // ещё не отправлял - сразу
    uint32_t period = sendPeriodMs() / 1000;
    if (period == 0) period = 1;
    const uint32_t k = last / period + 1;  // следующий период
    return k * period + shiftSec() + jitterSec(k);
}

bool Leaf::sendDue() {
    if (state_.count() == 0) return false;
    if (state_.sendNow()) return true;  // Н-09: внеочередной замер - сразу отправить
    const size_t cap = state_.capacity();
    if (!state_.lastSendFailed() && state_.count() >= cap - cap / 8) return true;  // В-20
    const uint32_t last = state_.lastSendSec();
    const uint32_t now = nowSec();
    if (last == 0 || last > now) return true;  // не отправлял или часы ушли назад
    return now >= nextSendSec();
}

bool Leaf::startSession() {
    if (battery_ == BatteryState::Critical) {
        result_ = SessionResult::BatteryCritical;  // П-03: радио не трогаем
        return false;
    }
    if (state_.count() == 0) {
        result_ = SessionResult::NothingToSend;
        return false;
    }
    if (!radioOn_) {
        if (!radio_.begin()) {
            state_.setLastSendFailed(true);
            ++stats_.txErrors;
            notify(LeafEvent::TxError, 0);
            result_ = SessionResult::TxError;
            return false;
        }
        radioOn_ = true;
    }
    const uint32_t now = nowSec();
    state_.setLastSendSec(now != 0 ? now : 1);  // 0 значит «не отправлял»
    state_.setSendNow(false);
    state_.setLastSendFailed(true);  // пока сеанс не удался (сброс посреди него - тоже неудача)
    clearResults();
    resultTx_ = false;
    waitMore_ = false;
    endResult_ = SessionResult::Running;
    packetsDone_ = 0;
    ++stats_.sessions;
    result_ = SessionResult::Running;
    phase_ = Phase::Build;
    return true;
}

SessionResult Leaf::runSession() {
    if (!startSession()) return result_;
    while (loop() == SessionResult::Running) {
    }
    return result_;
}

// Собрать пакет из самых старых неотправленных замеров: подряд идущие
// с одинаковой отметкой точности времени, ровным шагом и сколько влезет.
bool Leaf::buildPacket() {
    const size_t n = state_.count();
    if (n == 0) return false;
    const uint8_t sensors = state_.sensorCount();
    size_t fixed = kHeaderSize + kDataFixedSize;
    size_t perSample = 0;
    for (uint8_t s = 0; s < sensors; ++s) {
        fixed += codeLength(state_.sensorCode(s));
        perSample += state_.sensorWidth(s);
    }
    size_t maxSamples = 255;
    if (perSample != 0 && (kMaxPacket - fixed) / perSample < maxSamples)
        maxSamples = (kMaxPacket - fixed) / perSample;
    if (maxSamples == 0) return false;

    const LeafMeasurement first = state_.at(0);
    const uint16_t exactFlag = first.flags & LeafMeasurement::TimeExact;
    uint16_t step = roundStep(measurePeriodMs() / 1000);
    if (n >= 2) {
        const LeafMeasurement second = state_.at(1);
        const uint32_t diff = second.time - first.time;
        if ((second.flags & LeafMeasurement::TimeExact) == exactFlag && second.time >= first.time &&
            diff >= 5 && diff < 2555)
            step = roundStep(diff);
    }
    size_t k = 1;
    while (k < n && k < maxSamples) {
        const LeafMeasurement m = state_.at(k);
        if ((m.flags & LeafMeasurement::TimeExact) != exactFlag) break;
        const uint32_t expected = first.time + static_cast<uint32_t>(k) * step;
        const int32_t off = static_cast<int32_t>(m.time - expected);
        if (off > static_cast<int32_t>(kGridToleranceSec) || off < -static_cast<int32_t>(kGridToleranceSec)) break;
        ++k;
    }

    Header h;
    h.net = cfg_.netId;
    h.type = PacketType::Data;
    h.role = Role::Leaf;
    h.device = cfg_.deviceId;
    h.seq = state_.takeSeq();
    state_.save(storage_);  // сброс посреди сеанса не повторит номер пакета (проверка кода, 21.12)
    h.hops = cfg_.initialHops > kMaxHops ? kMaxHops : cfg_.initialHops;
    h.flags = flags::NeedAck;
    if (exactFlag != 0) h.flags |= flags::TimeExact;
    if (battery_ == BatteryState::Low) h.flags |= flags::LowBattery;

    // Без точного времени в пакете - «сколько секунд назад» был первый замер.
    const uint32_t now = nowSec();
    const uint32_t firstTime = exactFlag != 0 ? first.time : (now >= first.time ? now - first.time : 0);
    if (!writer_.begin(h, batteryLevel(), firstTime, step, static_cast<uint8_t>(k))) return false;
    for (uint8_t s = 0; s < sensors; ++s) {
        for (size_t i = 0; i < k; ++i) {
            const LeafMeasurement m = state_.at(i);
            values_[i] = m.value[s];
            present_[i] = (m.present >> s) & 1u;
        }
        if (!writer_.addSensor(state_.sensorCode(s), state_.sensorWidth(s), values_, present_))
            return false;
    }
    seq_ = h.seq;
    packetSamples_ = k;
    attempts_ = 0;
    cadTries_ = 0;
    return true;
}

void Leaf::pauseRandom(uint32_t now, Phase next) {
    const uint32_t lo = cfg_.forwardDelayMinMs;
    const uint32_t hi = cfg_.forwardDelayMaxMs > lo ? cfg_.forwardDelayMaxMs : lo;
    untilMs_ = now + lo + clock_.random(hi - lo + 1);
    afterPause_ = next;
    phase_ = Phase::Pause;
}

void Leaf::transmit(uint32_t now) {
    ++attempts_;
    const int rc = radio_.send(writer_.data(), writer_.size());
    if (rc < 0) {
        ++stats_.txErrors;
        notify(LeafEvent::TxError, static_cast<uint32_t>(-rc));
        retryOrGiveUp(clock_.nowMs());
        return;
    }
    ++stats_.transmissions;
    ackFor_ = seq_;
    resultTx_ = false;
    notify(LeafEvent::PacketSent, seq_);
    // t_отв считается от конца передачи. send настоящего радио ждёт конца
    // передачи, и она может занять больше расчётного (проверка 5а: до 1 с
    // после пробуждения радио), поэтому берётся позднее из двух: «сейчас»
    // после send и «начало плюс длительность пакета» (заглушка в проверках
    // возвращается сразу).
    const uint32_t after = clock_.nowMs();
    const uint32_t planned = now + radio_.airTimeMs(writer_.size());
    untilMs_ = (due(after, planned) ? after : planned) + cfg_.ackWaitMs;
    phase_ = Phase::Listen;
}

void Leaf::retryOrGiveUp(uint32_t now) {
    if (attempts_ < cfg_.sendAttempts) {  // В-02
        ++stats_.retries;
        notify(LeafEvent::Retry, static_cast<uint32_t>(attempts_) + 1);
        cadTries_ = 0;
        pauseRandom(now, Phase::Cad);
        return;
    }
    ++stats_.noAck;
    notify(LeafEvent::NoAck, seq_);
    finish(SessionResult::NoAck);  // замеры остаются, уйдут в следующий раз
}

// Наше ли это подтверждение: наша сеть, адресат - мы, ответ на текущий пакет.
bool Leaf::checkAck(const uint8_t* buf, size_t len) {
    Header h;
    Ack a;
    if (!decodeAck(buf, len, h, a, nullptr, nullptr) || h.net != cfg_.netId ||
        h.device != cfg_.deviceId || a.ackSeq != ackFor_) {
        ++stats_.foreignPackets;
        return false;
    }
    const bool more = (a.flags & ackflags::MoreCommands) != 0;
    // Окно для следующей части: сосед передаёт её сразу за этой, а она
    // может быть длиной в целый пакет.
    const uint32_t moreWindow = cfg_.ackWaitMs + radio_.airTimeMs(kMaxPacket);
    if (waitMore_) {
        // Ещё одна часть ответа на тот же пакет: только команды (Н-06).
        takeCommands(buf, len);
        if (more) {
            untilMs_ = clock_.nowMs() + moreWindow;
        } else {
            waitMore_ = false;
            phase_ = Phase::Build;
        }
        return true;
    }
    if (resultTx_) {
        // Подтверждение результата команды: он дошёл до соседа.
        resultTx_ = false;
        popResult();
        takeCommands(buf, len);  // в нём могут быть и новые команды
        if (more) {
            waitMore_ = true;
            untilMs_ = clock_.nowMs() + moreWindow;
            notify(LeafEvent::MoreCommands, ackFor_);
            phase_ = Phase::Listen;
        } else {
            phase_ = Phase::Build;
        }
        return true;
    }
    ++stats_.acked;
    if (a.unixTime != 0 && (a.flags & ackflags::TimeExact) != 0) applyTime(a.unixTime, len);

    if ((a.flags & ackflags::PathToGateway) == 0 && cfg_.keepWithoutGateway) {
        notify(LeafEvent::NoGateway, seq_);  // В-12: оставить замеры у себя
        endResult_ = SessionResult::KeptNoGateway;  // сеанс кончится после результатов команд
    } else {
        state_.dropOldest(packetSamples_);  // В-01
        state_.addSent(static_cast<uint32_t>(packetSamples_));
        stats_.measurementsSent += static_cast<uint32_t>(packetSamples_);
        notify(LeafEvent::Acked, seq_);
        // В-21: накопленное без шлюза отдаётся порциями по N_порц пакетов.
        if (cfg_.keepWithoutGateway && cfg_.backlogPackets != 0 &&
            ++packetsDone_ >= cfg_.backlogPackets)
            endResult_ = SessionResult::Delivered;
    }
    takeCommands(buf, len);  // Н-02: команды из почтового ящика соседа
    // Доставленные замеры и выполненные команды - сразу в память во сне:
    // сброс до конца сеанса не повторит ни замеры, ни команды.
    state_.save(storage_);
    if (more) {  // Н-06: у соседа есть ещё команды - слушать ещё окно
        waitMore_ = true;
        untilMs_ = clock_.nowMs() + moreWindow;
        notify(LeafEvent::MoreCommands, seq_);
        phase_ = Phase::Listen;
    } else {
        phase_ = Phase::Build;  // результаты команд, затем следующий пакет (В-04)
    }
    return true;
}

// Команды из подтверждения (пакет уже проверен: наш и целый).
void Leaf::takeCommands(const uint8_t* buf, size_t len) {
    Header h;
    Ack a;
    decodeAck(buf, len, h, a,
              [](const Command& c, void* ctx) { static_cast<Leaf*>(ctx)->runCommand(c); }, this);
}

// Одна команда: выполнить (или узнать повтор) и поставить результат в очередь.
void Leaf::runCommand(const Command& c) {
    if (!commandFor(c, cfg_.deviceId)) return;
    for (size_t i = 0; i < resultCount_; ++i) {
        if (results_[i].id == c.id) return;  // уже в этом сеансе (пришла в двух ответах)
    }
    CommandReply reply;
    CommandStatus prev = CommandStatus::Done;
    if (state_.commandDone(c.id, &prev)) {
        // Н-05: уже выполнена, результат, видимо, потерялся - только повторить его.
        reply.status = prev;
        if (c.code == CommandCode::ReportState && prev == CommandStatus::Done) {
            uint8_t b[kStateReportSize];
            reply.set(b, encodeStateReport(stateReport(), b, sizeof b));
        }
        ++stats_.commandRepeats;
        notify(LeafEvent::CommandRepeat, c.id);
        queueResult(c.id, reply);
        return;
    }
    const bool handled = cmdHandler_ != nullptr && cmdHandler_(c, reply, cmdCtx_);
    if (!handled) {
        reply = CommandReply();
        executeDefault(c, reply);
    }
    // «Занято» - не окончательный ответ: повтор от сервера выполнится заново.
    if (reply.status != CommandStatus::Busy) state_.rememberCommand(c.id, reply.status);
    ++stats_.commands;
    notify(LeafEvent::CommandDone, c.id | (static_cast<uint32_t>(reply.status) << 16));
    queueResult(c.id, reply);
}

void Leaf::executeDefault(const Command& c, CommandReply& reply) {
    reply.status = CommandStatus::Done;
    switch (c.code) {
        case CommandCode::SetSamplePeriod: {
            uint32_t sec = 0;
            if (!commandPeriodSec(c, sec) || sec > kMaxMeasurePeriodSec) break;  // Н-18
            state_.setMeasurePeriodMs(sec * 1000);  // Н-10: хранится в памяти во сне
            // Со следующего сна: следующий замер - не позже чем через новый период.
            const uint32_t now = nowSec();
            const uint32_t next = state_.nextMeasureSec();
            if (next != 0 && static_cast<int32_t>(next - (now + sec)) > 0) state_.setNextMeasureSec(now + sec);
            return;
        }
        case CommandCode::SetSendPeriod: {
            uint32_t sec = 0;
            if (!commandPeriodSec(c, sec) || sec < minSendPeriodSec()) break;  // Э-08
            state_.setSendPeriodMs(sec * 1000);  // следующая отправка - по новому периоду
            return;
        }
        case CommandCode::SensorOnOff: {
            uint16_t code = 0;
            bool on = false;
            if (!commandSensor(c, code, on)) break;
            for (uint8_t i = 0; i < state_.sensorCount(); ++i) {
                if (state_.sensorCode(i) == code) {
                    state_.setSensorOn(i, on);
                    return;
                }
            }
            break;  // Н-07: такого датчика нет
        }
        case CommandCode::SampleNow:
            if (c.valueLen != 0) break;
            state_.setSampleNow(true);
            return;
        case CommandCode::ReportState: {
            if (c.valueLen != 0) break;
            uint8_t b[kStateReportSize];
            reply.set(b, encodeStateReport(stateReport(), b, sizeof b));
            return;
        }
        case CommandCode::Reboot:
            if (c.valueLen != 0) break;
            rebootRequested_ = true;
            return;
        default:
            reply.status = CommandStatus::UnknownCode;  // Н-08, и свои коды без программы
            return;
    }
    reply.status = CommandStatus::BadValue;  // Н-07
}

StateReport Leaf::stateReport() {
    StateReport s;
    s.role = Role::Leaf;
    s.batteryMv = batteryMv_;
    const uint32_t now = nowSec();
    s.uptimeSec = now >= state_.startSec() ? now - state_.startSec() : 0;
    s.resets = state_.resets();
    s.sent = state_.sentTotal();
    s.lost = state_.lostCount();
    s.buffered = static_cast<uint16_t>(state_.count());
    s.measurePeriodSec = measurePeriodMs() / 1000;
    s.sendPeriodSec = sendPeriodMs() / 1000;
    return s;
}

void Leaf::queueResult(uint16_t id, const CommandReply& reply) {
    if (resultCount_ >= kMaxResults) return;  // не влезло - сервер повторит команду
    PendingResult& r = results_[resultCount_++];
    r.id = id;
    r.status = reply.status;
    r.len = static_cast<uint8_t>(reply.len);
    for (size_t i = 0; i < reply.len; ++i) r.data[i] = reply.data[i];
}

void Leaf::clearResults() {
    resultCount_ = 0;
    resultAttempts_ = 0;
    resultCadTries_ = 0;
    resultBuilt_ = false;
    resultTx_ = false;
}

void Leaf::popResult() {
    for (size_t i = 1; i < resultCount_; ++i) results_[i - 1] = results_[i];
    if (resultCount_ > 0) --resultCount_;
    resultAttempts_ = 0;
    resultCadTries_ = 0;
    resultBuilt_ = false;
}

void Leaf::resultRetryOrDrop(uint32_t now) {
    resultTx_ = false;
    if (resultAttempts_ < cfg_.sendAttempts) {
        notify(LeafEvent::Retry, static_cast<uint32_t>(resultAttempts_) + 1);
        resultCadTries_ = 0;
        pauseRandom(now, Phase::ResultCad);
        return;
    }
    // Никто не подтвердил: забыть все результаты этого сеанса - сервер
    // повторит команды, лист повторит результаты (Н-05).
    clearResults();
    phase_ = Phase::Build;
}

// Проверка канала перед передачей (В-05). Сначала забрать из радио чужие
// пакеты, услышанные за паузу: пока пакет не забран, канал «занят».
bool Leaf::channelBusy() {
    if (!cfg_.leafCad) return false;
    uint8_t buf[kMaxPacket];
    for (int k = 0; k < 8; ++k) {
        size_t len = sizeof(buf);
        int16_t rssi = 0;
        float snr = 0;
        if (!radio_.receive(buf, len, rssi, snr)) break;
        ++stats_.foreignPackets;
    }
    return radio_.channelBusy() == radio_status::Busy;
}

// Отправить самый первый результат: по всей сети, с отметкой «нужно
// подтверждение»; дальше - ждать подтверждение, как после замеров.
void Leaf::sendResult(uint32_t now) {
    if (channelBusy()) {
        ++stats_.channelBusy;
        notify(LeafEvent::ChannelBusy, static_cast<uint32_t>(resultCadTries_) + 1);
        if (++resultCadTries_ >= cfg_.cadAttempts) {
            // Не вышло - сервер повторит команду, лист повторит результат.
            clearResults();
            phase_ = Phase::Build;
            return;
        }
        pauseRandom(now, Phase::ResultCad);
        return;
    }
    if (!resultBuilt_ && !buildResult()) {
        popResult();  // не собрался (не бывает) - пропустить
        phase_ = Phase::Build;
        return;
    }
    ++resultAttempts_;
    const int rc = radio_.send(resultBuf_, resultLen_);
    if (rc < 0) {
        ++stats_.txErrors;
        notify(LeafEvent::TxError, static_cast<uint32_t>(-rc));
        resultRetryOrDrop(clock_.nowMs());
        return;
    }
    ++stats_.results;
    notify(LeafEvent::ResultSent, results_[0].id);
    resultTx_ = true;
    // Окно ответа - от конца передачи, как у замеров (transmit).
    const uint32_t after = clock_.nowMs();
    const uint32_t planned = now + radio_.airTimeMs(resultLen_);
    untilMs_ = (due(after, planned) ? after : planned) + cfg_.ackWaitMs;
    phase_ = Phase::Listen;
}

bool Leaf::buildResult() {
    const PendingResult& p = results_[0];
    Header h;
    h.net = cfg_.netId;
    h.type = PacketType::CommandResult;
    h.role = Role::Leaf;
    h.device = cfg_.deviceId;
    h.seq = state_.takeSeq();
    state_.save(storage_);
    h.hops = cfg_.initialHops > kMaxHops ? kMaxHops : cfg_.initialHops;
    h.flags = flags::NeedAck;
    if (battery_ == BatteryState::Low) h.flags |= flags::LowBattery;
    CommandResult r;
    r.commandId = p.id;
    r.status = p.status;
    r.data = p.len > 0 ? p.data : nullptr;
    r.dataLen = p.len;
    resultLen_ = encodeCommandResult(h, r, resultBuf_, sizeof resultBuf_);
    if (resultLen_ == 0) return false;
    ackFor_ = h.seq;
    resultBuilt_ = true;
    return true;
}

// Подвести часы по подтверждению (время из сети).
// - Время раньше Y_мин не принимается (Т-05).
// - Микросхему часов подводим, только если разошлись больше Δt_доп (Т-04).
// - Замеры по своим (неточным) часам переводятся на точное время.
// - Подвели больше чем на t_зад (Т-06): точные замеры после прошлой
//   подводки пересчитываются по прямой - часы уходили равномерно, ошибка
//   росла от 0 в момент подводки до delta сейчас; расписание сдвигается.
void Leaf::applyTime(uint32_t unixSec, size_t ackLen) {
    if (!validUnixTime(unixSec, cfg_.minValidYear)) return;
    // Отправитель записал целые секунды, пока шёл пакет - прошло ещё
    // время передачи; в среднем доля секунды - половина.
    unixSec += (radio_.airTimeMs(ackLen) + 500) / 1000;
    const uint32_t own = nowSec();
    const int64_t delta = static_cast<int64_t>(unixSec) - static_cast<int64_t>(own);
    const int64_t absDelta = delta < 0 ? -delta : delta;
    if (exact_ && source_ == TimeQuality::Rtc && absDelta <= static_cast<int64_t>(cfg_.timeToleranceSec))
        return;  // Т-04: микросхема точнее сети, расхождение допустимое

    const bool jump = absDelta > static_cast<int64_t>(cfg_.roleSwitchDelayMs / 1000);
    const uint32_t lastSync = state_.lastSyncSec();
    for (size_t i = 0; i < state_.count(); ++i) {
        const LeafMeasurement m = state_.at(i);
        int64_t t = m.time;
        if ((m.flags & LeafMeasurement::TimeExact) == 0) {
            t += delta;  // свои часы -> точное время
        } else if (jump && lastSync != 0 && m.time > lastSync && own > lastSync) {
            t += delta * static_cast<int64_t>(m.time - lastSync) / static_cast<int64_t>(own - lastSync);
        } else {
            continue;
        }
        state_.setTime(i, t > 0 ? static_cast<uint32_t>(t) : 0, true);
    }
    if (!exact_ || jump) {  // расписание - на новые часы
        const int64_t start = static_cast<int64_t>(state_.startSec()) + delta;
        state_.setStartSec(start > 0 ? static_cast<uint32_t>(start) : 0);
        if (state_.lastSendSec() != 0) {
            const int64_t t = static_cast<int64_t>(state_.lastSendSec()) + delta;
            state_.setLastSendSec(t > 0 ? static_cast<uint32_t>(t) : 1);
        }
        if (state_.nextMeasureSec() != 0) {
            const int64_t t = static_cast<int64_t>(state_.nextMeasureSec()) + delta;
            state_.setNextMeasureSec(t > 0 ? static_cast<uint32_t>(t) : 1);
        }
    }
    if (exact_ && jump) notify(LeafEvent::TimeJump, static_cast<uint32_t>(absDelta));
    timeSec_ = unixSec;
    baseMs_ = clock_.nowMs();
    exact_ = true;
    timeChanged_ = true;
    state_.setLastSyncSec(unixSec);
    notify(LeafEvent::TimeSet, unixSec);
}

SessionResult Leaf::finish(SessionResult r) {
    result_ = r;
    state_.setLastSendFailed(r != SessionResult::Delivered);
    phase_ = Phase::Done;
    state_.save(storage_);
    return r;
}

SessionResult Leaf::loop() {
    const uint32_t now = clock_.nowMs();
    switch (phase_) {
        case Phase::Idle:
        case Phase::Done:
            return result_;

        case Phase::Build:
            // Сначала результаты команд (лист отправляет их сразу), потом -
            // конец сеанса, если он уже решён, или следующий пакет замеров.
            if (resultCount_ > 0) {
                phase_ = Phase::ResultCad;
                return SessionResult::Running;
            }
            if (endResult_ != SessionResult::Running) return finish(endResult_);
            if (state_.count() == 0) return finish(SessionResult::Delivered);
            if (!buildPacket()) return finish(SessionResult::NothingToSend);
            phase_ = Phase::Cad;
            return SessionResult::Running;

        case Phase::Pause:
            if (!due(now, untilMs_)) return SessionResult::Running;
            phase_ = afterPause_;
            return SessionResult::Running;

        case Phase::Cad:
            if (channelBusy()) {  // В-05
                ++stats_.channelBusy;
                notify(LeafEvent::ChannelBusy, static_cast<uint32_t>(cadTries_) + 1);
                if (++cadTries_ >= cfg_.cadAttempts) return finish(SessionResult::ChannelBusy);
                pauseRandom(now, Phase::Cad);
                return SessionResult::Running;
            }
            transmit(now);
            return phase_ == Phase::Done ? result_ : SessionResult::Running;

        case Phase::Listen: {
            uint8_t buf[kMaxPacket];
            for (;;) {
                size_t len = sizeof(buf);
                int16_t rssi = 0;
                float snr = 0;
                if (!radio_.receive(buf, len, rssi, snr)) break;
                if (checkAck(buf, len)) return phase_ == Phase::Done ? result_ : SessionResult::Running;
            }
            if (due(now, untilMs_)) {
                if (waitMore_) {  // остальные команды придут в следующий раз
                    waitMore_ = false;
                    phase_ = Phase::Build;
                } else if (resultTx_) {
                    resultRetryOrDrop(now);
                } else {
                    retryOrGiveUp(now);
                }
            }
            return phase_ == Phase::Done ? result_ : SessionResult::Running;
        }

        case Phase::ResultCad:
            sendResult(now);
            return SessionResult::Running;
    }
    return result_;
}

void Leaf::end() {
    state_.save(storage_);
    if (radioOn_) radio_.sleep();
}

}  // namespace loramesh
