// Leaf - лист сети: живёт от батареи, просыпается, делает замер, копит
// замеры и время от времени отправляет их в сеть, а потом снова спит.
//
// Плата LilyGo T3S3 SX1262. Монитор порта - скорость 115200.
// Подходит и ESP8266 с модулем SX1276 (Инструменты - Плата - «NodeMCU 1.0
// (ESP-12E Module)»), радио и выводы скетч берёт сам. Отличия ESP8266:
// экрана нет; в памяти во сне 16 замеров, а не 64; для настоящего сна
// (REAL_SLEEP = true) GPIO16 (D0) соединить проводом с RST - иначе плата
// не проснётся; сон дольше ~3,5 ч идёт частями; счётчик «доставлено N из M»
// после настоящего сна у ESP8266 начинается заново.
// Для показа замер раз в 10 с, отправка раз в 60 с (при LONG_RANGE -
// раз в 5 и раз в 20 с, см. ниже). Датчиков нет -
// значения выдуманные: температура 20-25 °C, влажность 40-60 %; иногда
// «датчик влажности не ответил» - в пакет идёт отметка «нет значения».
//
// Каждое пробуждение плата печатает:
//   -- пробуждение 7 (после сна), время 14:15:30 (точное), в памяти 3 замера
//   замер: температура 23,45 °C, влажность 46,20 %
//   отправил пакет 1234 ... подтверждение: замеры доставлены
//   сплю 9,8 с
//
// REAL_SLEEP: false - «сон понарошку»: плата не засыпает, а ждёт, поэтому
// монитор порта всё время на связи (для проверки на столе). true -
// настоящий глубокий сон: USB на время сна пропадает, монитор порта
// показывает только обрывки, а замеры видно в окне заглушки сервера.
// Ток во сне мерить только с true.
//
// Экран (каждое пробуждение): номер листа и пробуждения, время, последний
// замер, сколько замеров в памяти, итог последнего сеанса, заряд, на
// сколько засыпаю. Нет экрана - всё работает, просто без картинки.
// Светодиод: короткая вспышка - проснулся; две вспышки - замеры доставлены;
// одна долгая (полсекунды) - сеанс не удался (никто не ответил, канал
// занят, ошибка радио, нет пути к шлюзу).
//
// LONG_RANGE - проверка дальности (лист носят, шлюз стоит у компьютера):
// мощность 14 дБм = 25 мВт - предел для полосы 868,7-869,2 МГц;
// SF10 вместо SF7 - каждый пакет передаётся примерно вшестеро дольше, зато
// приёмник разбирает сигнал на ~7,5 дБ слабее (дальность больше примерно
// в 2-2,5 раза); окно ожидания ответа 2 с вместо 0,4 с - ответ шлюза тоже
// идёт дольше. Отправка раз в 20 с: даже три попытки подряд (лист вне
// зоны) занимают меньше 10 % эфира - это тоже требование для полосы.
// На экране внизу - сколько сеансов удалось из скольких. Должен совпадать
// с LONG_RANGE в примере Gateway.

#include <LoRaMesh.h>
#include <status_screen.h>

#if defined(ARDUINO_LILYGO_T3S3_SX1262) && !ARDUINO_USB_CDC_ON_BOOT
#error "Включите Инструменты - USB CDC On Boot - Enabled"
#endif

using namespace loramesh;

// ---- Настройки этой платы ----
const uint16_t DEVICE_ID = 1;    // у каждой платы свой: 1, 2, 3...
// Дальность: true - SF10 и 14 дБм (см. выше), false - обычные настройки:
// SF7, -9 дБм для стола.
const bool LONG_RANGE = true;
const int8_t TX_POWER_DBM = LONG_RANGE ? 14 : -9;  // 14 дБм = 25 мВт - разрешённый предел
const bool REAL_SLEEP = false;   // см. выше
// Аккумулятор подключён к плате? false - заряд «неизвестен» (П-04).
// Без аккумулятора, от USB, плата меряет на этом выводе случайное
// напряжение и может решить, что батарея села, - тогда радио не включится.
const bool HAVE_BATTERY = false;
// Иногда (примерно раз в 8 замеров) датчик влажности «не отвечает» (В-19).
const bool SIMULATE_SENSOR_FAILURE = true;
// Экран тратит ток: пока он показывает картинку, это несколько мА, и при
// настоящем сне тоже - картинка остаётся, экран продолжает её рисовать.
// Для замера тока во сне поставьте false: экран будет погашен (уснёт).
const bool SHOW_SCREEN = true;

