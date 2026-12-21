// Главный файл библиотеки LoRaMesh: подключите его в скетче строкой
// #include <LoRaMesh.h>
//
// Класс LoRaMesh собирает вместе радио, часы и круг узла, чтобы скетчу
// хватало begin() в setup() и loop() в loop(). Части по отдельности
// (Node, Forwarder, пакеты) тоже доступны - библиотека, а не фреймворк.
#pragma once

#include "airtime.h"
#include "commands.h"
#include "config.h"
#include "dedup.h"
#include "forwarder.h"
#include "gateway.h"
#include "node.h"
#include "packet.h"
#include "payloads.h"
#include "platform.h"
#include "platform_esp.h"  // только на плате
#include "radio_sx1262.h"  // только на плате
#include "radio_sx1276.h"  // только на плате
#include "gateway_net.h"   // только на плате
#include "leaf.h"
#include "leaf_state.h"
#include "mailbox.h"
#include "uplink.h"

#ifdef ARDUINO

namespace loramesh {

// Радио платы, под которую собирается скетч: у ESP8266 - SX1276 (модули
// RFM95W, Ra-01H), иначе - SX1262 (LilyGo T3S3). Выводы - kPinsDefault.
#if defined(ESP8266)
using MeshRadio = RadioSx1276;
#else
using MeshRadio = RadioSx1262;
#endif

class LoRaMesh {
public:
    // cfg - настройки (копируются), pins - выводы платы.
    explicit LoRaMesh(const Config& cfg, const BoardPins& pins = kPinsDefault);

    // Включить радио и начать работу. false - радио не отвечает,
    // код ошибки - radioError().
    bool begin();
    // Вызывать в каждом loop() скетча, без долгих delay().
    void loop();

    // Событие «пакет принят»: вызывается для каждого принятого пакета.
    void onPacket(Node::PacketHandler fn, void* ctx = nullptr) { node_.onPacket(fn, ctx); }
    // События затопления: передал дальше, канал занят, доля эфира...
    void onForwardEvent(Forwarder::Listener fn, void* ctx = nullptr) {
        node_.onForwardEvent(fn, ctx);
    }
    // Только для проверок на столе: не слышать часть пакетов.
    void setRxFilter(Node::RxFilter fn, void* ctx = nullptr) { node_.setRxFilter(fn, ctx); }

    // Команды (commands.h): «пришла команда» этому узлу - программа может
    // выполнить её сама; свои данные разработчика; события про ящики.
    // Команда 6 «перезагрузиться» - loop() перезагружает плату сам, когда
    // результат ушёл (у шлюза - когда дошёл до сервера).
    void onCommand(CommandHandler fn, void* ctx = nullptr) { node_.onCommand(fn, ctx); }
    void onUserData(UserDataHandler fn, void* ctx = nullptr) { node_.onUserData(fn, ctx); }
    void onEvent(Node::EventListener fn, void* ctx = nullptr) { node_.onEvent(fn, ctx); }

    // Заголовок своего нового пакета и отправка.
    Header newHeader(PacketType type) { return node_.newHeader(type); }
    bool send(const uint8_t* data, size_t len) { return node_.send(data, len); }

    // Счётчики.
    const Node::Stats& stats() const { return node_.stats(); }
    const Forwarder::Stats& forwardStats() const { return node_.forwardStats(); }
    uint32_t crcErrors() const { return radio_.crcErrors(); }
    int radioError() const { return radio_.lastError(); }

    const Config& config() const { return cfg_; }
    Node& node() { return node_; }
    MeshRadio& radio() { return radio_; }

private:
    Config cfg_;
    MeshRadio radio_;
    EspClock clock_;
    Node node_;
};

// Лист со сном - всё, что нужно скетчу листа (пример Leaf):
//
//   LoRaMeshLeaf leaf(cfg);
//   void loop() {                       // одно пробуждение
//       leaf.begin();
//       leaf.setSensors(codes, widths, 2);
//       if (leaf.measureDue()) leaf.addMeasurement(values, present);
//       if (leaf.sendDue()) leaf.runSession();
//       leaf.sleepUntilNext();          // при настоящем сне не возвращается
//   }
//
// Настоящий глубокий сон отключает USB, и монитор порта теряет плату на
// время сна. Поэтому есть режим «сон понарошку» (setRealSleep(false)):
// плата не спит, а ждёт, всё остальное - как при настоящем сне (память
// во сне, часы, расписание). Для проверки на столе - понарошку, для
// работы от батареи и замера тока - настоящий.
class LoRaMeshLeaf {
public:
    explicit LoRaMeshLeaf(const Config& cfg, const BoardPins& pins = kPinsDefault);

    // Пробуждение: причина запуска, часы платы, память во сне, заряд.
    // Запускает слежку «не уснул за t_пред» (П-05).
    LeafState::LoadResult begin();

    bool setSensors(const uint16_t* codes, const uint8_t* widths, uint8_t count) {
        return leaf_.setSensors(codes, widths, count);
    }
    bool measureDue() { return leaf_.measureDue(); }
    bool addMeasurement(const int32_t* values, uint16_t present = 0xFFFF) {
        return leaf_.addMeasurement(values, present);
    }
    bool sendDue() { return leaf_.sendDue(); }
    // Сеанс связи целиком; после него часы платы ставятся по сети.
    SessionResult runSession();

    // Сохранить память, усыпить радио и уснуть до следующего замера или
    // отправки. Настоящий сон не возвращается (плата начнёт с setup);
    // сон понарошку возвращается, когда пора просыпаться.
    void sleepUntilNext();
    void setRealSleep(bool real) { realSleep_ = real; }
    bool realSleep() const { return realSleep_; }

    // События листа (отправил, подтвердили, повтор...) - для печати.
    void onEvent(Leaf::Listener fn, void* ctx = nullptr) { leaf_.setListener(fn, ctx); }
    // «Пришла команда» (commands.h): программа может выполнить её сама.
    // Команда 6 «перезагрузиться» - runSession перезагружает плату сам,
    // когда результат отправлен.
    void onCommand(CommandHandler fn, void* ctx = nullptr) { leaf_.onCommand(fn, ctx); }
    // Включён ли i-й датчик (команда 3 могла выключить): выключенный можно не опрашивать.
    bool sensorOn(uint8_t i) const { return leaf_.sensorOn(i); }

    ResetReason resetReason() const { return reason_; }
    uint32_t wakeCount() const;  // пробуждений с включения питания
    uint32_t nowSec() { return leaf_.nowSec(); }
    bool timeExact() const { return leaf_.timeExact(); }
    uint32_t lastSleepMs() const { return lastSleepMs_; }
    int radioError() const { return radio_.lastError(); }

    Leaf& leaf() { return leaf_; }
    const Config& config() const { return cfg_; }

private:
    Config cfg_;
    const BoardPins& pins_;
    MeshRadio radio_;
    EspClock clock_;
    RtcStorage storage_;
    Leaf leaf_;
    ResetReason reason_ = ResetReason::PowerOn;
    bool realSleep_ = true;
    bool fakeWoke_ = false;  // сон понарошку уже был: следующий begin - «после сна»
    uint32_t lastSleepMs_ = 0;
};

}  // namespace loramesh

#endif  // ARDUINO
