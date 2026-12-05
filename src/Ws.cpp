#include "Ws.h"

#include <esp_random.h>
#include <mbedtls/base64.h>

namespace {
constexpr size_t MAX_HEADER = 16384;          // response headers; xAI's are 1-2 KB
constexpr uint64_t MAX_MESSAGE = 4u << 20;    // refuse anything absurd rather than run out of PSRAM
}

bool Ws::connect(const char* host, const char* path, const String& headers, const char* caCerts, uint32_t timeoutMs,
                 int& status, String& err) {
    close();
    status = 0;
    const uint32_t start = millis();
    tls_ = new WiFiClientSecure();
    tls_->setCACert(caCerts);
    tls_->setHandshakeTimeout(timeoutMs / 1000 + 1);
    if (!tls_->connect(host, 443)) {
        err = "TLS connection failed";
        close();
        return false;
    }

    uint8_t raw[16];
    for (int i = 0; i < 16; i += 4) {
        const uint32_t r = esp_random();
        memcpy(raw + i, &r, 4);
    }
    unsigned char key[32];
    size_t keyLen = 0;
    mbedtls_base64_encode(key, sizeof key, &keyLen, raw, sizeof raw);
    key[keyLen] = 0;
    String req;
    req.reserve(512 + headers.length());
    req += "GET ";
    req += path;
    req += " HTTP/1.1\r\nHost: ";
    req += host;
    req += "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: ";
    req += (const char*)key;
    req += "\r\n";
    req += headers;
    req += "\r\n";
    if (tls_->write((const uint8_t*)req.c_str(), req.length()) != req.length()) {
        err = "couldn't send the request";
        close();
        return false;
    }

    // The response headers, read one byte at a time so nothing after them (the first frames) is consumed.
    String resp;
    resp.reserve(2048);
    while (!resp.endsWith("\r\n\r\n")) {
        if (resp.length() >= MAX_HEADER) {
            err = "response headers too long";
            close();
            return false;
        }
        if (millis() - start > timeoutMs || !tls_->connected()) {
            err = resp.length() ? "response cut short" : "no response";
            close();
            return false;
        }
        const int c = tls_->available() > 0 ? tls_->read() : -1;
        if (c < 0) {
            delay(5);
            continue;
        }
        resp += (char)c;
    }
    // "HTTP/1.1 101 Switching Protocols"
    const int sp = resp.indexOf(' ');
    status = sp > 0 ? resp.substring(sp + 1, sp + 4).toInt() : 0;
    if (status != 101) {
        // Keep a little of the body for the log: it usually says why.
        String body;
        const uint32_t until = millis() + 500;
        while (millis() < until && body.length() < 300) {
            const int c = tls_->available() > 0 ? tls_->read() : -1;
            if (c < 0) delay(5);
            else body += (char)c;
        }
        err = "HTTP " + String(status) + (body.length() ? ": " + body : String());
        close();
        return false;
    }
    closed_ = false;
    hdrHave_ = 0;
    hdrNeed_ = 2;
    inPayload_ = false;
    msgLen_ = 0;
    return true;
}

bool Ws::growMsg(size_t need) {
    if (need <= msgCap_) return true;
    size_t n = msgCap_ ? msgCap_ : 16384;
    while (n < need) n *= 2;
    void* p = ps_realloc(msg_, n);
    if (!p) return false;
    msg_ = (char*)p;
    msgCap_ = n;
    return true;
}