// Датчики: коды из «Формата бинарного пакета» и ширина значения в байтах.
const uint16_t SENSOR_CODES[] = {1, 2};  // 1 - температура (0,01 °C), 2 - влажность (0,01 %)
const uint8_t SENSOR_WIDTHS[] = {2, 2};

// Заряд: на T3S3 аккумулятор подключён к выводу 1 через делитель пополам.
uint16_t readBatteryMv() {
#if defined(ESP32)
    return static_cast<uint16_t>(analogReadMilliVolts(kPinsDefault.batteryAdc) * 2);
#else
    return 0;  // ESP8266: делитель на A0 у каждой платы свой - заряд неизвестен
#endif
}

Config makeConfig() {
    Config c;
    c.deviceId = DEVICE_ID;
    c.txPowerDbm = TX_POWER_DBM;
    c.measurePeriodMs = LONG_RANGE ? 5000 : 10000;  // T_зам для показа (по умолчанию 60 с)
    c.sendPeriodMs = LONG_RANGE ? 20000 : 60000;    // T_отпр для показа (по умолчанию 5 мин)
    if (LONG_RANGE) {
        c.spreadingFactor = 10;
        c.ackWaitMs = 2000;
    }
    if (HAVE_BATTERY) c.readBatteryMv = readBatteryMv;
    return c;
}

LoRaMeshLeaf leaf(makeConfig());
StatusScreen screen;
StatusLed led(kPinsDefault.led, kPinsDefault.ledActiveLow);

// Для экрана: последний замер и итог последнего сеанса. RTC_DATA_ATTR -
// в памяти, которая не стирается в глубоком сне (иначе после настоящего
// сна всё начиналось бы с нуля). У ESP8266 такой памяти нет - обычная.
#ifndef RTC_DATA_ATTR
#define RTC_DATA_ATTR
#endif
RTC_DATA_ATTR int32_t lastValues[2] = {0, 0};
RTC_DATA_ATTR uint16_t lastPresent = 0;  // 0 - замеров ещё не было
RTC_DATA_ATTR int8_t lastSession = -1;   // -1 - сеансов ещё не было
// Сколько сеансов с замерами было и сколько из них доставлено.
RTC_DATA_ATTR uint32_t sessionsTried = 0, sessionsOk = 0;

// Выдуманные датчики: значение медленно гуляет в своих пределах.
// Номер пробуждения перемешивается, чтобы значения не повторялись.
// Случайное число от аппаратного генератора платы.
uint32_t boardRandom() {
#if defined(ESP8266)
    return ESP.random();
#else
    return esp_random();
#endif
}

