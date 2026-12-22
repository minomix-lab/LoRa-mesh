// ESP8266_SX1276_SelfTest - стандартная проверка платы ESP8266 (модуль
// ESP8266MOD, NodeMCU, Wemos D1 mini) с радиомодулем LoRa SX1276 (RFM95W,
// Ra-01H, Ra-02 868 и подобные). Не зависит от библиотеки LoRaMesh.
// Радио - через RadioLib (MIT, автор Jan Gromes); поиск модуля - свой код
// по описанию регистров SX1276 (Semtech, SX1276/77/78/79 datasheet).
//
// Разводка платы заранее неизвестна, поэтому скетч сам ищет, куда
// подключён модуль, и в конце печатает готовую строку выводов для скетчей.
//
// Что проверяется, по порядку:
//   1. чип ESP8266: частота, флеш-память, свободная память, причина запуска;
//   2. светодиод GPIO2: мигает 3 раза (смотрите на плату);
//   3. кнопка FLASH (GPIO0): нажмите её в течение 10 секунд;
//   4. поиск модуля: на каком выводе NSS он отвечает (регистр версии 0x42
//      должен быть 0x12), где сброс RST и прерывание DIO0;
//   5. радио через RadioLib на 869,0 МГц, проверка канала;
//   6. приём 30 секунд: 15 с при SF7 (пример RadioPing на LilyGo) и 15 с при
//      SF10 (примеры Leaf, Gateway, Node при kLongRange = true) - печатает RSSI;
//   7. передача одного тестового пакета - только если нажать FLASH (с
//      антенной!); без нажатия в эфир ничего не уходит.
// В конце - итог и строка «выводы для скетчей».
//
// Плата в Arduino IDE: «NodeMCU 1.0 (ESP-12E Module)» (подходит для любой
// платы на ESP8266MOD / ESP-12). Монитор порта - 115200.
// Нужна библиотека RadioLib 7.x или 8.x (менеджер библиотек).
//
// ВАЖНО: SX1278 (модули Ra-01, Ra-02 без «H», надписи 433/470 МГц) отвечает
// той же версией 0x12, но работает только на 410-525 МГц и LilyGo на 869 МГц
// не услышит. Отличить можно только по надписи на модуле: нужен SX1276 /
// RFM95W / Ra-01H / «868» / «915». Если на модуле «433» или «Ra-01» -
// плата в общей сети работать не сможет.

#include <RadioLib.h>
#include <SPI.h>

#if !defined(ESP8266)
#error "Этот скетч - для ESP8266: Инструменты - Плата - NodeMCU 1.0 (ESP-12E Module)"
#endif

// Выводы, на которых ищем модуль (GPIO). Шина SPI у ESP8266 своя и
// постоянная: SCK 14 (D5), MISO 12 (D6), MOSI 13 (D7) - их не перебираем.
// GPIO1 и GPIO3 - печать в USB, GPIO6-11 - флеш-память: их не трогаем.
const uint8_t kNssCandidates[] = {15, 2, 0, 4, 5, 16};
const uint8_t kOtherCandidates[] = {4, 5, 16, 0, 2, 15};  // для RST и DIO0
const char* gpioName(uint8_t g) {
    switch (g) {
        case 16: return "D0";
        case 5: return "D1";
        case 4: return "D2";
        case 0: return "D3";
        case 2: return "D4";
        case 14: return "D5";
        case 12: return "D6";
        case 13: return "D7";
        case 15: return "D8";
        default: return "?";
    }
}

const uint8_t kLed = 2;      // синий светодиод модуля ESP-12, горит от 0
const uint8_t kButton = 0;   // кнопка FLASH

int okCount = 0, skipCount = 0, failCount = 0;
int foundNss = -1, foundRst = -1, foundDio0 = -1;

void ok(const char* what) {
    okCount++;
    Serial.printf("  [ОК]        %s\n", what);
}
void skip(const char* what) {
    skipCount++;
    Serial.printf("  [ПРОПУЩЕНО] %s\n", what);
}
void fail(const char* what) {
    failCount++;
    Serial.printf("  [ОШИБКА]    %s\n", what);
}

// --- Регистры SX1276 напрямую по SPI (для поиска модуля) ---
const SPISettings kSpi(1000000, MSBFIRST, SPI_MODE0);
const uint8_t kRegOpMode = 0x01, kRegIrqFlags = 0x12, kRegDioMapping1 = 0x40, kRegVersion = 0x42;

