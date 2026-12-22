// Дарья, проверка MatrixNode через настоящее ядро LoRaMesh и имитатор радио.
// На входе по одному пакету команд в hex. На выходе результат или "-".
#include <cassert>
#include <cstdio>
#include <iostream>
#include <string>
#include "fakes.h"
#include "node.h"
#include "gateway.h"
#include "../LoRaMesh/examples/MatrixNode/MatrixProtocol.h"

using namespace loramesh;
using namespace fake;

// Проверяем и путь через промежуточный узел, когда шлюз Daria напрямую не слышит.
struct TestLink : IServerLink {
  std::string down;
  bool connected() override { return true; }
  const char* name() const override { return "test"; }
  int getDownlink(const char*, char* out, size_t cap, size_t& n) override {
    assert(down.size() < cap);
    n = down.size();
    memcpy(out, down.c_str(), n + 1);
    return 200;
  }
  int postUplink(const char* json, size_t n) override {
    std::cout.write(json, n) << '\n';
    return 200;
  }
};

int main(int argc, char**) {
  FakeTime t;
  FakeMedium air(t);
  air.airScale = 6;
  air.link(5, 2);
  FakeClock clock(t, 11);
  FakeRadio receiver(air, 5), gateway(air, 2);
  Config cfg;
  cfg.deviceId = 5;
  cfg.spreadingFactor = 10;
  cfg.ackWaitMs = 2000;
  cfg.timeRequestOnStart = false;
  Node node(cfg, clock, receiver);
  node.begin();
  matrix::State s;
  s.tick(3000);
  node.onCommand([](const Command& c, CommandReply& r, void* ctx) {
    return c.target == 5 && matrix::apply(*static_cast<matrix::State*>(ctx), c, r, 4000,
                                          {38, 256, true, 53});
  }, &s);
  std::string line;
  if (argc > 1) {
    air.cut(2, 5);
    air.cut(5, 2);
    air.link(2, 3);
    air.link(3, 5);
    FakeRadio relayRadio(air, 3);
    Config gw = cfg, relayCfg = cfg;
    gw.deviceId = 2;
    relayCfg.deviceId = 3;
    Node root(gw, clock, gateway), relay(relayCfg, clock, relayRadio);
    root.begin();
    relay.begin();
    TestLink link;
    std::getline(std::cin, link.down);
    Uplink uplink(gw);
    DownlinkParser parser;
    Gateway bridge(gw, clock, root, link, uplink, parser);
    bridge.begin();
    root.onPacket([](const ReceivedPacket& p, void* ctx) {
      static_cast<Gateway*>(ctx)->onReceived(p);
    }, &bridge);
    for (; t.ms < gw.pollPeriodMs; ++t.ms) {
      air.tick();
      root.loop();
      bridge.loop();
      relay.loop();
      node.loop();
    }
    assert(node.stats().commands == 1 && node.forwarder().stats().forwarded > 0);
    assert(relay.stats().commands == 0 && relay.forwarder().stats().forwarded >= 2);
    return 0;
  }
  while (std::getline(std::cin, line)) {
    uint8_t packet[kMaxPacket];
    assert(line.size() <= 2 * sizeof packet && line.size() % 2 == 0);
    for (size_t i = 0; i < line.size(); i += 2) {
      packet[i/2] = uint8_t(std::stoul(line.substr(i, 2), nullptr, 16));
    }
    receiver.deliver(packet, line.size()/2, -60);
    bool replied = false;
    for (unsigned ms = 0; ms < 10000; ++ms) {
      ++t.ms;
      air.tick();
      node.loop();
      size_t n = sizeof packet;
      int16_t rssi;
      float snr;
      Header h;
      CommandResult result;
      if (gateway.receive(packet, n, rssi, snr) && decodeCommandResult(packet, n, h, result)) {
        assert(h.device == 5 && h.role == Role::Node && !replied);
        for (size_t i = 0; i < n; ++i) printf("%02x", unsigned(packet[i]));
        replied = true;
      }
    }
    if (!replied) printf("-");
    printf("\n");
    fflush(stdout);
  }
}
