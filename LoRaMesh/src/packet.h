// Формат пакета сети: сборка и разбор.
// Описание формата - заметка «Формат бинарного пакета».
// Этот файл не зависит от платы и Arduino, поэтому проверяется на компьютере.
//
// Порядок байтов в многобайтовых числах - младший байт первым
// (little-endian), как в LoRaWAN и в самих ESP32.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace loramesh {

// Вид пакета (4 бита во втором байте заголовка).
enum class PacketType : uint8_t {
    Beacon = 0,       // маяк времени (короткий, 7 байт, без номера устройства)
    TimeRequest = 1,  // запрос времени
    Data = 2,         // замеры
    Ack = 3,          // подтверждение
    Command = 4,      // команда от сервера
    CommandResult = 5,// результат команды
    UserData = 6,     // свои данные разработчика
};

// Роль отправителя (2 бита во втором байте заголовка).
enum class Role : uint8_t {
    Leaf = 0,     // лист: батарея, спит, не передаёт чужие пакеты
    Node = 1,     // сетевой узел: розетка, передаёт пакеты дальше
    Gateway = 2,  // шлюз: сетевой узел с выходом на сервер
};

// Отметки в последнем байте заголовка (младшие 4 бита - счётчик прыжков).
namespace flags {
constexpr uint8_t NeedAck = 0x10;     // нужно подтверждение
constexpr uint8_t TimeExact = 0x20;   // у отправителя точное время
constexpr uint8_t LowBattery = 0x40;  // батарея садится
}  // namespace flags

constexpr size_t kHeaderSize = 7;
constexpr size_t kBeaconSize = 7;
constexpr size_t kMaxPacket = 255;  // больше LoRa за раз не передаёт
constexpr uint8_t kMaxHops = 15;    // счётчик прыжков - 4 бита

struct Header {
    uint8_t net = 0;          // номер сети
    PacketType type = PacketType::Data;
    Role role = Role::Leaf;
    uint16_t device = 0;      // номер устройства (выдаёт сервер)
    uint16_t seq = 0;         // номер пакета у отправителя
    uint8_t hops = 0;         // сколько ещё раз можно передать дальше (0-15)
    uint8_t flags = 0;        // отметки flags::*
};

// Записывает заголовок в buf. Возвращает число байт (7) или 0, если
// места мало или поля вне допустимых значений.
size_t encodeHeader(const Header& h, uint8_t* buf, size_t cap);

// Читает заголовок. false - пакет короче заголовка или поля неверные.
bool decodeHeader(const uint8_t* buf, size_t len, Header& out);

// Меняет в готовом пакете только счётчик прыжков (при передаче дальше).
bool setHops(uint8_t* buf, size_t len, uint8_t hops);

// --- Короткий маяк времени: сеть 1, вид 1, прыжки 1, время 4 ---
struct Beacon {
    uint8_t net = 0;
    uint8_t hops = 0;
    uint32_t unixTime = 0;
};
size_t encodeBeacon(const Beacon& b, uint8_t* buf, size_t cap);
bool decodeBeacon(const uint8_t* buf, size_t len, Beacon& out);

// --- Коды датчиков и команд: 1 или 2 байта ---
// Код 0-127 - один байт (старший бит 0).
// Код 128-32767 - два байта: первый 1xxxxxxx (старшие 7 бит кода), второй - младшие 8.
constexpr uint16_t kMaxCode = 32767;
size_t writeCode(uint16_t code, uint8_t* buf, size_t cap);   // 0 - не влезло или код > 32767
size_t readCode(const uint8_t* buf, size_t len, uint16_t& code);  // 0 - пакет оборвался

// --- Пакет с замерами ---
// После заголовка: заряд 1, время первого замера 4, шаг замеров 1 (по 10 с),
// число замеров 1, число датчиков 1, затем для каждого датчика код и значения.
constexpr size_t kDataFixedSize = 8;
constexpr uint8_t kBatteryMains = 0;     // питание от сети
constexpr uint8_t kBatteryUnknown = 255; // заряд неизвестен

// Отметка «нет значения» (датчик не ответил, В-19): значение из одних
// единиц во всех его байтах - 0xFF, 0xFFFF, 0xFFFFFF или 0xFFFFFFFF.
// Так же отмечают пропуск в метеорологическом формате BUFR. Настоящее
// значение, которое случайно совпало с отметкой (у датчика со знаком это
// -1, у датчика без знака - самое большое число), записывается на единицу
// младшего разряда меньше: например, -0,01 °C уходит как -0,02 °C.
constexpr uint32_t noValueRaw(uint8_t width) {
    return width >= 4 ? 0xFFFFFFFFUL : ((1UL << (8 * width)) - 1);
}
// Сырое значение из пакета - это отметка «нет значения»?
constexpr bool isNoValue(uint32_t raw, uint8_t width) { return raw == noValueRaw(width); }

class DataPacketWriter {
public:
    // Начинает пакет. periodSec округляется до шага 10 с (10-2550 с).
    // samples - сколько замеров у каждого датчика (1-255).
    bool begin(const Header& h, uint8_t battery, uint32_t firstSampleTime,
               uint16_t periodSec, uint8_t samples);

    // Добавляет датчик: код и samples значений по width байт (1-4).
    // Отрицательные значения записываются в дополнительном коде.
    // present (если не nullptr) - есть ли i-е значение; где false, в пакет
    // идёт отметка «нет значения» (noValueRaw).
    // false - не влезло; пакет при этом не портится.
    bool addSensor(uint16_t code, uint8_t width, const int32_t* values,
                   const bool* present = nullptr);

    const uint8_t* data() const { return buf_; }
    size_t size() const { return len_; }

private:
    uint8_t buf_[kMaxPacket] = {};
    size_t len_ = 0;
    uint8_t samples_ = 0;
    bool started_ = false;
};

// Разбор пакета с замерами. Ширину значения по коду датчика знает
// тот, кто разбирает (сервер), поэтому её дают функцией.
using WidthByCode = uint8_t (*)(uint16_t code);  // 0 - код неизвестен

struct DataSummary {
    Header header;
    uint8_t battery = 0;
    uint32_t firstSampleTime = 0;
    uint16_t periodSec = 0;
    uint8_t samples = 0;
    uint8_t sensors = 0;
};

// Вызывается для каждого значения: код датчика, номер замера, сырое значение
// (байты как есть; со знаком оно или без, сервер знает по коду датчика).
using ValueCallback = void (*)(uint16_t code, uint8_t index, uint32_t raw, void* ctx);

// false - пакет повреждён, оборван или в нём неизвестный код датчика.
bool decodeData(const uint8_t* buf, size_t len, WidthByCode widthOf,
                DataSummary& out, ValueCallback onValue, void* ctx);

}  // namespace loramesh
