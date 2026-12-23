// SimpleNode - самая короткая программа сетевого узла (переприёмника).
// Узел питается от сети, всегда слушает эфир и передаёт чужие пакеты дальше.
// Ещё он отвечает спящим приборам и хранит для них команды - всё это
// библиотека делает сама внутри mesh.loop().
//
// Для примера узел выполняет одну свою команду, код 64: включить или
// выключить светодиод. Не нужна - удалите onCommand и строку mesh.onCommand.

#include <LoRaMesh.h>
using namespace loramesh;

// ---- Что изменить под свой прибор ----
const uint16_t DEVICE_ID = 3;   // номер прибора, у каждой платы свой
const uint16_t CMD_LAMP = 64;   // свои команды - с кода 64

Config makeConfig() {
    Config c;
    c.deviceId = DEVICE_ID;
    applyRange(c);  // настройки радио, одинаковые для всей сети
    return c;
}

LoRaMesh mesh(makeConfig());

void setLamp(bool on) {
    digitalWrite(kPinsDefault.led, on != kPinsDefault.ledActiveLow ? HIGH : LOW);
}

// Библиотека вызывает эту функцию один раз на каждую новую команду узлу.
bool onCommand(const Command& c, CommandReply& reply, void*) {
    if (c.code != CMD_LAMP) return false;  // не наша - пусть выполнит библиотека
    if (c.valueLen != 1 || c.value[0] > 1) {
        reply.status = CommandStatus::BadValue;
        return true;
    }
    setLamp(c.value[0] == 1);
    return true;  // выполнили сами, серверу уйдёт «выполнено»
}

// Библиотека вызывает эту функцию для каждого принятого пакета.
void onPacket(const ReceivedPacket& p, void*) {
    if (p.result == RxResult::Queued)
        Serial.printf("Пакет %u от прибора %u, сигнал %d дБм: передам дальше\n",
                      p.header.seq, p.header.device, p.rssi);
}

void setup() {
    Serial.begin(115200);
    pinMode(kPinsDefault.led, OUTPUT);
    setLamp(false);
    mesh.onCommand(onCommand);
    mesh.onPacket(onPacket);
    if (!mesh.begin()) Serial.printf("Радио не отвечает, код %d\n", mesh.radioError());
    else Serial.println("Узел работает");
}

void loop() {
    mesh.loop();  // вызывать постоянно, без долгих delay()
}
