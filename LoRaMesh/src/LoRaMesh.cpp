#ifdef ARDUINO

#include "LoRaMesh.h"

namespace loramesh {

LoRaMesh::LoRaMesh(const Config& cfg, const BoardPins& pins)
    : cfg_(cfg), radio_(pins, cfg_), node_(cfg_, clock_, radio_) {}

bool LoRaMesh::begin() {
    if (!radio_.begin()) return false;
    node_.begin();
    return true;
}

void LoRaMesh::loop() {
    node_.loop();
    if (node_.rebootDue()) {  // команда 6: результат ушёл - перезагрузиться
        delay(50);
        ESP.restart();
    }
}

// --- Лист со сном ---

LoRaMeshLeaf::LoRaMeshLeaf(const Config& cfg, const BoardPins& pins)
    : cfg_(cfg), pins_(pins), radio_(pins, cfg_), leaf_(cfg_, clock_, radio_, storage_) {}

uint32_t LoRaMeshLeaf::wakeCount() const { return espWakeCount(); }

LeafState::LoadResult LoRaMeshLeaf::begin() {
    // ESP8266: длинный сон идёт частями - если не доспали, снова уснуть.
    if (!fakeWoke_) espContinueLongSleep();
    reason_ = fakeWoke_ ? ResetReason::DeepSleep : espResetReason();
    // Счётчик пробуждений переживает сон (память часов), но не включение.
    espSetWakeCount(reason_ == ResetReason::DeepSleep ? espWakeCount() + 1 : 1);
    espReleaseHold(pins_.cs);
    espStartSleepWarning(cfg_.sleepWarnMs);  // П-05
    bool exact = false;
    const uint32_t now = espUnixTime(exact);
    return leaf_.begin(now, exact, reason_);
}

SessionResult LoRaMeshLeaf::runSession() {
    if (!leaf_.startSession()) return leaf_.result();
    while (leaf_.loop() == SessionResult::Running) delay(1);
    if (leaf_.timeChanged()) espSetUnixTime(leaf_.nowSec());
    if (leaf_.rebootRequested()) {
        // Команда 6: результат отправлен - сохранить память во сне и
        // перезагрузиться (память во сне это переживает, повтор команды
        // не перезагрузит плату снова).
        leaf_.end();
        delay(50);
        ESP.restart();
    }
    return leaf_.result();
}

void LoRaMeshLeaf::sleepUntilNext() {
    lastSleepMs_ = leaf_.sleepMs();
    leaf_.end();
    // Радио после включения питания не спит само: если в это пробуждение
    // оно не включалось, включить и сразу усыпить (кроме просадки - П-06).
    if (reason_ != ResetReason::DeepSleep && reason_ != ResetReason::Brownout &&
        leaf_.stats().sessions == 0 && radio_.begin())
        radio_.sleep();
    if (realSleep_) espDeepSleep(lastSleepMs_, pins_.cs);
    espCancelSleepWarning();
    fakeWoke_ = true;
    delay(lastSleepMs_);
}

}  // namespace loramesh

#endif  // ARDUINO
