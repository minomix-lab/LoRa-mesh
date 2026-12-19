// Таблица повторов: узел узнаёт пакет, который уже слышал (правило 1
// из заметки «О выборе маршрутизации»). Пакет узнаётся по неизменным полям
// заголовка - номер устройства, номер пакета, вид пакета; счётчик прыжков
// не входит, потому что его меняет каждый узел, передающий пакет дальше.
//
// Идея - кольцо записей постоянного размера, как в MeshCore
// (src/helpers/SimpleMeshTables.h, github.com/ripplebiz/MeshCore,
// автор Scott Powell, лицензия MIT). Код написан заново, не скопирован.
//
// Файл без Arduino.h: проверяется на компьютере.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "config.h"
#include "packet.h"

namespace loramesh {

class DedupTable {
public:
    static constexpr size_t kSize = Config::dedupSize;  // N_пам

    struct Result {
        bool isNew;      // пакет услышан впервые (за последние t_пам)
        uint8_t copies;  // сколько раз услышан, считая этот (1 - новый; до 255)
    };

    // memoryMs - t_пам: столько помнится услышанный пакет.
    explicit DedupTable(uint32_t memoryMs = Config().dedupMemoryMs) : memoryMs_(memoryMs) {}

    // Отметить услышанный пакет. nowMs - время в миллисекундах (millis);
    // переход счётчика времени через 2^32 (раз в 49 дней) учитывается.
    Result mark(uint16_t device, uint16_t seq, PacketType type, uint32_t nowMs);
    Result mark(const Header& h, uint32_t nowMs) { return mark(h.device, h.seq, h.type, nowMs); }

    // Слышали ли пакет (без отметки).
    bool seen(uint16_t device, uint16_t seq, PacketType type, uint32_t nowMs) const;

    // Забыть записи старше t_пам. mark делает это сам; узел вызывает expire
    // в своём круге, чтобы за 49 дней тишины старые записи не «помолодели».
    void expire(uint32_t nowMs);

    void clear();
    size_t count() const;  // сколько пакетов помнится сейчас (для проверок)

private:
    struct Entry {
        uint16_t device;
        uint16_t seq;
        uint8_t type;
        uint8_t copies;  // 0 - запись пустая
        uint32_t firstMs;
    };

    bool alive(const Entry& e, uint32_t nowMs) const {
        return e.copies != 0 && static_cast<uint32_t>(nowMs - e.firstMs) < memoryMs_;
    }
    int find(uint16_t device, uint16_t seq, uint8_t type, uint32_t nowMs) const;

    Entry entries_[kSize] = {};
    size_t next_ = 0;  // куда писать следующий новый пакет (самая старая запись)
    uint32_t memoryMs_;
};

}  // namespace loramesh