int32_t fakeValue(int32_t lo, int32_t hi, uint32_t salt) {
    const uint32_t r = boardRandom() ^ (salt * 2654435761UL);
    return lo + static_cast<int32_t>(r % static_cast<uint32_t>(hi - lo + 1));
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
    } else if (lastPresent & 0x2) {
        screen.line(2, "%ld.%02ld°C  %ld.%02ld%%", (long)(lastValues[0] / 100),
                    (long)(lastValues[0] % 100), (long)(lastValues[1] / 100),
                    (long)(lastValues[1] % 100));
    } else {
        screen.line(2, "%ld.%02ld°C  влажн. --", (long)(lastValues[0] / 100),
                    (long)(lastValues[0] % 100));
    }
    screen.line(3, "в памяти %u замеров", (unsigned)leaf.leaf().state().count());
    screen.line(4, "сеанс: %s",
                lastSession < 0 ? "ещё не было" : resultShort(static_cast<SessionResult>(lastSession)));
    const uint16_t mv = leaf.leaf().batteryMv();
    if (mv) screen.line(5, "заряд %u мВ", (unsigned)mv);
    else screen.line(5, "заряд неизвестен");
    screen.line(6, "%s", status);
    if (sessionsTried > 0)
        screen.line(7, "доставлено %lu из %lu", (unsigned long)sessionsOk, (unsigned long)sessionsTried);
    else
        screen.line(7, "сон %s", REAL_SLEEP ? "настоящий" : "понарошку");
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
    const bool afterSleep = espResetReason() == ResetReason::DeepSleep;
    const uint32_t waitMs = afterSleep ? 300 : 3000;
    while (!Serial && millis() < waitMs) {
    }
    led.begin();
    if (SHOW_SCREEN) {
        if (!screen.begin()) Serial.println("Экрана нет - работаю без него.");
    } else if (!afterSleep && screen.begin()) {
        screen.off();  // экран не нужен - погасить один раз при включении, он так и спит
    }
    leaf.setRealSleep(REAL_SLEEP);
    leaf.onEvent(onLeafEvent);
    leaf.onCommand(onCommand);
    if (!afterSleep) {
        Serial.println();
        Serial.printf("Leaf: лист %u, замер раз в %lu с, отправка раз в %lu с, сон %s\n", DEVICE_ID,
                      (unsigned long)(leaf.config().measurePeriodMs / 1000),
                      (unsigned long)(leaf.config().sendPeriodMs / 1000),
                      REAL_SLEEP ? "настоящий" : "понарошку (USB не пропадает)");
        Serial.printf("Радио: %.1f МГц, SF%u, %d дБм\n", leaf.config().frequencyMHz,
                      (unsigned)leaf.config().spreadingFactor, leaf.config().txPowerDbm);
    }
}

// Одно пробуждение. При настоящем сне loop выполняется один раз, потом
// плата засыпает и после сна начинает с setup; при сне понарошку loop
// просто повторяется.
void loop() {
    const LeafState::LoadResult load = leaf.begin();
    leaf.setSensors(SENSOR_CODES, SENSOR_WIDTHS, 2);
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
        const uint32_t salt = leaf.wakeCount();
        const int32_t values[2] = {fakeValue(2000, 2500, salt), fakeValue(4000, 6000, salt + 7)};
        uint16_t present = 0x3;  // оба датчика ответили
        if (SIMULATE_SENSOR_FAILURE && boardRandom() % 8 == 0) present = 0x1;  // влажность молчит
        // Датчик, выключенный командой 3, можно не опрашивать (экономия заряда).
        if (!leaf.sensorOn(1)) present &= ~0x2;
        if (!leaf.addMeasurement(values, present))
            Serial.println("буфер был полон - самый старый замер потерян (В-03)");
        Serial.printf("замер: температура %ld,%02ld °C, влажность ", (long)(values[0] / 100),
                      (long)(values[0] % 100));
        if (present & 0x2) Serial.printf("%ld,%02ld %%\n", (long)(values[1] / 100), (long)(values[1] % 100));
        else if (!leaf.sensorOn(1)) Serial.println("выключена командой");
        else Serial.println("нет значения (датчик не ответил)");
        lastValues[0] = values[0];
        lastValues[1] = values[1];
        lastPresent = present;
    }

    if (leaf.sendDue()) {
        Serial.printf("пора отправлять: %u замеров\n", (unsigned)leaf.leaf().state().count());
        drawScreen("отправляю замеры...");
        const SessionResult r = leaf.runSession();
        Serial.printf("сеанс: %s\n", resultName(r));
        lastSession = static_cast<int8_t>(r);
        if (r != SessionResult::NothingToSend && r != SessionResult::BatteryCritical) {
            ++sessionsTried;
            if (r == SessionResult::Delivered) ++sessionsOk;
        }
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
