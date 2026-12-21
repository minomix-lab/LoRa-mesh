// Node - сетевой узел: передаёт дальше каждый новый пакет сети один раз.
//
// Прошейте этим скетчем несколько плат LilyGo T3S3 SX1262, у каждой
// свой DEVICE_ID (1, 2, 3...). Монитор порта - скорость 115200.
// Подходит и ESP8266 с модулем SX1276 (Инструменты - Плата - «NodeMCU 1.0
// (ESP-12E Module)»): радио и выводы скетч берёт сам (kPinsDefault в
// config.h, выводы - проверить по плате самотестом ESP8266_SX1276_SelfTest).
// У ESP8266 кнопка BOOT называется FLASH, экрана нет, светодиод - синий на
// модуле, а меньше 2 дБм модуль SX1276 не умеет (вместо -9 будет 2).
// Плата печатает каждое событие:
//   принят пакет 1:17, RSSI -50 - жду паузу и передам дальше
//   передал дальше 1:17 (осталось прыжков 3)
//   повтор 1:17, не передаю
// и раз в 30 секунд - счётчики.
// Кнопка BOOT - отправить свой тестовый пакет замеров.
//
// Экран (раз в секунду): номер узла, сколько работает, принято, передано
// дальше, своих пакетов, повторов, последний пакет и сила его сигнала,
// доля эфира за час. Нет экрана - всё работает, просто без картинки.
// Светодиод: короткая вспышка - принят пакет; две вспышки - узел сам
// передал пакет в эфир (дальше или свой).
// Не держите BOOT при включении: плата уйдёт в режим загрузки прошивки.

#include <LoRaMesh.h>
#include <status_screen.h>

#if defined(ARDUINO_LILYGO_T3S3_SX1262) && !ARDUINO_USB_CDC_ON_BOOT
#error "Включите Инструменты - USB CDC On Boot - Enabled"
#endif

using namespace loramesh;

// ---- Настройки этой платы ----
const uint16_t DEVICE_ID = 1;     // у каждой платы свой: 1, 2, 3...
// Дальность: true - SF10 и 14 дБм, как в примерах Leaf и Gateway (должно
// совпадать у всех плат сети, иначе они не слышат друг друга); false -
// SF7 и -9 дБм (самая слабая, для проверки на столе).
const bool LONG_RANGE = true;
const int8_t TX_POWER_DBM = LONG_RANGE ? 14 : -9;
// Только для проверки на столе: true - плата не слышит пакеты, пришедшие
// прямо от отправителя, а только переданные кем-то дальше. Так плата
// «стоит далеко», даже если лежит рядом. В настоящей сети - false.
const bool SIMULATE_FAR = false;

Config makeConfig() {
    Config c;
    c.deviceId = DEVICE_ID;
    c.txPowerDbm = TX_POWER_DBM;
    if (LONG_RANGE) {
        c.spreadingFactor = 10;  // как у Leaf и Gateway
        c.ackWaitMs = 2000;
    }
    return c;
}

LoRaMesh mesh(makeConfig());
StatusScreen screen;
StatusLed led(kPinsDefault.led, kPinsDefault.ledActiveLow);

bool lastButton = HIGH;
uint32_t lastStatsMs = 0;
int16_t testValue = 0;
uint32_t lastScreenMs = 0;
// Последний принятый пакет - для экрана.
bool haveLast = false;
uint16_t lastDevice = 0, lastSeq = 0;
int16_t lastRssi = 0;
float lastSnr = 0;

// Пакет принят радио.
void onPacket(const ReceivedPacket& p, void*) {
    const Header& h = p.header;
    switch (p.result) {
        case RxResult::Queued:
            Serial.printf("принят пакет %u:%u, RSSI %d - жду паузу и передам дальше\n", h.device,
                          h.seq, p.rssi);
            break;
        case RxResult::LastHop:
            Serial.printf("принят пакет %u:%u, RSSI %d - прыжки кончились, дальше не передаю\n",
                          h.device, h.seq, p.rssi);
            break;
        case RxResult::Duplicate:
            Serial.printf("повтор %u:%u, не передаю\n", h.device, h.seq);
            break;
        case RxResult::QueueFull:
            Serial.printf("принят пакет %u:%u, но очередь полна - не передаю\n", h.device, h.seq);
            break;
        case RxResult::Foreign:
            Serial.printf("пакет чужой сети, выброшен (RSSI %d)\n", p.rssi);
            break;
        case RxResult::Malformed:
            Serial.printf("странный пакет длиной %u, выброшен\n", (unsigned)p.len);
            break;
    }
    if (p.result != RxResult::Malformed && p.result != RxResult::Foreign) {
        haveLast = true;
        lastDevice = h.device;
        lastSeq = h.seq;
    }
    lastRssi = p.rssi;
    lastSnr = mesh.stats().lastSnr;
    led.blink(1);  // экран здесь не трогаем: он обновится в loop()
}

