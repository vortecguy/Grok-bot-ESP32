// "Hey Grok": the only reader of the board's microphone. While idle it listens for the wake word, entirely on the
// device; during a conversation it hands the audio to the Grok client (capture) instead. Nothing is recorded.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace wake {

bool begin();                // after audio::begin(); loads the model and starts the microphone task
void setEnabled(bool on);    // microphone on (not muted)
bool enabled();
void setDetect(bool on);     // the "Hey Grok" setting: run the detector while idle
bool heard();                // true once per detection
uint32_t lastHeardMs();      // millis() of the last detection, 0 = never
uint8_t level();             // microphone loudness 0-255, for the animation

// Conversation audio: mono 16 kHz. startCapture() drops anything older; while capturing, the detector pauses.
// Audio heard while the speaker plays is left out (the board has no echo cancelling).
void startCapture();
void stopCapture();
size_t available();
size_t takeCaptured(int16_t* mono, size_t max);

}  // namespace wake
