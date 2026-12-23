// MultiGateway - узел, который сам становится шлюзом, когда у него есть
// Wi-Fi и сервер, и снова узлом, когда их нет. Таких плат в сети может быть
// несколько: пакет дойдёт до сервера через любую, повторы сервер отсеет.
//
//  - Сети Wi-Fi - списком в secrets.h (образец рядом): плата пробует их по
//    очереди.
//  - Адрес сервера вписывать не надо: плата спрашивает «LoRaMesh?» (UDP,
//    порт 8080) у всех адресов своей сети, учебный сервер отвечает.
//  - Кнопка BOOT (у ESP8266 - FLASH) выключает и включает Wi-Fi этой платы.
//    То же делает команда 70 с сервера: cmd 3 raw 70 00 - выключить,
//    cmd 3 raw 70 01 - включить.
//  - EMULATE: плата раз в SEND_PERIOD_S шлёт условные замеры.
//
// Роль меняется, когда сервера нет (или он снова есть) дольше t_зад, 1 минута.

#include <LoRaMesh.h>
#include <status_screen.h>
#if defined(ESP8266)
#include <ESP8266WiFi.h>
#else
#include <WiFi.h>
#endif
#include <WiFiUdp.h>
#include <math.h>

#if defined(ARDUINO_LILYGO_T3S3_SX1262) && !ARDUINO_USB_CDC_ON_BOOT
#error "Включите Инструменты - USB CDC On Boot - Enabled"
#endif
#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Нет secrets.h: скопируйте secrets.h.example и впишите сети Wi-Fi"
#endif

using namespace loramesh;

// ---- Настройки этой платы ----
const uint16_t DEVICE_ID = 2;        // у каждой платы свой
const bool EMULATE = true;           // слать условные замеры
const bool LEAF_FAR = false;         // стенд: не слышать лист напрямую
const uint32_t SEND_PERIOD_S = 30;

const uint32_t POLL_PERIOD_MS = 5000;
const uint16_t CMD_WIFI = 70;
const uint16_t SERVER_PORT = 8080;
const uint32_t WIFI_TRY_MS = 15000;     // ждать одну сеть, потом следующая
const uint32_t WIFI_ABSENT_MS = 6000;   // такой сети рядом нет - дольше не ждать
const uint32_t WIFI_PAUSE_MS = 300;     // между отключением и новой сетью
const uint32_t NET_USELESS_MS = 60000;  // сеть есть, а сервера в ней нет - пробовать следующую
const uint32_t BUTTON_HOLD_MS = 300;    // короче - не нажатие, а помеха при открытии порта
const uint32_t SERVER_SILENT_MS = 15000;  // сервер молчит - искать заново
const uint32_t PROBE_MS = 40;           // пауза между вопросами «LoRaMesh?»
const size_t NETS = sizeof(WIFI_NETS) / sizeof(WIFI_NETS[0]);

Config makeConfig() {
    Config c;
    c.deviceId = DEVICE_ID;
    applyRange(c);
    c.pollPeriodMs = POLL_PERIOD_MS;
    return c;
}

HttpLink http;
bool wifiOn = true;        // выключается кнопкой или командой
bool serverKnown = false;  // адрес сервера в этой сети найден
IPAddress serverIp;

// Дорога до сервера: закрыта, пока Wi-Fi выключен или адрес не найден.
class FoundLink : public IServerLink {
public:
    bool connected() override { return wifiOn && serverKnown && http.connected(); }
    int postUplink(const char* json, size_t len) override { return http.postUplink(json, len); }
    int getDownlink(const char* path, char* out, size_t cap, size_t& outLen) override {
        return http.getDownlink(path, out, cap, outLen);
    }
    uint32_t serverUnixTime() override { return http.serverUnixTime(); }
    const char* name() const override { return "Wi-Fi"; }
};

const Config cfg = makeConfig();
LoRaMesh mesh(cfg);
EspClock gwClock;
Uplink uplink(cfg);
DownlinkParser parser;
FoundLink serverLink;
Gateway gateway(cfg, gwClock, mesh.node(), serverLink, uplink, parser);

StatusScreen screen;
StatusLed led(kPinsDefault.led, kPinsDefault.ledActiveLow);
WiFiUDP udp;

size_t net = 0;               // какую сеть пробуем
uint32_t tryStartMs = 0;
bool beginPending = false;    // отключились, пора подключаться к новой сети
bool wasWifi = false;
uint32_t lastAnswerMs = 0;    // когда сервер отвечал последний раз
uint32_t lastProbeMs = 0;
uint32_t probeHost = 0;       // 0 - вопрос всем сразу, дальше по одному адресу
bool wifiChange = false;      // команда 70 ждёт, пока уйдёт её результат
bool wifiWanted = true;
uint32_t wifiChangeMs = 0;

