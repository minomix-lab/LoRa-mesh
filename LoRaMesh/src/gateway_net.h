// Дорога шлюза до сервера на плате: Wi-Fi (HTTP) и запасной канал по
// USB-кабелю. Реализуют IServerLink из gateway.h. Только для платы.
//
// Идея запасного канала по USB и устройство опроса сервера (короткие
// ограничения ожидания, счёт ошибок) - из учебного проекта одногруппницы
// (бегущая строка на LilyGo T3-S3); код написан заново.
#pragma once

#ifdef ARDUINO

#include <Arduino.h>

#include "config.h"
#include "gateway.h"

namespace loramesh {

// Wi-Fi и HTTP. Адрес сервера - как "http://192.168.1.10:8080" (без / в конце).
class HttpLink : public IServerLink {
public:
    // Пустое имя сети - Wi-Fi не используется.
    void begin(const char* ssid, const char* password, const char* serverUrl);
    bool configured() const { return configured_; }

    bool connected() override;
    int postUplink(const char* json, size_t len) override;
    int getDownlink(const char* path, char* out, size_t cap, size_t& outLen) override;
    uint32_t serverUnixTime() override { return serverTime_; }
    const char* name() const override { return "Wi-Fi"; }

    // Точное время из интернета (NTP); 0 - ещё не пришло.
    uint32_t ntpTime() const;
    // Сколько миллисекунд Wi-Fi уже нет (0 - есть).
    uint32_t downForMs() const;

    static constexpr uint16_t kTimeoutMs = 3000;  // ожидание ответа сервера
    // Ожидание соединения: сервер выключен - шлюз «глохнет» не дольше
    // этого (В-23). У ESP8266 отдельного срока нет, там действует kTimeoutMs.
    static constexpr int32_t kConnectMs = 1000;

private:
    void rememberDate(const String& date);

    bool configured_ = false;
    char url_[96] = {};
    uint32_t serverTime_ = 0;
    uint32_t serverTimeAtMs_ = 0;
    mutable uint32_t lostSinceMs_ = 0;
    mutable bool wasUp_ = false;
};

// Строки по USB (монитор порта): заглушка сервера, запущенная с ключом
// --serial, отвечает на них. Протокол - tools/README.md:
//   @HELLO <шлюз>        -> @OK 200 <unix>
//   @UP <JSON>           -> @OK <код> <unix>
//   @POLL <адрес>        -> @DOWN <код> <unix> <JSON>
// Остальные строки платы - обычная печать, заглушка показывает их как есть.
class SerialLink : public IServerLink {
public:
    explicit SerialLink(Stream& port) : port_(port) {}
    void begin(uint16_t gatewayId);

    // Кабель подключён и порт открыт программой на компьютере.
    bool connected() override;
    int postUplink(const char* json, size_t len) override;
    int getDownlink(const char* path, char* out, size_t cap, size_t& outLen) override;
    uint32_t serverUnixTime() override;
    const char* name() const override { return "USB"; }

    // Отвечает ли заглушка (был ответ на последний запрос).
    bool answering() const { return answering_; }

    static constexpr uint16_t kTimeoutMs = 1500;

private:
    // Ждёт строку, начинающуюся с prefix; true - пришла (в line_, без prefix).
    bool waitLine(const char* prefix);

    Stream& port_;
    uint16_t gatewayId_ = 0;
    bool helloDone_ = false;
    bool answering_ = false;
    uint32_t serverTime_ = 0;
    uint32_t serverTimeAtMs_ = 0;
    char line_[Config::downlinkJsonPool / 2 + 32];
};

// Выбор дороги: Wi-Fi, если он настроен и подключён; USB - если Wi-Fi не
// настроен или его нет дольше t_зад.
class AutoLink : public IServerLink {
public:
    AutoLink(HttpLink& http, SerialLink& serial, const Config& cfg)
        : http_(http), serial_(serial), switchMs_(cfg.roleSwitchDelayMs) {}

    bool connected() override { return current().connected(); }
    int postUplink(const char* json, size_t len) override {
        return current().postUplink(json, len);
    }
    int getDownlink(const char* path, char* out, size_t cap, size_t& outLen) override {
        return current().getDownlink(path, out, cap, outLen);
    }
    uint32_t serverUnixTime() override { return current().serverUnixTime(); }
    const char* name() const override {
        return const_cast<AutoLink*>(this)->current().name();
    }

    IServerLink& current();

private:
    HttpLink& http_;
    SerialLink& serial_;
    uint32_t switchMs_;
};

}  // namespace loramesh

#endif  // ARDUINO
