// The ST77922's built-in touch controller (I2C 0x55): one finger, in landscape screen coordinates.
#pragma once

#include <Arduino.h>

namespace touch {

bool begin();      // false when the controller does not answer
bool pressed();    // a finger is on the screen right now
// Where the finger is (or last was), in landscape 480x320 coordinates; `flip` as for the panel.
void position(bool flip, int16_t& x, int16_t& y);
uint32_t reportCount();  // fresh reports so far (diagnostics)

}  // namespace touch
