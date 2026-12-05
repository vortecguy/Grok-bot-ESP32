// Register map from Freenove's ST77922_Touch driver: 16-bit register addresses, TOUCH_INFO (0x0010)
// bit 3 = new touch data, each point is 7 bytes from 0x0014 with bit 7 of byte 0 = finger down.
#include "Touch.h"

#include <Wire.h>

namespace touch {
namespace {

constexpr uint8_t ADDR = 0x55;
constexpr int PIN_SDA = 38;
constexpr int PIN_SCL = 39;
constexpr int PIN_RST = 48;
constexpr int PIN_INT = 47;
bool ok = false;
uint8_t maxPoints = 1;  // the controller's report holds this many 7-byte points
bool down = false;
uint16_t rawX = 0, rawY = 0;  // portrait 320x480, as the controller reports it
uint32_t lastReportMs = 0;    // the controller's last fresh touch report
uint32_t reports = 0;
// A finger on the glass is reported many times a second. When the reports stop without a "lifted" one
// (it can be missed), the finger is gone.
constexpr uint32_t SILENT_RELEASE_MS = 250;
constexpr bool TOUCH_TRACE = false;  // log raw reports (diagnostics)

bool readReg(uint16_t reg, uint8_t* buf, size_t len) {
    Wire.beginTransmission(ADDR);
    Wire.write((uint8_t)(reg >> 8));
    Wire.write((uint8_t)reg);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom((uint16_t)ADDR, len) != len) return false;
    for (size_t i = 0; i < len; i++) buf[i] = Wire.read();
    return true;
}

}  // namespace

bool begin() {
    Wire.begin(PIN_SDA, PIN_SCL, 100000);
    pinMode(PIN_INT, INPUT);
    pinMode(PIN_RST, OUTPUT);
    digitalWrite(PIN_RST, LOW);
    delay(50);
    digitalWrite(PIN_RST, HIGH);
    delay(150);
    uint8_t status = 0xFF;
    for (int i = 0; i < 20; i++) {  // the controller reports busy in the low nibble while it starts
        if (readReg(0x0001, &status, 1) && (status & 0x0F) == 0) break;
        delay(20);
    }
    ok = (status & 0x0F) == 0;
    uint8_t n = 0;
    if (ok && readReg(0x0009, &n, 1) && n >= 1 && n <= 10) maxPoints = n;
    Serial.printf("[touch] status %02x, %u points\n", status, maxPoints);
    return ok;
}

bool pressed() {
    if (!ok) return false;
    uint8_t info = 0;
    const bool infoOk = readReg(0x0010, &info, 1);
    static uint32_t lastTrace = 0;
    if (infoOk && (info & 0x08)) {  // fresh data: is point 0 down?
        // The whole report, as Freenove's driver reads it: the controller only moves on to the next
        // report once every point of this one has been read.
        uint8_t all[70] = {0};
        const bool pOk = readReg(0x0014, all, (size_t)maxPoints * 7);
        const uint8_t* p = all;
        static uint8_t prev[4] = {0};
        if (TOUCH_TRACE && memcmp(prev, p, 4) != 0) {
            memcpy(prev, p, 4);
            Serial.printf("[touch-raw] info %02x read %d bytes %02x %02x %02x %02x %02x %02x %02x\n", info, pOk, p[0], p[1], p[2], p[3], p[4], p[5], p[6]);
        }
        if (pOk) {
            lastReportMs = millis();
            reports++;
            down = (p[0] & 0x80) != 0;
            if (down) {
                rawX = ((p[0] & 0x3F) << 8) | p[1];
                rawY = ((p[2] & 0x3F) << 8) | p[3];
            }
        }
    }
    if (TOUCH_TRACE && down && millis() - lastTrace > 500) {
        lastTrace = millis();
        Serial.printf("[touch-raw] held: info %02x ok %d, last report %u ms ago\n", info, infoOk, (unsigned)(millis() - lastReportMs));
    }
    if (down && millis() - lastReportMs > SILENT_RELEASE_MS) down = false;
    return down;
}

uint32_t reportCount() { return reports; }

// Same mapping as panel::push(): landscape (lx, ly) is portrait (319 - ly, lx).
void position(bool flip, int16_t& x, int16_t& y) {
    const int16_t px = rawX > 319 ? 319 : rawX, py = rawY > 479 ? 479 : rawY;
    if (flip) {
        x = 479 - py;
        y = px;
    } else {
        x = py;
        y = 319 - px;
    }
}

}  // namespace touch
