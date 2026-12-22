// StandLeaf - лист сети для выставочного стенда: то же, что пример Leaf,
// но с настоящими датчиками вместо выдуманных значений.
//
// Датчики (любой можно не подключать - тогда в пакет идёт отметка
// «нет значения», а на сервере пустая клетка; так видно правило В-19):
//  - BME280 (температура, влажность, давление) или BMP280 (без влажности)
//    на своей шине I2C: SDA - вывод 40 (AIR_SDA), SCL - вывод 39 (AIR_SCL),
//    VCC - 3V3, GND - GND;
//  - ёмкостный датчик влажности почвы (Capacitive Soil Moisture Sensor
//    v1.2): AOUT - вывод SOIL_PIN, VCC - 3V3, GND - GND.
// Коды датчиков: 1 температура, 2 влажность, 3 давление (стандартные) и
// 64 влажность почвы, % (код разработчика: заглушка сервера его знает).
//
// Для показа замер раз в 10 с, отправка раз в 30 с: подышал на датчик или
// полил цветок - через полминуты видно в панели сервера.
//
// Калибровка датчика почвы: монитор порта печатает напряжение датчика при
// каждом замере («почва: 2480 мВ»). Подержите датчик в воздухе - это
// SOIL_DRY_MV, опустите в стакан воды до черты - SOIL_WET_MV.
//
// Остальное (сон понарошку, экран, светодиод, команды с сервера) - как в
// примере Leaf, см. его описание.

#include <LoRaMesh.h>
#include <status_screen.h>
#include <bme280.h>

#if defined(ARDUINO_LILYGO_T3S3_SX1262) && !ARDUINO_USB_CDC_ON_BOOT
#error "Включите Инструменты - USB CDC On Boot - Enabled"
#endif

using namespace loramesh;

// ---- Настройки этой платы ----
const uint16_t DEVICE_ID = 1;    // у каждой платы свой: 1, 2, 3...
// Дальность (SF и мощность) - одна настройка на всю сеть: kLongRange в
// LoRaMesh/src/config.h. Поменяли - прошейте заново все платы.
const bool REAL_SLEEP = false;   // см. выше
// Аккумулятор подключён к плате? false - заряд «неизвестен» (П-04).
// Без аккумулятора, от USB, плата меряет на этом выводе случайное
// напряжение и может решить, что батарея села, - тогда радио не включится.
const bool HAVE_BATTERY = false;
// Датчик почвы: вывод и калибровка (см. выше), например 16. -1 - датчика почвы нет.
const int8_t SOIL_PIN = -1;
// Датчик BME280/BMP280: выводы экрана (18, 17) на гребёнку не выведены.
const int8_t AIR_SDA = 40;
const int8_t AIR_SCL = 39;
const uint16_t SOIL_DRY_MV = 2500;  // в воздухе
const uint16_t SOIL_WET_MV = 1100;  // в воде
// Экран тратит ток: пока он показывает картинку, это несколько мА, и при
// настоящем сне тоже - картинка остаётся, экран продолжает её рисовать.
// Для замера тока во сне поставьте false: экран будет погашен (уснёт).
const bool SHOW_SCREEN = true;

// Датчики: коды из «Формата бинарного пакета» и ширина значения в байтах.
// 1 - температура (0,01 °C), 2 - влажность (0,01 %), 3 - давление (0,1 гПа),
// 64 - влажность почвы (1 %). Больше 16 датчиков лист не хранит (leafSensors).
const uint16_t SENSOR_CODES[] = {1, 2, 3, 64};
const uint8_t SENSOR_WIDTHS[] = {2, 2, 2, 1};
const uint8_t SENSOR_COUNT = SOIL_PIN >= 0 ? 4 : 3;  // без датчика почвы - только воздух

// Заряд: на T3S3 аккумулятор подключён к выводу 1 через делитель пополам.
uint16_t readBatteryMv() {
    return static_cast<uint16_t>(analogReadMilliVolts(kPinsT3S3.batteryAdc) * 2);
}

Config makeConfig() {
    Config c;
    c.deviceId = DEVICE_ID;
    applyRange(c);
    c.measurePeriodMs = 10000;  // T_зам для показа (по умолчанию 60 с)
    c.sendPeriodMs = 30000;     // T_отпр для показа (по умолчанию 5 мин)
    if (HAVE_BATTERY) c.readBatteryMv = readBatteryMv;
    return c;
}

