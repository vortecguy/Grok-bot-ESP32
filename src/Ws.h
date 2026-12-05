// A small WebSocket client (RFC 6455) over WiFiClientSecure, used from a single task: connect, poll for
// messages, send text. It replaces ESP-IDF 4.4's esp_websocket_client, whose handshake reader writes one byte
// past its 1 KB buffer when a server's response headers fill it (xAI's, with Cloudflare cookies, do) and hands
// the rest of the headers on as message data.
#pragma once

#include <Arduino.h>
#include <WiFiClientSecure.h>

class Ws {
public:
    using Handler = void (*)(char* msg, size_t len);  // one whole message, NUL-terminated (msg[len] == 0)

    // Opens wss://host/path with extra request headers ("Name: value\r\n" lines). On failure, status is the
    // HTTP status the server answered with (0 if it never answered) and err says what went wrong.
    bool connect(const char* host, const char* path, const String& headers, const char* caCerts, uint32_t timeoutMs,
                 int& status, String& err);
    // Reads what has arrived and calls handler for each complete message. Returns false once the connection
    // has closed. Reads at most about maxBytes per call so the caller's other work keeps going.
    bool poll(Handler handler, size_t maxBytes = 65536);
    bool sendText(const char* s, size_t n);
    void close();
    bool open() const { return tls_ != nullptr && !closed_; }

private:
    bool sendFrame(uint8_t op, const uint8_t* data, size_t n);
    bool growMsg(size_t need);

    WiFiClientSecure* tls_ = nullptr;
    bool closed_ = true;
    // Frame being read
    uint8_t hdr_[14];
    size_t hdrHave_ = 0, hdrNeed_ = 2;
    bool inPayload_ = false;
    uint8_t op_ = 0;
    bool fin_ = false;
    uint64_t payloadLen_ = 0, payloadHave_ = 0;
    uint8_t ctrl_[128];  // control frame payloads are at most 125 bytes
    // Message being assembled (PSRAM)
    char* msg_ = nullptr;
    size_t msgCap_ = 0, msgLen_ = 0;
};
