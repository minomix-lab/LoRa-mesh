// Шлюз (заметка «Алгоритмы работы узлов», раздел «Шлюз»): делает всё,
// что сетевой узел, и ещё
// 1) каждый новый пакет для сервера ставит в очередь uplink (не разбирая);
// 2) отправляет очередь на сервер, при неудаче - паузы 1, 2, 4... с;
// 3) раз в T_опр забирает у сервера команды и передаёт их в эфир, а
//    узлу шлюза - для выполнения или в почтовый ящик соседа-листа (D2);
//    в первом опросе после включения - отметка «перезапустился»: ящик
//    пуст, сервер выдаёт команды без результата снова (D4);
// 4) как только узнал точное время, и дальше раз в T_мая - маяк (Т-01);
// 5) как только сервер замолчал, маяк не шлёт; молчит дольше t_зад - плата
//    становится сетевым узлом (Р-01), а когда сервер снова на связи дольше
//    t_зад - опять шлюзом (Р-02).
//
// Как именно идёт связь с сервером (Wi-Fi или USB-кабель), шлюзу не важно:
// он говорит через интерфейс IServerLink. Так ядро шлюза проверяется на
// компьютере с поддельным сервером.
//
// Файл без Arduino.h: проверяется на компьютере.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "config.h"
#include "node.h"
#include "packet.h"
#include "platform.h"
#include "uplink.h"

namespace loramesh {

// Связь шлюза с сервером. Все вызовы ждут ответа (не дольше нескольких
// секунд). Код ответа - как в HTTP: 200 - взято, 4xx - данные неправильные,
// 5xx - ошибка сервера, 0 и меньше - ответа нет.
class IServerLink {
public:
    virtual ~IServerLink() = default;
    // Есть ли сейчас дорога до сервера (Wi-Fi подключён, кабель открыт).
    virtual bool connected() = 0;
    // POST /uplink с телом json.
    virtual int postUplink(const char* json, size_t len) = 0;
    // GET по адресу path (например "/downlink?gateway=1&sent=17"),
    // ответ сервера - в out (с нулём в конце), длина - в outLen.
    virtual int getDownlink(const char* path, char* out, size_t cap, size_t& outLen) = 0;
    // Время сервера из последнего ответа (UNIX, секунды; 0 - неизвестно).
    // Это запасной источник, если нет службы точного времени (Т-02).
    virtual uint32_t serverUnixTime() { return 0; }
    // Короткое имя канала для печати: "Wi-Fi", "USB".
    virtual const char* name() const = 0;
};

// События шлюза - для печати в скетче.
enum class GatewayEvent : uint8_t {
    Queued,          // новый пакет поставлен в очередь на сервер
    UplinkAccepted,  // сервер принял пачку
    UplinkRejected,  // сервер сказал «данные неправильные» - пачка выброшена (В-14)
    UplinkFailed,    // нет ответа или ошибка сервера - повторим позже (В-15)
    Polled,          // спросили сервер о командах
    DownlinkToAir,   // пакет с сервера передан в эфир
    DownlinkBad,     // пакет с сервера испорчен - в эфир не отдан (Н-17)
    BeaconSent,      // разослан маяк времени
    TimeSet,         // узнали точное время
    ServerLost,      // сервера нет дольше t_зад: стал сетевым узлом (Р-01)
    ServerAnswers,   // сервер ответил; продержится t_зад - стану шлюзом (Р-03)
    ServerBack,      // сервер на связи дольше t_зад: снова шлюз (Р-02)
};

class Gateway {
public:
    struct Stats {
        uint32_t queued = 0;        // пакетов поставлено в очередь на сервер
        uint32_t uplinkOk = 0;      // удачных отправок (пачек)
        uint32_t uplinkFail = 0;    // неудачных отправок
        uint32_t polls = 0;         // опросов сервера
        uint32_t downlinkAir = 0;   // пакетов с сервера передано в эфир
        uint32_t downlinkBad = 0;   // испорченных пакетов с сервера
        uint32_t beacons = 0;       // маяков
        uint32_t deferred = 0;      // раз разговор с сервером отложен ради ответа листу
    };

    // Дольше этого разговор с сервером не откладывается, даже если ответы
    // листам идут один за другим.
    static constexpr uint32_t kMaxDeferMs = 2000;