// События затопления.
void onForward(ForwardEvent e, const Header& h, void*) {
    switch (e) {
        case ForwardEvent::Forwarded:
            Serial.printf("передал дальше %u:%u (осталось прыжков %u)\n", h.device, h.seq, h.hops);
            led.blink(2);
            break;
        case ForwardEvent::OwnSent:
            Serial.printf("отправил свой пакет %u:%u\n", h.device, h.seq);
            led.blink(2);
            break;
        case ForwardEvent::Cancelled:
            Serial.printf("соседи уже передали %u:%u, отменяю свою передачу\n", h.device, h.seq);
            break;
        case ForwardEvent::ChannelBusy:
            Serial.println("канал занят, подожду");
            break;
        case ForwardEvent::CadGaveUp:
            Serial.println("канал долго занят, передача отложена");
            break;
        case ForwardEvent::AirtimeDeferred:
            Serial.println("превышена доля эфира, передача отложена");
            break;
        case ForwardEvent::Expired:
            Serial.printf("пакет %u:%u слишком долго ждал, выброшен\n", h.device, h.seq);
            break;
        case ForwardEvent::QueueFull:
            Serial.println("очередь передач полна");
            break;
        case ForwardEvent::TxError:
            Serial.printf("ОШИБКА передачи, код %d\n", mesh.radioError());
            break;
    }
}

// Фильтр «стою далеко»: пакет со счётчиком прыжков H_нач пришёл прямо от отправителя.
bool farFilter(const uint8_t* data, size_t len, int16_t, void*) {
    Header h;
    if (!decodeHeader(data, len, h)) return true;
    return h.hops < mesh.config().initialHops;
}

void sendTestPacket() {
    DataPacketWriter w;
    // Время замера пока неизвестно (0); один датчик с кодом 1, значение растёт.
    w.begin(mesh.newHeader(PacketType::Data), kBatteryMains, 0, 60, 1);
    const int32_t value = testValue++;
    w.addSensor(1, 2, &value);
    if (mesh.send(w.data(), w.size()))
        Serial.println("свой тестовый пакет поставлен в очередь");
    else
        Serial.println("ОШИБКА: свой пакет не поставлен");
}

void printStats() {
    const Node::Stats& s = mesh.stats();
    const Forwarder::Stats& f = mesh.forwardStats();
    Serial.printf(
        "-- счётчики: принято %lu, передано дальше %lu, своих %lu, повторов %lu, "
        "прыжки кончились %lu, чужих %lu, странных %lu, испорченных %lu, канал занят %lu, "
        "эфир за час %lu мс из %lu\n",
        (unsigned long)s.radioPackets, (unsigned long)f.forwarded, (unsigned long)f.ownSent,
        (unsigned long)f.duplicates, (unsigned long)f.lastHop, (unsigned long)f.foreign,
        (unsigned long)f.malformed, (unsigned long)mesh.crcErrors(), (unsigned long)f.channelBusy,
        (unsigned long)mesh.node().forwarder().airtime().used(millis()),
        (unsigned long)mesh.node().forwarder().airtime().budget());
}

// Экран: 8 строк по 21 знаку. Вызывается не чаще раза в секунду и не
// из приёма пакета - чтобы не задерживать радио.
void drawScreen() {
    const Node::Stats& s = mesh.stats();
    const Forwarder::Stats& f = mesh.forwardStats();
    const uint32_t up = millis() / 1000;
    const uint32_t used = mesh.node().forwarder().airtime().used(millis());
    const uint32_t budget = mesh.node().forwarder().airtime().budget();
    const uint32_t permille = budget ? used * 1000 / budget : 0;  // доля бюджета, в десятых процента
    screen.clear();
    screen.line(0, "Узел %u  %d дБм", DEVICE_ID, mesh.config().txPowerDbm);
    screen.line(1, "работает %lu:%02lu:%02lu", (unsigned long)(up / 3600),
                (unsigned long)(up / 60 % 60), (unsigned long)(up % 60));
    screen.line(2, "принято    %lu", (unsigned long)s.radioPackets);
    screen.line(3, "передал    %lu", (unsigned long)f.forwarded);
    screen.line(4, "своих %lu повтор %lu", (unsigned long)f.ownSent, (unsigned long)f.duplicates);
    if (haveLast) screen.line(5, "последний %u:%u", lastDevice, lastSeq);
    else screen.line(5, "пакетов ещё не было");
    if (s.radioPackets > 0) screen.line(6, "RSSI %d SNR %.1f", lastRssi, lastSnr);
    screen.line(7, "эфир %lu.%lu%% бюджета", (unsigned long)(permille / 10),
                (unsigned long)(permille % 10));
    screen.show();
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
    Serial.printf("Node: сетевой узел %u\n", DEVICE_ID);
    if (screen.begin()) {
        screen.line(0, "Узел %u", DEVICE_ID);
        screen.line(1, "запускаю радио...");
        screen.show();
    } else {
        Serial.println("Экрана нет - работаю без него.");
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
    if (SIMULATE_FAR) {
        mesh.setRxFilter(farFilter);
        Serial.println("Режим «стою далеко»: пакеты прямо от отправителя не слышу.");
    }
    Serial.printf("Радио готово: %.1f МГц, SF%u, %d дБм. Нажмите BOOT - отправить тестовый пакет.\n",
                  mesh.config().frequencyMHz, (unsigned)mesh.config().spreadingFactor,
                  mesh.config().txPowerDbm);
#if defined(ESP8266)
    Serial.printf("ESP8266: радио SX1276, мощность на деле %d дБм, свободно памяти %u байт.\n",
                  mesh.radio().actualPowerDbm(), (unsigned)ESP.getFreeHeap());
#endif
}

void loop() {
    mesh.loop();
    led.loop();

    if (millis() - lastScreenMs >= 1000) {
        lastScreenMs = millis();
        drawScreen();
    }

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