LoRaMeshLeaf leaf(makeConfig());
StatusScreen screen;
Bme280 env;
StatusLed led(kPinsT3S3.led);

// Для экрана: последний замер и итог последнего сеанса. RTC_DATA_ATTR -
// в памяти, которая не стирается в глубоком сне (иначе после настоящего
// сна всё начиналось бы с нуля).
RTC_DATA_ATTR int32_t lastValues[4] = {0, 0, 0, 0};
RTC_DATA_ATTR uint16_t lastPresent = 0;  // 0 - замеров ещё не было
RTC_DATA_ATTR int8_t lastSession = -1;   // -1 - сеансов ещё не было

// Влажность почвы в процентах по напряжению датчика: сухо - 0, вода - 100.
// Чем мокрее, тем меньше напряжение.
int32_t soilPercent(uint32_t mv) {
    if (mv >= SOIL_DRY_MV) return 0;
    if (mv <= SOIL_WET_MV) return 100;
    return static_cast<int32_t>((SOIL_DRY_MV - mv) * 100 / (SOIL_DRY_MV - SOIL_WET_MV));
}

// Опрос датчиков. Бит i в present - есть значение i-го датчика.
// Выключенный командой 3 датчик не опрашиваем (бережём заряд).
uint16_t readSensors(int32_t values[4]) {
    uint16_t present = 0;
    Bme280::Reading r;
    if ((leaf.sensorOn(0) || leaf.sensorOn(1) || leaf.sensorOn(2)) && env.read(r)) {
        values[0] = r.tempC100;
        values[1] = static_cast<int32_t>(r.humidity100);
        values[2] = static_cast<int32_t>((r.pressurePa + 5) / 10);  // 0,1 гПа = 10 Па
        present |= 0x1 | 0x4;
        if (r.hasHumidity) present |= 0x2;
    }
    if (SOIL_PIN >= 0 && leaf.sensorOn(3)) {
        const uint32_t mv = analogReadMilliVolts(SOIL_PIN);
        Serial.printf("почва: %lu мВ (сухо %u, вода %u)\n", (unsigned long)mv, SOIL_DRY_MV, SOIL_WET_MV);
        // Совсем без датчика вывод «висит» около нуля - это не «вода», а «нет датчика».
        if (mv > 300) {
            values[3] = soilPercent(mv);
            present |= 0x8;
        }
    }
    for (uint8_t i = 0; i < SENSOR_COUNT; i++)
        if (!leaf.sensorOn(i)) present &= ~(1u << i);
    return present;
}

// Значение для печати: 2345 и 2 знака -> «23,45»; нет значения - «--».
void printValue(const char* name, int32_t v, uint8_t digits, const char* unit, bool have, bool on) {
    Serial.printf("%s ", name);
    if (!on) Serial.print("выключен командой");
    else if (!have) Serial.print("нет значения");
    else if (digits == 2) Serial.printf("%ld,%02ld %s", (long)(v / 100), (long)abs(v % 100), unit);
    else if (digits == 1) Serial.printf("%ld,%ld %s", (long)(v / 10), (long)abs(v % 10), unit);
    else Serial.printf("%ld %s", (long)v, unit);
}

const char* reasonName(ResetReason r) {
    switch (r) {
        case ResetReason::PowerOn: return "включение";
        case ResetReason::DeepSleep: return "после сна";
        case ResetReason::Brownout: return "ПРОСАДКА ПИТАНИЯ";
        case ResetReason::Other: return "перезагрузка";
    }
    return "?";
}

const char* loadName(LeafState::LoadResult r) {
    switch (r) {
        case LeafState::LoadResult::Restored: return "память цела";
        case LeafState::LoadResult::Empty: return "память пуста (первое включение)";
        case LeafState::LoadResult::Corrupted: return "память испорчена - начинаю с чистого листа";
        case LeafState::LoadResult::OtherVersion: return "память от другой версии - начинаю с чистого листа";
    }
    return "?";
}

const char* resultName(SessionResult r) {
    switch (r) {
        case SessionResult::Running: return "идёт";
        case SessionResult::Delivered: return "замеры доставлены";
        case SessionResult::KeptNoGateway: return "подтвердили, но пути к шлюзу нет - замеры храню";
        case SessionResult::NoAck: return "никто не ответил - замеры храню, отправлю позже";
        case SessionResult::ChannelBusy: return "канал долго занят - отправлю позже";
        case SessionResult::TxError: return "ОШИБКА радио";
        case SessionResult::BatteryCritical: return "батарея почти села - радио не включаю";
        case SessionResult::NothingToSend: return "нечего отправлять";
    }
    return "?";
}

