// Everything drawn on the 480x320 landscape screen.
#pragma once

#include <Adafruit_GFX.h>
#include <U8g2_for_Adafruit_GFX.h>

namespace ui {

enum class Screen : uint8_t { Connecting, Hotspot, SignIn, Main };
enum class Mic : uint8_t { Muted, Idle, Live };  // red with a line through it / gray / green
enum class Agent : uint8_t { Idle, Connecting, Listening, Thinking, Speaking, Error };

struct View {
    Screen screen = Screen::Connecting;
    // Main
    Mic mic = Mic::Idle;
    Agent agent = Agent::Idle;
    const char* name = "";      // shown while the agent is active
    const char* status = "";    // one line under the agent
    const char* caption = "";   // what the agent is saying (wrapped, last lines shown)
    const char* clock = "";
    const char* timers = "";    // running timers, one per line, top right
    bool alert = false;         // an alarm is ringing: the status line is the alert
    float micLevel = 0;         // 0..1
    float outLevel = 0;         // 0..1
    // Connecting / Hotspot / SignIn
    const char* qr = "";        // QR code contents
    const char* title = "";
    const char* line1 = "";
    const char* line2 = "";
    const char* line3 = "";
};

// Touch zones, in screen coordinates.
constexpr int16_t MIC_X = 0, MIC_Y = 0, MIC_W = 96, MIC_H = 96;
constexpr int16_t AGENT_CX = 240, AGENT_CY = 140, AGENT_TOUCH_R = 115;
// The part of the screen the animation changes: pushed every frame; the rest only when it changes.
// The panel takes whole rows, so this column band is sent at full height.
constexpr int16_t ANIM_X = 116, ANIM_Y = 0, ANIM_W = 248, ANIM_H = 320;

bool inMic(int16_t x, int16_t y);
bool inAgent(int16_t x, int16_t y);

void draw(GFXcanvas16& g, U8G2_FOR_ADAFRUIT_GFX& u8, const View& v, uint32_t nowMs);
// A fingerprint of everything outside the animation area, to know when a full push is needed.
uint32_t staticHash(const View& v);
extern uint32_t agentUs;  // time the last draw() spent on the character (device builds)

// Grok's transcript uses typographic quotes, dashes and emoji: maps them to what the fonts can draw.
String printable(const String& utf8);

}  // namespace ui
