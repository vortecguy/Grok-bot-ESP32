// Smart home control through Home Assistant's conversation API (POST /api/conversation/process): Grok passes a
// plain command ("turn off the kitchen lights", "is the garage door open?") and Home Assistant's Assist, which
// knows the devices' names and areas, carries it out and says what it did. Smart Life (Tuya) devices are
// reached through Home Assistant's Tuya integration; they must be exposed to Assist (Settings > Voice
// assistants > Expose).
#pragma once

#include <Arduino.h>

namespace home {

void configure(const String& url, const String& token);
bool configured();
// Blocking, up to ~10 s. Returns what Home Assistant answered, or what went wrong, as a sentence for Grok.
String command(const String& text);

}  // namespace home
