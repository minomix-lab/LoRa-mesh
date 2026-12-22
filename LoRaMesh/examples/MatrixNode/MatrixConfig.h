// Дарья, проект «Бегущая строка» (project_LoRa, 2026). Версия для LoRaMesh.
#pragma once
#include <Arduino.h>

// На этой макетке GPIO38 проверен скетчем test_0.
#ifndef MATRIX_PIN
#define MATRIX_PIN 38
#endif
#if MATRIX_PIN < 0
#error "Set MATRIX_PIN in MatrixConfig.h to a verified GPIO before uploading"
#endif

constexpr uint8_t MATRIX_WIDTH = 32;
constexpr uint8_t MATRIX_HEIGHT = 8;
// Биты совпадают с NeoMatrix, чтобы сохранить уже выбранную разводку.
constexpr uint8_t LAYOUT_BOTTOM = 1;
constexpr uint8_t LAYOUT_RIGHT = 2;
constexpr uint8_t LAYOUT_CORNER = LAYOUT_BOTTOM | LAYOUT_RIGHT;
constexpr uint8_t LAYOUT_COLUMNS = 4;
constexpr uint8_t LAYOUT_ZIGZAG = 8;
constexpr uint8_t MATRIX_LAYOUT = LAYOUT_ZIGZAG; // Слева сверху, по строкам.

// Встроенный экран SSD1306 на LilyGO T3-S3.
constexpr int OLED_SDA = 18;
constexpr int OLED_SCL = 17;
constexpr uint8_t OLED_ADDRESS = 0x3C;

constexpr uint16_t DEVICE_ID = 5;
constexpr bool LONG_RANGE = true;  // Как в Gateway.
constexpr int8_t TX_POWER_DBM = LONG_RANGE ? 14 : -9;  // Как в Gateway, Node и Leaf.
static_assert(DEVICE_ID > 0 && DEVICE_ID < 65535, "Нужен адрес устройства");
