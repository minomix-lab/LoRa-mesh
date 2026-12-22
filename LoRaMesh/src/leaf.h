// Сеанс связи листа (заметки «Алгоритмы работы узлов», раздел «Лист»,
// и «Полные схемы работы узлов», схема 2).
//
// Лист живёт вспышками: проснулся, замерил, если пора - отправил, уснул.
// Этот файл - всё, что лист делает между пробуждением и сном, кроме самого
// сна и чтения датчиков (их делает скетч, C3):
//   1. begin: загрузить память во сне (leaf_state.h), узнать заряд:
//      ниже U_крит или перезагрузка из-за просадки - радио не включать
//      (П-03, П-06), ниже U_низ - отметка «батарея садится» и периоды
//      вдвое длиннее (П-02), функции заряда нет - «неизвестен» (П-04);
//   2. addMeasurement: замер в буфер (самый старый вытесняется, В-03);
//   3. sendDue: пора ли отправлять - время следующей отправки (Э-06) или
//      буфер почти полон, а прошлый сеанс удался (В-20);
//   4. startSession + loop: собрать пакеты из неотправленных замеров
//      (не влезли в один - несколько, В-04), проверить канал (если
//      leafCad, В-05), отправить, слушать t_отв; нет ответа - случайная
//      пауза и снова, всего N_попыт попыток (В-02); подтверждение -
//      подвести часы и стереть отправленные замеры, если у соседа есть
//      путь к шлюзу или keepWithoutGateway выключен (В-01, В-12);
//   5. end: сохранить память, усыпить радио.
//
// Подтверждение листу (payloads.h): в заголовке номер устройства - номер
// листа-адресата, внутри - номер пакета листа, на который это ответ
// (так отвечает node.cpp). Лист принимает только такое подтверждение.
//
// Время: скетч при пробуждении сообщает, сколько сейчас секунд по его
// часам и точное ли это время (UNIX). Подтверждение с точным временем
// подводит часы листа; замеры, записанные по своим часам, переводятся
// на точное время. После сеанса скетч берёт nowSec() и, если
// timeChanged(), ставит свои часы (на ESP32 - часы, идущие во сне).
// Правила времени (C4, timekeeper.h): время раньше Y_мин - неточное
// (Т-05); давно не подводили и часы могли уйти больше Δt_доп - неточное
// (Т-07), замеры уходят как «секунд назад» (Т-03); подвели больше чем на
// t_зад - время замеров с прошлой подводки пересчитывается по прямой,
// расписание сдвигается (Т-06); микросхему часов сеть подводит, только
// если разошлись больше Δt_доп (Т-04).
//
// Команды (D2, commands.h; заметка «О двунаправленной связи с
// автономными узлами»): сосед кладёт в подтверждение команды из почтового
// ящика листа. Лист выполняет каждую (Н-02), запоминает её номер и статус
// в памяти во сне и сразу отправляет результат - отдельным пакетом с
// отметкой «нужно подтверждение», как замеры: в это время соседи как раз
// передают дальше пакет замеров, и результат легко теряется в наложении.
// Нет подтверждения за N_попыт попыток - результат забывается: сервер
// повторит команду, а лист, узнав номер, не выполнит её снова, а только
// повторит результат (Н-05).
// Отметка «есть ещё» в подтверждении - слушать ещё одно окно (Н-06).
// Что делает каждая системная команда:
//   1, 2 - новый T_зам или T_отпр, действует со следующего сна и хранится
//          в памяти во сне (Н-10); неверное значение - статус 2 (Н-07):
//          не кратно 10 с, T_зам больше 2550 с (шаг времени в пакете,
//          Н-18), T_отпр меньше T_отпр.мин (доля эфира, Э-08);
//   3    - датчик выключен: его значение уходит как «нет значения», скетч
//          может его не опрашивать (sensorOn); датчика нет - статус 2;
//   4    - внеочередной замер при ближайшем пробуждении и сразу отправка (Н-09);
//   5    - отчёт о состоянии (commands.h): заряд, сколько работает,
//          перезагрузки, отправлено и потеряно замеров, периоды;
//   6    - перезагрузка после отправки результата (rebootRequested);
//   другой код меньше 64 - статус 1 «не поддерживается» (Н-08); с 64 -
//          команда разработчика: её получает программа (onCommand, Н-15),
//          нет программы - статус 1.
//
// Файл без Arduino.h и без динамической памяти; время, радио и память -
// только через platform.h. Проверяется на компьютере (tests/test_leaf.cpp).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "commands.h"
#include "config.h"
#include "leaf_state.h"
#include "packet.h"
#include "platform.h"
#include "timekeeper.h"

