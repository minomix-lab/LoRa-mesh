// Node - сетевой узел: передаёт дальше каждый новый пакет сети один раз.
//
// Прошейте этим скетчем несколько плат LilyGo T3S3 SX1262, у каждой
// свой DEVICE_ID (1, 2, 3...). Монитор порта - скорость 115200.
// Плата печатает каждое событие:
//   принят пакет 1:17, RSSI -50 - жду паузу и передам дальше
//   передал дальше 1:17 (осталось прыжков 3)
//   повтор 1:17, не передаю
// и раз в 30 секунд - счётчики.
// Кнопка BOOT - отправить свой тестовый пакет замеров.
// Не держите BOOT при включении: плата уйдёт в режим загрузки прошивки.

#include <LoRaMesh.h>

#if defined(ARDUINO_LILYGO_T3S3_SX1262) && !ARDUINO_USB_CDC_ON_BOOT
#error "Включите Инструменты - USB CDC On Boot - Enabled"
#endif

using namespace loramesh;

// ---- Настройки этой платы ----
const uint16_t DEVICE_ID = 1;     // у каждой платы свой: 1, 2, 3...
const int8_t TX_POWER_DBM = -9;   // -9 - самая слабая (для проверки на столе); в сети - 14
// Только для проверки на столе: true - плата не слышит пакеты, пришедшие
// прямо от отправителя, а только переданные кем-то дальше. Так плата
// «стоит далеко», даже если лежит рядом. В настоящей сети - false.
const bool SIMULATE_FAR = false;

Config makeConfig() {
    Config c;
    c.deviceId = DEVICE_ID;
    c.txPowerDbm = TX_POWER_DBM;
    return c;
}

LoRaMesh mesh(makeConfig());

bool lastButton = HIGH;
uint32_t lastStatsMs = 0;
int16_t testValue = 0;

void blink() {
    digitalWrite(kPinsT3S3.led, HIGH);
    delay(20);
    digitalWrite(kPinsT3S3.led, LOW);
}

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
    blink();
}

// События затопления.
void onForward(ForwardEvent e, const Header& h, void*) {
    switch (e) {
        case ForwardEvent::Forwarded:
            Serial.printf("передал дальше %u:%u (осталось прыжков %u)\n", h.device, h.seq, h.hops);
            break;
        case ForwardEvent::OwnSent:
            Serial.printf("отправил свой пакет %u:%u\n", h.device, h.seq);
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

void setup() {
    Serial.begin(115200);
    while (!Serial && millis() < 3000) {
    }
    pinMode(kPinsT3S3.button, INPUT_PULLUP);
    pinMode(kPinsT3S3.led, OUTPUT);

    Serial.println();
    Serial.printf("Node: сетевой узел %u\n", DEVICE_ID);
    if (!mesh.begin()) {
        Serial.printf("ОШИБКА: радио не отвечает, код %d\n", mesh.radioError());
        while (true) {
            blink();
            delay(200);
        }
    }
    mesh.onPacket(onPacket);
    mesh.onForwardEvent(onForward);
    if (SIMULATE_FAR) {
        mesh.setRxFilter(farFilter);
        Serial.println("Режим «стою далеко»: пакеты прямо от отправителя не слышу.");
    }
    Serial.printf("Радио готово: %.1f МГц, %d дБм. Нажмите BOOT - отправить тестовый пакет.\n",
                  mesh.config().frequencyMHz, mesh.config().txPowerDbm);
}

void loop() {
    mesh.loop();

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
