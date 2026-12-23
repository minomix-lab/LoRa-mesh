// StandNode - сетевой узел для выставочного стенда: то же, что пример
// Node (передаёт дальше каждый новый пакет сети один раз), и ещё сам
// меряет температуру, влажность и давление воздуха, свет и влажность почвы
// (что подключено) и раз в SEND_PERIOD_S секунд отправляет замеры на сервер. Так видно, что
// узел от сети - тоже устройство с датчиками, а не только ретранслятор.
//
// Подключение (любой датчик можно не подключать):
//  - BME280 (или BMP280 - без влажности): VCC - 3V3, GND - GND, SDA - 42,
//    SCL - 41; не нужен - AIR_SENSOR = false;
//  - фоторезистор: 3V3 - фоторезистор - вывод LIGHT_PIN - резистор 10 кОм - GND
//    (модуль с выводом AO: VCC - 3V3, GND - GND, AO - LIGHT_PIN; у многих
//    модулей больше света - меньше напряжение, тогда LIGHT_INVERT = true);
//  - ёмкостный датчик почвы: AOUT - SOIL_PIN, VCC - 3V3, GND - GND;
//  - большой светодиод (виден издалека): вывод EXT_LED_PIN - резистор
//    220-330 Ом - длинная ножка светодиода, короткая - GND;
//  - кнопка «отправить сейчас»: вывод BUTTON_PIN - кнопка - GND
//    (кнопка BOOT на плате делает то же).
// Коды датчиков: 1 температура, 2 влажность, 3 давление, 65 свет, %, и
// 64 влажность почвы, % (64 и 65 - коды разработчика).
//
// Монитор порта - 115200. Экран и светодиод - как в примере Node.

#include <LoRaMesh.h>
#include <bme280.h>
#include <status_screen.h>

#if defined(ARDUINO_LILYGO_T3S3_SX1262) && !ARDUINO_USB_CDC_ON_BOOT
#error "Включите Инструменты - USB CDC On Boot - Enabled"
#endif

using namespace loramesh;

// ---- Настройки этой платы ----
const uint16_t DEVICE_ID = 1;     // у каждой платы свой: 1, 2, 3...
// Дальность (SF и мощность) - одна настройка на всю сеть: kLongRange в
// LoRaMesh/src/config.h. Поменяли - прошейте заново все платы.
// Датчики и кнопки стенда (-1 - не подключено).
const bool AIR_SENSOR = true;       // BME280 или BMP280
const int8_t AIR_SDA = 42;
const int8_t AIR_SCL = 41;
const int8_t LIGHT_PIN = 15;
const bool LIGHT_INVERT = false;
const int8_t SOIL_PIN = -1;
const uint16_t SOIL_DRY_MV = 2500;  // датчик почвы в воздухе
const uint16_t SOIL_WET_MV = 1100;  // в воде
const int8_t EXT_LED_PIN = 40;      // ничего не подключено - не мешает
const int8_t BUTTON_PIN = 39;       // ничего не подключено - не мешает
const uint32_t SEND_PERIOD_S = 20;  // свои замеры раз в 20 с
// Только для проверки на столе: true - плата не слышит пакеты, пришедшие
// прямо от отправителя, а только переданные кем-то дальше. Так плата
// «стоит далеко», даже если лежит рядом. В настоящей сети - false.
const bool SIMULATE_FAR = false;

Config makeConfig() {
    Config c;
    c.deviceId = DEVICE_ID;
    applyRange(c);
    return c;
}

LoRaMesh mesh(makeConfig());
StatusScreen screen;
Bme280 env;
Bme280::Reading air;                    // последний замер воздуха
bool haveAir = false;
StatusLed led(kPinsT3S3.led);
StatusLed extLed(EXT_LED_PIN);
uint32_t lastOwnMs = 0;
bool lastExtButton = HIGH;
int32_t lastLight = -1, lastSoil = -1;  // для экрана, -1 - нет значения

bool lastButton = HIGH;
uint32_t lastStatsMs = 0;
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
    extLed.blink(1);
}

