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
//
// Экран (раз в секунду): дорога до сервера (Wi-Fi или USB) и есть ли связь,
// очередь на сервер, сколько пачек ушло и сколько не вышло, команды с
// сервера, принято и передано дальше, последний пакет и его RSSI, время.
// Нет экрана - всё работает, просто без картинки.
// Светодиод: короткая вспышка - принят пакет; две вспышки - шлюз сам
// передал пакет в эфир (дальше, свой, команду с сервера, маяк).
//
// «Лист далеко» (для стола и стенда): шлюз не слышит пакеты, которые лист
// передал сам, а только переданные дальше сетевым узлом. Так лист, узел и
// шлюз могут лежать рядом, а путь всё равно «лист - узел - шлюз».
// Включается настройкой LEAF_FAR или тумблером (FAR_SWITCH_PIN) на ходу.
//
// Дальность (SF и мощность) - одна настройка на всю сеть: kLongRange в
// LoRaMesh/src/config.h. Поменяли - прошейте заново все платы.

#include <LoRaMesh.h>
#include <status_screen.h>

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
// Как часто спрашивать сервер о командах. По умолчанию в библиотеке 30 с;
// для показа 5 с: текст с панели появляется на матрице почти сразу. Эфир
// это не занимает - опрос идёт по Wi-Fi или кабелю.
const uint32_t POLL_PERIOD_MS = 5000;
// Только для стола и стенда: true - «лист далеко» (см. выше). В сети - false.
const bool LEAF_FAR = false;
// Тумблер «лист далеко»: вывод - тумблер - GND. Замкнут - лист далеко,
// разомкнут - рядом (если LEAF_FAR = false). -1 - вывод не трогать.
#if defined(ESP8266)
const int8_t FAR_SWITCH_PIN = -1;  // у ESP8266 свободных выводов мало - только LEAF_FAR
#else
const int8_t FAR_SWITCH_PIN = 41;  // ничего не подключено - тумблер «разомкнут»
#endif

