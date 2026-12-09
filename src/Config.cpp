#include "Config.h"

#include <Preferences.h>

Config config;

namespace {
constexpr const char* NS = "grokbot";
}

void Config::load() {
    Preferences p;
    p.begin(NS, true);
    if (p.isKey("key")) apiKey = p.getString("key", apiKey);
    if (p.isKey("name")) agentName = p.getString("name", agentName);
    if (p.isKey("voice")) voice = p.getString("voice", voice);
    if (p.isKey("persona")) persona = p.getString("persona", persona);
    if (p.isKey("tz")) timezone = p.getString("tz", timezone);
    if (p.isKey("cal")) calendarUrl = p.getString("cal", calendarUrl);
    if (p.isKey("tuyadc")) tuyaRegion = p.getString("tuyadc", tuyaRegion);
    if (p.isKey("tuyaid")) tuyaId = p.getString("tuyaid", tuyaId);
    if (p.isKey("tuyasec")) tuyaSecret = p.getString("tuyasec", tuyaSecret);
    if (p.isKey("haurl")) haUrl = p.getString("haurl", haUrl);
    if (p.isKey("hatok")) haToken = p.getString("hatok", haToken);
    if (p.isKey("devname")) deviceName = p.getString("devname", deviceName);
    if (p.isKey("house")) houseCode = p.getString("house", houseCode);
    allowDropIn = p.getBool("dropin", allowDropIn);
    meetingLeadMin = p.getUChar("lead", meetingLeadMin);
    use24h = p.getBool("h24", use24h);
    volume = p.getUChar("vol", volume);
    brightness = p.getUChar("bright", brightness);
    // "follow2": the default went from 8 to 16 s, so a stored 8 under the old key is not carried over.
    followUpSec = p.getUChar("follow2", followUpSec);
    muted = p.getBool("muted", muted);
    wakeWord = p.getBool("wake", wakeWord);
    chimes = p.getBool("chimes", chimes);
    captions = p.getBool("captions", captions);
    // "search2": the default went from off to on, so an off saved under the old key is not carried over.
    webSearch = p.getBool("search2", webSearch);
    flip = p.getBool("flip", flip);
    p.end();
    if (agentName.length() == 0) agentName = "Grok";
    if (voice.length() == 0) voice = "ara";
}

void Config::save() const {
    Preferences p;
    p.begin(NS, false);
    p.putString("key", apiKey);
    p.putString("name", agentName);
    p.putString("voice", voice);
    p.putString("persona", persona);
    p.putString("tz", timezone);
    p.putBool("h24", use24h);
    p.putUChar("vol", volume);
    p.putUChar("bright", brightness);
    p.putUChar("follow2", followUpSec);
    p.putBool("muted", muted);
    p.putBool("wake", wakeWord);
    p.putBool("chimes", chimes);
    p.putBool("captions", captions);
    p.putBool("search2", webSearch);
    p.putBool("flip", flip);
    p.putString("cal", calendarUrl);
    p.putString("tuyadc", tuyaRegion);
    p.putString("tuyaid", tuyaId);
    p.putString("tuyasec", tuyaSecret);
    p.putString("haurl", haUrl);
    p.putString("hatok", haToken);
    p.putUChar("lead", meetingLeadMin);
    p.putString("devname", deviceName);
    p.putString("house", houseCode);
    p.putBool("dropin", allowDropIn);
    p.end();
}