uint8_t regRead(uint8_t nss, uint8_t reg, bool select = true) {
    SPI.beginTransaction(kSpi);
    digitalWrite(nss, select ? LOW : HIGH);
    SPI.transfer(reg & 0x7F);
    uint8_t v = SPI.transfer(0x00);
    digitalWrite(nss, HIGH);
    SPI.endTransaction();
    return v;
}

void regWrite(uint8_t nss, uint8_t reg, uint8_t v) {
    SPI.beginTransaction(kSpi);
    digitalWrite(nss, LOW);
    SPI.transfer(reg | 0x80);
    SPI.transfer(v);
    digitalWrite(nss, HIGH);
    SPI.endTransaction();
}

// Все выводы-кандидаты - входы без подтяжки: ничего не «давим».
void releaseAll() {
    for (uint8_t g : kNssCandidates) pinMode(g, INPUT);
}

void testChip() {
    Serial.println("1. Чип");
    Serial.printf("     ESP8266, номер %06X, %u МГц, ядро Arduino %s\n", ESP.getChipId(),
                  ESP.getCpuFreqMHz(), ESP.getCoreVersion().c_str());
    Serial.printf("     флеш-память %u КБ, свободно памяти (куча) %u байт\n",
                  ESP.getFlashChipRealSize() / 1024, ESP.getFreeHeap());
    Serial.printf("     причина запуска: %s\n", ESP.getResetReason().c_str());
    if (ESP.getFlashChipRealSize() < 1024 * 1024)
        Serial.println("     флеш-памяти меньше 1 МБ - библиотеке может не хватить");
    ok("чип отвечает");
}

void testLed() {
    Serial.println("2. Светодиод GPIO2 (D4): должен мигнуть 3 раза");
    pinMode(kLed, OUTPUT);
    for (int i = 0; i < 3; i++) {
        digitalWrite(kLed, LOW);  // горит от 0
        delay(300);
        digitalWrite(kLed, HIGH);
        delay(300);
    }
    pinMode(kLed, INPUT);  // GPIO2 может оказаться выводом модуля - отпускаем
    ok("светодиод включался (проверьте глазами; на некоторых платах его нет)");
}

void testButton() {
    Serial.println("3. Кнопка FLASH: нажмите её в течение 10 секунд");
    pinMode(kButton, INPUT_PULLUP);
    uint32_t start = millis();
    while (millis() - start < 10000) {
        if (digitalRead(kButton) == LOW) {
            ok("кнопка FLASH нажата");
            while (digitalRead(kButton) == LOW) delay(10);
            pinMode(kButton, INPUT);
            return;
        }
        delay(10);
    }
    pinMode(kButton, INPUT);
    skip("кнопку не нажали за 10 секунд");
}

// Модуль на этом NSS: выбран - регистр версии 0x12, не выбран - не 0x12.
// Вторая половина отсеивает ложное «нашёлся», когда настоящий NSS висит в
// воздухе и модуль отвечает всегда.
bool probeNss(uint8_t nss) {
    releaseAll();
    pinMode(nss, OUTPUT);
    digitalWrite(nss, HIGH);
    delay(2);
    const uint8_t selected = regRead(nss, kRegVersion, true);
    const uint8_t deselected = regRead(nss, kRegVersion, false);
    Serial.printf("     NSS GPIO%-2u (%s): ответ 0x%02X, без выбора 0x%02X\n", nss, gpioName(nss),
                  selected, deselected);
    return selected == 0x12 && deselected != 0x12;
}

// Сброс: переводим модуль в «LoRa, сон» (не как после включения), коротко
// тянем вывод к 0 и отпускаем. Если это RST - модуль вернётся в режим по
// умолчанию 0x09. Вывод только тянется к 0 и отпускается (у RST модуля
// своя подтяжка), поэтому если это не RST, ничему не вредит.
int findRst(uint8_t nss) {
    for (uint8_t g : kOtherCandidates) {
        if (g == nss) continue;
        regWrite(nss, kRegOpMode, 0x00);  // FSK, сон
        regWrite(nss, kRegOpMode, 0x80);  // LoRa, сон
        if (regRead(nss, kRegOpMode) != 0x80) return -1;  // модуль не держит режим
        pinMode(g, OUTPUT);
        digitalWrite(g, LOW);
        delay(1);
        pinMode(g, INPUT);
        delay(10);
        if (regRead(nss, kRegOpMode) == 0x09) return g;
    }
    return -1;
}

