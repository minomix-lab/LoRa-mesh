// SimpleGateway - самая короткая программа шлюза: сетевой узел, который по
// Wi-Fi отдаёт пакеты сети серверу и забирает у него команды.
//
// Если сервер молчит дольше минуты, шлюз сам работает как сетевой узел, а
// когда сервер вернулся - снова как шлюз.

#include <LoRaMesh.h>
using namespace loramesh;

// ---- Что изменить под свою сеть ----
const uint16_t DEVICE_ID = 2;                         // номер прибора, у каждой платы свой
const char* WIFI_NAME = "Имя сети Wi-Fi";             // только 2,4 ГГц
const char* WIFI_PASSWORD = "Пароль Wi-Fi";
const char* SERVER_URL = "http://192.168.1.100:8080"; // адрес сервера, без / в конце

Config makeConfig() {
    Config c;
    c.deviceId = DEVICE_ID;
    applyRange(c);  // настройки радио, одинаковые для всей сети
    return c;
}

// Эти объекты большие, поэтому создаются здесь, а не внутри функций.
const Config cfg = makeConfig();
LoRaMesh mesh(cfg);        // узел: радио и передача дальше
EspClock gwClock;          // часы платы
HttpLink wifiLink;         // дорога до сервера
Uplink uplink(cfg);        // очередь пакетов на сервер
DownlinkParser parser;     // разбор ответов сервера
Gateway gateway(cfg, gwClock, mesh.node(), wifiLink, uplink, parser);

// Каждый принятый пакет надо отдать шлюзу, иначе на сервер он не попадёт.
void onPacket(const ReceivedPacket& p, void*) {
    if (p.result != RxResult::Duplicate && goesToServer(p.header.type))
        Serial.printf("Пакет %u от прибора %u, сигнал %d дБм\n",
                      p.header.seq, p.header.device, p.rssi);
    gateway.onReceived(p);
}

void onGatewayEvent(GatewayEvent ev, int32_t detail, void*) {
    if (ev == GatewayEvent::UplinkAccepted) Serial.println("Сервер принял пакеты");
    if (ev == GatewayEvent::UplinkRejected) Serial.printf("Сервер отклонил пакеты, код %ld\n", (long)detail);
    if (ev == GatewayEvent::UplinkFailed) Serial.printf("Сервер не ответил, код %ld\n", (long)detail);
    if (ev == GatewayEvent::DownlinkToAir) Serial.printf("Команда %ld передана в сеть\n", (long)detail);
}

void setup() {
    Serial.begin(115200);
    mesh.onPacket(onPacket);
    gateway.setListener(onGatewayEvent);
    if (!mesh.begin()) Serial.printf("Радио не отвечает, код %d\n", mesh.radioError());
    gateway.begin();  // только после mesh.begin()
    wifiLink.begin(WIFI_NAME, WIFI_PASSWORD, SERVER_URL);
}

void loop() {
    mesh.loop();                         // радио
    if (!gateway.hasTime()) {            // точное время из интернета
        const uint32_t t = wifiLink.ntpTime();
        if (t != 0) gateway.setUnixTime(t);
    }
    gateway.loop();                      // сервер
}
