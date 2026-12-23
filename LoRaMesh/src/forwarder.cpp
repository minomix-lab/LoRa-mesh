#include "forwarder.h"

#include <string.h>

#include "payloads.h"

namespace loramesh {

namespace {

constexpr int16_t kWeakRssi = -120;   // слабее - как -120
constexpr int16_t kStrongRssi = -30;  // сильнее - как -30

// Ключ маяка в таблице повторов: у маяка нет номера устройства и пакета,
// поэтому его узнают по времени внутри (две половины по 16 бит).
void beaconKey(const Beacon& b, uint16_t& device, uint16_t& seq) {
    device = static_cast<uint16_t>(b.unixTime >> 16);
    seq = static_cast<uint16_t>(b.unixTime & 0xFFFF);
}

}  // namespace

Forwarder::Forwarder(const Config& cfg, IClock& clock, IRadio& radio)
    : cfg_(cfg),
      clock_(clock),
      radio_(radio),
      dedup_(cfg.dedupMemoryMs),
      airtime_(cfg.airtimePercent) {}

// Проверяет, что пакет целый, и даёт его заголовок. Пакеты, которые
// узел разобрать может, разбираются полностью; у пакета замеров ширину
// значений знает только сервер, поэтому проверяется длина постоянной части.
bool Forwarder::parse(const uint8_t* buf, size_t len, Header& h) const {
    if (buf == nullptr || len < 2 || len > kMaxPacket) return false;
    if ((buf[1] & 0x0F) == static_cast<uint8_t>(PacketType::Beacon)) {
        Beacon b;
        if (len != kBeaconSize || !decodeBeacon(buf, len, b)) return false;
        h = Header();
        h.net = b.net;
        h.type = PacketType::Beacon;
        h.role = Role::Gateway;
        h.hops = b.hops;
        return true;
    }
    if (!decodeHeader(buf, len, h)) return false;
    Header tmp;
    switch (h.type) {
        case PacketType::TimeRequest:
            return decodeTimeRequest(buf, len, tmp);
        case PacketType::Data:
            return len >= kHeaderSize + kDataFixedSize;
        case PacketType::Ack: {
            Ack a;
            return decodeAck(buf, len, tmp, a, nullptr, nullptr);
        }
        case PacketType::Command: {
            Command c;
            return decodeCommand(buf, len, tmp, c);
        }
        case PacketType::CommandResult: {
            CommandResult r;
            return decodeCommandResult(buf, len, tmp, r);
        }
        case PacketType::UserData: {
            UserData u;
            return decodeUserData(buf, len, tmp, u);
        }
        default:
            return false;
    }
}

RxResult Forwarder::onReceive(const uint8_t* buf, size_t len, int16_t rssi, Header* header) {
    ++stats_.received;
    if (buf == nullptr || len == 0) {
        ++stats_.malformed;
        return RxResult::Malformed;
    }
    if (buf[0] != cfg_.netId) {  // номер сети - первый байт у всех пакетов
        ++stats_.foreign;
        return RxResult::Foreign;
    }
    Header h;
    if (!parse(buf, len, h)) {
        ++stats_.malformed;
        return RxResult::Malformed;
    }
    if (header != nullptr) *header = h;

    uint16_t device = h.device, seq = h.seq;
    if (h.type == PacketType::Beacon) {
        Beacon b;
        decodeBeacon(buf, len, b);
        beaconKey(b, device, seq);
    }
    const uint32_t now = clock_.nowMs();
    // Очередь полна - новый пакет не запоминать как услышанный: иначе повтор
    // листа счёлся бы копией и не ушёл дальше, а лист получил бы
    // подтверждение и стёр замеры (проверка кода, 21.12).
    if (h.hops > 1 && freeSlot() < 0 && !dedup_.seen(device, seq, h.type, now)) {
        ++stats_.queueFull;
        notify(ForwardEvent::QueueFull, h);
        return RxResult::QueueFull;
    }
    const DedupTable::Result r = dedup_.mark(device, seq, h.type, now);

    // Услышали результат команды - она дошла, повторять её соседу незачем.
    CommandResult done;
    Header tmp;
    if (h.type == PacketType::CommandResult && decodeCommandResult(buf, len, tmp, done)) {
        for (Entry& e : queue_) {
            Command c;
            if (e.used && e.sent && e.type == static_cast<uint8_t>(PacketType::Command) &&
                decodeCommand(e.data, e.len, tmp, c) && c.id == done.commandId && c.target == h.device)
                e.used = false;
        }
    }

    if (!r.isNew) {
        ++stats_.duplicates;
        // Копия с меньшим счётчиком прыжков - сосед передал наш пакет дальше.
        for (Entry& e : queue_) {
            if (e.used && e.sent && e.device == device && e.seq == seq &&
                e.type == static_cast<uint8_t>(h.type) && h.hops < (e.data[6] & 0x0F))  // счётчик прыжков в заголовке
                e.used = false;
        }
        // Правило 5: копий от соседей (без первой, которую слышали мы) набралось K_отм.
        if (cfg_.suppressCopies != 0 && r.copies - 1 >= cfg_.suppressCopies) {
            for (Entry& e : queue_) {
                if (e.used && !e.own && e.device == device && e.seq == seq &&
                    e.type == static_cast<uint8_t>(h.type)) {
                    e.used = false;
                    ++stats_.cancelled;
                    notify(ForwardEvent::Cancelled, h);
                }
            }
        }
        return RxResult::Duplicate;
    }
    if (h.hops <= 1) {
        ++stats_.lastHop;
        return RxResult::LastHop;
    }
    Entry& e = queue_[freeSlot()];  // место есть: проверено выше
    memcpy(e.data, buf, len);
    e.len = static_cast<uint8_t>(len);
    setHops(e.data, len, static_cast<uint8_t>(h.hops - 1));
    e.used = true;
    e.own = false;
    e.cadTries = 0;
    e.sent = false;
    e.retriesLeft = retriesFor(h);
    e.device = device;
    e.seq = seq;
    e.type = static_cast<uint8_t>(h.type);
    e.addedMs = now;
    e.dueMs = now + pauseFor(rssi);
    return RxResult::Queued;
}

bool Forwarder::sendOwn(const uint8_t* buf, size_t len, uint32_t delayMs) {
    Header h;
    if (!parse(buf, len, h)) return false;
    uint16_t device = h.device, seq = h.seq;
    if (h.type == PacketType::Beacon) {
        Beacon b;
        decodeBeacon(buf, len, b);
        beaconKey(b, device, seq);
    }
    const int slot = freeSlot();
    if (slot < 0) {
        ++stats_.queueFull;
        notify(ForwardEvent::QueueFull, h);
        return false;
    }
    const uint32_t now = clock_.nowMs();
    dedup_.mark(device, seq, h.type, now);
    Entry& e = queue_[slot];
    memcpy(e.data, buf, len);
    e.len = static_cast<uint8_t>(len);
    e.used = true;
    e.own = true;
    e.cadTries = 0;
    e.sent = false;
    e.retriesLeft = retriesFor(h);
    e.device = device;
    e.seq = seq;
    e.type = static_cast<uint8_t>(h.type);
    e.addedMs = now;
    e.dueMs = now + delayMs;
    return true;
}

bool Forwarder::cancelOwn(uint16_t device, uint16_t seq, PacketType type) {
    bool found = false;
    for (Entry& e : queue_) {
        if (e.used && e.own && e.device == device && e.seq == seq &&
            e.type == static_cast<uint8_t>(type)) {
            e.used = false;
            found = true;
        }
    }
    return found;
}

bool Forwarder::loop() {
    const uint32_t now = clock_.nowMs();
    if (txActive_ && !due(now, txEndMs_)) return false;  // ещё передаём
    txActive_ = false;

    // Пакет старше t_пам не передаём: соседи его уже забыли и приняли бы за новый.
    for (Entry& e : queue_) {
        if (e.used && now - e.addedMs >= cfg_.dedupMemoryMs) {
            e.used = false;
            ++stats_.expired;
            notify(ForwardEvent::Expired, e);
        }
    }

    const int i = pick(now);
    if (i < 0) return false;
    Entry& e = queue_[i];

    const uint32_t air = radio_.airTimeMs(e.len);
    const uint32_t wait = airtime_.waitMs(now, air);
    if (wait != 0 && e.sent) {  // на повторы доли эфира нет
        e.used = false;
        return false;
    }
    if (wait != 0) {  // доля эфира исчерпана (В-06)
        e.dueMs = now + (wait == Airtime::kNever ? cfg_.dedupMemoryMs : wait);
        ++stats_.airtimeDeferred;
        notify(ForwardEvent::AirtimeDeferred, e);
        return false;
    }

    if (radio_.channelBusy() == radio_status::Busy) {  // В-05
        ++stats_.channelBusy;
        if (++e.cadTries >= cfg_.cadAttempts) {
            // Сдаёмся до следующего раза: долгая пауза, потом снова N_CAD попыток.
            e.cadTries = 0;
            e.dueMs = now + cfg_.forwardDelayMaxMs * cfg_.cadAttempts;
            ++stats_.cadGaveUp;
            notify(ForwardEvent::CadGaveUp, e);
        } else {
            e.dueMs = now + randomBetween(cfg_.forwardDelayMinMs, cfg_.forwardDelayMaxMs);
            notify(ForwardEvent::ChannelBusy, e);
        }
        return false;
    }

    const int rc = radio_.send(e.data, e.len);
    const bool repeat = e.sent;
    e.used = false;
    if (rc < 0) {
        ++stats_.txErrors;
        notify(ForwardEvent::TxError, e);
        return false;
    }
    airtime_.record(now, air);
    txEndMs_ = now + air;
    txActive_ = true;
    if (e.retriesLeft > 0) {
        // Ждём, пока сосед выдержит паузу и передаст дальше; не услышали - повтор.
        --e.retriesLeft;
        e.used = true;
        e.sent = true;
        e.cadTries = 0;
        e.dueMs = clock_.nowMs() + 2 * air + cfg_.forwardDelayMaxMs +
                  randomBetween(cfg_.forwardDelayMinMs, cfg_.forwardDelayMaxMs);
    }
    if (repeat) {
        ++stats_.hopRetries;
        notify(ForwardEvent::Repeated, e);
    } else if (e.own) {
        ++stats_.ownSent;
        notify(ForwardEvent::OwnSent, e);
    } else {
        ++stats_.forwarded;
        notify(ForwardEvent::Forwarded, e);
    }
    return true;
}

uint8_t Forwarder::retriesFor(const Header& h) const {
    const bool important = h.type == PacketType::Command || h.type == PacketType::CommandResult;
    return important ? cfg_.hopRetries : 0;
}

void Forwarder::sendOnce(const Header& h) {
    for (Entry& e : queue_) {
        if (e.used && e.device == h.device && e.seq == h.seq && e.type == static_cast<uint8_t>(h.type))
            e.retriesLeft = 0;
    }
}

size_t Forwarder::queued() const {
    size_t n = 0;
    for (const Entry& e : queue_) n += e.used ? 1 : 0;
    return n;
}

bool Forwarder::hasOwn(PacketType type) const {
    for (const Entry& e : queue_) {
        if (e.used && e.own && e.type == static_cast<uint8_t>(type)) return true;
    }
    return false;
}

int Forwarder::freeSlot() const {
    for (size_t i = 0; i < kQueueSize; ++i) {
        if (!queue_[i].used) return static_cast<int>(i);
    }
    return -1;
}

// Из пакетов, которым пора, выбрать: сначала свои подтверждения (лист
// слушает ответ всего t_отв, а части ответа с командами идут одна за
// другой), потом чужие (их передать важнее, чем свои повторы - В-06),
// потом остальные свои; среди равных - кому пора раньше.
int Forwarder::pick(uint32_t nowMs) const {
    auto rank = [](const Entry& e) {
        if (e.own && e.type == static_cast<uint8_t>(PacketType::Ack)) return 0;
        return e.own ? 2 : 1;
    };
    int best = -1;
    for (size_t i = 0; i < kQueueSize; ++i) {
        const Entry& e = queue_[i];
        if (!e.used || !due(nowMs, e.dueMs)) continue;
        if (best < 0) {
            best = static_cast<int>(i);
            continue;
        }
        const Entry& b = queue_[best];
        if (rank(e) != rank(b)) {
            if (rank(e) < rank(b)) best = static_cast<int>(i);
        } else if (static_cast<int32_t>(e.dueMs - b.dueMs) < 0) {
            best = static_cast<int>(i);
        }
    }
    return best;
}

// Правило 4: пауза от t_пауз.мин; окно случайной добавки - от четверти
// (сигнал -120 дБм и слабее) до всего промежутка (-30 дБм и сильнее).
uint32_t Forwarder::pauseFor(int16_t rssi) {
    const uint32_t lo = cfg_.forwardDelayMinMs;
    const uint32_t hi = cfg_.forwardDelayMaxMs > lo ? cfg_.forwardDelayMaxMs : lo;
    const uint32_t range = hi - lo;
    int32_t s = rssi;
    if (s < kWeakRssi) s = kWeakRssi;
    if (s > kStrongRssi) s = kStrongRssi;
    const uint32_t strength = static_cast<uint32_t>(s - kWeakRssi);  // 0..90
    const uint32_t span = static_cast<uint32_t>(kStrongRssi - kWeakRssi);
    const uint32_t window = range / 4 + (range - range / 4) * strength / span;
    return lo + clock_.random(window + 1);
}

uint32_t Forwarder::randomBetween(uint32_t lo, uint32_t hi) {
    if (hi <= lo) return lo;
    return lo + clock_.random(hi - lo + 1);
}

void Forwarder::notify(ForwardEvent e, const Header& h) {
    if (listener_ != nullptr) listener_(e, h, listenerCtx_);
}

void Forwarder::notify(ForwardEvent e, const Entry& entry) {
    if (listener_ == nullptr) return;
    Header h;
    if (parse(entry.data, entry.len, h)) listener_(e, h, listenerCtx_);
}

}  // namespace loramesh
