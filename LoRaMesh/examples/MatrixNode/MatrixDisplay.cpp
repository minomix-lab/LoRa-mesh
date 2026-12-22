// Дарья, проект «Бегущая строка» (project_LoRa, 2026). Версия для LoRaMesh.
#include "MatrixDisplay.h"
#include <Preferences.h>
#include <esp32-hal-periman.h>

namespace {
Preferences settings;
bool canSave = false;
uint8_t layout = MATRIX_LAYOUT;

// Для одной панели проверяем все сочетания угла, оси и направления цепочки.
uint16_t pixelIndex(uint16_t x, uint16_t y) {
  if (layout & LAYOUT_RIGHT) x = MATRIX_WIDTH - 1 - x;
  if (layout & LAYOUT_BOTTOM) y = MATRIX_HEIGHT - 1 - y;
  const bool columns = layout & LAYOUT_COLUMNS;
  const uint16_t line = columns ? x : y;
  const uint16_t length = columns ? MATRIX_HEIGHT : MATRIX_WIDTH;
  uint16_t offset = columns ? y : x;
  if ((layout & LAYOUT_ZIGZAG) && (line & 1)) offset = length - 1 - offset;
  return line * length + offset;
}
}

void MatrixDisplay::begin(matrix::State& state) {
  canSave = settings.begin("matrix-test", false);
  if (canSave) layout = settings.getUChar("layout", MATRIX_LAYOUT);
  leds.begin();
  layout &= 15;
  state.layout = layout;
  leds.setBrightness(state.brightness);
  leds.clear();
  leds.show();
  font.begin(canvas);
  font.setFont(u8g2_font_5x8_t_cyrillic);
  font.setFontMode(1);
  font.setForegroundColor(1);
}

matrix::Diagnostics MatrixDisplay::diagnostics() const {
  return {MATRIX_PIN, MATRIX_WIDTH * MATRIX_HEIGHT, rmt.load(), peakPixels.load()};
}

void MatrixDisplay::update(const matrix::State& s) {
  const uint32_t now = millis();
  const uint32_t interval = s.mode == matrix::Scroll ? s.stepMs :
                            s.mode == matrix::Rainbow ? 20 : 60;
  if (s.layout != layout) {
    layout = s.layout;
    if (!canSave || settings.putUChar("layout", layout) != 1)
      Serial.println("Разводка действует до перезапуска.");
  }
  if (revision != s.revision) {
    revision = s.revision;
    width = font.getUTF8Width(s.text);
    peakPixels = 0;
    x = MATRIX_WIDTH;
    previousStep = now - interval;
  }
  if (previousMode != s.mode || brightness != s.brightness) {
    if (s.mode == matrix::Check) x = MATRIX_WIDTH;
    previousMode = s.mode;
    brightness = s.brightness;
    leds.setBrightness(brightness);
    previousStep = now - interval;
  }
  if (now - previousStep < interval) return;
  previousStep = now;
  rmt = perimanGetPinBusType(MATRIX_PIN) == ESP32_BUS_TYPE_RMT_TX;
  if (s.mode == matrix::Solid) {
    leds.fill(s.fill);
    leds.show();
    return;
  }
  if (s.mode == matrix::Rainbow) {
    // Один оборот за 8,192 с. Фаза замыкается и при переполнении millis().
    const uint16_t phase = uint16_t(now * 8UL);
    for (uint16_t col = 0; col < MATRIX_WIDTH; ++col) {
      const uint16_t hue = uint16_t(col * 65536UL / MATRIX_WIDTH - phase);
      const uint32_t color = leds.ColorHSV(hue, 255, 170);
      for (uint16_t row = 0; row < MATRIX_HEIGHT; ++row) {
        leds.setPixelColor(pixelIndex(col, row), color);
      }
    }
    leds.show();
    return;
  }
  if (s.mode == matrix::Check) {
    const unsigned long elapsed = now - s.checkStart;
    if (elapsed < 3000) {
      // Повторяем кадры на случай, если питание матрицы включили позже.
      leds.fill(elapsed < 1000 ? leds.Color(255, 0, 0) :
                  elapsed < 2000 ? leds.Color(0, 255, 0) : leds.Color(0, 0, 255));
      leds.show();
      return;
    }
  }
  canvas.fillScreen(0);
  font.setCursor(x, 7); // Базовая линия шрифта на матрице высотой 8 пикселей.
  font.print(s.text);

  // Шрифт рисует только маску. На GPIO38 отправляем пиксели как в test_0.
  leds.clear();
  uint16_t lit = 0;
  for (uint16_t row = 0; row < MATRIX_HEIGHT; ++row) {
    for (uint16_t col = 0; col < MATRIX_WIDTH; ++col) {
      if (!canvas.getPixel(col, row)) continue;
      leds.setPixelColor(pixelIndex(col, row), s.color);
      ++lit;
    }
  }
  if (lit > peakPixels) peakPixels = lit;
  leds.show();
  if (--x < -width) x = MATRIX_WIDTH;
}