// DIO0: включаем проверку канала (CAD), по её окончании модуль поднимает
// DIO0; стираем флаги - DIO0 опускается. Ищем вывод, который так себя ведёт.
int findDio0(uint8_t nss, int rst) {
    regWrite(nss, kRegOpMode, 0x80);       // LoRa, сон
    regWrite(nss, kRegOpMode, 0x81);       // LoRa, ожидание
    regWrite(nss, kRegDioMapping1, 0x80);  // DIO0 = «проверка канала закончена»
    regWrite(nss, kRegIrqFlags, 0xFF);
    regWrite(nss, kRegOpMode, 0x87);       // LoRa, проверка канала
    uint32_t start = millis();
    while ((regRead(nss, kRegIrqFlags) & 0x04) == 0) {
        if (millis() - start > 500) return -1;
        delay(1);
    }
    bool high[sizeof kOtherCandidates] = {};
    for (size_t i = 0; i < sizeof kOtherCandidates; i++) {
        const uint8_t g = kOtherCandidates[i];
        if (g == nss || g == rst) continue;
        high[i] = digitalRead(g) == HIGH;
    }
    regWrite(nss, kRegIrqFlags, 0xFF);
    delay(1);
    int found = -1;
    for (size_t i = 0; i < sizeof kOtherCandidates; i++) {
        const uint8_t g = kOtherCandidates[i];
        if (g == nss || g == rst || !high[i]) continue;
        if (digitalRead(g) == LOW && found < 0) found = g;
    }
    regWrite(nss, kRegOpMode, 0x81);
    return found;
}

void testFindModule() {
    Serial.println("4. Поиск модуля SX1276 (регистр версии должен быть 0x12)");
    SPI.begin();  // SCK 14 (D5), MISO 12 (D6), MOSI 13 (D7)
    for (uint8_t nss : kNssCandidates) {
        if (probeNss(nss)) {
            foundNss = nss;
            break;
        }
    }
    if (foundNss < 0) {
        releaseAll();
        fail("модуль не найден ни на одном выводе NSS");
        Serial.println("     Что проверить:");
        Serial.println("     - питание модуля 3,3 В (не 5 В!) и общая земля GND с ESP8266;");
        Serial.println("     - SCK - GPIO14 (D5), MISO - GPIO12 (D6), MOSI - GPIO13 (D7);");
        Serial.println("     - NSS (CS) модуля - на одном из GPIO 15, 2, 0, 4, 5, 16;");
        Serial.println("     - пайку ножек модуля (часто не пропаян один угол);");
        Serial.println("     - если у модуля есть перемычки или выключатель питания - включены ли.");
        Serial.println("     Ответ 0x00 или 0xFF везде - модуль не отвечает (питание, MISO).");
        Serial.println("     Другое число - модуль не SX127x (например, SX1262 - он другой).");
        return;
    }
    Serial.printf("     модуль отвечает на NSS = GPIO%d (%s)\n", foundNss, gpioName(foundNss));
    ok("модуль SX1276/77/78/79 найден");
    Serial.println("     ВНИМАНИЕ: SX1278 (433 МГц) отвечает так же. Посмотрите надпись на");
    Serial.println("     модуле: нужен SX1276 / RFM95 / Ra-01H / 868 / 915. Надпись 433 или");
    Serial.println("     Ra-01 - модуль не услышит LilyGo.");

    foundRst = findRst(foundNss);
    if (foundRst >= 0) {
        Serial.printf("     сброс RST = GPIO%d (%s)\n", foundRst, gpioName(foundRst));
        ok("вывод сброса найден");
    } else {
        skip("вывод сброса не найден (RST не подключён - можно работать без него)");
    }

    foundDio0 = findDio0(foundNss, foundRst);
    if (foundDio0 >= 0) {
        Serial.printf("     прерывание DIO0 = GPIO%d (%s)\n", foundDio0, gpioName(foundDio0));
        ok("вывод DIO0 найден");
    } else {
        skip("DIO0 не найден (библиотека умеет и без него, опрашивая модуль)");
    }
}

// --- Радио через RadioLib ---
Module* gModule = nullptr;
SX1276* gRadio = nullptr;