// События затопления.
void onForward(ForwardEvent e, const Header& h, void*) {
    switch (e) {
        case ForwardEvent::Forwarded:
            Serial.printf("передал дальше %u:%u (осталось прыжков %u)\n", h.device, h.seq, h.hops);
            led.blink(2);
            extLed.blink(3, 80, 80);  // передал дальше - три заметные вспышки
            break;
        case ForwardEvent::Repeated:
            Serial.printf("сосед не передал %u:%u дальше - повторяю\n", h.device, h.seq);
            break;
        case ForwardEvent::OwnSent:
            Serial.printf("отправил свой пакет %u:%u\n", h.device, h.seq);
            led.blink(2);
            extLed.blink(1, 400);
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

int32_t soilPercent(uint32_t mv) {
    if (mv >= SOIL_DRY_MV) return 0;
    if (mv <= SOIL_WET_MV) return 100;
    return static_cast<int32_t>((SOIL_DRY_MV - mv) * 100 / (SOIL_DRY_MV - SOIL_WET_MV));
}

// Свои замеры: воздух, свет и почва, по одному замеру, время - сетевое (если узел
// его знает, иначе 0 - сервер поставит время приёма).
void sendOwnMeasurement(const char* why) {
    int32_t light = 0, soil = 0;
    bool haveLight = false, haveSoil = false;
    if (LIGHT_PIN >= 0) {
        const uint32_t mv = analogReadMilliVolts(LIGHT_PIN);
        light = static_cast<int32_t>(mv * 100 / 3100);
        if (light > 100) light = 100;
        if (LIGHT_INVERT) light = 100 - light;
        haveLight = true;
        Serial.printf("свет: %lu мВ = %ld %%\n", (unsigned long)mv, (long)light);
    }
    if (SOIL_PIN >= 0) {
        const uint32_t mv = analogReadMilliVolts(SOIL_PIN);
        haveSoil = mv > 300;  // меньше - датчик не подключён
        soil = soilPercent(mv);
        Serial.printf("почва: %lu мВ = %ld %%\n", (unsigned long)mv, (long)soil);
    }
    haveAir = AIR_SENSOR && env.read(air);
    if (haveAir) {
        Serial.printf("воздух: %.2f °C, ", air.tempC100 / 100.0);
        if (air.hasHumidity) Serial.printf("%.2f %%, ", air.humidity100 / 100.0);
        Serial.printf("%.1f гПа\n", air.pressurePa / 100.0);
    } else if (AIR_SENSOR) {
        Serial.println("датчик воздуха не отвечает: отправляю «нет значения»");
    }
    lastLight = haveLight ? light : -1;
    lastSoil = haveSoil ? soil : -1;
    if (!AIR_SENSOR && !haveLight && SOIL_PIN < 0) return;  // нечего слать

    DataPacketWriter w;
    const uint32_t t = mesh.node().hasTime() ? mesh.node().unixTime() : 0;
    w.begin(mesh.newHeader(PacketType::Data), kBatteryMains, t, SEND_PERIOD_S, 1);
    if (AIR_SENSOR) {
        const int32_t temp = air.tempC100, hum = air.humidity100, press = (air.pressurePa + 5) / 10;
        const bool haveHum = haveAir && air.hasHumidity;
        w.addSensor(1, 2, &temp, &haveAir);
        w.addSensor(2, 2, &hum, &haveHum);
        w.addSensor(3, 2, &press, &haveAir);
    }
    if (LIGHT_PIN >= 0) w.addSensor(65, 1, &light, &haveLight);
    if (SOIL_PIN >= 0) w.addSensor(64, 1, &soil, &haveSoil);
    if (mesh.send(w.data(), w.size()))
        Serial.printf("свои замеры (%s) поставлены в очередь\n", why);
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
    if (lastLight >= 0 || lastSoil >= 0) {
        char l[16] = "--", p[16] = "--";
        if (lastLight >= 0) snprintf(l, sizeof(l), "%ld%%", (long)lastLight);
        if (lastSoil >= 0) snprintf(p, sizeof(p), "%ld%%", (long)lastSoil);
        screen.line(1, "свет %s почва %s", l, p);  // вместо «работает»
    }
    if (haveAir) {
        if (air.hasHumidity)
            screen.line(1, "%.1f°C %lu%% %luгПа", air.tempC100 / 100.0, (unsigned long)(air.humidity100 / 100),
                        (unsigned long)(air.pressurePa / 100));
        else
            screen.line(1, "%.1f°C %luгПа", air.tempC100 / 100.0, (unsigned long)(air.pressurePa / 100));
    }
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
    pinMode(kPinsT3S3.button, INPUT_PULLUP);
    if (BUTTON_PIN >= 0) pinMode(BUTTON_PIN, INPUT_PULLUP);
    led.begin();
    extLed.begin();
    if (LIGHT_PIN >= 0) analogSetPinAttenuation(LIGHT_PIN, ADC_11db);
    if (SOIL_PIN >= 0) analogSetPinAttenuation(SOIL_PIN, ADC_11db);

    Serial.println();
    Serial.printf("StandNode: сетевой узел %u, свои замеры раз в %lu с\n", DEVICE_ID,
                  (unsigned long)SEND_PERIOD_S);
    if (screen.begin()) {
        screen.line(0, "Узел %u", DEVICE_ID);
        screen.line(1, "запускаю радио...");
        screen.show();
    } else {
        Serial.printf("Экрана нет (%s) - работаю без него.\n", screen.problem());
    }
    if (AIR_SENSOR) {
        if (env.begin(AIR_SDA, AIR_SCL)) Serial.printf("датчик воздуха: %s, адрес 0x%02X\n", env.name(), env.address());
        else Serial.println("датчик воздуха BME280/BMP280 не найден - проверьте провода");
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
    Serial.printf("Радио готово: %.1f МГц, %d дБм. Нажмите BOOT - отправить свои замеры.\n",
                  mesh.config().frequencyMHz, mesh.config().txPowerDbm);
}

void loop() {
    mesh.loop();
    led.loop();
    extLed.loop();

    if (millis() - lastOwnMs >= SEND_PERIOD_S * 1000) {
        lastOwnMs = millis();
        sendOwnMeasurement("по расписанию");
    }
    if (BUTTON_PIN >= 0) {
        const bool b = digitalRead(BUTTON_PIN);
        if (lastExtButton == HIGH && b == LOW) {
            sendOwnMeasurement("кнопка");
            delay(50);
        }
        lastExtButton = b;
    }

    if (millis() - lastScreenMs >= 1000) {
        lastScreenMs = millis();
        drawScreen();
    }

    const bool button = digitalRead(kPinsT3S3.button);
    if (lastButton == HIGH && button == LOW) {
        sendOwnMeasurement("кнопка BOOT");
        delay(50);  // дребезг контактов
    }
    lastButton = button;

    if (millis() - lastStatsMs >= 30000) {
        lastStatsMs = millis();
        printStats();
    }
}