namespace loramesh {

// Почему плата запустилась (скетч узнаёт у ESP32 и передаёт в begin).
enum class ResetReason : uint8_t {
    PowerOn,    // включили питание или нажали сброс
    DeepSleep,  // проснулась после глубокого сна (обычный случай листа)
    Brownout,   // перезагрузка из-за просадки напряжения (П-06)
    Other,      // всё остальное (сбой программы, сторожевой таймер...)
};

// Что известно о заряде батареи.
enum class BatteryState : uint8_t {
    Normal,    // в норме
    Low,       // ниже U_низ: отметка «батарея садится» (П-02)
    Critical,  // ниже U_крит или просадка: радио не включать (П-03, П-06)
    Unknown,   // функции заряда нет или она вернула 0 (П-04)
};

// Чем закончился сеанс.
enum class SessionResult : uint8_t {
    Running,          // ещё идёт: звать loop() дальше
    Delivered,        // замеры отправлены, подтверждены и стёрты (В-01); все, а при
                      // keepWithoutGateway - не больше N_порц пакетов, остальные
                      // остались в памяти до следующего сеанса (В-21)
    KeptNoGateway,    // подтвердили, но пути к шлюзу нет - замеры оставлены (В-12)
    NoAck,            // никто не подтвердил за N_попыт попыток (В-02)
    ChannelBusy,      // канал занят N_CAD раз подряд - отложено до следующего раза (В-05)
    TxError,          // радио не включилось или не смогло передать
    BatteryCritical,  // заряд ниже U_крит - радио не включалось (П-03)
    NothingToSend,    // буфер пуст
};

// События листа - для печати в скетче. detail - число к событию.
enum class LeafEvent : uint8_t {
    BatteryUnknown,   // функции заряда нет: защита П-03 не работает (П-04)
    BatteryLow,       // заряд ниже U_низ (detail - мВ)
    BatteryCritical,  // заряд ниже U_крит, радио не включаем (detail - мВ, 0 - просадка)
    PacketSent,       // пакет передан (detail - номер пакета)
    ChannelBusy,      // канал занят (detail - номер проверки подряд)
    Retry,            // ответа нет, пробуем снова (detail - номер попытки)
    Acked,            // подтверждение получено, замеры стёрты (detail - номер пакета)
    NoGateway,        // подтвердили, но пути к шлюзу нет (detail - номер пакета)
    NoAck,            // никто не подтвердил (detail - номер пакета)
    TxError,          // радио не смогло передать
    TimeSet,          // часы подведены по подтверждению (detail - UNIX-время)
    TimeInvalid,      // часы показывают время раньше Y_мин - считаю неточным (Т-05, detail - секунды)
    TimeStale,        // давно не подводили, часы могли уйти больше Δt_доп - неточное (Т-07, detail - возможная ошибка, с)
    TimeJump,         // подвели больше чем на t_зад - время замеров пересчитано (Т-06, detail - на сколько, с)
    CommandDone,      // команда выполнена (detail - номер команды + статус × 65536)
    CommandRepeat,    // команда уже выполнялась - только повтор результата (Н-05, detail - номер)
    ResultSent,       // результат команды отправлен (detail - номер команды)
    MoreCommands,     // в ящике соседа есть ещё команды - слушаю ещё окно (Н-06)
};

class Leaf {
public:
    struct Stats {
        uint32_t sessions = 0;          // начато сеансов
        uint32_t transmissions = 0;     // передач (с повторами)
        uint32_t retries = 0;           // повторов из-за молчания соседей
        uint32_t acked = 0;             // получено подтверждений
        uint32_t noAck = 0;             // пакетов, которые никто не подтвердил
        uint32_t channelBusy = 0;       // раз канал был занят
        uint32_t txErrors = 0;          // ошибок радио
        uint32_t measurementsSent = 0;  // замеров отправлено и стёрто
        uint32_t foreignPackets = 0;    // услышано чужих пакетов за ожидание
        uint32_t commands = 0;          // команд выполнено
        uint32_t commandRepeats = 0;    // повторов уже выполненных команд (Н-05)
        uint32_t results = 0;           // результатов отправлено
    };

    using Listener = void (*)(LeafEvent ev, uint32_t detail, void* ctx);

    Leaf(const Config& cfg, IClock& clock, IRadio& radio, IStorage& storage);

    // Пробуждение. nowSec - сейчас по часам скетча, timeExact - это точное
    // UNIX-время (иначе - секунды по своим часам). reason - причина запуска.
    // Загружает память во сне и узнаёт заряд (функция cfg.readBatteryMv).
    LeafState::LoadResult begin(uint32_t nowSec, bool timeExact, ResetReason reason);

