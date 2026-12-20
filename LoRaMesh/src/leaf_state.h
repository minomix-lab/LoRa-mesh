// Память листа во сне: всё, что лист должен помнить между пробуждениями.
// Лежит в памяти часов (RTC), которая переживает глубокий сон, но не
// перезагрузку после сбоя. Поэтому при загрузке сверяются метка версии
// и контрольная сумма CRC-16: не сошлись - чистое состояние, но номер
// пакета начинается со случайного места (З-08), чтобы соседи не приняли
// новые пакеты за повторы старых.
//
// Что хранится: номер следующего пакета, буфер из N_буф замеров (самый
// старый вытесняется, В-03), номера N_ком последних выполненных команд,
// текущие T_зам и T_отпр, время последней отправки, следующего замера и
// последней подводки часов, коды датчиков.
//
// Идея из LoRaMesher (src/types/storage/rtc_state_store.cpp,
// github.com/LoRaMesher/LoRaMesher, лицензия MIT): состояние в RTC-памяти
// с меткой и контрольной суммой. Код написан заново, не скопирован.
//
// Файл без Arduino.h и без динамической памяти: проверяется на компьютере.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "config.h"
#include "platform.h"

namespace loramesh {

// Один замер: время и значения всех датчиков листа.
struct LeafMeasurement {
    // Отметки замера (поле flags).
    static constexpr uint16_t TimeExact = 0x0001;  // время - точное UNIX-время

    uint32_t time = 0;                       // секунды: UNIX или время по своим часам
    int32_t value[Config::leafSensors] = {};  // значение i-го датчика из sensorCode(i)
    uint16_t present = 0;  // бит i = 1 - значение i-го датчика есть; 0 - «нет значения» (В-19)
    uint16_t flags = 0;    // отметки LeafMeasurement::*
};

class LeafState {
public:
    static constexpr uint16_t kVersion = 3;                     // менять при смене устройства памяти
    static constexpr size_t kBufferSize = Config::leafBufferSize;  // N_буф
    static constexpr size_t kSensors = Config::leafSensors;
    static constexpr size_t kCommands = Config::commandMemory;     // N_ком

    // Чем закончилась загрузка.
    enum class LoadResult : uint8_t {
        Restored,      // память цела, состояние восстановлено
        Empty,         // сохранённого нет (первое включение)
        Corrupted,     // контрольная сумма не сошлась или поля неверные
        OtherVersion,  // записано другой версией библиотеки
    };

    // Загрузить из памяти во сне. Если не Restored - чистое состояние
    // (как reset). Состояние после этого всегда годно к работе.
    LoadResult load(IStorage& storage, IClock& clock, const Config& cfg);
    // Записать в память во сне (с новой контрольной суммой). Вызывать
    // перед сном и после каждого важного изменения.
    void save(IStorage& storage);
    // Чистое состояние: буфер пуст, команды забыты, T_зам и T_отпр из cfg,
    // номер пакета - случайный.
    void reset(IClock& clock, const Config& cfg);

    // --- Номер пакета ---
    // Взять номер для нового пакета (следующий будет на 1 больше).
    uint16_t takeSeq() { return d_.nextSeq++; }
    uint16_t peekSeq() const { return d_.nextSeq; }

    // --- Датчики ---
    // Задать список датчиков: коды и ширины значений в байтах (1-4).
    // Если список отличается от сохранённого, накопленные замеры стираются
    // (их нельзя отправить с новыми кодами) и считаются потерянными.
    // false - датчиков больше kSensors или неверная ширина; ничего не меняется.
    bool setSensors(const uint16_t* codes, const uint8_t* widths, uint8_t count);
    uint8_t sensorCount() const { return d_.sensorCount; }
    uint16_t sensorCode(uint8_t i) const { return d_.sensorCode[i]; }
    uint8_t sensorWidth(uint8_t i) const { return d_.sensorWidth[i]; }

    // --- Буфер замеров ---
    // Добавить замер. false - буфер был полон и самый старый замер
    // вытеснен (В-03); счётчик потерянных при этом растёт.
    bool push(const LeafMeasurement& m);
    size_t count() const { return d_.count; }
    bool full() const { return d_.count == kBufferSize; }
    // i-й замер, 0 - самый старый. i должно быть меньше count().
    const LeafMeasurement& at(size_t i) const;
    // То же для правки: сеанс листа переводит время замеров на точное,
    // когда узнаёт его из подтверждения.
    LeafMeasurement& at(size_t i) { return d_.buf[(d_.head + i) % kBufferSize]; }
    // Стереть n самых старых замеров (отправлены и подтверждены).
    void dropOldest(size_t n);
    // Сколько замеров потеряно из-за переполнения буфера (до 2^32 - 1).
    uint32_t lostCount() const { return d_.lost; }

    // --- Выполненные команды ---
    // Помнить номер выполненной команды (последние N_ком, по кругу).
    void rememberCommand(uint16_t id);
    // Выполнялась ли команда с этим номером (повтор не выполнять).
    bool commandDone(uint16_t id) const;
    size_t commandCount() const { return d_.commandCount; }

    // --- Периоды и время ---
    uint32_t measurePeriodMs() const { return d_.measurePeriodMs; }  // T_зам
    uint32_t sendPeriodMs() const { return d_.sendPeriodMs; }        // T_отпр
    void setMeasurePeriodMs(uint32_t ms) { d_.measurePeriodMs = ms; }
    void setSendPeriodMs(uint32_t ms) { d_.sendPeriodMs = ms; }
    // Время последней отправки в секундах (UNIX или по своим часам),
    // 0 - ещё не отправлял.
    uint32_t lastSendSec() const { return d_.lastSendSec; }
    void setLastSendSec(uint32_t sec) { d_.lastSendSec = sec; }
    // Когда следующий замер, секунды (те же часы), 0 - ещё не мерил.
    uint32_t nextMeasureSec() const { return d_.nextMeasureSec; }
    void setNextMeasureSec(uint32_t sec) { d_.nextMeasureSec = sec; }
    // Когда часы последний раз подводили по сети (UNIX), 0 - не подводили.
    // По нему лист знает, насколько могли уйти часы (Т-07), и пересчитывает
    // время замеров при большой подводке (Т-06).
    uint32_t lastSyncSec() const { return d_.lastSyncSec; }
    void setLastSyncSec(uint32_t sec) { d_.lastSyncSec = sec; }

private:
    // Всё, что пишется в память во сне, - одним куском без пропусков.
    struct Data {
        uint16_t version;
        uint16_t nextSeq;
        uint32_t measurePeriodMs;
        uint32_t sendPeriodMs;
        uint32_t lastSendSec;
        uint32_t nextMeasureSec;
        uint32_t lastSyncSec;
        uint32_t lost;
        uint16_t head;   // где самый старый замер
        uint16_t count;  // сколько замеров в буфере
        uint16_t commands[kCommands];
        uint8_t commandNext;   // куда писать следующий номер команды
        uint8_t commandCount;
        uint8_t sensorCount;
        uint8_t reserved;
        uint16_t sensorCode[kSensors];
        uint8_t sensorWidth[kSensors];
        LeafMeasurement buf[kBufferSize];
        uint16_t crc;  // CRC-16 всех байт до этого поля
    };

public:
    // Сколько байт занимает состояние в памяти во сне.
    static constexpr size_t kStoredSize = sizeof(Data);

private:
    bool valid() const;
    static uint16_t crcOf(const Data& d);

    Data d_ = {};
};

}  // namespace loramesh
