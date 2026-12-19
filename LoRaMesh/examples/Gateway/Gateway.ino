// Gateway - шлюз: сетевой узел, который ещё отправляет пакеты сети на
// сервер и передаёт в сеть команды с сервера.
//
// Дорога до сервера:
//  - Wi-Fi: имя сети, пароль и адрес сервера - в secrets.h рядом со
//    скетчем (образец - secrets.h.example);
//  - запасная - USB-кабель: если Wi-Fi не настроен или его нет дольше
//    t_зад (1 минута), шлюз говорит с заглушкой сервера по кабелю.
//    Заглушку тогда запускают так: python tools\mock_server.py --serial auto
//    (монитор порта Arduino IDE должен быть закрыт - порт один).
//
// Монитор порта - 115200. Шлюз печатает события: принят пакет, отправлено
// на сервер, команда с сервера ушла в эфир, маяк времени.
// Кнопка BOOT - отправить свой тестовый пакет замеров (он тоже уйдёт на сервер).

#include <LoRaMesh.h>

#if defined(ARDUINO_LILYGO_T3S3_SX1262) && !ARDUINO_USB_CDC_ON_BOOT
#error "Включите Инструменты - USB CDC On Boot - Enabled"
#endif

#if __has_include("secrets.h")
#include "secrets.h"
#else
// secrets.h нет - работаем только по USB-кабелю.
#define WIFI_SSID ""
#define WIFI_PASSWORD ""
#define SERVER_URL ""
#endif

using namespace loramesh;

// ---- Настройки этой платы ----
const uint16_t DEVICE_ID = 2;     // номер шлюза (у каждой платы свой)
const int8_t TX_POWER_DBM = -9;   // -9 - самая слабая (для проверки на столе); в сети - 14

Config makeConfig() {
    Config c;
    c.deviceId = DEVICE_ID;
    c.txPowerDbm = TX_POWER_DBM;
    return c;
}

const Config cfg = makeConfig();
LoRaMesh mesh(cfg);
EspClock gwClock;

// Большие части шлюза - статически, не на стеке.
Uplink uplink(cfg);
DownlinkParser parser;
HttpLink wifiLink;
SerialLink usbLink(Serial);
AutoLink serverLink(wifiLink, usbLink, cfg);
Gateway gateway(cfg, gwClock, mesh.node(), serverLink, uplink, parser);

bool lastButton = HIGH;
uint32_t lastStatsMs = 0;
int16_t testValue = 0;
const char* lastChannel = "";
bool lastConnected = false;

void blink() {
    digitalWrite(kPinsT3S3.led, HIGH);
    delay(20);
    digitalWrite(kPinsT3S3.led, LOW);
}

void onPacket(const ReceivedPacket& p, void*) {
    const Header& h = p.header;
    switch (p.result) {
        case RxResult::Queued:
        case RxResult::LastHop:
        case RxResult::QueueFull:
            Serial.printf("принят пакет %u:%u (вид %u), RSSI %d\n", h.device, h.seq,
                          static_cast<unsigned>(h.type), p.rssi);
            break;
        case RxResult::Duplicate:
            Serial.printf("повтор %u:%u, на сервер второй раз не отправляю\n", h.device, h.seq);
            break;
        case RxResult::Foreign:
            Serial.printf("пакет чужой сети, выброшен (RSSI %d)\n", p.rssi);
            break;
        case RxResult::Malformed:
            Serial.printf("странный пакет длиной %u, выброшен\n", (unsigned)p.len);
            break;
    }
    gateway.onReceived(p);
    blink();
}

void onForward(ForwardEvent e, const Header& h, void*) {
    switch (e) {
        case ForwardEvent::Forwarded:
            Serial.printf("передал дальше %u:%u (осталось прыжков %u)\n", h.device, h.seq, h.hops);
            break;
        case ForwardEvent::OwnSent:
            Serial.printf("передал в эфир %u:%u (вид %u)\n", h.device, h.seq,
                          static_cast<unsigned>(h.type));
            break;
        case ForwardEvent::ChannelBusy:
            Serial.println("канал занят, подожду");
            break;
        case ForwardEvent::AirtimeDeferred:
            Serial.println("превышена доля эфира, передача отложена");
            break;
        case ForwardEvent::TxError:
            Serial.printf("ОШИБКА передачи, код %d\n", mesh.radioError());
            break;
        default:
            break;
    }
}

