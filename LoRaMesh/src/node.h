// Круг работы сетевого узла (заметка «Алгоритмы работы узлов»):
// принять всё, что пришло по радио, отдать затоплению (forwarder.h),
// ответить соседу-листу, передать из очереди то, чему пора.
//
// Команды (D2; commands.h, mailbox.h):
// - команда этому узлу (или всем) - выполнить сразу и разослать результат
//   (Н-01); повтор уже выполненной - не выполнять, повторить результат
//   (Н-05); сам узел умеет 5 «прислать состояние» и 6 «перезагрузиться»,
//   остальное - программа через onCommand или «не поддерживается»;
// - команда соседу-листу (или всем) - в его почтовый ящик (Н-02, Н-11);
//   лист получит её в следующем подтверждении; не влезло в одно - ещё
//   подтверждения следом с отметкой «есть ещё» (Н-06);
// - услышан результат команды от листа - убрать её из ящика;
// - свои данные разработчика этому узлу - событие onUserData (Н-15).
// Шлюз отдаёт узлу и команды, пришедшие с сервера (takeServerPacket):
// свой пакет узел из эфира не слышит.
//
// Ответ листу (заметка «О двунаправленной связи с автономными узлами»):
// - пакет замеров от листа с отметкой «нужно подтверждение», услышанный
//   прямо от листа (счётчик прыжков ещё H_нач, то есть его никто не
//   передавал дальше), - ответить подтверждением после паузы: кто слышит
//   лист лучше, отвечает раньше;
// - в подтверждении - время узла и «путь к шлюзу есть», если узел сам
//   шлюз или за последние T_мая слышал маяк;
// - услышал подтверждение другого соседа тому же пакету листа - свой
//   ответ отменить (Э-03);
// - повтор того же пакета от листа (подтверждение до него не дошло) -
//   ответить снова, а дальше пакет не передавать: это уже делает
//   затопление, повтор оно не передаёт (В-08).
// Подтверждение идёт только напрямую (счётчик прыжков 0). В его заголовке
// номер устройства - номер листа-адресата, номер пакета - свой счётчик
// узла; номер пакета листа, на который это ответ, лежит внутри (ackSeq).
//
// Время (timekeeper.h, Т-08): узел, включившийся без точного времени,
// один раз (после случайной паузы) рассылает соседям запрос времени.
// Отвечает сосед с точным временем, услышавший запрос напрямую, -
// подтверждением на этот запрос, как листу (с временем и «путём к
// шлюзу»), с паузой по силе сигнала; услышал ответ другого соседа -
// свой отменяет (как Э-03). Маяк подводит часы по правилам timekeeper.h.
//
// Файл без Arduino.h: проверяется на компьютере.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "commands.h"
#include "config.h"
#include "forwarder.h"
#include "mailbox.h"
#include "packet.h"
#include "payloads.h"
#include "platform.h"
#include "timekeeper.h"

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

// События узла про команды и ящики - для печати в скетче.
enum class NodeEvent : uint8_t {
    CommandDone,      // своя команда выполнена (detail - номер + статус × 65536)
    CommandRepeat,    // своя команда уже выполнялась - повтор результата (Н-05, detail - номер)
    MailStored,       // команда положена в ящик (detail - номер листа + номер команды × 65536)
    MailNotNeighbor,  // команда листу, который не сосед, - не положена (Н-12, detail - адресат + номер × 65536)
    MailToLeaf,       // команды из ящика отданы листу в подтверждении (detail - лист + сколько × 65536)
    MailDone,         // услышан результат - команда убрана из ящика (detail - лист + номер × 65536)
    NewLeaf,          // новый сосед-лист (Р-06, detail - номер листа)
    UserData,         // свои данные разработчика этому узлу (detail - канал)
    Reboot,           // команда 6: перезагрузка, как только уйдёт результат
};

// Свои данные разработчика (Н-15): библиотека их не разбирает.
using UserDataHandler = void (*)(const UserData& u, const Header& from, void* ctx);