bool buttonDone = true;       // это нажатие уже сработало (и кнопка, зажатая при включении)
uint32_t lastButtonMs = 0, lastStatsMs = 0, lastScreenMs = 0, lastOwnMs = 0;
uint16_t lastDevice = 0, lastSeq = 0;
int16_t lastRssi = 0;
uint32_t ownSent = 0;
int32_t ownTemp = 0, ownHum = 0;

// ---- Wi-Fi и поиск сервера ----

void tryNet(size_t i) {
    net = i % NETS;
    serverKnown = false;
    tryStartMs = millis();
    Serial.printf("Wi-Fi: пробую сеть «%s»\n", WIFI_NETS[net].ssid);
    // Пока плата подключается к прошлой сети, ядро ESP32 не даёт её сменить
    // («sta is connecting»): сначала отключиться, подключаться чуть позже.
    WiFi.setAutoReconnect(false);  // HttpLink::begin() включит обратно
    WiFi.disconnect();
    beginPending = true;
}

void setWifi(bool on) {
    if (on == wifiOn) return;
    wifiOn = on;
    Serial.printf("Wi-Fi этой платы %s\n", on ? "ВКЛЮЧЁН: ищу сеть и сервер" : "ВЫКЛЮЧЕН: через минуту стану узлом");
    if (on) {
        tryNet(net);
    } else {
        serverKnown = false;
        wasWifi = false;
        beginPending = false;
        udp.stop();
        WiFi.setAutoReconnect(false);
        WiFi.disconnect();
    }
}

void probe() {
    if (millis() - lastProbeMs < PROBE_MS) return;
    lastProbeMs = millis();
    if (udp.parsePacket() > 0) {
        char text[24] = {};
        const int n = udp.read(text, sizeof(text) - 1);
        if (n > 0 && strncmp(text, "LoRaMesh!", 9) == 0) {
            const IPAddress ip = udp.remoteIP();
            lastAnswerMs = millis();
            if (serverKnown && ip == serverIp) return;  // тот же адрес, просто молчал
            serverIp = ip;
            serverKnown = true;
            char url[40];
            snprintf(url, sizeof(url), "http://%u.%u.%u.%u:%u", ip[0], ip[1], ip[2], ip[3], SERVER_PORT);
            Serial.printf("нашёл сервер: %s\n", url);
            udp.stop();
            tryStartMs = millis();
            wasWifi = false;
            http.begin(WIFI_NETS[net].ssid, WIFI_NETS[net].password, url);  // сеть переподключится, это 1-3 с
            return;
        }
    }
    const IPAddress me = WiFi.localIP();
    IPAddress to(255, 255, 255, 255);
    if (probeHost != 0) to = IPAddress(me[0], me[1], me[2], probeHost);
    if (++probeHost > 254) probeHost = 0;
    if (to == me) return;
    udp.beginPacket(to, SERVER_PORT);
    udp.write(reinterpret_cast<const uint8_t*>("LoRaMesh?"), 9);
    udp.endPacket();
}

void wifiLoop() {
    if (!wifiOn) return;
    if (beginPending) {
        if (millis() - tryStartMs < WIFI_PAUSE_MS) return;
        beginPending = false;
        WiFi.begin(WIFI_NETS[net].ssid, WIFI_NETS[net].password);
    }
    const bool up = WiFi.status() == WL_CONNECTED;
    if (up != wasWifi) {
        wasWifi = up;
        if (up) {
            Serial.printf("Wi-Fi: есть сеть «%s», мой адрес %s\n", WIFI_NETS[net].ssid,
                          WiFi.localIP().toString().c_str());
            udp.stop();
            udp.begin(SERVER_PORT);
            probeHost = 0;
            lastAnswerMs = millis();
        } else {
            Serial.println("Wi-Fi: сеть пропала");
            tryStartMs = millis();
        }
    }
    if (!up) {
        const uint32_t t = millis() - tryStartMs;
        const bool absent = WiFi.status() == WL_NO_SSID_AVAIL && t >= WIFI_ABSENT_MS;
        if (absent || t >= WIFI_TRY_MS) tryNet(net + 1);
        return;
    }
    if (millis() - lastAnswerMs >= NET_USELESS_MS) {
        tryNet(net + 1);
        return;
    }
    if (!serverKnown || millis() - lastAnswerMs >= SERVER_SILENT_MS) probe();
}

// ---- События библиотеки ----

