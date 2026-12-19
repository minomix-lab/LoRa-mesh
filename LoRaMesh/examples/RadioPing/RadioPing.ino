// RadioPing - проверка радио между двумя платами LilyGo T3S3 SX1262.
//
// Обе платы прошиваются этим скетчем и сразу слушают эфир.
// Нажмите кнопку BOOT на одной плате - она начнёт раз в 2 секунды
// передавать «ping N». Вторая плата печатает в мониторе порта
// (скорость 115200) строку: ping N, RSSI -40, SNR 9.5
// Ещё одно нажатие BOOT - плата снова только слушает.
//
// Кнопку не держать при включении: BOOT при включении переводит
// ESP32 в режим загрузки прошивки, и скетч не запустится.

#include <LoRaMesh.h>

// На T3S3 кабель USB подключён прямо к ESP32-S3: без этого пункта
// печать уходит не в USB, и монитор порта пуст.
#if defined(ARDUINO_LILYGO_T3S3_SX1262) && !ARDUINO_USB_CDC_ON_BOOT
#error "Включите Инструменты - USB CDC On Boot - Enabled"
#endif

using namespace loramesh;

Config config;                         // настройки по умолчанию: 869,0 МГц, 25 мВт, SF7
RadioSx1262 radio(kPinsT3S3, config);  // выводы платы T3S3

bool sending = false;      // передаёт ли эта плата
uint32_t pingNumber = 0;   // номер следующего ping
uint32_t lastSendMs = 0;   // когда был последний ping
bool lastButton = HIGH;    // кнопка в прошлый раз (HIGH - не нажата)

void blink() {
    digitalWrite(kPinsT3S3.led, HIGH);
    delay(30);
    digitalWrite(kPinsT3S3.led, LOW);
}

void setup() {
    Serial.begin(115200);
    // ESP32-S3 печатает через USB: ждём, пока откроется монитор порта (до 3 с).
    while (!Serial && millis() < 3000) {
    }
    pinMode(kPinsT3S3.button, INPUT_PULLUP);
    pinMode(kPinsT3S3.led, OUTPUT);

    Serial.println();
    Serial.println("RadioPing: проверка радио");
    if (!radio.begin()) {
        Serial.printf("ОШИБКА: радио не отвечает, код %d\n", radio.lastError());
        Serial.println("Проверьте, что в Инструменты - Revision выбрано Radio-SX1262.");
        while (true) {  // часто мигаем: что-то не так
            blink();
            delay(200);
        }
    }
    Serial.printf("Радио готово: %.1f МГц, %d дБм, SF%d. Пакет ping летит %u мс.\n",
                  config.frequencyMHz, config.txPowerDbm, config.spreadingFactor,
                  (unsigned)radio.airTimeMs(12));
    Serial.println("Слушаю эфир. Нажмите BOOT, чтобы передавать ping.");
}

void loop() {
    // Нажатие BOOT переключает «слушаю» и «передаю».
    bool button = digitalRead(kPinsT3S3.button);
    if (lastButton == HIGH && button == LOW) {
        sending = !sending;
        Serial.println(sending ? "Передаю ping раз в 2 с." : "Только слушаю.");
        delay(50);  // дребезг контактов
    }
    lastButton = button;

    if (sending && millis() - lastSendMs >= 2000) {
        lastSendMs = millis();
        char text[24];
        int len = snprintf(text, sizeof text, "ping %lu", (unsigned long)pingNumber);
        int st = radio.send(reinterpret_cast<const uint8_t*>(text), len);
        if (st == 0) {
            Serial.printf("отправил %s\n", text);
            pingNumber++;
            blink();
        } else {
            Serial.printf("ОШИБКА передачи, код %d\n", st);
        }
    }

    uint8_t buf[kMaxPacket];
    size_t len = sizeof buf;
    int16_t rssi = 0;
    float snr = 0;
    if (radio.receive(buf, len, rssi, snr)) {
        // Печатаем принятые байты как текст; непечатные - точкой.
        for (size_t i = 0; i < len; i++) {
            Serial.print(buf[i] >= 32 && buf[i] < 127 ? (char)buf[i] : '.');
        }
        Serial.printf(", RSSI %d, SNR %.1f", rssi, snr);
        if (radio.crcErrors() > 0) {
            Serial.printf(" (испорченных пакетов: %lu)", (unsigned long)radio.crcErrors());
        }
        Serial.println();
        blink();
    }
}
