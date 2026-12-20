// Время и его качество (заметка «О синхронизации времени в сети»,
// сценарии Т-01..Т-08, З-09).
//
// Уровни качества, от худшего к лучшему: нет времени, по сети (маяк,
// подтверждение, ответ на запрос времени), от микросхемы часов, из
// интернета (служба точного времени NTP или ответ сервера).
//
// Правила, по которым часы принимают новое время (Timekeeper::offer):
// 1. Время раньше 1 января Y_мин - сбитое, не принимается (Т-05).
// 2. Источник не хуже своего - принимается; хуже - нет. Исключение:
//    микросхему часов сеть подводит, если они разошлись больше чем на
//    Δt_доп (Т-04).
// 3. Вперёд - сразу, назад больше чем на kBackwardSlackSec - только когда
//    kBackwardVotes источника подряд согласны между собой (как в MeshCom:
//    один ошибочный маяк не утащит часы всей сети в прошлое).
// 4. К присланному времени добавляется длительность передачи пакета и
//    полсекунды: отправитель пишет целые секунды, доля секунды неизвестна,
//    в среднем это половина (поправка на передачу, как в MeshCom и LoRaWAN).
// 5. Часы стареют: возможная ошибка растёт на driftPpm миллионных долей
//    от прошедшего времени; больше Δt_доп - время считается неточным
//    (Т-07), а любой источник снова годится.
//
// Файл без Arduino.h: проверяется на компьютере (tests/test_timekeeper.cpp).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "config.h"
#include "platform.h"

namespace loramesh {

enum class TimeQuality : uint8_t {
    None = 0,      // времени нет (или оно устарело)
    Network = 1,   // из маяка, подтверждения или ответа на запрос времени
    Rtc = 2,       // от микросхемы часов
    Internet = 3,  // из интернета: NTP или ответ сервера
};

// Начало года по UTC в секундах UNIX (годы 1970-2105).
uint32_t yearStartUnix(uint16_t year);
// Время не раньше 1 января minYear (Т-05).
inline bool validUnixTime(uint32_t unixSec, uint16_t minYear) {
    return unixSec != 0 && unixSec >= yearStartUnix(minYear);
}
// На сколько секунд могли уйти часы за elapsedSec при уходе driftPpm
// миллионных долей (округление вверх).
uint32_t driftErrorSec(uint32_t elapsedSec, uint32_t driftPpm);

class Timekeeper {
public:
    static constexpr uint32_t kBackwardSlackSec = 2;  // назад на столько - сразу
    static constexpr uint8_t kBackwardVotes = 3;      // назад дальше - столько согласных

    enum class Offer : uint8_t {
        Accepted,      // часы подведены
        Worse,         // источник хуже своего - не принято
        Invalid,       // время раньше Y_мин - не принято (Т-05)
        WaitBackward,  // назад: ждём согласных источников
    };

    // driftPpm - насколько могут уходить эти часы (миллионные доли).
    Timekeeper(const Config& cfg, IClock& clock, uint32_t driftPpm);

    // Предложить время unixSec от источника q; transitMs - сколько длилась
    // передача пакета, в котором оно пришло (0 - не по радио).
    Offer offer(uint32_t unixSec, TimeQuality q, uint32_t transitMs = 0);
    // Поставить время без правил 2-4 (например, из часов платы после сна).
    // false - время раньше Y_мин.
    bool set(uint32_t unixSec, TimeQuality q);
    // Забыть время.
    void clear();

    // Сейчас, секунды UNIX; 0 - времени нет.
    uint32_t nowSec();
    // Качество с учётом старения (устарело - None).
    TimeQuality quality();
    bool exact() { return quality() != TimeQuality::None; }
    // На сколько сдвинулись часы при последнем принятом времени, секунды
    // (+ вперёд, - назад; 0 - времени до этого не было).
    int32_t lastCorrectionSec() const { return lastCorrection_; }
    // Возможная ошибка часов сейчас, секунды.
    uint32_t errorSec();

private:
    void accept(uint64_t unixMs, TimeQuality q);
    void advance();  // перенести отсчёт на сейчас (millis переходит через 0 раз в 49 суток)

    const Config& cfg_;
    IClock& clock_;
    uint32_t driftPpm_;
    TimeQuality quality_ = TimeQuality::None;
    uint64_t baseUnixMs_ = 0;  // UNIX-время (мс) в момент baseMs_
    uint32_t baseMs_ = 0;
    uint64_t agedMs_ = 0;      // сколько прошло с последней подводки
    int32_t lastCorrection_ = 0;
    // Голоса за время в прошлом (правило 3).
    uint8_t votes_ = 0;
    int64_t voteOffsetMs_ = 0;  // предложенное минус своё
};

}  // namespace loramesh
