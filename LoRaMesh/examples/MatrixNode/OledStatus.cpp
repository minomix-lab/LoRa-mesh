// Дарья, проект «Бегущая строка» (project_LoRa, 2026). Версия для LoRaMesh.
#include "OledStatus.h"

#include <Adafruit_SSD1306.h>
#include <LoRaMesh.h>
#include <status_screen.h>
#include <Wire.h>
#include <U8g2_for_Adafruit_GFX.h>

namespace {

Adafruit_SSD1306 screen(128, 64, &Wire, -1);
U8G2_FOR_ADAFRUIT_GFX font;
bool ready = false;
void row(int y, const char* text) {
  font.setCursor(1, y);
  font.print(text);
}

// До 21 символа шрифта 6x12. Не разрезаем многобайтные буквы UTF-8.
String shortLine(const String& line) {
  size_t cut = 0;
  unsigned chars = 0;
  for (size_t i = 0; i < line.length(); ++i) {
    if ((line[i] & 0xC0) == 0x80) continue;
    if (chars == 18) cut = i;
    if (++chars > 21) return line.substring(0, cut) + "...";
  }
  return line;
}
}

bool OledStatus::begin() {
  loramesh::freeI2cBus(OLED_SDA, OLED_SCL);  // экран мог зависнуть после перезагрузки платы
  if (!Wire.begin(OLED_SDA, OLED_SCL)) return false;
  Wire.beginTransmission(OLED_ADDRESS);
  if (Wire.endTransmission() != 0) return false;
  // Wire уже запущен на выводах T3-S3.
  if (!screen.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS, false, false)) return false;
  screen.setRotation(2); // Плата установлена вверх ногами, поворачиваем OLED на 180°.
  font.begin(screen);
  font.setFont(u8g2_font_6x12_t_cyrillic);
  font.setFontMode(1);
  font.setForegroundColor(SSD1306_WHITE);
  ready = true;
  return true;
}

void OledStatus::update(const Panel& p) {
  if (!ready) return;
  screen.clearDisplay();
  row(9, "Daria #");
  font.print(DEVICE_ID);
  font.print(loramesh::kLongRange ? "  SF10" : "  SF7");
  if (p.error) {
    row(21, "Ошибка радио ");
    font.print(p.error);
  } else if (!p.received) {
    row(21, "Жду сеть LoRaMesh");
  } else {
    row(21, "RSSI ");
    font.print(p.rssi);
    font.print(" дБм");
  }
  row(34, "RX ");
  font.print(p.received);
  font.print("  FWD ");
  font.print(p.forwarded);
  const char* modes[] = {"Строка", "Радуга", "RGB", p.state.fill ? "Заливка" : "Выкл"};
  row(47, modes[p.state.mode]);
  font.print(" ");
  font.print(p.source);
  row(60, shortLine(p.state.text).c_str());
  screen.display();
}
