// «Идёт ли сейчас приём пакета» - по отметкам радиочипа.
//
// Зачем: проверка канала (CAD) переводит радио из приёма в проверку, и пакет,
// который в эту секунду принимался, пропадает. На проверке 8в (22.12) шлюз
// так потерял почти половину пакетов: он ждал очереди передать прошлый пакет,
// раз за разом проверял канал и обрывал приём следующего. Поэтому сначала
// спрашиваем сам приёмник, и пока он принимает - канал занят, CAD не нужен.
//
// Отметкам верим не вечно: «слышу начало пакета» бывает и от шума, а
// «заголовок верный» могла остаться от пакета, который оборвался.
// Файл без Arduino.h: проверяется и на компьютере.
#pragma once

#include <stdint.h>

namespace loramesh {

class RxWatch {
public:
    // preamble - чип слышит начало пакета, header - принял верный заголовок.
    // preambleMs - за сколько после начала обязан прийти заголовок,
    // packetMs - сколько длится самый длинный пакет.
    // true - пакет принимается, приёмник не трогать.
    bool receiving(uint32_t nowMs, bool preamble, bool header, uint32_t preambleMs, uint32_t packetMs) {
        const uint8_t stage = header ? 2 : (preamble ? 1 : 0);
        if (stage != stage_) {
            stage_ = stage;
            sinceMs_ = nowMs;
        }
        if (stage == 0) return false;
        return nowMs - sinceMs_ < (stage == 2 ? packetMs : preambleMs);
    }
    // Приёмник запущен заново или пакет прочитан: прошлые отметки не считаются.
    void reset() { stage_ = 0; }

private:
    uint8_t stage_ = 0;
    uint32_t sinceMs_ = 0;
};

// Начало пакета и его заголовок в эфире, мс, с запасом: преамбула, 4,25
// символа синхронизации, 8 символов заголовка и ещё около 5.
inline uint32_t preambleHeaderMs(uint8_t sf, float bandwidthKHz, uint16_t preambleLength) {
    const float symbolMs = static_cast<float>(1UL << sf) / bandwidthKHz;
    return static_cast<uint32_t>(symbolMs * static_cast<float>(preambleLength + 17)) + 1;
}

}  // namespace loramesh