void onGateway(GatewayEvent e, int32_t d, void*) {
    switch (e) {
        case GatewayEvent::Queued:
            Serial.printf("в очереди на сервер: %ld\n", (long)d);
            break;
        case GatewayEvent::UplinkAccepted:
            Serial.printf("сервер принял пакеты (%s)\n", serverLink.name());
            break;
        case GatewayEvent::UplinkRejected:
            Serial.printf("сервер ответил %ld: данные неправильные, выброшены\n", (long)d);
            break;
        case GatewayEvent::UplinkFailed:
            Serial.printf("сервер не ответил (код %ld), повторю через %lu с\n", (long)d,
                          (unsigned long)(uplink.retry().delayMs() / 1000));
            break;
        case GatewayEvent::Polled:
            if (d < 200 || d >= 300) Serial.printf("опрос команд: сервер не ответил (код %ld)\n", (long)d);
            break;
        case GatewayEvent::DownlinkToAir:
            Serial.printf("команда %ld с сервера передана в эфир\n", (long)d);
            break;
        case GatewayEvent::DownlinkBad:
            Serial.printf("команда %ld с сервера испорчена, в эфир не отдаю\n", (long)d);
            break;
        case GatewayEvent::BeaconSent:
            Serial.printf("разослал маяк времени %ld\n", (long)d);
            break;
        case GatewayEvent::TimeSet:
            Serial.printf("узнал точное время: %ld (UNIX)\n", (long)d);
            break;
    }
}

void sendTestPacket() {
    DataPacketWriter w;
    w.begin(mesh.newHeader(PacketType::Data), kBatteryMains, gateway.unixTime(), 60, 1);
    const int32_t value = testValue++;
    w.addSensor(1, 2, &value);
    if (gateway.sendOwn(w.data(), w.size()))
        Serial.println("свой тестовый пакет поставлен в очередь");
    else
        Serial.println("ОШИБКА: свой пакет не поставлен");
}

void printStats() {
    const Gateway::Stats& g = gateway.stats();
    Serial.printf(
        "-- шлюз (%s, %s): в очереди %u, отправлено пачек %lu, неудач %lu, опросов %lu, "
        "команд в эфир %lu, маяков %lu; принято радио %lu, передано дальше %lu\n",
        serverLink.name(), lastConnected ? "сервер на связи" : "нет связи",
        (unsigned)uplink.size(), (unsigned long)g.uplinkOk, (unsigned long)g.uplinkFail,
        (unsigned long)g.polls, (unsigned long)g.downlinkAir, (unsigned long)g.beacons,
        (unsigned long)mesh.stats().radioPackets, (unsigned long)mesh.forwardStats().forwarded);
}

void setup() {
    Serial.begin(115200);
    while (!Serial && millis() < 3000) {
    }
    pinMode(kPinsT3S3.button, INPUT_PULLUP);
    pinMode(kPinsT3S3.led, OUTPUT);

    Serial.println();
    Serial.printf("Gateway: шлюз %u\n", DEVICE_ID);
    if (!mesh.begin()) {
        Serial.printf("ОШИБКА: радио не отвечает, код %d\n", mesh.radioError());
        while (true) {
            blink();
            delay(200);
        }
    }
    mesh.onPacket(onPacket);
    mesh.onForwardEvent(onForward);
    gateway.setListener(onGateway);
    gateway.begin();

    wifiLink.begin(WIFI_SSID, WIFI_PASSWORD, SERVER_URL);
    usbLink.begin(DEVICE_ID);
    if (wifiLink.configured())
        Serial.printf("Подключаюсь к Wi-Fi «%s», сервер %s\n", WIFI_SSID, SERVER_URL);
    else
        Serial.println("Wi-Fi не настроен (нет secrets.h) - связь с сервером по USB-кабелю.");
    Serial.printf("Радио готово: %.1f МГц, %d дБм. Нажмите BOOT - отправить тестовый пакет.\n",
                  cfg.frequencyMHz, cfg.txPowerDbm);
}

void loop() {
    mesh.loop();

    // Точное время из интернета, как только пришло (Т-01).
    if (!gateway.hasTime()) {
        const uint32_t t = wifiLink.ntpTime();
        if (t != 0) gateway.setUnixTime(t);
    }
    gateway.loop();

    // Печать смены дороги до сервера.
    const char* ch = serverLink.name();
    const bool up = serverLink.connected();
    if (ch != lastChannel || up != lastConnected) {
        lastChannel = ch;
        lastConnected = up;
        Serial.printf("дорога до сервера: %s, %s\n", ch, up ? "есть" : "нет");
    }

    const bool button = digitalRead(kPinsT3S3.button);
    if (lastButton == HIGH && button == LOW) {
        sendTestPacket();
        delay(50);  // дребезг контактов
    }
    lastButton = button;

    if (millis() - lastStatsMs >= 30000) {
        lastStatsMs = millis();
        printStats();
    }
}
