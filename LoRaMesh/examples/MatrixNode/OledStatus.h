// Дарья, проект «Бегущая строка» (project_LoRa, 2026). Версия для LoRaMesh.
#pragma once
#include "MatrixConfig.h"
#include "MatrixProtocol.h"

// Копируется в очередь целиком, указателей на принятый пакет здесь нет.
struct Panel {
  matrix::State state;
  uint32_t received = 0, forwarded = 0, commands = 0;
  int error = 0, rssi = 0;
  char source[32] = "";
};

namespace OledStatus {
bool begin();
void update(const Panel& panel);
}
