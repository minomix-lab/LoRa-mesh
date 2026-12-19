#include "airtime.h"

namespace loramesh {

Airtime::Airtime(uint8_t percent)
    : budget_(percent >= 100 ? kNever : kWindowMs / 100 * percent) {}

void Airtime::advance(uint32_t nowMs) {
    if (!started_) {
        started_ = true;
        curStartMs_ = nowMs;
        return;
    }
    // Разница вычитанием: переход millis через 2^32 не мешает.
    const uint32_t steps = (nowMs - curStartMs_) / kBucketMs;
    if (steps == 0) return;
    if (steps >= kBuckets) {
        clear();
        started_ = true;
    } else {
        for (uint32_t i = 0; i < steps; ++i) {
            cur_ = (cur_ + 1) % kBuckets;
            buckets_[cur_] = 0;
        }
    }
    curStartMs_ += steps * kBucketMs;
}

void Airtime::record(uint32_t nowMs, uint32_t ms) {
    advance(nowMs);
    buckets_[cur_] += ms;
}

uint32_t Airtime::used(uint32_t nowMs) {
    advance(nowMs);
    uint32_t sum = 0;
    for (uint32_t b : buckets_) sum += b;
    return sum;
}

uint32_t Airtime::waitMs(uint32_t nowMs, uint32_t ms) {
    if (budget_ == kNever) return 0;
    if (ms > budget_) return kNever;
    const uint32_t total = used(nowMs);
    if (total + ms <= budget_) return 0;
    // Ждём, пока уйдут самые старые корзины: следующая за текущей
    // уходит первой, через минуту - следующая и так далее.
    const uint32_t intoMinute = nowMs - curStartMs_;
    uint32_t freed = 0;
    for (size_t k = 1; k <= kBuckets; ++k) {
        freed += buckets_[(cur_ + k) % kBuckets];
        if (total - freed + ms <= budget_) return k * kBucketMs - intoMinute;
    }
    return kWindowMs;  // сюда не дойти: за час уходят все корзины
}

void Airtime::clear() {
    for (uint32_t& b : buckets_) b = 0;
    cur_ = 0;
    started_ = false;
}

}  // namespace loramesh