class Node {
public:
    struct Stats {
        uint32_t radioPackets = 0;  // всего принято радио
        uint32_t filtered = 0;      // отброшено фильтром проверки
        int16_t lastRssi = 0;       // сила последнего сигнала (Э-05)
        float lastSnr = 0;
        uint32_t leafAcks = 0;       // подтверждений листам поставлено в очередь
        uint32_t leafAcksCancelled = 0;  // из них отменено: ответил другой сосед (Э-03)
        uint32_t beacons = 0;        // услышано маяков
        uint32_t timeRequests = 0;   // своих запросов времени отправлено (Т-08)
        uint32_t timeReplies = 0;    // ответов на чужие запросы времени
        uint32_t timeAccepted = 0;   // раз часы подведены по сети
        uint32_t commands = 0;       // своих команд выполнено
        uint32_t commandRepeats = 0; // повторов своих команд (Н-05)
        uint32_t results = 0;        // результатов отправлено
        uint32_t mailToLeaf = 0;     // команд отдано листам в подтверждениях
        uint32_t userData = 0;       // своих данных принято
    };

    using EventListener = void (*)(NodeEvent ev, uint32_t detail, void* ctx);
    // Свой пакет для сервера (результат команды): у шлюза он должен ещё
    // попасть в очередь на сервер. Вернуть false - не взят.
    using OwnSink = bool (*)(const uint8_t* data, size_t len, void* ctx);
    // Можно ли уже перезагружаться (шлюз: очередь на сервер пуста).
    using RebootGuard = bool (*)(void* ctx);

    // После команды 6 узел ждёт столько, чтобы результат ушёл в эфир...
    static constexpr uint32_t kRebootDelayMs = 2000;
    // ...но не дольше этого, даже если очередь не пустеет.
    static constexpr uint32_t kRebootMaxWaitMs = 30000;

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

    // --- Команды ---
    // «Пришла команда» этому узлу (commands.h): программа может выполнить
    // её сама (например, сменить период своих замеров или свой код от 64).
    void onCommand(CommandHandler fn, void* ctx = nullptr) { cmdHandler_ = fn; cmdCtx_ = ctx; }
    // Свои данные разработчика этому узлу или всем (Н-15).
    void onUserData(UserDataHandler fn, void* ctx = nullptr) { userHandler_ = fn; userCtx_ = ctx; }
    // События про команды и ящики (для печати).
    void onEvent(EventListener fn, void* ctx = nullptr) { evHandler_ = fn; evCtx_ = ctx; }
    // Шлюз: свои пакеты для сервера отдавать сюда, а не прямо в эфир.
    void setOwnSink(OwnSink fn, void* ctx = nullptr) { ownSink_ = fn; ownSinkCtx_ = ctx; }
    void setRebootGuard(RebootGuard fn, void* ctx = nullptr) { rebootGuard_ = fn; rebootGuardCtx_ = ctx; }
    // Пакет с сервера (шлюз передал его в эфир сам и из эфира не услышит):
    // команда или свои данные - обработать, как принятые по радио.
    // false - это не команда и не свои данные или пакет испорчен.
    bool takeServerPacket(const uint8_t* data, size_t len);
    // Пришла команда 6 (перезагрузиться).
    bool rebootRequested() const { return rebootRequested_; }
    // Пора перезагружаться: результат ушёл (или ждали kRebootMaxWaitMs).
    bool rebootDue();
    // Отчёт о состоянии узла (тот же, что уходит на команду 5).
    StateReport stateReport();
    Mailbox& mailbox() { return mailbox_; }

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

    // --- Время и путь к шлюзу (для ответа листу) ---
    // Точное время (UNIX, секунды) от шлюза: из интернета (NTP, сервер).
    // Маяк и ответ на запрос времени узел обрабатывает сам (timekeeper.h).
    void setUnixTime(uint32_t unixSec, TimeQuality q = TimeQuality::Internet);
    // Сейчас по точным часам; 0 - время неизвестно или устарело.
    uint32_t unixTime();
    bool hasTime() { return time_.exact(); }
    Timekeeper& time() { return time_; }
    // Есть ли путь к шлюзу: узел сам шлюз (и сервер у него на связи) или за
    // последние T_мая слышал маяк.
    bool hasGatewayPath();
    // Шлюз сообщает узлу, есть ли связь с сервером: без неё листы получают
    // ответ «пути нет» (Р-08).
    void setServerReachable(bool ok) { serverReachable_ = ok; }

