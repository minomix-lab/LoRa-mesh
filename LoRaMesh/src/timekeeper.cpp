#include "timekeeper.h"

namespace loramesh {

uint32_t yearStartUnix(uint16_t year) {
    if (year <= 1970) return 0;
    if (year > 2105) year = 2105;
    uint32_t days = 0;
    for (uint16_t y = 1970; y < year; ++y) {
        const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
        days += leap ? 366 : 365;
    }
    return days * 86400UL;
}

uint32_t driftErrorSec(uint32_t elapsedSec, uint32_t driftPpm) {
    const uint64_t e = (static_cast<uint64_t>(elapsedSec) * driftPpm + 999999ULL) / 1000000ULL;
    return e > 0xFFFFFFFFULL ? 0xFFFFFFFFUL : static_cast<uint32_t>(e);
}

Timekeeper::Timekeeper(const Config& cfg, IClock& clock, uint32_t driftPpm)
    : cfg_(cfg), clock_(clock), driftPpm_(driftPpm) {}

void Timekeeper::advance() {
    const uint32_t now = clock_.nowMs();
    const uint32_t elapsed = now - baseMs_;
    baseUnixMs_ += elapsed;
    agedMs_ += elapsed;
    baseMs_ = now;
}

uint32_t Timekeeper::errorSec() {
    advance();
    const uint64_t sec = agedMs_ / 1000;
    return driftErrorSec(sec > 0xFFFFFFFFULL ? 0xFFFFFFFFUL : static_cast<uint32_t>(sec), driftPpm_);
}

TimeQuality Timekeeper::quality() {
    if (quality_ == TimeQuality::None) return TimeQuality::None;
    if (errorSec() > cfg_.timeToleranceSec) return TimeQuality::None;  // Т-07
    return quality_;
}

uint32_t Timekeeper::nowSec() {
    if (quality_ == TimeQuality::None) return 0;
    advance();
    return static_cast<uint32_t>(baseUnixMs_ / 1000);
}

void Timekeeper::clear() {
    quality_ = TimeQuality::None;
    votes_ = 0;
    lastCorrection_ = 0;
}

void Timekeeper::accept(uint64_t unixMs, TimeQuality q) {
    advance();
    if (quality_ != TimeQuality::None) {
        const int64_t d = static_cast<int64_t>(unixMs) - static_cast<int64_t>(baseUnixMs_);
        lastCorrection_ = static_cast<int32_t>(d / 1000);
    } else {
        lastCorrection_ = 0;
    }
    baseUnixMs_ = unixMs;
    agedMs_ = 0;
    quality_ = q;
    votes_ = 0;
}

bool Timekeeper::set(uint32_t unixSec, TimeQuality q) {
    if (q == TimeQuality::None || !validUnixTime(unixSec, cfg_.minValidYear)) return false;
    accept(static_cast<uint64_t>(unixSec) * 1000ULL, q);
    return true;
}

Timekeeper::Offer Timekeeper::offer(uint32_t unixSec, TimeQuality q, uint32_t transitMs) {
    if (q == TimeQuality::None || !validUnixTime(unixSec, cfg_.minValidYear)) return Offer::Invalid;
    const uint64_t offered = static_cast<uint64_t>(unixSec) * 1000ULL + transitMs + 500;
    const TimeQuality own = quality();
    if (own == TimeQuality::None) {
        accept(offered, q);
        return Offer::Accepted;
    }
    advance();
    const int64_t diffMs = static_cast<int64_t>(offered) - static_cast<int64_t>(baseUnixMs_);
    if (q < own) {
        // Т-04: микросхема часов разошлась с сетью больше чем на Δt_доп.
        const int64_t tol = static_cast<int64_t>(cfg_.timeToleranceSec) * 1000;
        if (own == TimeQuality::Rtc && (diffMs > tol || diffMs < -tol)) {
            accept(offered, q);
            return Offer::Accepted;
        }
        return Offer::Worse;
    }
    if (diffMs < -static_cast<int64_t>(kBackwardSlackSec) * 1000 && q < TimeQuality::Internet) {
        // Назад: нужен kBackwardVotes согласных голосов подряд (в пределах 2 с).
        const int64_t gap = diffMs - voteOffsetMs_;
        if (votes_ == 0 || gap > 2000 || gap < -2000) {
            votes_ = 1;
            voteOffsetMs_ = diffMs;
        } else {
            ++votes_;
        }
        if (votes_ < kBackwardVotes) return Offer::WaitBackward;
    }
    accept(offered, q);
    return Offer::Accepted;
}

}  // namespace loramesh
