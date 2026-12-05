// Smart Life / Tuya devices through Tuya's cloud OpenAPI: a cloud project on platform.tuya.com with the user's
// Smart Life account linked to it gives an Access ID and Secret. Requests are signed with HMAC-SHA256 (Tuya's
// "Sign requests for cloud authorization"); the access token (2 h) is cached.
//
// Used from the grok task, while Grok answers: each call blocks for a request or two (~0.5 s each).
#pragma once

#include <Arduino.h>

namespace tuya {

// region: "ue" Eastern America, "us" Western America, "eu" Central Europe, "we" Western Europe, "in" India,
// "sg" Singapore, "cn" China (or the data center's name).
void configure(const String& region, const String& accessId, const String& secret);
bool configured();

// Answers for Grok, as plain sentences/lines.
String devices();                                       // names, kind, online, current state
String functions(const String& device);                 // what can be set, with types and ranges
String control(const String& device, const String& commandsJson);  // [{"code":"switch_led","value":"true"}]

}  // namespace tuya