int16_t startRadio(uint8_t sf) {
#if RADIOLIB_VERSION_MAJOR >= 8
    ConfigLoRa_t c;
    c.frequency = 869000000;
    c.bandwidth = 125000;
    c.spreadingFactor = sf;
    c.codingRate = 5;
    c.syncWord = 0x25;  // как у библиотеки LoRaMesh (Config::syncWord)
    c.power = 10;
    c.preambleLength = 8;
    int16_t st = gRadio->begin(c);
#else
    int16_t st = gRadio->begin(869.0, 125.0, sf, 5, 0x25, 10, 8);
#endif
    if (st == RADIOLIB_ERR_NONE) st = gRadio->setCRC(true);
    return st;
}

void testRadio() {
    Serial.println("5. Радио через RadioLib");
    if (foundNss < 0) {
        skip("модуль не найден - радио не проверяется");
        return;
    }
    gModule = new Module(foundNss, RADIOLIB_NC, foundRst >= 0 ? foundRst : RADIOLIB_NC, RADIOLIB_NC, SPI);
    gRadio = new SX1276(gModule);
    int16_t st = startRadio(7);
    if (st != RADIOLIB_ERR_NONE) {
        Serial.printf("     код ошибки RadioLib %d\n", st);
        if (st == RADIOLIB_ERR_INVALID_FREQUENCY)
            Serial.println("     869 МГц не подходит - похоже, это модуль на 433 МГц (SX1278)");
        fail("радио не запустилось на 869,0 МГц");
        return;
    }
    ok("радио включилось на 869,0 МГц, SF7");
    // Проверка канала - по флагам модуля (DIO1 не нужен).
    st = gRadio->startChannelScan();
    uint32_t start = millis();
    uint16_t f = 0;
    while (st == RADIOLIB_ERR_NONE && ((f = gRadio->getIRQFlags()) & RADIOLIB_SX127X_CLEAR_IRQ_FLAG_CAD_DONE) == 0) {
        if (millis() - start > 500) {
            st = RADIOLIB_ERR_TX_TIMEOUT;
            break;
        }
        delay(1);
    }
    if (st == RADIOLIB_ERR_NONE) {
        Serial.printf("     канал %s\n", (f & RADIOLIB_SX127X_CLEAR_IRQ_FLAG_CAD_DETECTED) ? "занят" : "свободен");
        ok("проверка канала работает");
    } else {
        Serial.printf("     код ошибки RadioLib %d\n", st);
        fail("проверка канала не работает");
    }
    gRadio->standby();
}

// Слушать ms миллисекунд, печатать принятое. Возвращает число пакетов.
int listenFor(uint32_t ms) {
    gRadio->startReceive();
    int count = 0;
    uint32_t start = millis();
    while (millis() - start < ms) {
        if (gRadio->getIRQFlags() & RADIOLIB_SX127X_CLEAR_IRQ_FLAG_RX_DONE) {
            uint8_t buf[256];
            size_t len = gRadio->getPacketLength();
            if (len > sizeof buf) len = sizeof buf;
            int16_t st = gRadio->readData(buf, len);
            if (st == RADIOLIB_ERR_NONE) {
                count++;
                Serial.printf("     принят пакет %u байт, RSSI %.0f дБм, SNR %.1f дБ: ", (unsigned)len,
                              gRadio->getRSSI(), gRadio->getSNR());
                for (size_t i = 0; i < len && i < 24; i++)
                    Serial.print(buf[i] >= 32 && buf[i] < 127 ? (char)buf[i] : '.');
                Serial.println();
            } else if (st == RADIOLIB_ERR_CRC_MISMATCH) {
                Serial.println("     принят испорченный пакет (контрольная сумма не сошлась)");
            }
            gRadio->startReceive();
        }
        delay(2);
    }
    gRadio->standby();
    return count;
}

void testReceive() {
    Serial.println("6. Приём 30 секунд (включите рядом LilyGo с RadioPing и нажмите на ней BOOT,");
    Serial.println("   или LilyGo с примером Leaf / Gateway / Node)");
    if (gRadio == nullptr) {
        skip("радио не запущено - приём не проверяется");
        return;
    }
    Serial.println("     15 секунд при SF7 (RadioPing):");
    int n = listenFor(15000);
    Serial.println("     15 секунд при SF10 (Leaf, Gateway, Node при kLongRange = true):");
    if (startRadio(10) == RADIOLIB_ERR_NONE) n += listenFor(15000);
    if (n > 0) {
        Serial.printf("     принято пакетов: %d\n", n);
        ok("модуль слышит другие платы");
    } else {
        skip("за 30 секунд ничего не принято (рядом никто не передавал?)");
    }
}

