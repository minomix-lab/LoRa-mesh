// Учёт доли эфира D: сколько миллисекунд узел передавал за последний час.
// Закон разрешает в полосе 868,7-869,2 МГц говорить не больше 10 % времени
// (заметка «О частотном диапазоне и времени в эфире», сценарии Э-04, В-06).
//
// Час делится на 60 корзин по минуте; в корзине - сколько узел передавал
// в эту минуту. Корзина старше часа очищается, поэтому окно «скользит».
// Идея учёта - как в MeshCore (src/Dispatcher.cpp, github.com/ripplebiz/MeshCore,
// автор Scott Powell, лицензия MIT). Код написан заново, не скопирован.
//
// Файл без Arduino.h: проверяется на компьютере.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "config.h"

namespace loramesh {

class Airtime {
public:
    static constexpr uint32_t kBucketMs = 60000UL;  // корзина - минута
    static constexpr size_t kBuckets = 60;          // окно - час
    static constexpr uint32_t kWindowMs = kBucketMs * kBuckets;
    static constexpr uint32_t kNever = 0xFFFFFFFFUL;  // пакет длиннее всей доли

    // percent - D в процентах (100 и больше - без ограничения).
    explicit Airtime(uint8_t percent = Config().airtimePercent);

    // Узел передавал ms миллисекунд, начиная с nowMs.
    void record(uint32_t nowMs, uint32_t ms);
    // Сколько миллисекунд узел передавал за последний час.
    uint32_t used(uint32_t nowMs);
    // Сколько можно передавать за час.
    uint32_t budget() const { return budget_; }
    // Можно ли сейчас передать пакет длительностью ms.
    bool canSend(uint32_t nowMs, uint32_t ms) { return waitMs(nowMs, ms) == 0; }
    // Через сколько миллисекунд можно передать (0 - сейчас, kNever - никогда).
    uint32_t waitMs(uint32_t nowMs, uint32_t ms);

    void clear();

private:
    void advance(uint32_t nowMs);

    uint32_t buckets_[kBuckets] = {};
    size_t cur_ = 0;          // корзина текущей минуты
    uint32_t curStartMs_ = 0; // когда началась текущая минута
    bool started_ = false;
    uint32_t budget_;
};

}  // namespace loramesh
