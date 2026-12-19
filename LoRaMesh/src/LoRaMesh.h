// Главный файл библиотеки LoRaMesh: подключите его в скетче строкой
// #include <LoRaMesh.h>
//
// Класс LoRaMesh собирает вместе радио, часы и круг узла, чтобы скетчу
// хватало begin() в setup() и loop() в loop(). Части по отдельности
// (Node, Forwarder, пакеты) тоже доступны - библиотека, а не фреймворк.
#pragma once

#include "airtime.h"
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
#include "gateway_net.h"   // только на плате
#include "leaf_state.h"
#include "uplink.h"

#ifdef ARDUINO

namespace loramesh {

class LoRaMesh {
public:
    // cfg - настройки (копируются), pins - выводы платы.
    explicit LoRaMesh(const Config& cfg, const BoardPins& pins = kPinsT3S3);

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
    RadioSx1262& radio() { return radio_; }

private:
    Config cfg_;
    RadioSx1262 radio_;
    EspClock clock_;
    Node node_;
};

}  // namespace loramesh

#endif  // ARDUINO