    const Stats& stats() const { return stats_; }
    const Forwarder::Stats& forwardStats() const { return fwd_.stats(); }
    Forwarder& forwarder() { return fwd_; }
    const Config& config() const { return cfg_; }

    // Сколько ответов листам помнится, чтобы отменить их по Э-03.
    static constexpr size_t kPendingAcks = 4;
    // Сколько подтверждений подряд узел отправляет листу, если команды из
    // ящика не влезли в одно (Н-06). Остальные - в следующий раз.
    static constexpr uint8_t kMaxAckParts = 3;
    // Запас на то, что лист начинает слушать не сразу после передачи, мс.
    static constexpr uint32_t kAckMarginMs = 50;

private:
    // Свой ответ листу, который ещё можно отменить.
    struct PendingAck {
        bool used;
        uint16_t leaf;     // номер листа
        uint16_t leafSeq;  // номер его пакета
        uint16_t ackSeq;   // номер нашего (первого) подтверждения (в заголовке)
        uint8_t parts;     // сколько подтверждений подряд (номера ackSeq, ackSeq + 1...)
        bool withMail;     // в них команды из ящика
        uint32_t untilMs;  // после этого забыть: подтверждение уже передано
    };

    void handlePacket(const ReceivedPacket& p);
    void answerLeaf(const ReceivedPacket& p);
    void hearAck(const ReceivedPacket& p);
    void answerTimeRequest(const ReceivedPacket& p);
    void sendTimeRequest();
    bool queueAck(uint16_t to, uint16_t toSeq, int16_t rssi, bool withMail);
    void notify(NodeEvent ev, uint32_t detail) {
        if (evHandler_ != nullptr) evHandler_(ev, detail, evCtx_);
    }
    void handleCommand(const uint8_t* data, size_t len);
    void handleResult(const uint8_t* data, size_t len);
    void handleUserData(const uint8_t* data, size_t len);
    void executeOwn(const Command& c);
    void sendResult(uint16_t id, const CommandReply& reply);
    uint32_t replyPauseMs(int16_t rssi);

    Config cfg_;
    IClock& clock_;
    IRadio& radio_;
    Forwarder fwd_;
    Stats stats_;
    uint16_t seq_ = 0;
    Role role_ = Role::Node;
    uint32_t lastExpireMs_ = 0;
    Timekeeper time_;
    bool timeRequestPending_ = false;  // Т-08: запрос времени ещё не отправлен
    uint32_t timeRequestAtMs_ = 0;
    uint16_t timeRequestSeq_ = 0;      // номер нашего запроса (ответ - на него)
    bool heardBeacon_ = false;
    bool serverReachable_ = true;      // только для роли «шлюз»
    uint32_t lastBeaconMs_ = 0;
    PendingAck pending_[kPendingAcks] = {};
    PacketHandler handler_ = nullptr;
    void* handlerCtx_ = nullptr;
    RxFilter filter_ = nullptr;
    void* filterCtx_ = nullptr;

    Mailbox mailbox_;
    CommandMemory done_;
    CommandHandler cmdHandler_ = nullptr;
    void* cmdCtx_ = nullptr;
    UserDataHandler userHandler_ = nullptr;
    void* userCtx_ = nullptr;
    EventListener evHandler_ = nullptr;
    void* evCtx_ = nullptr;
    OwnSink ownSink_ = nullptr;
    void* ownSinkCtx_ = nullptr;
    RebootGuard rebootGuard_ = nullptr;
    void* rebootGuardCtx_ = nullptr;
    bool rebootRequested_ = false;
    uint32_t rebootAtMs_ = 0;
    uint64_t uptimeMs_ = 0;      // сколько работает (millis переходит через 0)
    uint32_t lastUptimeMs_ = 0;
};

}  // namespace loramesh
