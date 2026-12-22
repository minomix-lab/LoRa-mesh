// Дарья, проект «Бегущая строка» (project_LoRa, 2026). Версия для LoRaMesh.
#pragma once
#include <commands.h>
#include <string.h>

namespace matrix {
using loramesh::Command;
using loramesh::CommandReply;
using loramesh::CommandStatus;

enum Code : uint16_t {
  Text = 80, Color, Effect, Fill, Brightness, Speed, Diagnostic, NextLayout
};
enum Mode : uint8_t { Scroll, Rainbow, Check, Solid };
constexpr size_t MaxText = 240;

struct State {
  char text[MaxText + 1] = "Введите текст";
  uint32_t color = 0xFF5000, fill = 0;
  uint32_t checkStart = 0, revision = 0;
  uint16_t stepMs = 60;
  uint8_t brightness = 5, layout = 8;
  Mode mode = Check;

  void tick(uint32_t now) {
    if (mode == Check && now - checkStart >= 3000) mode = Scroll;
  }
};

struct Diagnostics {
  uint8_t pin;
  uint16_t pixels;
  bool rmt;
  uint16_t peak;
};

// Одна строка UTF-8, без управляющих символов, суррогатов и избыточных кодировок.
inline bool validText(const uint8_t* p, size_t n) {
  if (n == 0 || n > MaxText) return false;
  for (size_t i = 0; i < n;) {
    const uint8_t b = p[i++];
    if (b < 32 || b == 127) return false;
    if (b < 128) continue;
    if (b < 0xC2 || b > 0xF4) return false;
    unsigned tail = b < 0xE0 ? 1 : b < 0xF0 ? 2 : 3;
    if (i + tail > n) return false;
    if ((b == 0xE0 && p[i] < 0xA0) || (b == 0xED && p[i] > 0x9F) ||
        (b == 0xF0 && p[i] < 0x90) || (b == 0xF4 && p[i] > 0x8F)) return false;
    while (tail--) if ((p[i++] & 0xC0) != 0x80) return false;
  }
  return true;
}

inline void writeRgb(uint8_t* p, uint32_t rgb) {
  p[0] = rgb >> 16;
  p[1] = rgb >> 8;
  p[2] = rgb;
}

inline void report(const State& s, CommandReply& r) {
  static_assert(loramesh::kMaxResultData >= 32, "Нужно 32 байта ответа");
  uint8_t* b = r.data;
  b[0] = 'M';
  b[1] = s.mode;
  writeRgb(b + 2, s.color);
  writeRgb(b + 5, s.fill);
  b[8] = s.brightness;
  b[9] = s.layout;
  b[10] = strlen(s.text);
  size_t n = b[10] > 21 ? 21 : b[10];
  while (n && (s.text[n] & 0xC0) == 0x80) --n;
  memcpy(b + 11, s.text, n);
  r.len = 11 + n;
}

// Здесь меняется только состояние. Запись во флеш и рисование выполняет другая задача.
inline bool apply(State& s, const Command& c, CommandReply& r, uint32_t now,
                  const Diagnostics& d) {
  if (c.code < 80 || c.code > 95) return false;
  r.len = 0;
  r.status = CommandStatus::BadValue;
  const uint8_t* v = c.value;
  const size_t n = c.valueLen;
  if (n && !v) return true;
  switch (c.code) {
    case Text:
      if (!validText(v, n)) return true;
      memcpy(s.text, v, n);
      s.text[n] = 0;
      ++s.revision;
      if (s.mode == Rainbow) s.mode = Scroll;
      break;
    case Color:
    case Fill: {
      if (n != 3) return true;
      uint32_t rgb = (uint32_t(v[0]) << 16) | (uint32_t(v[1]) << 8) | v[2];
      if (c.code == Color) { s.color = rgb; s.mode = Scroll; }
      else { s.fill = rgb; s.mode = Solid; }
      break;
    }
    case Effect:
      if (n != 1 || v[0] > Check) return true;
      s.mode = Mode(v[0]);
      if (s.mode == Check) s.checkStart = now;
      break;
    case Brightness:
      if (n != 1 || !v[0] || v[0] > 40) return true;
      s.brightness = v[0];
      break;
    case Speed: {
      if (n != 2) return true;
      uint16_t ms = v[0] | (uint16_t(v[1]) << 8);
      if (ms < 20 || ms > 1000) return true;
      s.stepMs = ms;
      break;
    }
    case Diagnostic: {
      if (n) return true;
      uint8_t data[] = {'S', d.pin, uint8_t(d.pixels), uint8_t(d.pixels >> 8),
                        uint8_t(d.rmt), uint8_t(d.peak), uint8_t(d.peak >> 8)};
      r.set(data, sizeof data);
      r.status = CommandStatus::Done;
      return true;
    }
    case NextLayout:
      if (n) return true;
      // Как в project_LoRa: ось, угол, затем направление цепочки.
      s.layout ^= 4;
      if (!(s.layout & 4)) {
        if ((s.layout & 3) == 3) s.layout ^= 8;
        s.layout = (s.layout & ~3) | ((s.layout + 1) & 3);
      }
      break;
    default:
      r.status = CommandStatus::UnknownCode;
      return true;
  }
  s.tick(now);
  r.status = CommandStatus::Done;
  report(s, r);
  return true;
}
}  // namespace matrix
