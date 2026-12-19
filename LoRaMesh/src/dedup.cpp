#include "dedup.h"

namespace loramesh {

int DedupTable::find(uint16_t device, uint16_t seq, uint8_t type, uint32_t nowMs) const {
    for (size_t i = 0; i < kSize; ++i) {
        const Entry& e = entries_[i];
        if (alive(e, nowMs) && e.device == device && e.seq == seq && e.type == type) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

DedupTable::Result DedupTable::mark(uint16_t device, uint16_t seq, PacketType type,
                                    uint32_t nowMs) {
    expire(nowMs);
    const uint8_t t = static_cast<uint8_t>(type);
    const int i = find(device, seq, t, nowMs);
    if (i >= 0) {
        Entry& e = entries_[i];
        if (e.copies < 255) ++e.copies;
        return {false, e.copies};
    }
    // Новый пакет - на место самой старой записи кольца.
    entries_[next_] = {device, seq, t, 1, nowMs};
    next_ = (next_ + 1) % kSize;
    return {true, 1};
}

bool DedupTable::seen(uint16_t device, uint16_t seq, PacketType type, uint32_t nowMs) const {
    return find(device, seq, static_cast<uint8_t>(type), nowMs) >= 0;
}

void DedupTable::expire(uint32_t nowMs) {
    for (Entry& e : entries_) {
        if (e.copies != 0 && !alive(e, nowMs)) e.copies = 0;
    }
}

void DedupTable::clear() {
    for (Entry& e : entries_) e.copies = 0;
    next_ = 0;
}

size_t DedupTable::count() const {
    size_t n = 0;
    for (const Entry& e : entries_) n += e.copies != 0 ? 1 : 0;
    return n;
}

}  // namespace loramesh
