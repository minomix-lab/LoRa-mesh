#ifdef ARDUINO

#include "gateway_net.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(ESP8266)
#include <ESP8266HTTPClient.h>
#include <ESP8266WiFi.h>
#else
#include <HTTPClient.h>
#include <WiFi.h>
#endif

namespace loramesh {

namespace {
constexpr uint32_t kMinUnix = 1767225600UL;  // 2026-01-01: раньше - часы не поставлены
}  // namespace

// ---------------- HttpLink ----------------

void HttpLink::begin(const char* ssid, const char* password, const char* serverUrl) {
    configured_ = ssid != nullptr && ssid[0] != 0 && serverUrl != nullptr && serverUrl[0] != 0;
    if (!configured_) return;
    strncpy(url_, serverUrl, sizeof(url_) - 1);
    const size_t n = strlen(url_);
    if (n > 0 && url_[n - 1] == '/') url_[n - 1] = 0;
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(ssid, password);
#if !defined(ESP8266)
    WiFi.setSleep(false);  // без экономии: сервер отвечает быстрее
#endif
    // Точное время из интернета (Т-01): ядро само спросит службу NTP.
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    lostSinceMs_ = millis();
}

bool HttpLink::connected() {
    if (!configured_) return false;
    const bool up = WiFi.status() == WL_CONNECTED;
    if (up != wasUp_) {
        wasUp_ = up;
        if (!up) lostSinceMs_ = millis();
    }
    return up;
}

uint32_t HttpLink::downForMs() const {
    if (!configured_) return UINT32_MAX;
    if (WiFi.status() == WL_CONNECTED) return 0;
    if (wasUp_) {  // пропал только что, connected() ещё не вызывали
        wasUp_ = false;
        lostSinceMs_ = millis();
    }
    return millis() - lostSinceMs_;
}

uint32_t HttpLink::ntpTime() const {
    const time_t now = time(nullptr);
    return now >= static_cast<time_t>(kMinUnix) ? static_cast<uint32_t>(now) : 0;
}

void HttpLink::rememberDate(const String& date) {
    const uint32_t t = parseHttpDate(date.c_str());
    if (t >= kMinUnix) {
        serverTime_ = t;
        serverTimeAtMs_ = millis();
    }
}

int HttpLink::postUplink(const char* json, size_t len) {
    if (!connected()) return -1;
    WiFiClient client;
    HTTPClient http;
    http.setTimeout(kTimeoutMs);
#if !defined(ESP8266)
    http.setConnectTimeout(kConnectMs);
#endif
    String url = String(url_) + "/uplink";
    if (!http.begin(client, url)) return -1;
    static const char* kHeaders[] = {"Date"};
    http.collectHeaders(kHeaders, 1);
    http.addHeader("Content-Type", "application/json");
    const int code = http.POST(reinterpret_cast<uint8_t*>(const_cast<char*>(json)), len);
    if (code > 0) rememberDate(http.header("Date"));
    http.end();
    return code;
}

int HttpLink::getDownlink(const char* path, char* out, size_t cap, size_t& outLen) {
    outLen = 0;
    if (cap > 0) out[0] = 0;
    if (!connected()) return -1;
    WiFiClient client;
    HTTPClient http;
    http.setTimeout(kTimeoutMs);
#if !defined(ESP8266)
    http.setConnectTimeout(kConnectMs);
#endif
    String url = String(url_) + path;
    if (!http.begin(client, url)) return -1;
    static const char* kHeaders[] = {"Date"};
    http.collectHeaders(kHeaders, 1);
    const int code = http.GET();
    if (code > 0) {
        rememberDate(http.header("Date"));
        // Тело читаем сами, в свой буфер: без большой строки в куче.
        WiFiClient* stream = http.getStreamPtr();
        const int total = http.getSize();  // -1 - длина не сказана
        const uint32_t start = millis();
        // Ответ без тела (204, соединение закрыто): потока нет - нечего читать.
        while (stream != nullptr && outLen + 1 < cap && (total < 0 || static_cast<int>(outLen) < total) &&
               millis() - start < kTimeoutMs) {
            const int avail = stream->available();
            if (avail <= 0) {
                if (!http.connected()) break;
                delay(1);
                continue;
            }
            const size_t room = cap - 1 - outLen;
            const size_t want = static_cast<size_t>(avail) < room ? static_cast<size_t>(avail) : room;
            outLen += stream->readBytes(out + outLen, want);
        }
        out[outLen] = 0;
    }
    http.end();
    return code;
}

// ---------------- SerialLink ----------------

void SerialLink::begin(uint16_t gatewayId) {
    gatewayId_ = gatewayId;
    helloDone_ = false;
}

bool SerialLink::connected() {
#if defined(ESP8266)
    return true;  // у ESP8266 порт через отдельную микросхему: открыт ли он, не узнать
#else
    // Для USB CDC: true, когда программа на компьютере открыла порт.
    if (!Serial) {
        helloDone_ = false;
        return false;
    }
    if (!helloDone_) {
        helloDone_ = true;
        port_.printf("\n@HELLO %u\n", gatewayId_);
        if (waitLine("@OK ")) {
            int code = 0;
            unsigned long t = 0;
            if (sscanf(line_, "%d %lu", &code, &t) == 2 && t >= kMinUnix) {
                serverTime_ = t;
                serverTimeAtMs_ = millis();
            }
        }
    }
    return true;
#endif
}

uint32_t SerialLink::serverUnixTime() {
    return serverTime_;
}

bool SerialLink::waitLine(const char* prefix) {
    const size_t plen = strlen(prefix);
    const uint32_t start = millis();
    size_t n = 0;
    while (millis() - start < kTimeoutMs) {
        while (port_.available() > 0) {
            const int c = port_.read();
            if (c < 0) break;
            if (c == '\r') continue;
            if (c == '\n') {
                line_[n] = 0;
                if (n >= plen && strncmp(line_, prefix, plen) == 0) {
                    memmove(line_, line_ + plen, n - plen + 1);
                    answering_ = true;
                    return true;
                }
                n = 0;  // чужая строка - пропускаем
                continue;
            }
            if (n + 1 < sizeof(line_)) line_[n++] = static_cast<char>(c);
        }
        delay(1);
    }
    answering_ = false;
    return false;
}

int SerialLink::postUplink(const char* json, size_t len) {
    if (!connected()) return -1;
    while (port_.available() > 0) port_.read();  // старые ответы не нужны
    port_.print("@UP ");
    port_.write(reinterpret_cast<const uint8_t*>(json), len);
    port_.print('\n');
    if (!waitLine("@OK ")) return -1;
    int code = -1;
    unsigned long t = 0;
    if (sscanf(line_, "%d %lu", &code, &t) < 1) return -1;
    if (t >= kMinUnix) {
        serverTime_ = t;
        serverTimeAtMs_ = millis();
    }
    return code;
}

int SerialLink::getDownlink(const char* path, char* out, size_t cap, size_t& outLen) {
    outLen = 0;
    if (cap > 0) out[0] = 0;
    if (!connected()) return -1;
    while (port_.available() > 0) port_.read();
    port_.printf("@POLL %s\n", path);
    if (!waitLine("@DOWN ")) return -1;
    // "<код> <unix> <JSON>"
    char* p = line_;
    const long code = strtol(p, &p, 10);
    const unsigned long t = strtoul(p, &p, 10);
    while (*p == ' ') ++p;
    if (t >= kMinUnix) {
        serverTime_ = static_cast<uint32_t>(t);
        serverTimeAtMs_ = millis();
    }
    const size_t n = strlen(p);
    outLen = n < cap ? n : cap - 1;
    memcpy(out, p, outLen);
    out[outLen] = 0;
    return static_cast<int>(code);
}

// ---------------- AutoLink ----------------

IServerLink& AutoLink::current() {
    if (!http_.configured()) return serial_;
    if (http_.connected()) return http_;
    // Wi-Fi пропал: первые t_зад ждём его, потом - кабель.
    return http_.downForMs() >= switchMs_ ? static_cast<IServerLink&>(serial_)
                                          : static_cast<IServerLink&>(http_);
}

}  // namespace loramesh

#endif  // ARDUINO
