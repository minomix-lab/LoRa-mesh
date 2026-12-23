// SimpleLeaf - самая короткая программа листа: прибора на аккумуляторе,
// который почти всё время спит. С неё удобно начинать свой прибор.
//
// Одно пробуждение: проснуться - измерить - если пора, отправить - уснуть.
// При настоящем сне плата после пробуждения начинает программу заново, с
// setup(), поэтому обычные переменные не сохраняются. Накопленные замеры,
// номера пакетов и расписание библиотека хранит сама.
//
// ESP8266: чтобы плата просыпалась, соедините проводом выводы D0 и RST
// (на время загрузки программы провод снимите).

#include <LoRaMesh.h>
#if defined(ESP8266)
#include <ESP8266WiFi.h>
#endif

using namespace loramesh;

// ---- Что изменить под свой прибор ----
const uint16_t DEVICE_ID = 1;                  // номер прибора, у каждой платы свой
const bool REAL_SLEEP = true;                  // false - вместо сна ждать (для отладки на столе)
const uint32_t MEASURE_EVERY_MS = 60000UL;     // измерять раз в минуту
const uint32_t SEND_EVERY_MS = 5 * 60000UL;    // отправлять раз в 5 минут

// Датчики: код величины и сколько байт занимает значение.
const uint16_t CODES[] = {1, 2};   // 1 - температура, 2 - влажность (сотые доли)
const uint8_t WIDTHS[] = {2, 2};
const uint8_t SENSORS = 2;

// Прочитать датчики. Вернуть, какие ответили: бит 0 - первый, бит 1 - второй.
// Здесь вместо датчиков постоянные числа - замените на чтение своих.
uint16_t readSensors(int32_t* values) {
    values[0] = 2345;  // 23,45 °C
    values[1] = 5600;  // 56,00 %
    return 0x3;        // ответили оба
}

// Напряжение аккумулятора в милливольтах, 0 - неизвестно.
// Напишите под свой делитель напряжения и раскомментируйте строку в makeConfig.
uint16_t readBattery() {
    return 0;
}

Config makeConfig() {
    Config c;
    c.deviceId = DEVICE_ID;
    applyRange(c);  // настройки радио, одинаковые для всей сети
    c.measurePeriodMs = MEASURE_EVERY_MS;
    c.sendPeriodMs = SEND_EVERY_MS;
    // c.readBatteryMv = readBattery;
    return c;
}

LoRaMeshLeaf leaf(makeConfig());

void setup() {
    Serial.begin(115200);
#if defined(ESP8266)
    // Листу Wi-Fi не нужен, а включённый он быстро разряжает аккумулятор.
    WiFi.mode(WIFI_OFF);
    WiFi.forceSleepBegin();
    delay(1);
#endif
    leaf.setRealSleep(REAL_SLEEP);
}

void loop() {
    leaf.begin();                              // 1. проснулись: прочитать память
    leaf.setSensors(CODES, WIDTHS, SENSORS);   // 2. какие датчики есть

    if (leaf.measureDue()) {                   // 3. пора измерять?
        int32_t values[SENSORS];
        const uint16_t present = readSensors(values);
        leaf.addMeasurement(values, present);
        Serial.println("Замер записан");
    }

    if (leaf.sendDue()) {                      // 4. пора отправлять?
        const SessionResult r = leaf.runSession();
        if (r == SessionResult::Delivered) Serial.println("Отправлено, сосед подтвердил");
        else Serial.printf("Не отправлено, причина %d, ошибка радио %d\n", (int)r, leaf.radioError());
    }

    leaf.sleepUntilNext();                     // 5. уснуть до следующего дела
}
