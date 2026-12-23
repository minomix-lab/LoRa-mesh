// Дарья, проект «Бегущая строка» (project_LoRa, 2026). Версия для LoRaMesh.
// Внешние библиотеки: RadioLib и ArduinoJson (MIT), NeoPixel (LGPL-3.0),
// GFX (BSD-2), SSD1306 (BSD-3), BusIO (MIT), U8g2_for_Adafruit_GFX (BSD-2).
#include <LoRaMesh.h>
#include "MatrixDisplay.h"
#include "OledStatus.h"

#if !ARDUINO_USB_CDC_ON_BOOT
#error "Включите USB CDC On Boot в меню Инструменты"
#endif

using namespace loramesh;

Config makeConfig() {
  Config c;
  c.deviceId = DEVICE_ID;
  applyRange(c);
  return c;
}

LoRaMesh mesh(makeConfig());
MatrixDisplay display;
Panel panel;
QueueHandle_t frames;
bool radioReady = false;

// Только эта задача работает с дисплеями после setup().
void drawTask(void*) {
  Panel current;
  // До первой копии состояние по умолчанию могло затереть разводку из NVS.
  xQueueReceive(frames, &current, portMAX_DELAY);
  bool dirty = true;
  uint32_t last = millis() - 1000;
  for (;;) {
    if (xQueueReceive(frames, &current, 0) == pdTRUE) dirty = true;
    const auto mode = current.state.mode;
    current.state.tick(millis());
    if (mode != current.state.mode) dirty = true;
    display.update(current.state);
    if (dirty && millis() - last >= 1000) {
      OledStatus::update(current);
      last = millis();
      dirty = false;
    }
    delay(1);
  }
}

// Сколько плат переслали последнюю команду по дороге сюда: счётчик прыжков
// начинается с H_нач, каждая переславшая плата уменьшает его на 1.
unsigned relays = 0;

// Вызывается до разбора пакета, поэтому к onCommand число уже готово.
bool countRelays(const uint8_t* data, size_t len, int16_t, void*) {
  Header h;
  if (decodeHeader(data, len, h) && h.type == PacketType::Command) {
    const unsigned first = mesh.config().initialHops;
    relays = h.hops < first ? first - h.hops : 0;
  }
  return true;
}

// К тексту с сервера - число пересылок, если помещается. Ответ серверу не меняется.
void addRelays() {
  char tail[40];
  const size_t used = strlen(panel.state.text);
  const size_t n = snprintf(tail, sizeof tail, " (пересылок: %u)", relays);
  if (used + n <= matrix::MaxText) memcpy(panel.state.text + used, tail, n + 1);
}

bool onCommand(const Command& c, CommandReply& reply, void*) {
  if (c.target != DEVICE_ID) return false;
  if (!matrix::apply(panel.state, c, reply, millis(), display.diagnostics())) return false;
  if (reply.status == CommandStatus::Done) {
    if (c.code == matrix::Text) addRelays();
    Serial.printf("команда %u: пересылок по дороге %u\n", unsigned(c.id), relays);
    snprintf(panel.source, sizeof panel.source, "LoRa #%u", unsigned(c.id));
    xQueueOverwrite(frames, &panel);
  }
  return true;
}

// Отладка по USB использует те же коды и тот же обработчик, что и радио.
void executeLine(const char* line, size_t len) {
  struct Button { const char* name; uint16_t code; size_t size; uint8_t bytes[3]; };
  static const Button buttons[] = {
    {"/yellow", 81, 3, {255,80,0}}, {"/red", 81, 3, {255,0,0}},
    {"/green", 81, 3, {0,255,0}}, {"/blue", 81, 3, {0,0,255}},
    {"/white", 81, 3, {255,255,255}}, {"/scroll", 82, 1, {0}}, {"/rainbow", 82, 1, {1}},
    {"/rgb", 82, 1, {2}}, {"/off", 83, 3, {}},
    {"/test_blue", 83, 3, {0,0,255}}, {"/test_temperature", 83, 3, {255,255,255}},
    {"/status", 86, 0, {}}, {"/next", 87, 0, {}}
  };
  Command cmd;
  cmd.code = matrix::Text;
  cmd.value = reinterpret_cast<const uint8_t*>(line);
  cmd.valueLen = len;
  for (const auto& button : buttons) {
    if (len != strlen(button.name) || memcmp(line, button.name, len)) continue;
    cmd.code = button.code;
    cmd.value = button.bytes;
    cmd.valueLen = button.size;
    break;
  }
  CommandReply reply;
  const auto d = display.diagnostics();
  matrix::apply(panel.state, cmd, reply, millis(), d);
  if (reply.status != CommandStatus::Done) {
    Serial.println("Проверьте текст UTF-8.");
    return;
  }
  strcpy(panel.source, "USB");
  xQueueOverwrite(frames, &panel);
  Serial.printf("USB %u: GPIO%u, LED %u, RMT %u, пик %u, яркость %u, разводка %u\n",
                cmd.code, d.pin, d.pixels, d.rmt, d.peak, panel.state.brightness, panel.state.layout);
}

void readSerial() {
  static char line[matrix::MaxText + 1];
  static size_t n = 0;
  static uint32_t lastByte = 0;
  // Ограничиваем работу за один проход, даже если USB непрерывно занят.
  for (int i = 0; i < 64; ++i) {
    int ch = Serial.read();
    if (ch < 0 && (!n || millis() - lastByte < 250)) break;
    if (ch < 0 || ch == '\r' || ch == '\n') {
      if (n > matrix::MaxText) Serial.println("Максимум 240 байт.");
      else if (n) executeLine(line, n);
      n = 0;
      break;
    }
    lastByte = millis();
    if (n < sizeof line) line[n++] = char(ch);
  }
}

void setup() {
  Serial.begin(115200);
  display.begin(panel.state);
  if (!OledStatus::begin()) Serial.println("OLED недоступен");
  frames = xQueueCreate(1, sizeof(Panel));
  if (!frames || xTaskCreatePinnedToCore(drawTask, "matrix", 8192, nullptr, 1, nullptr, 0) != pdPASS) {
    Serial.println("Не удалось запустить матрицу");
    frames = nullptr;
    return;
  }
  mesh.onCommand(onCommand);
  mesh.setRxFilter(countRelays);
  radioReady = mesh.begin();
  if (!radioReady) {
    panel.error = mesh.radioError();
    Serial.printf("Ошибка SX1262: %d\n", panel.error);
  }
  panel.state.checkStart = millis();
  xQueueOverwrite(frames, &panel);
}

void loop() {
  if (frames) {
    if (radioReady) mesh.loop();
    panel.state.tick(millis());
    readSerial();
    const auto& stats = mesh.stats();
    const auto forwarded = mesh.forwardStats().forwarded;
    if (panel.received != stats.radioPackets || panel.forwarded != forwarded ||
        panel.commands != stats.commands) {
      panel.received = stats.radioPackets;
      panel.forwarded = forwarded;
      panel.commands = stats.commands;
      panel.rssi = stats.lastRssi;
      xQueueOverwrite(frames, &panel);
      if (Serial) Serial.printf("Daria #%u RX %lu RSSI %d FWD %lu CMD %lu %s\n",
          DEVICE_ID, (unsigned long)panel.received, panel.rssi, (unsigned long)forwarded,
          (unsigned long)panel.commands, panel.source);
    }
  }
  delay(1);
}
