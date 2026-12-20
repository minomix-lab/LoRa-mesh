// Остальные виды пакетов: подтверждение, команда, результат команды,
// запрос времени, свои данные. Заголовок и замеры - в packet.h.
// Описание формата - заметка «Формат бинарного пакета», раздел «Виды пакетов».
// Файл не зависит от платы и Arduino, поэтому проверяется на компьютере.
//
// Общие правила, как в packet.h:
// - функции сборки возвращают длину пакета или 0, если не влезло или поля неверные;
// - функции разбора возвращают false, если пакет другого вида, оборван
//   или в конце лишние байты (признак повреждения);
// - при разборе байты значения не копируются: указатель смотрит в принятый пакет,
//   поэтому пакет нужно держать, пока значение используется.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "packet.h"

namespace loramesh {

constexpr uint16_t kBroadcast = 0xFFFF;  // адресат «всем»

// --- Команда от сервера ---
// После заголовка: адресат 2, номер команды 2, срок хранения 1 (минуты),
// код 1-2 байта, длина значения 1, значение.
struct Command {
    uint16_t target = kBroadcast;   // номер устройства или kBroadcast
    uint16_t id = 0;                // номер команды (выдаёт сервер)
    uint8_t ttlMin = 0;             // сколько минут хранить в почтовом ящике
    uint16_t code = 0;              // код команды (0-32767), см. CommandCode
    const uint8_t* value = nullptr; // значение команды
    size_t valueLen = 0;            // 0-255
};

// Системные коды команд (заметка «Формат бинарного пакета», «Коды команд»).
namespace CommandCode {
constexpr uint16_t SetSamplePeriod = 1;  // сменить T_зам, значение - секунды
constexpr uint16_t SetSendPeriod = 2;    // сменить T_отпр, значение - секунды
constexpr uint16_t SensorOnOff = 3;      // код датчика и вкл/выкл
constexpr uint16_t SampleNow = 4;        // опросить датчики сейчас
constexpr uint16_t ReportState = 5;      // прислать состояние
constexpr uint16_t Reboot = 6;           // перезагрузиться
constexpr uint16_t FirstUser = 64;       // с этого кода - команды разработчика
}  // namespace CommandCode

// Только тело команды, без заголовка (так команды лежат внутри подтверждения).
size_t encodeCommandBody(const Command& c, uint8_t* buf, size_t cap);
// Сколько байт заняло тело (0 - оборвано).
size_t decodeCommandBody(const uint8_t* buf, size_t len, Command& out);

size_t encodeCommand(const Header& h, const Command& c, uint8_t* buf, size_t cap);
bool decodeCommand(const uint8_t* buf, size_t len, Header& h, Command& out);

// --- Подтверждение: сосед отвечает листу напрямую ---
// После заголовка: номер подтверждаемого пакета 2, время 4 (0 - неизвестно),
// отметки 1, затем 0 или больше команд (тело команды, как выше).
namespace ackflags {
constexpr uint8_t PathToGateway = 0x01;  // у соседа есть путь к шлюзу
constexpr uint8_t MoreCommands = 0x02;   // в ящике остались команды, не влезшие сюда
constexpr uint8_t TimeExact = 0x04;      // время в подтверждении точное
constexpr uint8_t All = 0x07;
}  // namespace ackflags

constexpr size_t kAckFixedSize = 7;

struct Ack {
    uint16_t ackSeq = 0;    // номер пакета, на который отвечаем
    uint32_t unixTime = 0;  // 0 - время неизвестно
    uint8_t flags = 0;      // ackflags::*
    uint8_t commands = 0;   // сколько команд внутри (заполняет разбор)
};

class AckWriter {
public:
    // Начинает подтверждение без команд.
    bool begin(const Header& h, const Ack& a);
    // Добавляет команду. false - не влезла; пакет при этом не портится.
    bool addCommand(const Command& c);
    // Меняет отметки подтверждения (например, «есть ещё команды», когда
    // уже ясно, что не всё влезло). false - не начато или отметки неверные.
    bool setFlags(uint8_t flags);
    // Наибольшая длина пакета (не больше kMaxPacket): команды сверх неё не
    // добавляются. Узел так укладывает подтверждение в окно ожидания листа.
    void setLimit(size_t maxLen) { limit_ = maxLen < kMaxPacket ? maxLen : kMaxPacket; }

    const uint8_t* data() const { return buf_; }
    size_t size() const { return len_; }

private:
    uint8_t buf_[kMaxPacket] = {};
    size_t len_ = 0;
    size_t limit_ = kMaxPacket;
    bool started_ = false;
};

// Вызывается для каждой команды внутри подтверждения - только если
// весь пакет целый (сначала проверяется пакет, потом вызовы).
using CommandCallback = void (*)(const Command& c, void* ctx);
bool decodeAck(const uint8_t* buf, size_t len, Header& h, Ack& out,
               CommandCallback onCommand, void* ctx);

// --- Результат команды: узел отвечает серверу ---
// После заголовка: номер команды 2, статус 1, длина данных 1, данные.
enum class CommandStatus : uint8_t {
    Done = 0,         // выполнено
    UnknownCode = 1,  // неизвестная команда
    BadValue = 2,     // неверное значение
    Busy = 3,         // занято, повторите позже
};

struct CommandResult {
    uint16_t commandId = 0;
    CommandStatus status = CommandStatus::Done;
    const uint8_t* data = nullptr;  // например, ответ на «прислать состояние»
    size_t dataLen = 0;             // 0-255
};

size_t encodeCommandResult(const Header& h, const CommandResult& r, uint8_t* buf, size_t cap);
bool decodeCommandResult(const uint8_t* buf, size_t len, Header& h, CommandResult& out);

// --- Запрос времени: только заголовок ---
size_t encodeTimeRequest(const Header& h, uint8_t* buf, size_t cap);
bool decodeTimeRequest(const uint8_t* buf, size_t len, Header& h);

// --- Свои данные разработчика ---
// После заголовка: адресат 2, канал 1, байты до конца пакета.
constexpr size_t kUserDataFixedSize = 3;
constexpr size_t kMaxUserData = kMaxPacket - kHeaderSize - kUserDataFixedSize;  // 245

struct UserData {
    uint16_t target = kBroadcast;
    uint8_t channel = 0;            // номер канала: разработчик сам решает, что он значит
    const uint8_t* data = nullptr;
    size_t dataLen = 0;             // 0-245
};

size_t encodeUserData(const Header& h, const UserData& u, uint8_t* buf, size_t cap);
bool decodeUserData(const uint8_t* buf, size_t len, Header& h, UserData& out);

}  // namespace loramesh