// Итог сеанса коротко - для экрана (до 13 знаков после «сеанс: »).
const char* resultShort(SessionResult r) {
    switch (r) {
        case SessionResult::Running: return "идёт...";
        case SessionResult::Delivered: return "доставлено";
        case SessionResult::KeptNoGateway: return "нет шлюза";
        case SessionResult::NoAck: return "нет ответа";
        case SessionResult::ChannelBusy: return "канал занят";
        case SessionResult::TxError: return "ошибка радио";
        case SessionResult::BatteryCritical: return "батарея села";
        case SessionResult::NothingToSend: return "нечего слать";
    }
    return "?";
}

// Экран: 8 строк по 21 знаку. status - что плата делает сейчас.
void drawScreen(const char* status) {
    if (!SHOW_SCREEN) return;
    screen.clear();
    screen.line(0, "Лист %u  пробужд. %lu", DEVICE_ID, (unsigned long)leaf.wakeCount());
    const uint32_t sec = leaf.nowSec();
    if (leaf.timeExact()) {
        const uint32_t day = sec % 86400;  // время UTC
        screen.line(1, "время %02lu:%02lu:%02lu UTC", (unsigned long)(day / 3600),
                    (unsigned long)(day / 60 % 60), (unsigned long)(day % 60));
    } else {
        screen.line(1, "%lu с от вкл.", (unsigned long)sec);
    }
    if (lastPresent == 0) {
        screen.line(2, "замеров ещё не было");
    } else {
        char t[24] = "--", h[24] = "--", p[24] = "--", s[24] = "--";
        if (lastPresent & 0x1)
            snprintf(t, sizeof(t), "%ld.%ld°C", (long)(lastValues[0] / 100), (long)abs(lastValues[0] % 100 / 10));
        if (lastPresent & 0x2) snprintf(h, sizeof(h), "%ld%%", (long)((lastValues[1] + 50) / 100));
        if (lastPresent & 0x4) snprintf(p, sizeof(p), "%ldгПа", (long)((lastValues[2] + 5) / 10));
        if (lastPresent & 0x8) snprintf(s, sizeof(s), "%ld%%", (long)lastValues[3]);
        screen.line(2, "%s возд.%s", t, h);
        if (SOIL_PIN >= 0) screen.line(3, "%s почва %s", p, s);
        else screen.line(3, "%s", p);
    }
    screen.line(4, "в памяти %u, %s", (unsigned)leaf.leaf().state().count(),
                lastSession < 0 ? "ещё не было" : resultShort(static_cast<SessionResult>(lastSession)));
    const uint16_t mv = leaf.leaf().batteryMv();
    if (mv) screen.line(5, "заряд %u мВ", (unsigned)mv);
    else screen.line(5, "заряд неизвестен");
    screen.line(6, "%s", status);
    screen.line(7, "датчик: %s", env.name());
    screen.show();
}

void printTime(uint32_t sec, bool exact) {
    if (exact) {
        const uint32_t day = sec % 86400;  // время UTC
        Serial.printf("%02lu:%02lu:%02lu UTC (точное)", (unsigned long)(day / 3600),
                      (unsigned long)(day / 60 % 60), (unsigned long)(day % 60));
    } else {
        Serial.printf("%lu с от включения (точного нет)", (unsigned long)sec);
    }
}

