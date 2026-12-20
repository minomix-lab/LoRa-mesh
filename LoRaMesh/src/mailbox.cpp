#include "mailbox.h"

#include <string.h>

namespace loramesh {

static_assert(Mailbox::kPerLeaf > 0 && Mailbox::kPerLeaf <= Mailbox::kSlots,
              "N_ящ: от 1 до mailboxSlots");
static_assert(Mailbox::kLeaves > 0, "mailboxLeaves: хотя бы 1");

Mailbox::Mailbox(const Config& cfg) : cfg_(cfg) {}

int Mailbox::findNeighbor(uint16_t leaf) const {
    for (size_t i = 0; i < kLeaves; ++i) {
        if (neighbors_[i].used && neighbors_[i].leaf == leaf) return static_cast<int>(i);
    }
    return -1;
}

bool Mailbox::isNeighbor(uint16_t leaf) const { return findNeighbor(leaf) >= 0; }

size_t Mailbox::neighbors() const {
    size_t n = 0;
    for (const Neighbor& e : neighbors_) n += e.used ? 1 : 0;
    return n;
}

void Mailbox::dropLeaf(uint16_t leaf) {
    for (Slot& s : slots_) {
        if (s.used && s.leaf == leaf) s.used = false;
    }
}

void Mailbox::heard(uint16_t leaf, uint32_t nowMs) {
    if (leaf == kBroadcast) return;
    int i = findNeighbor(leaf);
    if (i < 0) {
        // Свободное место, иначе - сосед, которого не слышали дольше всех.
        i = 0;
        for (size_t k = 0; k < kLeaves; ++k) {
            if (!neighbors_[k].used) {
                i = static_cast<int>(k);
                break;
            }
            if (static_cast<int32_t>(neighbors_[k].lastMs - neighbors_[i].lastMs) < 0)
                i = static_cast<int>(k);
        }
        if (neighbors_[i].used) {
            dropLeaf(neighbors_[i].leaf);
            ++stats_.forgotten;
        }
        neighbors_[i].used = true;
        neighbors_[i].leaf = leaf;
    }
    neighbors_[i].lastMs = nowMs;
}

size_t Mailbox::pending(uint16_t leaf) const {
    size_t n = 0;
    for (const Slot& s : slots_) n += (s.used && s.leaf == leaf) ? 1 : 0;
    return n;
}

size_t Mailbox::total() const {
    size_t n = 0;
    for (const Slot& s : slots_) n += s.used ? 1 : 0;
    return n;
}

// Самая старая команда листа (ofLeaf) или всего узла. -1 - нет ни одной.
int Mailbox::oldestSlot(bool ofLeaf, uint16_t leaf) const {
    int best = -1;
    for (size_t i = 0; i < kSlots; ++i) {
        const Slot& s = slots_[i];
        if (!s.used || (ofLeaf && s.leaf != leaf)) continue;
        if (best < 0 || static_cast<int32_t>(s.order - slots_[best].order) < 0)
            best = static_cast<int>(i);
    }
    return best;
}

Mailbox::PutResult Mailbox::putFor(uint16_t leaf, const Command& c, uint32_t nowMs) {
    const uint32_t keep = c.ttlMin != 0 ? c.ttlMin * 60000UL : cfg_.mailboxKeepMs;
    // Та же команда уже лежит - сервер повторил её: продлить срок.
    for (Slot& s : slots_) {
        if (s.used && s.leaf == leaf && s.id == c.id) {
            s.untilMs = nowMs + keep;
            ++stats_.refreshed;
            return PutResult::Refreshed;
        }
    }
    bool evicted = false;
    if (pending(leaf) >= kPerLeaf) {  // Н-13: ящик листа полон
        slots_[oldestSlot(true, leaf)].used = false;
        evicted = true;
    }
    int free = -1;
    for (size_t i = 0; i < kSlots && free < 0; ++i) {
        if (!slots_[i].used) free = static_cast<int>(i);
    }
    if (free < 0) {  // общее место кончилось
        free = oldestSlot(false, 0);
        slots_[free].used = false;
        evicted = true;
    }
    if (evicted) ++stats_.evicted;
    Slot& s = slots_[free];
    s.used = true;
    s.leaf = leaf;
    s.target = c.target;
    s.id = c.id;
    s.code = c.code;
    s.ttlMin = c.ttlMin;
    s.valueLen = static_cast<uint8_t>(c.valueLen);
    if (c.valueLen > 0) memcpy(s.value, c.value, c.valueLen);
    s.order = order_++;
    s.untilMs = nowMs + keep;
    ++stats_.stored;
    return evicted ? PutResult::Evicted : PutResult::Stored;
}

Mailbox::PutResult Mailbox::put(const Command& c, uint32_t nowMs) {
    if (c.valueLen > kMaxValue || (c.valueLen > 0 && c.value == nullptr) || c.code > kMaxCode)
        return PutResult::TooBig;
    if (c.target != kBroadcast) {
        if (!isNeighbor(c.target)) {
            ++stats_.notNeighbor;
            return PutResult::NotNeighbor;
        }
        return putFor(c.target, c, nowMs);
    }
    // «Всем» (Н-11): копия в ящик каждого соседа-листа.
    PutResult r = PutResult::NotNeighbor;
    for (const Neighbor& e : neighbors_) {
        if (!e.used) continue;
        const PutResult one = putFor(e.leaf, c, nowMs);
        if (r == PutResult::NotNeighbor || one == PutResult::Evicted) r = one;
    }
    if (r == PutResult::NotNeighbor) ++stats_.notNeighbor;
    return r;
}

size_t Mailbox::fill(uint16_t leaf, size_t skip, AckWriter& w) const {
    // По порядку поступления: каждый раз ищем следующую по order.
    size_t index = 0;
    size_t added = 0;
    bool havePrev = false;
    uint32_t prev = 0;
    for (;;) {
        int next = -1;
        for (size_t i = 0; i < kSlots; ++i) {
            const Slot& s = slots_[i];
            if (!s.used || s.leaf != leaf) continue;
            if (havePrev && static_cast<int32_t>(s.order - prev) <= 0) continue;
            if (next < 0 || static_cast<int32_t>(s.order - slots_[next].order) < 0)
                next = static_cast<int>(i);
        }
        if (next < 0) break;
        const Slot& s = slots_[next];
        prev = s.order;
        havePrev = true;
        if (index++ < skip) continue;
        Command c;
        c.target = s.target;
        c.id = s.id;
        c.ttlMin = s.ttlMin;
        c.code = s.code;
        c.value = s.valueLen > 0 ? s.value : nullptr;
        c.valueLen = s.valueLen;
        if (!w.addCommand(c)) break;  // не влезла - остальные в следующий раз
        ++added;
    }
    return added;
}

bool Mailbox::remove(uint16_t leaf, uint16_t commandId) {
    for (Slot& s : slots_) {
        if (s.used && s.leaf == leaf && s.id == commandId) {
            s.used = false;
            ++stats_.delivered;
            return true;
        }
    }
    return false;
}

void Mailbox::expire(uint32_t nowMs) {
    for (Slot& s : slots_) {
        if (s.used && due(nowMs, s.untilMs)) {
            s.used = false;
            ++stats_.expired;
        }
    }
    for (Neighbor& e : neighbors_) {
        if (e.used && nowMs - e.lastMs >= cfg_.neighborForgetMs) {
            e.used = false;
            dropLeaf(e.leaf);
            ++stats_.forgotten;
        }
    }
}

void Mailbox::clear() {
    for (Slot& s : slots_) s.used = false;
    for (Neighbor& e : neighbors_) e.used = false;
}

}  // namespace loramesh