bool Ws::poll(Handler handler, size_t maxBytes) {
    if (!open()) return false;
    if (!tls_->connected()) {
        closed_ = true;
        return false;
    }
    size_t budget = maxBytes;
    while (budget > 0) {
        const int avail = tls_->available();
        if (avail <= 0) break;
        if (!inPayload_) {
            // Header: 2 bytes, then 2 or 8 more for the length, then 4 if masked (servers don't mask).
            const int c = tls_->read();
            if (c < 0) break;
            budget--;
            hdr_[hdrHave_++] = (uint8_t)c;
            if (hdrHave_ == 2) {
                const uint8_t len7 = hdr_[1] & 0x7F;
                hdrNeed_ = 2 + (len7 == 126 ? 2 : len7 == 127 ? 8 : 0) + ((hdr_[1] & 0x80) ? 4 : 0);
            }
            if (hdrHave_ < hdrNeed_) continue;
            fin_ = hdr_[0] & 0x80;
            op_ = hdr_[0] & 0x0F;
            const uint8_t len7 = hdr_[1] & 0x7F;
            if (len7 == 126) payloadLen_ = ((uint64_t)hdr_[2] << 8) | hdr_[3];
            else if (len7 == 127) {
                payloadLen_ = 0;
                for (int i = 0; i < 8; i++) payloadLen_ = (payloadLen_ << 8) | hdr_[2 + i];
            } else payloadLen_ = len7;
            hdrHave_ = 0;
            hdrNeed_ = 2;
            payloadHave_ = 0;
            if (op_ >= 8 && payloadLen_ > 125) {
                Serial.println("[ws] bad control frame");
                closed_ = true;
                return false;
            }
            if (op_ < 8 && msgLen_ + payloadLen_ + 1 > MAX_MESSAGE) {
                Serial.printf("[ws] message too large (%llu bytes)\n", (unsigned long long)(msgLen_ + payloadLen_));
                closed_ = true;
                return false;
            }
            if (op_ < 8 && !growMsg(msgLen_ + payloadLen_ + 1)) {
                Serial.println("[ws] out of memory for a message");
                closed_ = true;
                return false;
            }
            inPayload_ = true;
        }
        if (inPayload_ && payloadHave_ < payloadLen_) {
            uint8_t* dst = op_ >= 8 ? ctrl_ + payloadHave_ : (uint8_t*)msg_ + msgLen_;
            size_t want = (size_t)(payloadLen_ - payloadHave_);
            if (want > budget) want = budget;
            const int got = tls_->read(dst, want);
            if (got <= 0) break;
            budget -= got;
            payloadHave_ += got;
            if (op_ < 8) msgLen_ += got;
            if (payloadHave_ < payloadLen_) continue;
        }
        // The frame is complete.
        inPayload_ = false;
        if (op_ == 0x9) {  // ping: answer with the same payload
            sendFrame(0xA, ctrl_, (size_t)payloadLen_);
        } else if (op_ == 0x8) {  // close
            if (payloadLen_ >= 2) Serial.printf("[ws] closed by the server (%u)\n", (ctrl_[0] << 8) | ctrl_[1]);
            else Serial.println("[ws] closed by the server");
            closed_ = true;
            return false;
        } else if (op_ < 8 && fin_) {  // the last frame of a text or binary message
            msg_[msgLen_] = 0;
            handler(msg_, msgLen_);
            msgLen_ = 0;
        }
    }
    return true;
}

bool Ws::sendFrame(uint8_t op, const uint8_t* data, size_t n) {
    if (!open()) return false;
    uint8_t buf[14 + 1024];
    size_t h = 0;
    buf[h++] = 0x80 | op;  // FIN
    if (n < 126) buf[h++] = 0x80 | (uint8_t)n;
    else if (n < 65536) {
        buf[h++] = 0x80 | 126;
        buf[h++] = (uint8_t)(n >> 8);
        buf[h++] = (uint8_t)n;
    } else {
        buf[h++] = 0x80 | 127;
        for (int i = 7; i >= 0; i--) buf[h++] = (uint8_t)((uint64_t)n >> (8 * i));
    }
    const uint32_t mask = esp_random();
    const uint8_t* m = (const uint8_t*)&mask;
    memcpy(buf + h, m, 4);
    h += 4;
    // Masked payload, 1 KB at a time behind the header.
    size_t done = 0;
    do {
        size_t k = n - done;
        if (k > sizeof buf - h) k = sizeof buf - h;
        for (size_t i = 0; i < k; i++) buf[h + i] = data[done + i] ^ m[(done + i) & 3];
        if (tls_->write(buf, h + k) != h + k) {
            closed_ = true;
            return false;
        }
        done += k;
        h = 0;
    } while (done < n);
    return true;
}

bool Ws::sendText(const char* s, size_t n) { return sendFrame(0x1, (const uint8_t*)s, n); }

void Ws::close() {
    if (tls_) {
        if (!closed_ && tls_->connected()) {
            const uint8_t normal[2] = {0x03, 0xE8};  // 1000
            sendFrame(0x8, normal, 2);
        }
        tls_->stop();
        delete tls_;
        tls_ = nullptr;
    }
    closed_ = true;
    msgLen_ = 0;
}
