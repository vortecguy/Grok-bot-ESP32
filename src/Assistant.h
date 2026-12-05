// What Grok can do on the device, as realtime "function" tools: cooking timers, reminders at a date and time,
// the user's calendar (and spoken alerts before meetings), smart home commands through Home Assistant, and
// ending the conversation when the user says "stop" or "thank you".
//
// Timers ring on the device until tapped (or "Hey Grok" is said); reminders and meetings are announced by
// starting a conversation in which Grok says them. Timers live in RAM; reminders are kept in NVS.
#pragma once

#include <Arduino.h>

namespace assistant {

void begin();
// From the loop task. Fires due timers, reminders and meeting alerts and plays the alarm.
void loop();

// Conversation set-up: the tools Grok is given (a JSON array of function definitions) and what it is told.
String functionsJson();
String instructions();
// From the grok task: runs one tool call and returns its result for Grok (a JSON string). Sets end when Grok
// asked to end the conversation.
String call(const String& name, const String& args, bool& end);

// Alarm (a timer that finished, or an alert nobody could hear): rings until dismissed.
bool ringing();
void dismiss();  // also clears the alert line
String alertLine();   // what the status line should say ("" = nothing): the ringing timer or the last alert
String timersText();  // running timers, one per line: "Pasta 4:32"
// A reminder or meeting that is due and should be spoken: the text Grok is given to say it. The loop task
// starts a conversation with it; if that can't happen (muted, offline), it calls ringFor() instead.
bool takeAnnouncement(String& prompt, String& shown);
void ringFor(const String& shown);
// How the alarm gets Grok to say something: starts a conversation with the prompt, or adds it to the open one.
// Returns false if it can't (muted, offline, Grok busy).
void setSpeaker(bool (*speak)(const String& prompt));

}  // namespace assistant