    // Датчики листа (коды и ширины значений, до Config::leafSensors).
    bool setSensors(const uint16_t* codes, const uint8_t* widths, uint8_t count) {
        return state_.setSensors(codes, widths, count);
    }
    // Замер: значения всех датчиков по порядку setSensors. Бит i в present
    // = 0 - i-й датчик не ответил, «нет значения» (В-19).
    // false - буфер был полон и самый старый замер вытеснен (В-03).
    bool addMeasurement(const int32_t* values, uint16_t present = 0xFFFF);

    // Пора ли делать замер: ещё не мерил, наступило время следующего замера
    // (с запасом 1 с: часы во сне могут разбудить чуть раньше) или часы
    // ушли назад больше чем на период.
    bool measureDue();
    // Когда следующий замер (секунды по часам листа), 0 - ещё не мерил.
    // Замеры идут ровной сеткой с шагом T_зам: опоздание пробуждения не
    // копится; пропущен целый период - сетка начинается заново.
    uint32_t nextMeasureSec() const { return state_.nextMeasureSec(); }

    // Когда проснуться в следующий раз (секунды по часам листа): к
    // следующему замеру или раньше, если до него наступает время отправки
    // накопленных замеров. Всегда позже, чем сейчас.
    uint32_t nextWakeSec();
    // Сколько миллисекунд спать до nextWakeSec() (не меньше 1000).
    uint32_t sleepMs();

    // Пора ли отправлять: есть замеры и наступило время следующей отправки
    // (или лист ещё ни разу не отправлял), или буфер почти полон. После
    // неудачного сеанса полный буфер ждёт обычного срока (В-20): иначе лист
    // без соседей занимал бы эфир и тратил батарею при каждом замере.
    bool sendDue();
    // Когда следующая отправка, секунды по часам листа (Э-06):
    // начало периода T_отпр, следующего за прошлой отправкой, + личный
    // сдвиг t_сдвиг (от номера устройства) + случайная добавка t_дрож.
    uint32_t nextSendSec();

    // Начать сеанс. false - не начат, причина в result(): BatteryCritical
    // (радио при этом не трогается), NothingToSend или TxError.
    bool startSession();
    // Шаг сеанса: звать, пока возвращает Running.
    SessionResult loop();
    // Сеанс целиком (ждёт сам, по часам IClock). На плате - вместо
    // startSession и loop; в проверках не годится: время там стоит.
    SessionResult runSession();
    bool running() const { return phase_ != Phase::Idle && phase_ != Phase::Done; }
    SessionResult result() const { return result_; }

    // Перед сном: сохранить память и усыпить радио (если включалось).
    void end();

    // --- Время ---
    // Откуда точное время, которое скетч даёт в begin: по умолчанию - из
    // сети (часы платы, подведённые по подтверждению). Rtc - микросхема
    // часов: она не стареет так быстро, и сеть подводит её, только если
    // они разошлись больше чем на Δt_доп (Т-04).
    void setTimeSource(TimeQuality q) { source_ = q; }
    uint32_t nowSec();                  // сейчас по часам листа
    bool timeExact() const { return exact_; }
    bool timeChanged() const { return timeChanged_; }  // подвели за это пробуждение

    // --- Заряд ---
    BatteryState battery() const { return battery_; }
    uint16_t batteryMv() const { return batteryMv_; }  // 0 - неизвестен
    // Заряд в пакете: 1-254, 255 - неизвестен (формат пакета).
    uint8_t batteryLevel() const;

    // --- Периоды с учётом заряда (П-02: при низком - вдвое длиннее) ---
    uint32_t measurePeriodMs() const;  // T_зам
    uint32_t sendPeriodMs() const;     // T_отпр
    // T_отпр.мин, секунды (Э-08): лист не считает свою долю эфира, поэтому
    // период отправки по команде - не меньше N_попыт · t_пак.макс / D.
    uint32_t minSendPeriodSec();
    // Личный сдвиг внутри периода отправки, секунды (Э-06).
    uint32_t shiftSec() const;

    void setListener(Listener fn, void* ctx = nullptr) { listener_ = fn; listenerCtx_ = ctx; }

