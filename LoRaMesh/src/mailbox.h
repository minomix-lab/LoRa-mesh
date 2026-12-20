// Почтовые ящики: сетевой узел хранит команды для своих соседей-листов,
// пока те спят (заметка «О двунаправленной связи с автономными узлами»;
// сценарии Н-02, Н-03, Н-06, Н-13, Н-14, Р-06, Р-07).
//
// Правила:
// - сосед-лист - тот, чей пакет узел услышал напрямую (счётчик прыжков не
//   тронут); никакой регистрации (Р-06); забывается после t_сосед тишины,
//   его ящик стирается (Р-07);
// - команда кладётся, только если адресат - известный сосед-лист; команда
//   «всем» (0xFFFF) - в ящик каждого соседа-листа (Н-11); иначе - не
//   кладётся (Н-12);
// - у листа до N_ящ команд; новая при полном ящике вытесняет самую старую
//   (Н-13); та же команда (тот же номер) ещё раз - не дублируется, а
//   продлевает срок (сервер повторил её);
// - срок хранения - из команды (минуты) или t_хран, если в команде 0 (Н-03);
// - выдача в подтверждение: сколько влезает, по порядку поступления;
//   остальное - отметка «есть ещё» (Н-06, решает node.cpp);
// - команда удаляется, когда узел услышал её результат от листа;
// - после перезагрузки узла ящики пусты (Н-14): обычная память.
//
// Место под команды общее на все ящики (Config::mailboxSlots): если оно
// кончилось, вытесняется самая старая команда узла.
//
// Идея - хранилище сообщений узла MeshCom (src/msgstore_api.h,
// github.com/icssw-org/MeshCom-Firmware): узел держит сообщения и отдаёт
// их адресату, когда слышит его. Код написан заново, не скопирован.
//
// Файл без Arduino.h и без динамической памяти: проверяется на компьютере.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "config.h"
#include "packet.h"
#include "payloads.h"

namespace loramesh {

class Mailbox {
public:
    static constexpr size_t kPerLeaf = Config::mailboxSize;    // N_ящ
    static constexpr size_t kLeaves = Config::mailboxLeaves;
    static constexpr size_t kSlots = Config::mailboxSlots;
    // Самое длинное значение команды, которое ещё влезает в подтверждение
    // одно: пакет 255 - заголовок 7 - подтверждение 7 - адресат, номер,
    // срок 5 - код 2 - длина значения 1.
    static constexpr size_t kMaxValue =
        kMaxPacket - kHeaderSize - kAckFixedSize - 5 - 2 - 1;  // 233

    // Что стало с командой.
    enum class PutResult : uint8_t {
        Stored,       // положена
        Refreshed,    // уже лежала - срок продлён
        Evicted,      // положена, самая старая вытеснена (Н-13)
        NotNeighbor,  // адресат не сосед-лист (или соседей-листов нет) - не положена
        TooBig,       // значение не влезет в подтверждение - не положена
    };

    struct Stats {
        uint32_t stored = 0;     // положено команд (с копиями «всем»)
        uint32_t refreshed = 0;  // повторов, продливших срок
        uint32_t evicted = 0;    // вытеснено при переполнении (Н-13)
        uint32_t expired = 0;    // стёрто по сроку (Н-03)
        uint32_t delivered = 0;  // удалено: услышан результат
        uint32_t notNeighbor = 0;// не положено: адресат не сосед (Н-12)
        uint32_t forgotten = 0;  // соседей-листов забыто (Р-07)
    };

    explicit Mailbox(const Config& cfg);

    // Узел услышал лист напрямую (Р-06). Новый сосед при полной таблице
    // вытесняет того, кого не слышали дольше всех (с его ящиком).
    void heard(uint16_t leaf, uint32_t nowMs);
    bool isNeighbor(uint16_t leaf) const;
    size_t neighbors() const;

    // Положить команду для её адресата (или всех соседей-листов).
    PutResult put(const Command& c, uint32_t nowMs);

    // Сколько команд ждёт лист.
    size_t pending(uint16_t leaf) const;
    size_t total() const;

    // Дописать в подтверждение команды листа, начиная с skip-й (по порядку
    // поступления), пока влезают. Возвращает, сколько дописано.
    size_t fill(uint16_t leaf, size_t skip, AckWriter& w) const;

    // Услышан результат команды от листа: убрать её из его ящика.
    // false - такой не было.
    bool remove(uint16_t leaf, uint16_t commandId);

    // Стереть команды с истёкшим сроком и забыть соседей, которых не
    // слышали t_сосед. Вызывать время от времени (узел - раз в секунду).
    void expire(uint32_t nowMs);

    // Всё стереть (как после перезагрузки, Н-14).
    void clear();

    const Stats& stats() const { return stats_; }

private:
    struct Slot {
        bool used;
        uint16_t leaf;      // чей ящик
        uint16_t target;    // адресат из команды (номер листа или «всем»)
        uint16_t id;        // номер команды
        uint16_t code;
        uint8_t ttlMin;
        uint8_t valueLen;
        uint32_t order;     // порядок поступления (больше - новее)
        uint32_t untilMs;   // срок хранения
        uint8_t value[kMaxValue];
    };
    struct Neighbor {
        bool used;
        uint16_t leaf;
        uint32_t lastMs;    // когда слышали последний раз
    };

    static bool due(uint32_t now, uint32_t at) { return static_cast<int32_t>(now - at) >= 0; }
    int findNeighbor(uint16_t leaf) const;
    void dropLeaf(uint16_t leaf);
    PutResult putFor(uint16_t leaf, const Command& c, uint32_t nowMs);
    int oldestSlot(bool ofLeaf, uint16_t leaf) const;

    Config cfg_;
    Slot slots_[kSlots] = {};
    Neighbor neighbors_[kLeaves] = {};
    uint32_t order_ = 0;
    Stats stats_;
};

}  // namespace loramesh