Config makeConfig() {
    Config c;
    c.deviceId = DEVICE_ID;
    applyRange(c);
    c.pollPeriodMs = POLL_PERIOD_MS;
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

StatusScreen screen;
StatusLed led(kPinsDefault.led, kPinsDefault.ledActiveLow);

bool lastButton = HIGH;
uint32_t lastStatsMs = 0;
int16_t testValue = 0;
const char* lastChannel = "";
bool lastConnected = false;
uint32_t lastScreenMs = 0;
// Последний принятый пакет - для экрана.
bool haveLast = false;
uint16_t lastDevice = 0, lastSeq = 0;
uint8_t lastRelays = 0;  // сколько узлов передали последний пакет дальше по пути
bool leafFar = LEAF_FAR;
int16_t lastRssi = 0;
float lastSnr = 0;

void onPacket(const ReceivedPacket& p, void*) {
    const Header& h = p.header;
    switch (p.result) {
        case RxResult::Queued:
        case RxResult::LastHop:
        case RxResult::QueueFull:
            Serial.printf("принят пакет %u:%u (вид %u), RSSI %d, SNR %.1f\n", h.device, h.seq,
                          static_cast<unsigned>(h.type), p.rssi, p.snr);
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
    if (p.result != RxResult::Malformed && p.result != RxResult::Foreign) {
        haveLast = true;
        lastDevice = h.device;
        lastSeq = h.seq;
        // Прыжки уменьшает каждый, кто передаёт дальше (у пакетов «только
        // соседям» их 0 с самого начала - они всегда напрямую).
        lastRelays = (h.hops != 0 && h.hops < cfg.initialHops) ? cfg.initialHops - h.hops : 0;
        lastRssi = p.rssi;
        lastSnr = p.snr;
    }
    led.blink(1);  // экран здесь не трогаем: он обновится в loop()
}

void onForward(ForwardEvent e, const Header& h, void*) {
    switch (e) {
        case ForwardEvent::Forwarded:
            Serial.printf("передал дальше %u:%u (осталось прыжков %u)\n", h.device, h.seq, h.hops);
            led.blink(2);
            break;
        case ForwardEvent::Repeated:
            Serial.printf("сосед не передал %u:%u дальше - повторяю\n", h.device, h.seq);
            break;
        case ForwardEvent::OwnSent:
            Serial.printf("передал в эфир %u:%u (вид %u)\n", h.device, h.seq,
                          static_cast<unsigned>(h.type));
            led.blink(2);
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
        case GatewayEvent::ServerLost:
            Serial.printf("Сервера нет уже %ld с: СТАЛ СЕТЕВЫМ УЗЛОМ - передаю пакеты дальше, маяк не шлю.\n", (long)d);
            break;
        case GatewayEvent::ServerAnswers:
            Serial.printf("Сервер снова отвечает. Продержится %ld с - стану шлюзом.\n", (long)d);
            break;
        case GatewayEvent::ServerBack:
            Serial.printf("Сервер на связи уже %ld с: СНОВА СТАЛ ШЛЮЗОМ.\n", (long)d);
            break;
        case GatewayEvent::TimeSet:
            Serial.printf("узнал точное время: %ld (UNIX)\n", (long)d);
            break;
    }
}

void sendTestPacket() {
    DataPacketWriter w;
    Header h = mesh.newHeader(PacketType::Data);
    // Время точное - так и отметить; иначе в пакете «секунд назад» (0 - сейчас),
    // а не UNIX-время (проверка 5в: пакет без отметки показывался 1970 годом).
    if (gateway.hasTime()) h.flags |= flags::TimeExact;
    w.begin(h, kBatteryMains, gateway.hasTime() ? gateway.unixTime() : 0, 60, 1);
    const int32_t value = testValue++;
    w.addSensor(1, 2, &value);
    if (gateway.sendOwn(w.data(), w.size()))
        Serial.println("свой тестовый пакет поставлен в очередь");
    else
        Serial.println("ОШИБКА: свой пакет не поставлен");
}

// Есть и дорога до сервера (Wi-Fi или USB), и ответы от него.
bool serverOk() { return lastConnected && gateway.serverAnswers(); }

void printStats() {
    const Gateway::Stats& g = gateway.stats();
    Serial.printf(
        "-- %s (%s, %s): в очереди %u, отправлено пачек %lu, неудач %lu, опросов %lu, "
        "команд в эфир %lu, маяков %lu; принято радио %lu, передано дальше %lu\n",
        gateway.isGateway() ? "шлюз" : "сетевой узел", serverLink.name(), serverOk() ? "сервер на связи" : "сервера нет",
        (unsigned)uplink.size(), (unsigned long)g.uplinkOk, (unsigned long)g.uplinkFail,
        (unsigned long)g.polls, (unsigned long)g.downlinkAir, (unsigned long)g.beacons,
        (unsigned long)mesh.stats().radioPackets, (unsigned long)mesh.forwardStats().forwarded);
}

// Экран: 8 строк по 21 знаку. Вызывается не чаще раза в секунду и не
// из приёма пакета - чтобы не задерживать радио.
void drawScreen() {
    const Gateway::Stats& g = gateway.stats();
    const uint32_t up = millis() / 1000;
    screen.clear();
    screen.line(0, "%s %u  %s", gateway.isGateway() ? "ШЛЮЗ" : "УЗЕЛ", DEVICE_ID, lastChannel);
    screen.line(1, "сервер: %s", serverOk() ? "на связи" : "нет связи");
    screen.line(2, "очередь %u ушло %lu", (unsigned)uplink.size(), (unsigned long)g.uplinkOk);
    screen.line(3, "неудач %lu команд %lu", (unsigned long)g.uplinkFail,
                (unsigned long)g.downlinkAir);
    screen.line(4, "принято %lu дальше %lu", (unsigned long)mesh.stats().radioPackets,
                (unsigned long)mesh.forwardStats().forwarded);
    if (!haveLast) screen.line(5, "пакетов ещё не было");
    else if (lastRelays == 0) screen.line(5, "от %u напрямую %d", lastDevice, lastRssi);
    else screen.line(5, "от %u через %u уз. %d", lastDevice, lastRelays, lastRssi);
    if (gateway.hasTime()) {
        const uint32_t day = gateway.unixTime() % 86400;  // время UTC
        screen.line(6, "время %02lu:%02lu:%02lu UTC", (unsigned long)(day / 3600),
                    (unsigned long)(day / 60 % 60), (unsigned long)(day % 60));
    } else {
        screen.line(6, "время: ещё не знаю");
    }
    if (leafFar) screen.line(7, "режим: лист далеко");
    else if (haveLast) screen.line(7, "SNR %.1f дБ SF%u", lastSnr, (unsigned)cfg.spreadingFactor);
    else screen.line(7, "работает %lu:%02lu:%02lu", (unsigned long)(up / 3600),
                     (unsigned long)(up / 60 % 60), (unsigned long)(up % 60));
    screen.show();
}

// Фильтр «лист далеко»: пакет листа с полным счётчиком прыжков пришёл
// прямо от листа - шлюз его «не слышит». Переданный узлом дальше - слышит.
bool farFilter(const uint8_t* data, size_t len, int16_t, void*) {
    if (!leafFar) return true;
    Header h;
    if (!decodeHeader(data, len, h)) return true;
    return !(h.role == Role::Leaf && h.hops == cfg.initialHops);
}

void readFarSwitch() {
    if (FAR_SWITCH_PIN < 0) return;
    const bool far = LEAF_FAR || digitalRead(FAR_SWITCH_PIN) == LOW;
    if (far != leafFar) {
        leafFar = far;
        Serial.printf("тумблер: лист %s\n", far ? "далеко - слышу его только через узел"
                                                 : "рядом - слышу его напрямую");
    }
}

// Команды и почтовые ящики (D2): что узел сделал с командой.
void onNodeEvent(NodeEvent e, uint32_t d, void*) {
    const unsigned lo = d & 0xFFFF, hi = d >> 16;
    switch (e) {
        case NodeEvent::CommandDone:
            Serial.printf("команда %u мне: %s\n", lo, commandStatusName(static_cast<CommandStatus>(hi)));
            break;
        case NodeEvent::CommandRepeat:
            Serial.printf("команда %u мне уже выполнялась - повторяю результат (Н-05)\n", lo);
            break;
        case NodeEvent::MailStored:
            Serial.printf("команда %u для листа %u - в почтовый ящик\n", hi, lo);
            break;
        case NodeEvent::MailNotNeighbor:
            Serial.printf("команда %u для %u: это не мой сосед-лист, в ящик не кладу (Н-12)\n", hi, lo);
            break;
        case NodeEvent::MailToLeaf:
            Serial.printf("листу %u отдал в подтверждении команд: %u\n", lo, hi);
            break;
        case NodeEvent::MailDone:
            Serial.printf("лист %u прислал результат команды %u - убрал её из ящика\n", lo, hi);
            break;
        case NodeEvent::NewLeaf:
            Serial.printf("новый сосед-лист %u (Р-06)\n", lo);
            break;
        case NodeEvent::UserData:
            Serial.printf("свои данные для меня, канал %u\n", lo);
            break;
        case NodeEvent::Reboot:
            Serial.println("команда перезагрузиться: перезагружусь, как только уйдёт результат");
            break;
    }
}

void setup() {
    Serial.begin(115200);
    while (!Serial && millis() < 3000) {
    }
    pinMode(kPinsDefault.button, INPUT_PULLUP);
    led.begin();

    Serial.println();
    Serial.printf("Gateway: шлюз %u\n", DEVICE_ID);
    if (screen.begin()) {
        screen.line(0, "Шлюз %u", DEVICE_ID);
        screen.line(1, "запускаю радио...");
        screen.show();
    } else {
        Serial.printf("Экрана нет (%s) - работаю без него.\n", screen.problem());
    }
    if (!mesh.begin()) {
        Serial.printf("ОШИБКА: радио не отвечает, код %d\n", mesh.radioError());
        screen.line(1, "ОШИБКА: радио");
        screen.line(2, "не отвечает, код %d", mesh.radioError());
        screen.show();
        while (true) {
            led.blinkNow(1, 20);
            delay(200);
        }
    }
    mesh.onPacket(onPacket);
    mesh.onForwardEvent(onForward);
    mesh.onEvent(onNodeEvent);
    mesh.setRxFilter(farFilter);
    if (FAR_SWITCH_PIN >= 0) {
        pinMode(FAR_SWITCH_PIN, INPUT_PULLUP);
        leafFar = !(LEAF_FAR || digitalRead(FAR_SWITCH_PIN) == LOW);  // наоборот - чтобы напечатать
        readFarSwitch();
    } else if (leafFar) {
        Serial.println("Режим «лист далеко»: пакеты прямо от листа не слышу, только через узел.");
    }
    gateway.setListener(onGateway);
    gateway.begin();

    wifiLink.begin(WIFI_SSID, WIFI_PASSWORD, SERVER_URL);
    usbLink.begin(DEVICE_ID);
    if (wifiLink.configured())
        Serial.printf("Подключаюсь к Wi-Fi «%s», сервер %s\n", WIFI_SSID, SERVER_URL);
    else
        Serial.println("Wi-Fi не настроен (нет secrets.h) - связь с сервером по USB-кабелю.");
    Serial.printf("Радио готово: %.1f МГц, SF%u, %d дБм. Нажмите BOOT - отправить тестовый пакет.\n",
                  cfg.frequencyMHz, (unsigned)cfg.spreadingFactor, cfg.txPowerDbm);
}

void loop() {
    mesh.loop();
    led.loop();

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

    if (millis() - lastScreenMs >= 1000) {
        lastScreenMs = millis();
        drawScreen();
    }

    readFarSwitch();

    const bool button = digitalRead(kPinsDefault.button);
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
