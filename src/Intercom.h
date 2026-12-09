// Drop-in and announcements between the Grok Bots in a home, over the local network only (nothing goes through
// xAI). Devices with the same house code find each other by UDP broadcast; every packet is sealed with AES-128-GCM
// under a key made from the house code, so other devices on the network can't join, listen in or forge one.
//
// Drop-in: "drop in on Kitchen" connects at once (Kitchen chimes and shows who is there). No echo cancelling, so
// it works like a speakerphone: speech is sent only while someone talks, and each device's microphone pauses
// while its speaker plays the other side.
//
// Announcements: after a tone the user's own voice is recorded until they stop, then sent to every other device,
// which plays "Announcement from <this device>" (Grok's voice, captured once per start-up) and the recording.
//
// UDP and TCP on PORT. The Mac stand-in in tools/intercom/ speaks the same protocol.
#pragma once

#include <Arduino.h>

namespace intercom {

constexpr uint16_t PORT = 47820;

void begin();  // starts the intercom task (it waits for WiFi and a house code)
void configure(const String& name, const String& houseCode, bool allowDropIn);
bool enabled();    // a house code is set
String name();     // this device's name
String devices();  // the other devices heard recently, "Kitchen, Office"; "" if none
String match(const String& wanted);  // a device's name as it gives it, or "" if no device matches

// What the rest of the device is doing, from the loop task, every pass.
//   idle:   no Grok conversation and on the main screen (the microphone and speaker are free to use)
//   micOn:  the microphone isn't muted
void loop(bool idle, bool micOn);

// Drop-in. dropIn() starts calling once the device is idle (e.g. after Grok's conversation has ended).
enum class Call : uint8_t { None, Calling, Live };
void dropIn(const String& device);
void hangUp();
Call call();
String peer();       // who the call is with
bool hearingPeer();  // the other side's voice is playing

// Announcements. announce() records once the device is idle.
enum class Rec : uint8_t { None, Pending, Waiting, Recording, Sending };
void announce();
void stopRecording();  // a tap: send what has been recorded
Rec recording();
// The intro "Announcement from <name>" in Grok's voice. Until it has been captured, the announce tool asks Grok to
// say it and captures that reply into introBuffer(), then calls introDone().
bool introReady();
int16_t* introBuffer(size_t& maxSamples);
void introDone(size_t samples);

bool playingAnnouncement();
String announcementFrom();  // whose announcement is playing
String takeNotice();        // a message for the status line ("Announcement sent to 2 devices"), once

}  // namespace intercom
