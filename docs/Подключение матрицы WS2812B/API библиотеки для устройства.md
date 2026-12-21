# API библиотеки для устройства (сетевой узел)

Источник - `LoRaMesh/src/LoRaMesh.h`, `node.h`, `commands.h`, `payloads.h`, `forwarder.h`, `config.h` и примеры `LoRaMesh/examples/Node`, `StandNode`. Всё в пространстве имён `loramesh` (в скетче - `using namespace loramesh;`).

## Самый маленький сетевой узел
```cpp
#include <LoRaMesh.h>
using namespace loramesh;

Config makeConfig() {
    Config c;
    c.deviceId = 5;          // номер матрицы (предложение), у каждой платы свой
    c.txPowerDbm = -9;       // на столе -9 дБм; в сети и на показе - 14
    // c.spreadingFactor = 10; c.ackWaitMs = 2000;  // только если так же настроен шлюз (LONG_RANGE)
    return c;
}
LoRaMesh mesh(makeConfig());

bool onCommand(const Command& c, CommandReply& reply, void*) {
    if (c.code < 80 || c.code > 95) return false;    // не моя - пусть решает библиотека
    // ... выполнить, заполнить reply ...
    reply.status = CommandStatus::Done;
    return true;
}

void setup() {
    Serial.begin(115200);
    if (!mesh.begin()) Serial.printf("радио не отвечает, код %d\n", mesh.radioError());
    mesh.onCommand(onCommand);
}

void loop() {
    mesh.loop();             // как можно чаще, без долгих delay()
}
```
Это набросок для понимания; полный образец - `LoRaMesh/examples/StandNode/StandNode.ino` (узел со своими датчиками, экраном, событиями).

## Настройки `Config` (`config.h`), важные для матрицы
| Поле | По умолчанию | Что | Для матрицы |
|---|---|---|---|
| `netId` | 1 | номер сети | не менять |
| `deviceId` | 0 | номер устройства | **5** (предложение); не 0 (сервер) и не 65535 (всем) |
| `frequencyMHz` | 869.0 | частота | не менять |
| `spreadingFactor` | 7 | SF, «медленно, но далеко» | **как у шлюза**: пример `Gateway` сейчас стоит с `LONG_RANGE = true` (SF10); разные SF друг друга не слышат |
| `ackWaitMs` | 400 | сколько лист ждёт ответ | при SF10 - 2000, как в `Gateway` |
| `txPowerDbm` | 14 | мощность | на столе -9, на показе 14 (больше нельзя по закону) |
| `syncWord` | 0x25 | синхрослово сети | не менять |
| `initialHops` | 4 | прыжков у нового пакета | не менять |
| `airtimePercent` | 10 | доля эфира | не менять |

Все устройства одной сети обязаны совпадать по `netId`, `frequencyMHz`, `bandwidthKHz`, `spreadingFactor`, `codingRate`, `syncWord`.

## Класс `LoRaMesh` (фасад сетевого узла)
| Вызов | Что делает |
|---|---|
| `LoRaMesh(const Config& cfg, const BoardPins& pins = kPinsT3S3)` | создать; настройки копируются |
| `bool begin()` | включить радио, начать работу; `false` - радио не отвечает, код - `radioError()` |
| `void loop()` | один круг: принять до 8 пакетов, разобрать, ответить, передать из очереди то, чему пора; после команды 6 сам перезагружает плату |
| `onCommand(CommandHandler fn, void* ctx = nullptr)` | «пришла команда мне» |
| `onUserData(UserDataHandler fn, void* ctx = nullptr)` | «пришли свои данные мне или всем» |
| `onPacket(Node::PacketHandler fn, void* ctx = nullptr)` | каждый принятый пакет (для печати, экрана) |
| `onForwardEvent(Forwarder::Listener fn, void* ctx = nullptr)` | передал дальше, свой ушёл, канал занят, доля эфира... |
| `onEvent(Node::EventListener fn, void* ctx = nullptr)` | события про команды и ящики (`NodeEvent`) |
| `Header newHeader(PacketType type)` | заголовок своего нового пакета (сеть, номер, следующий номер пакета, роль, 4 прыжка) |
| `bool send(const uint8_t* data, size_t len)` | поставить свой пакет в очередь эфира; `false` - пакет неверный или очередь полна |
| `stats()`, `forwardStats()`, `crcErrors()`, `radioError()` | счётчики |
| `config()`, `node()`, `radio()` | доступ к частям (`mesh.node().hasTime()`, `mesh.node().unixTime()`, `mesh.node().forwarder().airtime().used(millis())`) |

