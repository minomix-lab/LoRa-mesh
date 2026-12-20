// Leaf - лист сети: живёт от батареи, просыпается, делает замер, копит
// замеры и время от времени отправляет их в сеть, а потом снова спит.
//
// Плата LilyGo T3S3 SX1262. Монитор порта - скорость 115200.
// Для показа замер раз в 10 с, отправка раз в 60 с. Датчиков нет -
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

#include <LoRaMesh.h>

#if defined(ARDUINO_LILYGO_T3S3_SX1262) && !ARDUINO_USB_CDC_ON_BOOT
#error "Включите Инструменты - USB CDC On Boot - Enabled"
#endif

using namespace loramesh;

// ---- Настройки этой платы ----
const uint16_t DEVICE_ID = 1;    // у каждой платы свой: 1, 2, 3...
const int8_t TX_POWER_DBM = -9;  // -9 - самая слабая (для проверки на столе); в сети - 14
const bool REAL_SLEEP = false;   // см. выше
// Аккумулятор подключён к плате? false - заряд «неизвестен» (П-04).
// Без аккумулятора, от USB, плата меряет на этом выводе случайное
// напряжение и может решить, что батарея села, - тогда радио не включится.
const bool HAVE_BATTERY = false;
// Иногда (примерно раз в 8 замеров) датчик влажности «не отвечает» (В-19).
const bool SIMULATE_SENSOR_FAILURE = true;

// Датчики: коды из «Формата бинарного пакета» и ширина значения в байтах.
const uint16_t SENSOR_CODES[] = {1, 2};  // 1 - температура (0,01 °C), 2 - влажность (0,01 %)
const uint8_t SENSOR_WIDTHS[] = {2, 2};

// Заряд: на T3S3 аккумулятор подключён к выводу 1 через делитель пополам.
uint16_t readBatteryMv() {
    return static_cast<uint16_t>(analogReadMilliVolts(kPinsT3S3.batteryAdc) * 2);
}

Config makeConfig() {
    Config c;
    c.deviceId = DEVICE_ID;
    c.txPowerDbm = TX_POWER_DBM;
    c.measurePeriodMs = 10000;  // T_зам для показа (по умолчанию 60 с)
    c.sendPeriodMs = 60000;     // T_отпр для показа (по умолчанию 5 мин)
    if (HAVE_BATTERY) c.readBatteryMv = readBatteryMv;
    return c;
}

LoRaMeshLeaf leaf(makeConfig());

// Выдуманные датчики: значение медленно гуляет в своих пределах.
// Номер пробуждения перемешивается, чтобы значения не повторялись.
int32_t fakeValue(int32_t lo, int32_t hi, uint32_t salt) {
    const uint32_t r = esp_random() ^ (salt * 2654435761UL);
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
    }
}

void setup() {
    Serial.begin(115200);
    // После включения дать монитору порта подключиться; после сна не ждать
    // долго - каждая секунда бодрствования тратит батарею.
    const uint32_t waitMs = esp_reset_reason() == ESP_RST_DEEPSLEEP ? 300 : 3000;
    while (!Serial && millis() < waitMs) {
    }
    pinMode(kPinsT3S3.led, OUTPUT);
    leaf.setRealSleep(REAL_SLEEP);
    leaf.onEvent(onLeafEvent);
    if (esp_reset_reason() != ESP_RST_DEEPSLEEP) {
        Serial.println();
        Serial.printf("Leaf: лист %u, замер раз в %lu с, отправка раз в %lu с, сон %s\n", DEVICE_ID,
                      (unsigned long)(leaf.config().measurePeriodMs / 1000),
                      (unsigned long)(leaf.config().sendPeriodMs / 1000),
                      REAL_SLEEP ? "настоящий" : "понарошку (USB не пропадает)");
    }
}

// Одно пробуждение. При настоящем сне loop выполняется один раз, потом
// плата засыпает и после сна начинает с setup; при сне понарошку loop
// просто повторяется.
void loop() {
    const LeafState::LoadResult load = leaf.begin();
    leaf.setSensors(SENSOR_CODES, SENSOR_WIDTHS, 2);
    digitalWrite(kPinsT3S3.led, HIGH);

    Serial.printf("-- пробуждение %lu (%s), время ", (unsigned long)leaf.wakeCount(),
                  reasonName(leaf.resetReason()));
    printTime(leaf.nowSec(), leaf.timeExact());
    Serial.printf(", %s, в памяти %u замеров\n", loadName(load),
                  (unsigned)leaf.leaf().state().count());

    if (leaf.measureDue()) {
        const uint32_t salt = leaf.wakeCount();
        const int32_t values[2] = {fakeValue(2000, 2500, salt), fakeValue(4000, 6000, salt + 7)};
        uint16_t present = 0x3;  // оба датчика ответили
        if (SIMULATE_SENSOR_FAILURE && esp_random() % 8 == 0) present = 0x1;  // влажность молчит
        if (!leaf.addMeasurement(values, present))
            Serial.println("буфер был полон - самый старый замер потерян (В-03)");
        Serial.printf("замер: температура %ld,%02ld °C, влажность ", (long)(values[0] / 100),
                      (long)(values[0] % 100));
        if (present & 0x2) Serial.printf("%ld,%02ld %%\n", (long)(values[1] / 100), (long)(values[1] % 100));
        else Serial.println("нет значения (датчик не ответил)");
    }

    if (leaf.sendDue()) {
        Serial.printf("пора отправлять: %u замеров\n", (unsigned)leaf.leaf().state().count());
        const SessionResult r = leaf.runSession();
        Serial.printf("сеанс: %s\n", resultName(r));
    }

    digitalWrite(kPinsT3S3.led, LOW);
    const uint32_t ms = leaf.leaf().sleepMs();
    Serial.printf("сплю %lu,%lu с\n", (unsigned long)(ms / 1000), (unsigned long)(ms % 1000 / 100));
    leaf.sleepUntilNext();
}