// Стенд «лист далеко»: пакет с полным счётчиком прыжков пришёл прямо от листа.
bool farFilter(const uint8_t* data, size_t len, int16_t, void*) {
    Header h;
    if (!LEAF_FAR || !decodeHeader(data, len, h)) return true;
    return !(h.role == Role::Leaf && h.hops == cfg.initialHops);
}

void onPacket(const ReceivedPacket& p, void*) {
    const Header& h = p.header;
    if (p.result == RxResult::Duplicate) {
        Serial.printf("повтор %u:%u\n", h.device, h.seq);
    } else if (p.result != RxResult::Malformed && p.result != RxResult::Foreign) {
        Serial.printf("принят пакет %u:%u (вид %u), RSSI %d, SNR %.1f\n", h.device, h.seq,
                      static_cast<unsigned>(h.type), p.rssi, p.snr);
        lastDevice = h.device;
        lastSeq = h.seq;
        lastRssi = p.rssi;
    }
    gateway.onReceived(p);
    led.blink(1);
}

void onForward(ForwardEvent e, const Header& h, void*) {
    if (e == ForwardEvent::Forwarded) {
        Serial.printf("передал дальше %u:%u (осталось прыжков %u)\n", h.device, h.seq, h.hops);
        led.blink(2);
    } else if (e == ForwardEvent::OwnSent) {
        Serial.printf("передал в эфир %u:%u (вид %u)\n", h.device, h.seq, static_cast<unsigned>(h.type));
        led.blink(2);
    } else if (e == ForwardEvent::Repeated) {
        Serial.printf("сосед не передал %u:%u дальше - повторяю\n", h.device, h.seq);
    } else if (e == ForwardEvent::TxError) {
        Serial.printf("ОШИБКА передачи, код %d\n", mesh.radioError());
    }
}

void onGateway(GatewayEvent e, int32_t d, void*) {
    switch (e) {
        case GatewayEvent::UplinkAccepted:
            lastAnswerMs = millis();
            Serial.println("сервер принял пакеты");
            break;
        case GatewayEvent::UplinkFailed:
            Serial.printf("сервер не ответил (код %ld), повторю\n", (long)d);
            break;
        case GatewayEvent::Polled:
            if (d >= 200 && d < 300) lastAnswerMs = millis();
            else Serial.printf("опрос команд: сервер не ответил (код %ld)\n", (long)d);
            break;
        case GatewayEvent::DownlinkToAir:
            Serial.printf("команда %ld с сервера передана в эфир\n", (long)d);
            break;
        case GatewayEvent::BeaconSent:
            Serial.printf("разослал маяк времени %ld\n", (long)d);
            break;
        case GatewayEvent::ServerLost:
            Serial.printf("Сервера нет уже %ld с: СТАЛ СЕТЕВЫМ УЗЛОМ\n", (long)d);
            break;
        case GatewayEvent::ServerAnswers:
            Serial.printf("Сервер отвечает. Продержится %ld с - стану шлюзом.\n", (long)d);
            break;
        case GatewayEvent::ServerBack:
            Serial.printf("Сервер на связи уже %ld с: СТАЛ ШЛЮЗОМ\n", (long)d);
            break;
        default:
            break;
    }
}

bool onCommand(const Command& c, CommandReply& reply, void*) {
    if (c.code != CMD_WIFI) return false;
    if (c.valueLen != 1 || c.value[0] > 1) {
        reply.status = CommandStatus::BadValue;
        return true;
    }
    wifiWanted = c.value[0] == 1;
    wifiChange = true;  // не сразу: сначала результат уйдёт на сервер
    wifiChangeMs = millis();
    return true;
}

// ---- Условные замеры, экран, печать ----

void sendOwnMeasurement() {
    // Плавная волна, у каждой платы своя.
    const float t = millis() / 1000.0f;
    ownTemp = static_cast<int32_t>(2200 + DEVICE_ID * 50 + 80 * sinf(t / 180 + DEVICE_ID));
    ownHum = static_cast<int32_t>(4000 + DEVICE_ID * 200 + 300 * cosf(t / 240 + DEVICE_ID));
    const bool exact = mesh.node().hasTime();
    Header h = mesh.newHeader(PacketType::Data);
    if (exact) h.flags |= flags::TimeExact;
    DataPacketWriter w;
    w.begin(h, kBatteryMains, exact ? mesh.node().unixTime() : 0, SEND_PERIOD_S, 1);
    w.addSensor(1, 2, &ownTemp);
    w.addSensor(2, 2, &ownHum);
    if (gateway.sendOwn(w.data(), w.size())) {
        ++ownSent;
        Serial.printf("мой замер (условный): %.2f °C, %.2f %%\n", ownTemp / 100.0f, ownHum / 100.0f);
    } else {
        Serial.println("свой замер не поставлен: очередь полна");
    }
}