void testTransmit() {
    Serial.println("7. Передача: нажмите FLASH в течение 5 секунд, чтобы передать один");
    Serial.println("   тестовый пакет (только с подключённой антенной!)");
    if (gRadio == nullptr) {
        skip("радио не запущено - передача не проверяется");
        return;
    }
    pinMode(kButton, INPUT_PULLUP);
    uint32_t start = millis();
    bool pressed = false;
    while (millis() - start < 5000) {
        if (digitalRead(kButton) == LOW) {
            pressed = true;
            break;
        }
        delay(10);
    }
    pinMode(kButton, INPUT);
    if (!pressed) {
        skip("кнопку не нажали - в эфир ничего не ушло");
        return;
    }
    // SF7 - как у RadioPing: LilyGo с RadioPing напечатает этот текст.
    if (startRadio(7) != RADIOLIB_ERR_NONE) {
        fail("радио не запустилось для передачи");
        return;
    }
    gRadio->setOutputPower(14, false);  // 14 дБм через PA_BOOST
    const char text[] = "SelfTest ESP8266";
    gRadio->startTransmit(reinterpret_cast<const uint8_t*>(text), sizeof text - 1);
    start = millis();
    bool done = false;
    while (millis() - start < 1000) {
        if (gRadio->getIRQFlags() & RADIOLIB_SX127X_CLEAR_IRQ_FLAG_TX_DONE) {
            done = true;
            break;
        }
        delay(1);
    }
    gRadio->finishTransmit();
    if (done) {
        Serial.println("     передан пакет «SelfTest ESP8266» (SF7, 14 дБм) - LilyGo с RadioPing");
        Serial.println("     должна его напечатать");
        ok("передача работает");
    } else {
        fail("передача не закончилась за 1 секунду");
    }
}

void setup() {
    Serial.begin(115200);
    delay(1500);
    Serial.println();
    Serial.println("=== Проверка платы ESP8266 + радиомодуль SX1276 ===");
    Serial.printf("RadioLib %d.%d.%d\n", RADIOLIB_VERSION_MAJOR, RADIOLIB_VERSION_MINOR,
                  RADIOLIB_VERSION_PATCH);
    testChip();
    testLed();
    testButton();
    testFindModule();
    testRadio();
    testReceive();
    testTransmit();
    if (gRadio != nullptr) gRadio->sleep();
    Serial.println();
    Serial.printf("Итог: ОК %d, пропущено %d, ошибок %d\n", okCount, skipCount, failCount);
    if (foundNss >= 0) {
        Serial.println("Выводы для скетчей (сравните с kPinsEsp8266Sx1276 в config.h):");
        Serial.printf("  NSS %d, RST %d, DIO0 %d  (-1 - не найден)\n", foundNss, foundRst, foundDio0);
        // Главное - NSS. RST и DIO0 библиотеке желательны, но не обязательны.
        if (foundNss == 15 && (foundRst == 5 || foundRst < 0) && (foundDio0 == 4 || foundDio0 < 0))
            Serial.println("  совпадают с выводами библиотеки по умолчанию - ничего менять не нужно");
        else
            Serial.println("  ОТЛИЧАЮТСЯ от выводов библиотеки - отправьте этот текст Claude");
        // GPIO0 (D3) и GPIO2 (D4) при включении должны быть в 1, иначе ESP8266
        // не запустит программу; DIO0 модуля без прерывания держит 0. К тому
        // же на них кнопка FLASH и светодиод, которые используют примеры.
        if (foundDio0 == 0 || foundDio0 == 2 || foundRst == 0 || foundRst == 2) {
            Serial.println("  ВНИМАНИЕ: модуль подключён к D3 (GPIO0) или D4 (GPIO2) - плата может");
            Serial.println("  не запускаться после сброса, кнопка и светодиод в примерах мешают.");
            Serial.println("  Перенесите DIO0 на D2 (GPIO4), RST - на D1 (GPIO5): так ждёт библиотека.");
        }
    }
    Serial.println(failCount == 0 ? "ПЛАТА В ПОРЯДКЕ" : "ЕСТЬ ОШИБКИ - отправьте этот текст Claude");
    Serial.println("Повторить проверку - кнопка RST.");
}

void loop() {}