**Обработчики - обычные функции**, а не лямбды с захватом: в библиотеке они хранятся как указатель на функцию. Нужен свой объект - передайте его адрес в `ctx` и получите обратно в последнем параметре.

## Команды: `onCommand`
```cpp
// commands.h
using CommandHandler = bool (*)(const Command& c, CommandReply& reply, void* ctx);

struct Command {               // payloads.h
    uint16_t target;           // кому (номер устройства или 0xFFFF - всем)
    uint16_t id;               // номер команды от сервера
    uint8_t ttlMin;            // срок в почтовом ящике (узлу не важен)
    uint16_t code;             // код команды
    const uint8_t* value;      // значение - указатель в принятый пакет! живёт до конца вызова
    size_t valueLen;           // 0-255 (практически до 241)
};

struct CommandReply {          // commands.h
    CommandStatus status = CommandStatus::Done;
    uint8_t data[32];          // kMaxResultData = 32
    size_t len = 0;
    bool set(const uint8_t* bytes, size_t n);   // false - больше 32 байт, ничего не записано
};

enum class CommandStatus : uint8_t { Done = 0, UnknownCode = 1, BadValue = 2, Busy = 3 };
```
Когда вызывается: для каждой **новой** команды, у которой адресат - этот `deviceId` или 0xFFFF. Повтор уже выполненной (тот же `id`) не вызывает обработчик: библиотека сама повторяет результат со старым статусом (без данных).

Что вернуть:
- `true` - «выполнила сама»: библиотека отправит результат со статусом и данными из `reply`.
- `false` - «не моя»: библиотека выполнит как обычно (5 - отчёт о состоянии, 6 - перезагрузка, остальное - «не поддерживается»). **Для кодов 5 и 6 возвращайте `false`**, чтобы они работали как у всех устройств.

Правила для обработчика:
- Быстро: только поменять состояние матрицы (текст, цвет, режим) и заполнить ответ. Не рисовать, не ждать, не `delay()`. Рисует `loop()`.
- Значение копировать сразу: `String text(reinterpret_cast<const char*>(c.value), c.valueLen);` (в `value` нет нуля в конце).
- Неверная длина значения - `reply.status = CommandStatus::BadValue; return true;`.
- Неизвестный код из своего диапазона - `CommandStatus::UnknownCode`, `return true`.
- «Занято» (`Busy`) - только если правда нельзя сейчас; сервер повторит через t_хран (по умолчанию 30 мин).

Результат отправляет библиотека сама (`Node::sendResult`), сразу, без паузы.

## Свои данные: отправить и принять
Отправить серверу (например, «кнопку на матрице нажали»):
```cpp
UserData u;
u.target = 0;              // серверу (0xFFFF - всем устройствам)
u.channel = 80;            // канал матрицы (предложение)
u.data = bytes; u.dataLen = n;   // до 245 байт
uint8_t buf[kMaxPacket];
const size_t len = encodeUserData(mesh.newHeader(PacketType::UserData), u, buf, sizeof buf);
if (len == 0 || !mesh.send(buf, len)) { /* не влезло или очередь полна */ }
```
Принять (`node.h`): `using UserDataHandler = void (*)(const UserData& u, const Header& from, void* ctx);` - вызывается для свежих «своих данных» этому узлу или всем; свои пакеты узел не получает. Помните: у своих данных нет подтверждения и повторов - для управления матрицей используйте **команды**.

## События и счётчики
- `NodeEvent` (`node.h`), второй параметр `detail` - младшие 16 бит и старшие 16 бит: `CommandDone` (номер + статус << 16), `CommandRepeat` (номер), `MailStored`, `MailNotNeighbor`, `MailToLeaf`, `MailDone`, `NewLeaf`, `UserData` (канал), `Reboot`. Готовая печать по-русски - функция `onNodeEvent` в примере `StandNode`; названия - `commandName(code)`, `commandStatusName(status)`.
- `ForwardEvent` (`forwarder.h`): `Forwarded`, `OwnSent`, `ChannelBusy`, `CadGaveUp`, `AirtimeDeferred`, `Expired`, `QueueFull`, `TxError`, `Cancelled`.
- `Node::Stats`: `radioPackets`, `lastRssi`, `lastSnr`, `commands`, `commandRepeats`, `results`, `leafAcks`, `userData`...
- `Forwarder::Stats`: `forwarded` (передано дальше), `ownSent`, `duplicates`, `lastHop`, `foreign`, `malformed`, `channelBusy`, `airtimeDeferred`...

