// Системные команды (заметка «Формат бинарного пакета», «Коды команд»;
// «О двунаправленной связи с автономными узлами»; сценарии Н-01..Н-15).
//
// Здесь только то, что одинаково у листа и у сетевого узла:
// - разбор значений команд (период, датчик вкл/выкл) и их проверка (Н-07);
// - отчёт «прислать состояние» (код 5): формат байтов ответа;
// - ответ на команду (статус и данные) и событие «команда пришла» для
//   программы разработчика: она может выполнить команду по-своему;
// - память номеров выполненных команд (N_ком) - повтор не выполняется,
//   а только получает результат ещё раз (Н-05).
// Само выполнение - в leaf.cpp (лист) и node.cpp (сетевой узел, шлюз).
//
// Значения команд - младший байт первым, как во всём пакете:
// - 1, 2 (периоды): секунды, 1-4 байта, от kMinPeriodSec до kMaxPeriodSec, кратно 10;
// - 3 (датчик): код датчика 1-2 байта (как в пакете замеров) и байт 1 - вкл,
//   0 - выкл;
// - 4, 5, 6: без значения.
// Неверное значение - статус «неверное значение» (2), неизвестный код -
// «не поддерживается» (1, Н-08). Коды с 64 - команды разработчика: их
// библиотека не разбирает, а отдаёт программе (Н-15).
//
// Файл без Arduino.h: проверяется на компьютере.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "config.h"
#include "packet.h"
#include "payloads.h"

namespace loramesh {

// Допустимые периоды в командах 1 и 2, секунды. Нижняя граница - шаг
// времени в пакете замеров (10 с), верхняя - сутки.
constexpr uint32_t kMinPeriodSec = 10;
constexpr uint32_t kMaxPeriodSec = 86400;
// Шаг времени между замерами в пакете - один байт по 10 с: период по команде
// кратен 10 с, а период замеров - не больше 2550 с (Н-18).
constexpr uint32_t kPeriodStepSec = 10;
constexpr uint32_t kMaxMeasurePeriodSec = 2550;

// Сколько байт данных может быть в результате команды, который ждёт
// отправки (отчёт о состоянии - 28 байт; ответ программы - до 32).
constexpr size_t kMaxResultData = 32;

// Адресована ли команда этому устройству (ему лично или всем, Н-11).
inline bool commandFor(const Command& c, uint16_t device) {
    return c.target == device || c.target == kBroadcast;
}

// Число из 1-4 байт, младший первым. false - длина 0 или больше 4.
bool readUintLE(const uint8_t* v, size_t len, uint32_t& out);

// Период из команды 1 или 2, секунды. false - значение неверное (Н-07).
bool commandPeriodSec(const Command& c, uint32_t& sec);

// Датчик и вкл/выкл из команды 3. false - значение неверное.
bool commandSensor(const Command& c, uint16_t& sensorCode, bool& on);

// Ответ на команду: статус и данные (например, отчёт о состоянии).
struct CommandReply {
    CommandStatus status = CommandStatus::Done;
    uint8_t data[kMaxResultData] = {};
    size_t len = 0;
    // Записать данные ответа. false - больше kMaxResultData, ничего не записано.
    bool set(const uint8_t* bytes, size_t n);
};

// Событие «пришла команда» для программы разработчика. Вызывается для
// каждой новой команды этому устройству (повтор уже выполненной - нет).
// Вернуть true - программа выполнила команду сама, статус и данные - в
// reply; false - пусть библиотека выполнит её как обычно (для кодов
// разработчика с 64 это «не поддерживается»).
using CommandHandler = bool (*)(const Command& c, CommandReply& reply, void* ctx);

// --- Отчёт о состоянии (ответ на команду 5) ---
// 28 байт: версия 1, роль 1, заряд мВ 2 (0 - неизвестен или питание от
// сети), сколько работает с 4 (секунды), перезагрузок 2 (0xFFFF -
// неизвестно), отправлено 4, потеряно 4, ждёт отправки 2, T_зам 4 и
// T_отпр 4 (секунды, 0 - у узла их нет).
// Лист: отправлено и потеряно - замеры, ждёт - замеры в памяти.
// Узел: отправлено - пакеты (свои и чужие), потеряно - пакеты, которые не
// удалось передать (очередь полна, пролежали t_пам), ждёт - очередь передач.
constexpr uint8_t kStateReportVersion = 1;
constexpr size_t kStateReportSize = 28;
constexpr uint16_t kResetsUnknown = 0xFFFF;

struct StateReport {
    Role role = Role::Leaf;
    uint16_t batteryMv = 0;
    uint32_t uptimeSec = 0;
    uint16_t resets = kResetsUnknown;
    uint32_t sent = 0;
    uint32_t lost = 0;
    uint16_t buffered = 0;
    uint32_t measurePeriodSec = 0;
    uint32_t sendPeriodSec = 0;
};

size_t encodeStateReport(const StateReport& s, uint8_t* buf, size_t cap);
bool decodeStateReport(const uint8_t* buf, size_t len, StateReport& out);

// --- Названия для печати ---
// Системная команда по-русски («сменить период отправки»); код от 64 -
// «команда разработчика»; прочие - «неизвестная команда».
const char* commandName(uint16_t code);
// Статус результата по-русски («выполнена», «неверное значение»...).
const char* commandStatusName(CommandStatus s);

// --- Номера выполненных команд (N_ком) в обычной памяти ---
// Для сетевого узла: он не спит, но после перезагрузки всё равно забывает
// (Н-14 - сервер повторит). Лист хранит то же в памяти во сне (leaf_state.h).
class CommandMemory {
public:
    static constexpr size_t kSize = Config::commandMemory;
    // Выполнялась ли команда; если да - её статус в status.
    bool find(uint16_t id, CommandStatus& status) const;
    // Запомнить (самый старый номер забывается).
    void remember(uint16_t id, CommandStatus status);
    size_t count() const { return count_; }

private:
    uint16_t ids_[kSize] = {};
    uint8_t status_[kSize] = {};
    uint8_t next_ = 0;
    uint8_t count_ = 0;
};

}  // namespace loramesh
