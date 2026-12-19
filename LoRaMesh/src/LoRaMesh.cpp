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

void LoRaMesh::loop() { node_.loop(); }

}  // namespace loramesh

#endif  // ARDUINO
