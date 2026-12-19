// Проверочная прошивка: собирает пакет замеров и раз в 5 секунд печатает его.
// Ручная проверка - docs/Ручные проверки.md в папке проекта, проверка 1.
#include <Arduino.h>

#include <LoRaMesh.h>

// На T3S3 кабель USB подключён прямо к ESP32-S3: без этого пункта
// печать уходит не в USB, и монитор порта пуст.
#if defined(ARDUINO_LILYGO_T3S3_SX1262) && !ARDUINO_USB_CDC_ON_BOOT
#error "Включите Инструменты - USB CDC On Boot - Enabled"
#endif

using namespace loramesh;

void setup() {
    Serial.begin(115200);
    delay(2000);  // время открыть монитор порта
    Serial.println("LoRaMesh: проверка пакета");
}

void loop() {
    Header h;
    h.net = 7;
    h.role = Role::Leaf;
    h.device = 1;
    h.seq = static_cast<uint16_t>(millis() / 5000);
    h.hops = 5;
    h.flags = flags::NeedAck;

    const int32_t temp[5] = {2345, 2350, 2348, 2340, 2333};
    const int32_t hum[5] = {5500, 5510, 5520, 5530, 5540};
    const int32_t pres[5] = {10132, 10131, 10130, 10129, 10128};

    DataPacketWriter w;
    w.begin(h, 200, 1797588000u, 60, 5);
    w.addSensor(1, 2, temp);
    w.addSensor(2, 2, hum);
    w.addSensor(3, 2, pres);

    Serial.printf("пакет %u, %u байт:", h.seq, static_cast<unsigned>(w.size()));
    for (size_t i = 0; i < w.size(); ++i) Serial.printf(" %02X", w.data()[i]);
    Serial.println();
    delay(5000);
}