    // --- Команды ---
    // Событие «пришла команда» (commands.h): программа может выполнить
    // команду сама - например, свою команду с кодом от 64 (Н-15).
    void onCommand(CommandHandler fn, void* ctx = nullptr) { cmdHandler_ = fn; cmdCtx_ = ctx; }
    // Пришла команда 6: перезагрузиться, как только сеанс закончится
    // (результат к этому времени уже отправлен).
    bool rebootRequested() const { return rebootRequested_; }
    // Включён ли i-й датчик (команда 3 могла его выключить): выключенный
    // скетч может не опрашивать - его значение всё равно уйдёт как «нет
    // значения».
    bool sensorOn(uint8_t i) const { return state_.sensorOn(i); }
    // Сколько результатов команд ждёт отправки в этом сеансе.
    size_t pendingResults() const { return resultCount_; }
    // Отчёт о состоянии листа сейчас (тот же, что уходит на команду 5).
    StateReport stateReport();
    const Stats& stats() const { return stats_; }
    LeafState& state() { return state_; }
    const Config& config() const { return cfg_; }

private:
    enum class Phase : uint8_t { Idle, Build, Pause, Cad, Listen, ResultCad, Done };

    // Результат команды, который ещё надо отправить.
    struct PendingResult {
        uint16_t id;
        CommandStatus status;
        uint8_t len;
        uint8_t data[kMaxResultData];
    };
    static constexpr size_t kMaxResults = Config::mailboxSize;

    void notify(LeafEvent ev, uint32_t detail) {
        if (listener_ != nullptr) listener_(ev, detail, listenerCtx_);
    }
    bool buildPacket();
    void transmit(uint32_t now);
    void retryOrGiveUp(uint32_t now);
    void pauseRandom(uint32_t now, Phase next);
    bool checkAck(const uint8_t* buf, size_t len);
    void takeCommands(const uint8_t* buf, size_t len);
    void runCommand(const Command& c);
    void executeDefault(const Command& c, CommandReply& reply);
    void queueResult(uint16_t id, const CommandReply& reply);
    bool channelBusy();
    void sendResult(uint32_t now);
    void resultRetryOrDrop(uint32_t now);
    void popResult();
    void clearResults();
    bool buildResult();
    void applyTime(uint32_t unixSec, size_t ackLen);
    SessionResult finish(SessionResult r);
    uint32_t jitterSec(uint32_t period) const;
    static bool due(uint32_t now, uint32_t at) { return static_cast<int32_t>(now - at) >= 0; }

    Config cfg_;
    IClock& clock_;
    IRadio& radio_;
    IStorage& storage_;
    LeafState state_;
    Stats stats_;

    // Часы листа: timeSec_ секунд в момент baseMs_.
    uint32_t timeSec_ = 0;
    uint32_t baseMs_ = 0;
    bool exact_ = false;
    bool timeChanged_ = false;
    TimeQuality source_ = TimeQuality::Network;

    BatteryState battery_ = BatteryState::Unknown;
    uint16_t batteryMv_ = 0;
    bool radioOn_ = false;

    // Текущий сеанс.
    Phase phase_ = Phase::Idle;
    SessionResult result_ = SessionResult::NothingToSend;
    DataPacketWriter writer_;  // собранный пакет: повторы шлют те же байты
    uint16_t seq_ = 0;         // его номер
    size_t packetSamples_ = 0; // сколько замеров в нём
    uint8_t attempts_ = 0;     // сколько раз передан
    uint8_t cadTries_ = 0;     // сколько раз подряд канал был занят
    uint8_t packetsDone_ = 0;  // пакетов замеров доставлено в этом сеансе (В-21)
    uint32_t untilMs_ = 0;     // конец паузы или ожидания ответа
    Phase afterPause_ = Phase::Cad;  // куда идти после паузы
    bool waitMore_ = false;    // слушаем ещё окно: у соседа есть ещё команды (Н-06)
    SessionResult endResult_ = SessionResult::Running;  // закончить сеанс этим после результатов

    // Результаты команд этого сеанса.
    PendingResult results_[kMaxResults] = {};
    size_t resultCount_ = 0;
    uint8_t resultCadTries_ = 0;
    uint8_t resultAttempts_ = 0;     // сколько раз передан текущий результат
    bool resultBuilt_ = false;       // пакет результата собран (повторы - те же байты)
    bool resultTx_ = false;          // ждём подтверждение результата, а не замеров
    uint8_t resultBuf_[kMaxPacket] = {};
    size_t resultLen_ = 0;
    uint16_t ackFor_ = 0;            // номер пакета, на который ждём подтверждение
    bool rebootRequested_ = false;
    CommandHandler cmdHandler_ = nullptr;
    void* cmdCtx_ = nullptr;

    // Место для сборки пакета: значения одного датчика по замерам.
    int32_t values_[255] = {};
    bool present_[255] = {};

    Listener listener_ = nullptr;
    void* listenerCtx_ = nullptr;
};

}  // namespace loramesh
