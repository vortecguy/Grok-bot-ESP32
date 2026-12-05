// The FNK0104N's ES8311 codec: microphone in, and streamed speech out through the speaker amplifier.
// Everything runs at 16 kHz, 16-bit, which is also the rate Grok is asked to send and receive.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace audio {

constexpr uint32_t RATE = 16000;

enum class Chime : uint8_t { Listen, Done, Error, Alarm, Attention };  // Alarm: one round of beeps

bool begin();                     // after touch::begin() (shares its I2C bus)
void setVolume(uint8_t percent);  // 0 = silent
void setMic(bool on);             // powers the ADC path up (0 dB) or mutes it
// Microphone: stereo 16-bit frames at 16 kHz from the codec's ADC. Returns the frames read.
size_t readMic(int16_t* stereo, size_t frames, uint32_t waitMs);

// Streamed playback (mono, 16 kHz). Queues up to a minute; returns the samples accepted.
size_t play(const int16_t* mono, size_t samples);
void stop();              // drop everything queued, at once (barge-in)
bool playing();           // queued audio or the speaker still on
bool speaking();          // queued audio, or real sound sent to the speaker in the last 200 ms (amp may be idling)
// Stream positions, in samples since start-up: what has been queued, and what has gone to the speaker.
uint32_t queuedPos();
uint32_t playedPos();
uint32_t lastSoundMs();   // millis() when the speaker last played real audio
uint8_t level();          // current output loudness 0-255, for the animation
void chime(Chime c);

}  // namespace audio
