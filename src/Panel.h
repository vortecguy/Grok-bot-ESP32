// The FNK0104N's 3.5" ST77922 panel (320x480 portrait, QSPI) and its backlight.
// The firmware draws in landscape (480x320) into a PSRAM frame; push() rotates it while sending.
#pragma once

#include <Arduino.h>

namespace panel {

constexpr int16_t WIDTH = 480;   // landscape, as drawn
constexpr int16_t HEIGHT = 320;

void begin();
// Sends a full 480x320 RGB565 frame. flip180 turns the picture upside down (for the other landscape).
void push(const uint16_t* frame, bool flip180);
// Sends the landscape columns x..x+w-1 at full height (whole panel rows: this panel garbles narrower
// windows). For animation: faster than a full push.
void pushRegion(const uint16_t* frame, int16_t x, int16_t y, int16_t w, int16_t h, bool flip180);
void setBrightness(uint8_t percent);

}  // namespace panel