void onLeafEvent(LeafEvent ev, uint32_t detail, void*) {
    switch (ev) {
        case LeafEvent::BatteryUnknown:
            Serial.println("заряд неизвестен: защита от разряда не работает (П-04)");
            break;
        case LeafEvent::BatteryLow:
            Serial.printf("батарея садится: %lu мВ - периоды вдвое длиннее (П-02)\n", (unsigned long)detail);
            break;
        case LeafEvent::BatteryCritical:
            if (detail == 0) Serial.println("перезагрузка из-за просадки питания - радио не включаю (П-06)");
            else Serial.printf("батарея почти села: %lu мВ - радио не включаю (П-03)\n", (unsigned long)detail);
            break;
        case LeafEvent::PacketSent:
            Serial.printf("отправил пакет %lu, жду подтверждения\n", (unsigned long)detail);
            break;
        case LeafEvent::ChannelBusy:
            Serial.printf("канал занят (%lu-й раз), подожду\n", (unsigned long)detail);
            break;
        case LeafEvent::Retry:
            Serial.printf("ответа нет, попытка %lu\n", (unsigned long)detail);
            break;
        case LeafEvent::Acked:
            Serial.printf("подтверждение на пакет %lu: замеры доставлены и стёрты\n", (unsigned long)detail);
            break;
        case LeafEvent::NoGateway:
            Serial.printf("подтверждение на пакет %lu, но пути к шлюзу нет\n", (unsigned long)detail);
            break;
        case LeafEvent::NoAck:
            Serial.printf("пакет %lu никто не подтвердил\n", (unsigned long)detail);
            break;
        case LeafEvent::TxError:
            Serial.printf("ОШИБКА радио, код %d\n", leaf.radioError());
            break;
        case LeafEvent::TimeSet:
            Serial.print("часы подведены по сети: ");
            printTime(detail, true);
            Serial.println();
            break;
        case LeafEvent::TimeInvalid:
            Serial.println("часы показывают время раньше 2026 года - считаю его неточным (Т-05)");
            break;
        case LeafEvent::TimeStale:
            Serial.printf("часы давно не подводили, могли уйти на %lu с - время неточное (Т-07)\n",
                          (unsigned long)detail);
            break;
        case LeafEvent::TimeJump:
            Serial.printf("часы ушли на %lu с - время замеров пересчитано (Т-06)\n", (unsigned long)detail);
            break;
        case LeafEvent::CommandDone:
            Serial.printf("команда %lu: %s\n", (unsigned long)(detail & 0xFFFF),
                          commandStatusName(static_cast<CommandStatus>(detail >> 16)));
            break;
        case LeafEvent::CommandRepeat:
            Serial.printf("команда %lu уже выполнялась - не выполняю, отправляю результат ещё раз (Н-05)\n",
                          (unsigned long)detail);
            break;
        case LeafEvent::ResultSent:
            Serial.printf("отправил результат команды %lu\n", (unsigned long)detail);
            break;
        case LeafEvent::MoreCommands:
            Serial.println("у соседа есть ещё команды - слушаю ещё (Н-06)");
            break;
    }
}

// Пришла команда: напечатать, какая. Выполняет её библиотека (false);
// свою команду (код от 64) программа выполнила бы здесь и вернула true.
bool onCommand(const Command& c, CommandReply&, void*) {
    Serial.printf("пришла команда %u: %s", c.id, commandName(c.code));
    uint32_t sec = 0;
    uint16_t sensor = 0;
    bool on = false;
    if ((c.code == CommandCode::SetSamplePeriod || c.code == CommandCode::SetSendPeriod) &&
        commandPeriodSec(c, sec))
        Serial.printf(" - %lu с (со следующего сна)", (unsigned long)sec);
    else if (c.code == CommandCode::SensorOnOff && commandSensor(c, sensor, on))
        Serial.printf(" - датчик %u %s", sensor, on ? "включить" : "выключить");
    else if (c.code == CommandCode::Reboot)
        Serial.print(" - перезагружусь, когда отправлю результат");
    Serial.println();
    return false;
}

void setup() {
    Serial.begin(115200);
    // После включения дать монитору порта подключиться; после сна не ждать
    // долго - каждая секунда бодрствования тратит батарею.
    const uint32_t waitMs = esp_reset_reason() == ESP_RST_DEEPSLEEP ? 300 : 3000;
    while (!Serial && millis() < waitMs) {
    }
    led.begin();
    if (SOIL_PIN >= 0) analogSetPinAttenuation(SOIL_PIN, ADC_11db);  // до ~3,1 В
    if (SHOW_SCREEN) {
        if (!screen.begin()) Serial.printf("Экрана нет (%s) - работаю без него.\n", screen.problem());
    } else if (esp_reset_reason() != ESP_RST_DEEPSLEEP && screen.begin()) {
        screen.off();  // экран не нужен - погасить один раз при включении, он так и спит
    }
    leaf.setRealSleep(REAL_SLEEP);
    leaf.onEvent(onLeafEvent);
    leaf.onCommand(onCommand);
    if (esp_reset_reason() != ESP_RST_DEEPSLEEP) {
        Serial.println();
        Serial.printf("StandLeaf: лист %u, замер раз в %lu с, отправка раз в %lu с, сон %s\n", DEVICE_ID,
                      (unsigned long)(leaf.config().measurePeriodMs / 1000),
                      (unsigned long)(leaf.config().sendPeriodMs / 1000),
                      REAL_SLEEP ? "настоящий" : "понарошку (USB не пропадает)");
    }
    // Датчик ищем при каждом запуске (после настоящего сна плата начинает с setup).
    if (env.begin(AIR_SDA, AIR_SCL)) {
        if (esp_reset_reason() != ESP_RST_DEEPSLEEP)
            Serial.printf("датчик воздуха: %s, адрес 0x%02X\n", env.name(), env.address());
    } else {
        Serial.println("датчик воздуха BME280/BMP280 не найден - температура, влажность и давление "
                       "пойдут как «нет значения»");
    }
}