Для OLED матрицы удобно: номер узла, `stats().radioPackets` (принято), `forwardStats().forwarded` (передал дальше), `stats().lastRssi`, `stats().commands`, последний текст.

## Что нельзя блокировать: матрица и радио в одном `loop()`
Как устроено радио (`radio_sx1262.cpp`): приём - по прерыванию, которое только ставит флаг; сам пакет забирает `mesh.loop()`. Радиочип хранит **один** принятый пакет: если следующий придёт раньше, чем `loop()` забрал предыдущий, предыдущий может потеряться. Самый короткий пакет при SF7 длится около 36 мс.

Отсюда правила:
1. `mesh.loop()` - каждые **20 мс или чаще**. Значит, любой кусок `loop()` скетча - не дольше 10-15 мс подряд.
2. Никаких `delay()` дольше 1-2 мс (короткий `delay(1)` в конце `loop()`, как у Дарьи, можно).
3. Сколько длится вывод на матрицу: 256 светодиодов x 24 бита x 1,25 мкс = **7,7 мс** на `matrix.show()` + рисование шрифта - это допустимо при шаге 20-60 мс (как сейчас в `MatrixDisplay::update`, который сам решает по `millis()`, пора ли новый кадр).
4. OLED: полный кадр SSD1306 по I2C - около 25 мс. Перерисовывать **только при изменении** и не чаще раза в секунду (у Дарьи в `OledStatus::update` уже есть отметка `dirty` - оставить, а показ RSSI Wi-Fi заменить на радио).
5. Чтение USB (её `readSerial`) - не ждёт, можно оставить для отладки.
6. Обработчики `onCommand`, `onPacket` - мгновенные, без рисования.

Где «замирает» сама библиотека: передача пакета (`RadioSx1262::send` ждёт её конца) - до **0,4 с при SF7** и до **2,3 с при SF10** для самого длинного пакета; обычный короткий пакет - 40-100 мс (SF7). В это время бегущая строка на долю секунды встанет. Для показа это приемлемо. Если мешает - вариант на потом: вынести рисование матрицы в отдельную задачу FreeRTOS на другом ядре ESP32-S3 (как её `WifiReceiver` уже работает в отдельной задаче), а `mesh.loop()` оставить в `loop()`; библиотеку вызывать **только из одной задачи**, а общие переменные (текст, цвет, режим) защищать мьютексом.

Порядок в `loop()` (предложение):
```cpp
void loop() {
    mesh.loop();          // радио первым
    display.update();     // кадр матрицы, если пора (около 8 мс)
    mesh.loop();          // ещё раз - после самой долгой части
    oledUpdate();         // только при изменении, не чаще раза в секунду
    readSerial();         // отладка по USB, не ждёт
    delay(1);
}
```

## Выводы платы LilyGo T3-S3 SX1262
По `config.h` (`kPinsT3S3`) и `variants/lilygo_t3_s3_sx1262/pins_arduino.h` ядра esp32 3.3.12:

| GPIO | Чем занят | Можно ли матрице |
|---|---|---|
| 5, 3, 6, 7 | SPI радио: SCK, MISO, MOSI, CS | нет |
| 8 | сброс радио | нет |
| 33 | DIO1 радио (прерывание «пакет принят») | нет |
| 34 | BUSY радио | нет |
| 37 | светодиод на плате (`StatusLed`) | нет |
| 0 | кнопка BOOT (держать при включении - режим прошивки) | только как кнопка |
| 1 | измерение заряда батареи | нет |
| 18, 17 | I2C экрана: SDA, SCL (адрес 0x3C) | только экран |
| 13, 11, 2, 14 | карта памяти SD (CS, MOSI, MISO, SCK) | лучше не трогать |
| 43, 44 | UART0 TX, RX | лучше не трогать |
| 10, 21 | второй I2C (разъём QWIIC) | свободны, если не нужен |
| **38** | разъём P1, свободен | **да - матрица WS2812B** |
| 39, 40, 41, 45, 46 (P1), 12, 15, 16, 35, 36, 47, 48 (P2) | свободны | да (в примерах стенда 15, 39, 40, 41 заняты датчиками и кнопками, но это другие платы) |

**GPIO38 свободен**: ни библиотека, ни экран, ни радио его не используют. Матрица выводится через RMT (Adafruit NeoPixel на ESP32), с SPI радио он не пересекается.

Экран один, на нём два возможных драйвера: наш `StatusScreen` (`status_screen.h`, без внешних библиотек) и `Adafruit_SSD1306` Дарьи. **Использовать только один** из них в скетче (оба зовут `Wire.begin(18, 17)` и пишут в один экран). Проще оставить её `OledStatus`.