const char* roadText() {
    if (!wifiOn) return "выключен";
    if (!wasWifi) return "ищу сеть";
    if (!serverKnown) return "ищу сервер";
    return gateway.serverAnswers() ? "сервер есть" : "сервер молчит";
}

void drawScreen() {
    screen.clear();
    screen.line(0, "%s %u", gateway.isGateway() ? "ШЛЮЗ" : "УЗЕЛ", DEVICE_ID);
    screen.line(1, "Wi-Fi: %s", roadText());
    screen.line(2, "сеть %s", wifiOn ? WIFI_NETS[net].ssid : "-");
    screen.line(3, "очередь %u ушло %lu", (unsigned)uplink.size(), (unsigned long)gateway.stats().uplinkOk);
    screen.line(4, "принято %lu дальше %lu", (unsigned long)mesh.stats().radioPackets,
                (unsigned long)mesh.forwardStats().forwarded);
    screen.line(5, "от %u:%u %d", lastDevice, lastSeq, lastRssi);
    if (EMULATE && ownSent > 0) screen.line(6, "мой замер %.1fC %.0f%%", ownTemp / 100.0f, ownHum / 100.0f);
    screen.line(7, "BOOT - Wi-Fi вкл/выкл");
    screen.show();
}

void printStats() {
    Serial.printf("-- %s %u, Wi-Fi: %s; в очереди %u, пачек %lu, неудач %lu, принято %lu, дальше %lu, "
                  "своих замеров %lu, свободно памяти %u\n",
                  gateway.isGateway() ? "шлюз" : "сетевой узел", DEVICE_ID, roadText(),
                  (unsigned)uplink.size(), (unsigned long)gateway.stats().uplinkOk,
                  (unsigned long)gateway.stats().uplinkFail, (unsigned long)mesh.stats().radioPackets,
                  (unsigned long)mesh.forwardStats().forwarded, (unsigned long)ownSent,
                  (unsigned)ESP.getFreeHeap());
}

void setup() {
#if ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
    // Порт открыт, но программа на компьютере его не читает: обычная печать
    // ждала бы до 2 с на строку, и радио теряло бы пакеты. Лучше потерять печать.
    Serial.setTxBufferSize(4096);
    Serial.setTxTimeoutMs(0);
#endif
    Serial.begin(115200);
    while (!Serial && millis() < 3000) {
    }
    pinMode(kPinsDefault.button, INPUT_PULLUP);
    led.begin();
    Serial.printf("\nMultiGateway: плата %u\n", DEVICE_ID);
    if (!screen.begin()) Serial.printf("Экрана нет (%s) - работаю без него.\n", screen.problem());
    if (!mesh.begin()) {
        Serial.printf("ОШИБКА: радио не отвечает, код %d\n", mesh.radioError());
        while (true) {
            led.blinkNow(1, 20);
            delay(200);
        }
    }
    mesh.onPacket(onPacket);
    mesh.onForwardEvent(onForward);
    mesh.onCommand(onCommand);
    mesh.setRxFilter(farFilter);
    gateway.setListener(onGateway);
    gateway.begin();

    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    tryNet(0);
    lastOwnMs = millis() - (SEND_PERIOD_S - 5 - DEVICE_ID % 8 * 3) * 1000;  // платы шлют не одновременно
    Serial.printf("Радио готово: SF%u, %d дБм\n", (unsigned)cfg.spreadingFactor, cfg.txPowerDbm);
}

void loop() {
    mesh.loop();
    led.loop();
    wifiLoop();

    if (!gateway.hasTime()) {
        const uint32_t t = http.ntpTime();
        if (t != 0) gateway.setUnixTime(t);
    }
    gateway.loop();

    const uint32_t now = millis();
    if (wifiChange && now - wifiChangeMs >= 5000) {
        wifiChange = false;
        setWifi(wifiWanted);
    }
    const bool button = digitalRead(kPinsDefault.button);
    if (button == HIGH) {
        lastButtonMs = now;
        buttonDone = false;
    } else if (!buttonDone && now - lastButtonMs >= BUTTON_HOLD_MS) {
        buttonDone = true;
        setWifi(!wifiOn);
    }
    if (EMULATE && now - lastOwnMs >= SEND_PERIOD_S * 1000) {
        lastOwnMs = now;
        sendOwnMeasurement();
    }
    if (now - lastScreenMs >= 1000) {
        lastScreenMs = now;
        drawScreen();
    }
    if (now - lastStatsMs >= 30000) {
        lastStatsMs = now;
        printStats();
    }
}
