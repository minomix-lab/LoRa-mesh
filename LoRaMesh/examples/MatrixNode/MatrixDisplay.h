// Дарья, проект «Бегущая строка» (project_LoRa, 2026). Версия для LoRaMesh.
#pragma once
#include "MatrixConfig.h"
#include "MatrixProtocol.h"
#include <Adafruit_NeoPixel.h>
#include <Adafruit_GFX.h>
#include <U8g2_for_Adafruit_GFX.h>
#include <atomic>

class MatrixDisplay {
 public:
  void begin(matrix::State& state);
  void update(const matrix::State& state);
  matrix::Diagnostics diagnostics() const;
 private:
  Adafruit_NeoPixel leds{MATRIX_WIDTH * MATRIX_HEIGHT, MATRIX_PIN, NEO_GRB + NEO_KHZ800};
  GFXcanvas1 canvas{MATRIX_WIDTH, MATRIX_HEIGHT};
  U8G2_FOR_ADAFRUIT_GFX font;
  std::atomic<uint16_t> peakPixels{0};
  std::atomic<bool> rmt{false};
  int16_t x = MATRIX_WIDTH, width = 0;
  uint32_t previousStep = 0, revision = UINT32_MAX;
  uint8_t previousMode = 255, brightness = 0;
};