    // detail - число для печати: сколько пакетов, код ответа, номер команды.
    using Listener = void (*)(GatewayEvent ev, int32_t detail, void* ctx);

    // uplink и parser большие (около 9 и 8 КБ): их создаёт скетч статически
    // и отдаёт шлюзу, чтобы они не попали на стек.
    Gateway(const Config& cfg, IClock& clock, Node& node, IServerLink& link,
            Uplink& uplink, DownlinkParser& parser);

    // Вызвать после node.begin(): роль в заголовках своих пакетов - «шлюз»;
    // с этой ролью узел отвечает листам «путь к шлюзу есть». Следующий
    // опрос сервера несёт отметку «перезапустился».
    void begin();
    // Вызывать в каждом круге после node.loop().
    void loop();

    // Отдать шлюзу каждый принятый пакет (из события Node::onPacket).
    // Новые пакеты для сервера встают в очередь; повторы - нет (В-11).
    void onReceived(const ReceivedPacket& p);

    // Свой пакет шлюза: в эфир и в очередь на сервер.
    bool sendOwn(const uint8_t* data, size_t len);

    // Точное время (UNIX, секунды), например из интернета (NTP).
    // Оно же уходит узлу: он кладёт его в подтверждения листам.
    void setUnixTime(uint32_t unixSec);
    // Сейчас по точным часам; 0 - время неизвестно.
    uint32_t unixTime();
    bool hasTime() const { return timeSet_; }
    // Роль сейчас: true - шлюз, false - сервера нет, работает сетевым узлом.
    bool isGateway() const { return !serverLost_; }
    // Ответил ли сервер на последнее обращение.
    bool serverAnswers() const { return !silent_; }

    void setListener(Listener fn, void* ctx = nullptr) { listener_ = fn; listenerCtx_ = ctx; }
    const Stats& stats() const { return stats_; }
    Uplink& uplink() { return uplink_; }
    IServerLink& link() { return link_; }

private:
    void notify(GatewayEvent ev, int32_t detail) {
        if (listener_ != nullptr) listener_(ev, detail, listenerCtx_);
    }
    void sendBeacon();
    bool sendUplink(uint32_t now);  // false - сервер не ответил или у него ошибка
    void serverAnswer(int code);    // код ответа на любой запрос
    void serverSilent();            // ответа нет или нет дороги до сервера
    void poll(uint32_t now);
    void takeServerTime();

    Config cfg_;
    IClock& clock_;
    Node& node_;
    IServerLink& link_;
    Uplink& uplink_;
    DownlinkParser& parser_;
    Stats stats_;

    bool timeSet_ = false;
    uint32_t unixBase_ = 0;    // точное время в момент baseMs_
    uint32_t baseMs_ = 0;
    bool beaconDue_ = false;   // маяк надо разослать при первой возможности
    uint32_t lastBeaconMs_ = 0;
    bool polledOnce_ = false;
    bool restartNotice_ = false;  // сказать серверу «я перезапустился» (D4)
    uint32_t lastPollMs_ = 0;
    RetryBackoff pollRetry_;   // паузы между неудачными опросами (В-23)
    bool silent_ = false;      // сервер молчит с silentSinceMs_
    uint32_t silentSinceMs_ = 0;
    bool serverLost_ = false;  // молчал дольше t_зад: роль «сетевой узел»
    uint32_t answersSinceMs_ = 0;  // с какого времени снова отвечает (при serverLost_)
    bool deferring_ = false;   // откладываем разговор с сервером
    uint32_t deferSinceMs_ = 0;

    Listener listener_ = nullptr;
    void* listenerCtx_ = nullptr;

    // Буферы запросов: в объекте, а не на стеке.
    char json_[Uplink::kJsonSize];
    char query_[Uplink::kQuerySize];
    char reply_[Config::downlinkJsonPool / 2];
    Downlink downlink_;
};

// Какие пакеты нужны серверу: замеры, результаты команд, свои данные.
// Маяки, запросы времени, подтверждения и команды (они сами от сервера) -
// дело сети, на сервер не идут.
bool goesToServer(PacketType type);

// Разбор заголовка HTTP Date ("Sat, 19 Dec 2026 21:00:00 GMT") в UNIX-время
// (Т-02: время из ответа сервера). 0 - не разобрали.
uint32_t parseHttpDate(const char* s);

}  // namespace loramesh