// Одно пробуждение. При настоящем сне loop выполняется один раз, потом
// плата засыпает и после сна начинает с setup; при сне понарошку loop
// просто повторяется.
void loop() {
    const LeafState::LoadResult load = leaf.begin();
    leaf.setSensors(SENSOR_CODES, SENSOR_WIDTHS, SENSOR_COUNT);
    led.blinkNow(1, 30);  // проснулся

    Serial.printf("-- пробуждение %lu (%s), время ", (unsigned long)leaf.wakeCount(),
                  reasonName(leaf.resetReason()));
    printTime(leaf.nowSec(), leaf.timeExact());
    Serial.printf(", %s, в памяти %u замеров\n", loadName(load),
                  (unsigned)leaf.leaf().state().count());
    // Периоды могли поменять команды с сервера (они хранятся в памяти во сне).
    const uint32_t measureSec = leaf.leaf().state().measurePeriodMs() / 1000;
    const uint32_t sendSec = leaf.leaf().state().sendPeriodMs() / 1000;
    if (leaf.resetReason() != ResetReason::DeepSleep &&
        (measureSec != leaf.config().measurePeriodMs / 1000 || sendSec != leaf.config().sendPeriodMs / 1000))
        Serial.printf("периоды заданы командой с сервера: замер раз в %lu с, отправка раз в %lu с\n",
                      (unsigned long)measureSec, (unsigned long)sendSec);

    if (leaf.measureDue()) {
        int32_t values[4] = {0, 0, 0, 0};
        const uint16_t present = readSensors(values);
        if (!leaf.addMeasurement(values, present))
            Serial.println("буфер был полон - самый старый замер потерян (В-03)");
        Serial.print("замер: ");
        printValue("температура", values[0], 2, "°C", present & 0x1, leaf.sensorOn(0));
        printValue(", влажность", values[1], 2, "%", present & 0x2, leaf.sensorOn(1));
        printValue(", давление", values[2], 1, "гПа", present & 0x4, leaf.sensorOn(2));
        if (SOIL_PIN >= 0) printValue(", почва", values[3], 0, "%", present & 0x8, leaf.sensorOn(3));
        Serial.println();
        for (uint8_t i = 0; i < 4; i++) lastValues[i] = values[i];
        lastPresent = present ? present : 0x100;  // 0x100 - замер был, но все датчики молчат
    }

    if (leaf.sendDue()) {
        Serial.printf("пора отправлять: %u замеров\n", (unsigned)leaf.leaf().state().count());
        drawScreen("отправляю замеры...");
        const SessionResult r = leaf.runSession();
        Serial.printf("сеанс: %s\n", resultName(r));
        lastSession = static_cast<int8_t>(r);
        if (r == SessionResult::Delivered) led.blinkNow(2, 60, 150);  // доставлено
        else if (r != SessionResult::NothingToSend && r != SessionResult::BatteryCritical)
            led.blinkNow(1, 500);  // не удалось (при севшей батарее не мигаю - бережём заряд)
    }

    const uint32_t ms = leaf.leaf().sleepMs();
    Serial.printf("сплю %lu,%lu с\n", (unsigned long)(ms / 1000), (unsigned long)(ms % 1000 / 100));
    char status[32];
    snprintf(status, sizeof(status), "сплю %lu.%lu с", (unsigned long)(ms / 1000),
             (unsigned long)(ms % 1000 / 100));
    drawScreen(status);
    leaf.sleepUntilNext();
}
