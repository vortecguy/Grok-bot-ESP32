// Grok Bot: a "Hey Grok" voice assistant on the Freenove FNK0104N (ESP32-S3, 3.5" 480x320 landscape).
//
// Start-up: no saved WiFi -> setup hotspot "GrokBot-xxxxxx" with a QR code to join it (WiFiManager). Once online,
// with no xAI API key saved, the screen shows a QR code for the device's own settings page, where the key is
// pasted ("sign in"). The settings stay at http://<ip>/ and http://grokbot.local/. Hold the screen 6 s to reopen
// the setup hotspot.
//
// Touch: the microphone (top left) mutes/unmutes. The agent starts a conversation without the wake word; while
// Grok is talking, a tap stops it and listens; holding the agent for a second hangs up.
#include <Arduino.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WiFiManager.h>
#include <esp_heap_caps.h>
#include <mbedtls/platform.h>
#include <time.h>

#include "Assistant.h"
#include "Audio.h"
#include "Calendar.h"
#include "Config.h"
#include "Grok.h"
#include "Home.h"
#include "Intercom.h"
#include "Tuya.h"
#include "Panel.h"
#include "RootCAs.h"
#include "Touch.h"
#include "Ui.h"
#include "Wake.h"

// 16 KB for loop(): TLS for the key check and drawing share it.
SET_LOOP_TASK_STACK_SIZE(16 * 1024);

namespace {

GFXcanvas16* frame = nullptr;
U8G2_FOR_ADAFRUIT_GFX u8;
WiFiManager wm;
String apName, apPass;

bool portalByUser = false;  // the hotspot was opened on purpose (long press / no WiFi saved)
bool online = false;        // onConnected() has run for the current connection

enum class KeyState : uint8_t { Unknown, Ok, Rejected };
KeyState keyState = KeyState::Unknown;
bool keyCheckPending = false;

String notice;               // a short message in place of the status line
uint32_t noticeUntil = 0;
uint32_t lastHash = 0;
uint32_t lastFrameMs = 0;
bool forceFull = true;

// ---- Settings page ---------------------------------------------------------------------------------------------
WiFiManagerParameter pIntro(
    "<p><b>Sign in to Grok:</b> open <a href='https://console.x.ai' target='_blank'>console.x.ai</a>, go to "
    "<i>API Keys</i>, create a key and paste it below. It is kept on this device only and sent only to "
    "api.x.ai. Usage is billed to that xAI account.</p>");
WiFiManagerParameter pKey("key", "xAI API key", "", 160, "type='password' placeholder='leave blank to keep the saved key'");
WiFiManagerParameter pSignOut("signout", "Sign out: type 1 to remove the saved key", "", 1);
WiFiManagerParameter pName("name", "Agent name (shown on the screen)", "", 24);
WiFiManagerParameter pVoice("voice", "Voice (ara, eve, rex, sal, leo, ...)", "", 16);
WiFiManagerParameter pPersona("persona", "Extra instructions for Grok (optional)", "", 300);
WiFiManagerParameter pFollow("follow", "Discussion mode: keep listening this many seconds after an answer (0 = off)", "", 2);
WiFiManagerParameter pWake("wake", "Listen for \"Hey Grok\" (1 = yes; heard on the device only)", "", 1);
WiFiManagerParameter pChimes("chimes", "Tones when listening starts and ends (1 = yes)", "", 1);
WiFiManagerParameter pCaptions("captions", "Show what Grok says on the screen (1 = yes)", "", 1);
WiFiManagerParameter pSearch("search", "Let Grok search the web and X (1 = yes)", "", 1);
WiFiManagerParameter pVol("vol", "Speaker volume %", "", 3);
WiFiManagerParameter pBright("bright", "Brightness %", "", 3);
WiFiManagerParameter pTz("tz", "Time zone (POSIX). US Central = CST6CDT,M3.2.0,M11.1.0; Eastern = EST5EDT,M3.2.0,M11.1.0", "", 63);
WiFiManagerParameter pH24("h24", "24-hour clock (1 = yes)", "", 1);
WiFiManagerParameter pFlip("flip", "Turn the picture upside down (1 = yes)", "", 1);
WiFiManagerParameter pCalIntro(
    "<hr><p><b>Calendar:</b> in Google Calendar on a computer, open Settings, pick the calendar under "
    "<i>Settings for my calendars</i>, and copy <i>Secret address in iCal format</i>. Grok Bot reads it every "
    "10 minutes and announces meetings before they start.</p>");
WiFiManagerParameter pCal("cal", "Calendar secret iCal address (blank keeps the saved one; - removes it)", "", 300,
                          "type='password'");
WiFiManagerParameter pLead("lead", "Announce meetings this many minutes before (0 = off)", "", 2);
WiFiManagerParameter pTuyaIntro(
    "<hr><p><b>Smart Life:</b> from your cloud project on <a href='https://platform.tuya.com' target='_blank'>"
    "platform.tuya.com</a> (with the Smart Life app account linked under <i>Devices</i>), copy the Access ID and "
    "Access Secret from the project's <i>Overview</i>.</p>");
WiFiManagerParameter pTuyaDc("tuyadc", "Data center: ue = Eastern America, us = Western America, eu = Central Europe, "
                             "we = Western Europe, in = India, sg = Singapore", "", 4);
WiFiManagerParameter pTuyaId("tuyaid", "Access ID / Client ID", "", 64);
WiFiManagerParameter pTuyaSecret("tuyasec", "Access Secret / Client Secret (blank keeps the saved one; - removes it)",
                                 "", 64, "type='password'");
WiFiManagerParameter pHaIntro(
    "<hr><p><b>Smart home (Home Assistant):</b> the address you open Home Assistant at, and a long-lived access "
    "token (your Home Assistant profile, <i>Security</i> tab, <i>Create token</i>). Smart Life devices come in "
    "through Home Assistant's Tuya integration; expose them to Assist under Settings &gt; Voice assistants.</p>");
WiFiManagerParameter pHaUrl("haurl", "Home Assistant address, e.g. http://homeassistant.local:8123", "", 100);
WiFiManagerParameter pHaToken("hatok", "Home Assistant access token (blank keeps the saved one; - removes it)", "",
                              300, "type='password'");
WiFiManagerParameter pIcIntro(
    "<hr><p><b>Drop-in and announcements:</b> give each Grok Bot in your home a name and the same house code (any "
    "phrase you like, the longer the better). Only devices with that code can drop in or announce; everything stays "
    "on your network and is encrypted with it.</p>");
WiFiManagerParameter pDevName("devname", "This device's name, e.g. Kitchen", "", 24);
WiFiManagerParameter pHouse("house", "House code (blank keeps the saved one; - removes it and turns drop-in off)", "",
                            64, "type='password'");
WiFiManagerParameter pDropIn("dropin", "Let the others drop in on this device (1 = yes)", "", 1);

void setNum(WiFiManagerParameter& p, int v) {
    char b[8];
    snprintf(b, sizeof b, "%d", v);
    p.setValue(b, p.getValueLength());
}

void fillParams() {
    pKey.setValue("", pKey.getValueLength());
    pSignOut.setValue("", 1);
    pName.setValue(config.agentName.c_str(), pName.getValueLength());
    pVoice.setValue(config.voice.c_str(), pVoice.getValueLength());
    pPersona.setValue(config.persona.c_str(), pPersona.getValueLength());
    setNum(pFollow, config.followUpSec);
    setNum(pWake, config.wakeWord);
    setNum(pChimes, config.chimes);
    setNum(pCaptions, config.captions);
    setNum(pSearch, config.webSearch);
    setNum(pVol, config.volume);
    setNum(pBright, config.brightness);
    pTz.setValue(config.timezone.c_str(), pTz.getValueLength());
    setNum(pH24, config.use24h);
    setNum(pFlip, config.flip);
    pCal.setValue("", pCal.getValueLength());  // secrets are never echoed into the page
    setNum(pLead, config.meetingLeadMin);
    pTuyaDc.setValue(config.tuyaRegion.c_str(), pTuyaDc.getValueLength());
    pTuyaId.setValue(config.tuyaId.c_str(), pTuyaId.getValueLength());
    pTuyaSecret.setValue("", pTuyaSecret.getValueLength());
    pHaUrl.setValue(config.haUrl.c_str(), pHaUrl.getValueLength());
    pHaToken.setValue("", pHaToken.getValueLength());
    pDevName.setValue(config.deviceName.c_str(), pDevName.getValueLength());
    pHouse.setValue("", pHouse.getValueLength());
    setNum(pDropIn, config.allowDropIn);
}

// This device's name for drop-in: the one set, or "Grok Bot" and the end of its MAC address.
String deviceName() {
    if (config.deviceName.length()) return config.deviceName;
    char id[6];
    snprintf(id, sizeof id, "%04x", (unsigned)((ESP.getEfuseMac() >> 32) & 0xFFFF));
    return String("Grok Bot ") + id;
}

void applyIntercom() { intercom::configure(deviceName(), config.houseCode, config.allowDropIn); }

bool intercomBusy() {
    return intercom::call() != intercom::Call::None || intercom::recording() != intercom::Rec::None ||
           intercom::playingAnnouncement();
}

int clampInt(const char* s, int lo, int hi, int fallback) {
    if (!s || !*s) return fallback;
    const int v = atoi(s);
    return v < lo ? lo : v > hi ? hi : v;
}

void applyMic() {
    audio::setMic(!config.muted);
    wake::setEnabled(!config.muted);
    wake::setDetect(config.wakeWord);
}

void onSaveParams() {
    String key = pKey.getValue();
    key.trim();
    if (key.length()) {
        config.apiKey = key;
        keyState = KeyState::Unknown;
        keyCheckPending = true;
    }
    if (!strcmp(pSignOut.getValue(), "1")) {
        config.apiKey = "";
        keyState = KeyState::Unknown;
        grok::end();
    }
    String name = pName.getValue();
    name.trim();
    config.agentName = name.length() ? name : "Grok";
    String voice = pVoice.getValue();
    voice.trim();
    voice.toLowerCase();
    config.voice = voice.length() ? voice : "ara";
    config.persona = pPersona.getValue();
    config.followUpSec = clampInt(pFollow.getValue(), 0, 60, config.followUpSec);
    config.wakeWord = clampInt(pWake.getValue(), 0, 1, config.wakeWord);
    config.chimes = clampInt(pChimes.getValue(), 0, 1, config.chimes);
    config.captions = clampInt(pCaptions.getValue(), 0, 1, config.captions);
    config.webSearch = clampInt(pSearch.getValue(), 0, 1, config.webSearch);
    config.volume = clampInt(pVol.getValue(), 0, 100, config.volume);
    config.brightness = clampInt(pBright.getValue(), 5, 100, config.brightness);
    String tz = pTz.getValue();
    tz.trim();
    if (tz.length()) config.timezone = tz;
    config.use24h = clampInt(pH24.getValue(), 0, 1, config.use24h);
    config.flip = clampInt(pFlip.getValue(), 0, 1, config.flip);
    String cal = pCal.getValue();
    cal.trim();
    if (cal == "-") config.calendarUrl = "";
    else if (cal.length()) config.calendarUrl = cal;
    config.meetingLeadMin = clampInt(pLead.getValue(), 0, 60, config.meetingLeadMin);
    String dc = pTuyaDc.getValue();
    dc.trim();
    dc.toLowerCase();
    if (dc.length()) config.tuyaRegion = dc;
    String tuyaId = pTuyaId.getValue();
    tuyaId.trim();
    config.tuyaId = tuyaId;
    String tuyaSec = pTuyaSecret.getValue();
    tuyaSec.trim();
    if (tuyaSec == "-") config.tuyaSecret = "";
    else if (tuyaSec.length()) config.tuyaSecret = tuyaSec;
    String haUrl = pHaUrl.getValue();
    haUrl.trim();
    config.haUrl = haUrl;
    String haTok = pHaToken.getValue();
    haTok.trim();
    if (haTok == "-") config.haToken = "";
    else if (haTok.length()) config.haToken = haTok;
    String devName = pDevName.getValue();
    devName.trim();
    config.deviceName = devName;
    String house = pHouse.getValue();
    house.trim();
    if (house == "-") config.houseCode = "";
    else if (house.length()) config.houseCode = house;
    config.allowDropIn = clampInt(pDropIn.getValue(), 0, 1, config.allowDropIn);
    config.save();
    applyIntercom();
    calendar::setUrl(config.calendarUrl);
    home::configure(config.haUrl, config.haToken);
    tuya::configure(config.tuyaRegion, config.tuyaId, config.tuyaSecret);

    audio::setVolume(config.volume);
    panel::setBrightness(config.brightness);
    applyMic();
    setenv("TZ", config.timezone.c_str(), 1);
    tzset();
    fillParams();  // never echo the key back into the page
    forceFull = true;
    Serial.println("[setup] settings saved");
}

// The setup hotspot's password: 10 random characters, made once and kept in NVS, shown on the screen.
String hotspotPassword() {
    Preferences p;
    p.begin("grokbot", false);
    String pass = p.getString("appass", "");
    if (pass.length() != 10) {
        static const char alphabet[] = "abcdefghjkmnpqrstuvwxyz23456789";  // no 0/o, 1/l/i: easy to read
        pass = "";
        for (int i = 0; i < 10; i++) pass += alphabet[esp_random() % (sizeof alphabet - 1)];
        p.putString("appass", pass);
    }
    p.end();
    return pass;
}

// ---- Grok -------------------------------------------------------------------------------------------------------

// Asks xAI about the key (GET /v1/api-key): the "signed in" check.
KeyState checkKey(const String& key) {
    WiFiClientSecure tls;
    tls.setCACert(ROOT_CAS);
    HTTPClient http;
    http.setTimeout(8000);
    if (!http.begin(tls, "https://api.x.ai/v1/api-key")) return KeyState::Unknown;
    http.addHeader("Authorization", "Bearer " + key);
    const int code = http.GET();
    http.end();
    Serial.printf("[grok] key check: HTTP %d\n", code);
    if (code == 200) return KeyState::Ok;
    if (code == 400 || code == 401 || code == 403) return KeyState::Rejected;
    return KeyState::Unknown;  // offline, or xAI busy: let the conversation try
}

String instructions() {
    String s = "You are " + config.agentName +
               ", a friendly voice assistant built into a small desk display with a speaker and a microphone. "
               "Everything you say is spoken aloud, so talk naturally and keep answers short: one to three sentences "
               "unless the user asks for more. Don't use lists, markdown, links or emoji. After you answer, the user "
               "can reply without saying the wake word.";
    const time_t now = time(nullptr);
    if (now > 1700000000) {
        char when[64];
        strftime(when, sizeof when, "%A, %B %d, %Y, %H:%M", localtime(&now));
        s += String(" The local date and time is ") + when + ".";
    }
    if (config.webSearch)
        s += " You can search the web and X: do so for anything current or local, such as news, weather, sports, "
             "prices or what is happening nearby, rather than saying you don't know.";
    else
        s += " You can't search the web in this conversation.";
    s += assistant::instructions();
    if (config.persona.length()) s += " " + config.persona;
    return s;
}

void showNotice(const String& s, uint32_t ms = 3500) {
    notice = s;
    noticeUntil = millis() + ms;
}

bool canTalk() {
    return !config.muted && config.hasKey() && keyState != KeyState::Rejected && WiFi.status() == WL_CONNECTED &&
           !intercomBusy();
}

// Starts a conversation; with a prompt, Grok speaks first (a reminder or meeting announcement).
void talk(const String& prompt = String()) {
    if (config.muted) return showNotice("The microphone is off. Tap it to turn it on");
    if (!config.hasKey() || keyState == KeyState::Rejected) return showNotice("Sign in first");
    if (WiFi.status() != WL_CONNECTED) return showNotice("No internet connection");
    if (intercomBusy()) return;
    grok::Session s;
    s.prompt = prompt;
    s.functions = assistant::functionsJson();
    s.tool = assistant::call;
    s.onGoodbye = assistant::dismiss;
    s.keepOpen = assistant::ringing;
    s.apiKey = config.apiKey;
    s.voice = config.voice;
    s.instructions = instructions();
    s.followUpSec = config.followUpSec;
    s.webSearch = config.webSearch;
    s.chimes = config.chimes;
    grok::start(s);
}

bool onMainScreen();

// The alarm's voice: "Your eggs timer is done", in a new conversation or the open one.
bool alarmSpeak(const String& prompt) {
    if (!canTalk() || !onMainScreen()) return false;
    if (!grok::active()) {
        talk(prompt);
        return true;
    }
    if (grok::state() != grok::State::Listening || grok::userSpeaking()) return false;
    grok::say(prompt);
    return true;
}

// ---- WiFi -------------------------------------------------------------------------------------------------------

void onConnected() {
    online = true;
    Serial.printf("[wifi] online, %s\n", WiFi.localIP().toString().c_str());
    configTzTime(config.timezone.c_str(), "pool.ntp.org", "time.google.com");
    MDNS.end();
    if (MDNS.begin("grokbot")) MDNS.addService("http", "tcp", 80);
    wm.startWebPortal();
    keyCheckPending = config.hasKey();
    forceFull = true;
}

void openHotspot() {
    Serial.println("[setup] hotspot opened by long press");
    grok::end();
    wm.stopWebPortal();
    wm.setConfigPortalTimeout(600);
    portalByUser = true;
    wm.startConfigPortal(apName.c_str(), apPass.c_str());
    forceFull = true;
}

// Retries the saved network every 20 s while offline and no setup hotspot is open.
void keepWifi() {
    static uint32_t lastBegin = 0;
    if (WiFi.status() == WL_CONNECTED || wm.getConfigPortalActive() || !wm.getWiFiIsSaved()) return;
    if (millis() - lastBegin < 20000) return;
    lastBegin = millis();
    Serial.println("[wifi] retrying the saved network");
    WiFi.mode(WIFI_STA);
    WiFi.begin();
}

// ---- Touch ------------------------------------------------------------------------------------------------------

bool onMainScreen() {
    return online && config.hasKey() && keyState != KeyState::Rejected && !wm.getConfigPortalActive();
}

void onTap(int16_t x, int16_t y) {
    if (assistant::ringing()) return assistant::dismiss();  // any tap stops the alarm
    // During a drop-in a tap anywhere hangs up; while recording an announcement it sends it.
    if (intercom::call() != intercom::Call::None) return intercom::hangUp();
    const intercom::Rec r = intercom::recording();
    if (r == intercom::Rec::Waiting || r == intercom::Rec::Recording) return intercom::stopRecording();
    if (!onMainScreen()) return;
    if (ui::inMic(x, y)) {
        config.muted = !config.muted;
        config.save();
        applyMic();
        if (config.muted) grok::end();
        Serial.printf("[mic] %s\n", config.muted ? "muted" : "on");
    } else if (ui::inAgent(x, y)) {
        if (!grok::active()) assistant::dismiss();  // clears a leftover alert line
        if (grok::state() == grok::State::Speaking) grok::interrupt();
        else if (!grok::active()) talk();
    }
}

void handleTouch() {
    static bool wasDown = false, longDone = false;
    static uint32_t downMs = 0;
    static int16_t x0 = 0, y0 = 0;
    const bool down = touch::pressed();
    if (down) {
        if (!wasDown) {
            touch::position(config.flip, x0, y0);
            downMs = millis();
            longDone = false;
        }
        const uint32_t held = millis() - downMs;
        if (!longDone && held > 1000 && intercom::call() != intercom::Call::None) {
            longDone = true;
            intercom::hangUp();
        } else if (!longDone && held > 1000 && grok::active() && ui::inAgent(x0, y0)) {
            longDone = true;
            grok::end();
        } else if (!longDone && held > 6000) {
            longDone = true;
            openHotspot();
        }
    } else if (wasDown && !longDone && millis() - downMs < 800) {
        onTap(x0, y0);
    }
    wasDown = down;
}

// ---- Screen -----------------------------------------------------------------------------------------------------

void render() {
    const uint32_t now = millis();
    const bool busy = grok::active();
    if (now - lastFrameMs < (busy ? 33u : 66u)) return;
    lastFrameMs = now;

    static String clock, status, caption, qr, line1, line2, line3, title, timers;
    static uint32_t capVersion = ~0u;
    static size_t captionLen = 0;
    ui::View v;
    if (wm.getConfigPortalActive() && (portalByUser || WiFi.status() != WL_CONNECTED)) {
        v.screen = ui::Screen::Hotspot;
        qr = "WIFI:T:WPA;S:" + apName + ";P:" + apPass + ";;";
        title = "Set up WiFi";
        line1 = "Scan to join the setup hotspot " + apName + ".";
        line2 = "Password: " + apPass;
        line3 = "Then choose your WiFi on the page that opens (or browse to 10.42.0.1).";
    } else if (!online) {
        v.screen = ui::Screen::Connecting;
        title = "Connecting to WiFi";
        line1 = "Hold the screen 6 seconds for WiFi setup";
    } else if (!config.hasKey() || keyState == KeyState::Rejected) {
        v.screen = ui::Screen::SignIn;
        const String url = "http://" + WiFi.localIP().toString() + "/param";
        qr = url;
        title = "Sign in to Grok";
        line1 = "Scan with your phone, or open " + url;
        line2 = keyState == KeyState::Rejected ? "xAI rejected the saved API key. Paste a new one."
                                               : "Paste an xAI API key from console.x.ai.";
        line3 = "The key stays on this device.";
    } else {
        v.screen = ui::Screen::Main;
        v.mic = config.muted ? ui::Mic::Muted : busy ? ui::Mic::Live : ui::Mic::Idle;
        const grok::State s = grok::state();
        switch (s) {
            case grok::State::Idle: v.agent = ui::Agent::Idle; break;
            case grok::State::Connecting:  // the microphone is already capturing: show it as listening
            case grok::State::Listening: v.agent = ui::Agent::Listening; break;
            case grok::State::Thinking: v.agent = ui::Agent::Thinking; break;
            case grok::State::Speaking: v.agent = ui::Agent::Speaking; break;
            case grok::State::Error: v.agent = ui::Agent::Error; break;
        }
        v.name = config.agentName.c_str();
        static String peerName;
        const intercom::Call call = intercom::call();
        const intercom::Rec rec = intercom::recording();
        static String alertLine;
        alertLine = assistant::alertLine();
        timers = assistant::timersText();
        v.timers = timers.c_str();
        v.alert = assistant::ringing();
        if (call != intercom::Call::None) {
            peerName = intercom::peer();
            v.name = peerName.c_str();
            v.mic = config.muted ? ui::Mic::Muted : ui::Mic::Live;
            v.agent = call == intercom::Call::Calling ? ui::Agent::Thinking
                      : intercom::hearingPeer()       ? ui::Agent::Speaking
                                                      : ui::Agent::Listening;
        } else if (rec == intercom::Rec::Waiting || rec == intercom::Rec::Recording) {
            v.mic = ui::Mic::Live;
            v.agent = ui::Agent::Listening;
        } else if (rec == intercom::Rec::Sending) {
            v.agent = ui::Agent::Thinking;
        } else if (intercom::playingAnnouncement()) {
            peerName = intercom::announcementFrom();
            v.name = peerName.c_str();
            v.agent = ui::Agent::Speaking;
        }
        if ((int32_t)(noticeUntil - now) > 0) status = notice;
        else if (call == intercom::Call::Calling) status = "Dropping in on " + peerName + "...";
        else if (call == intercom::Call::Live) status = "Drop-in with " + peerName + "  -  tap to hang up";
        else if (rec == intercom::Rec::Pending || rec == intercom::Rec::Waiting) status = "Say your announcement";
        else if (rec == intercom::Rec::Recording) status = "Recording...  tap to send";
        else if (rec == intercom::Rec::Sending) status = "Sending the announcement...";
        else if (intercom::playingAnnouncement()) status = "Announcement from " + peerName;
        else if (alertLine.length() && (s == grok::State::Idle || s == grok::State::Error)) status = alertLine;
        else if (s == grok::State::Error) status = grok::errorText();
        else if (s == grok::State::Connecting || s == grok::State::Listening) status = "Listening...";
        else if (s == grok::State::Thinking) status = "Thinking...";
        else if (s == grok::State::Speaking) status = "";
        else if (config.muted) status = "Microphone off";
        else if (WiFi.status() != WL_CONNECTED) status = "No internet connection";
        else status = config.wakeWord ? "Say \"Hey Grok\" or tap me" : "Tap me to talk";
        if (config.captions && s == grok::State::Speaking && rec == intercom::Rec::None) {
            const String c = grok::caption();  // grows as the speech plays
            if (grok::captionVersion() != capVersion || c.length() != captionLen) {
                capVersion = grok::captionVersion();
                captionLen = c.length();
                caption = ui::printable(c);
            }
        } else {
            caption = "";
        }
        v.caption = caption.c_str();
        v.micLevel = wake::level() / 255.0f;
        v.outLevel = audio::level() / 255.0f;
        const time_t t = time(nullptr);
        if (t > 1700000000) {
            struct tm lt;
            localtime_r(&t, &lt);
            char b[12];
            if (config.use24h) snprintf(b, sizeof b, "%02d:%02d", lt.tm_hour, lt.tm_min);
            else snprintf(b, sizeof b, "%d:%02d %s", lt.tm_hour % 12 ? lt.tm_hour % 12 : 12, lt.tm_min, lt.tm_hour < 12 ? "AM" : "PM");
            clock = b;
        } else {
            clock = "";
        }
    }
    v.status = status.c_str();
    v.clock = clock.c_str();
    v.qr = qr.c_str();
    v.title = title.c_str();
    v.line1 = line1.c_str();
    v.line2 = line2.c_str();
    v.line3 = line3.c_str();

    const uint32_t t0 = micros();
    ui::draw(*frame, u8, v, now);
    const uint32_t t1 = micros();
    const uint32_t h = ui::staticHash(v);
    if (forceFull || h != lastHash) {
        panel::push(frame->getBuffer(), config.flip);
        lastHash = h;
        forceFull = false;
    } else if (v.screen == ui::Screen::Main || v.screen == ui::Screen::Connecting) {
        panel::pushRegion(frame->getBuffer(), ui::ANIM_X, ui::ANIM_Y, ui::ANIM_W, ui::ANIM_H, config.flip);
    }
    // Frame cost, every 5 s: drawing and sending, in ms.
    static uint32_t frames = 0, drawUs = 0, pushUs = 0, agentSum = 0, lastLog = 0;
    frames++;
    drawUs += t1 - t0;
    agentSum += ui::agentUs;
    pushUs += micros() - t1;
    if (millis() - lastLog > 5000) {
        Serial.printf("[ui] %u frames, draw %.1f ms (character %.1f), push %.1f ms\n", (unsigned)frames,
                      drawUs / 1000.f / frames, agentSum / 1000.f / frames, pushUs / 1000.f / frames);
        frames = drawUs = pushUs = agentSum = 0;
        lastLog = millis();
    }
}

// Draw time of each character state, logged at start-up (the screen isn't touched).
void benchmark() {
    const char* names[] = {"idle", "connecting", "listening", "thinking", "speaking", "error"};
    for (int a = 0; a < 6; a++) {
        ui::View v;
        v.screen = ui::Screen::Main;
        v.agent = (ui::Agent)a;
        v.micLevel = v.outLevel = 0.7f;
        uint32_t agent = 0;
        const uint32_t t0 = micros();
        for (int i = 0; i < 10; i++) {
            ui::draw(*frame, u8, v, i * 33);
            agent += ui::agentUs;
        }
        Serial.printf("[bench] %-10s draw %.1f ms, character %.1f ms\n", names[a], (micros() - t0) / 10000.f,
                      agent / 10000.f);
    }
}

}  // namespace

// TLS buffers in PSRAM: each connection (xAI's WebSocket, Tuya, the calendar, Home Assistant) needs ~40 KB, and
// two at once ran internal RAM out ("SSL - Memory allocation failed") and left it too fragmented for the next.
// Small allocations stay internal, where they are faster.
void* tlsCalloc(size_t n, size_t size) {
    void* p = n * size >= 256 ? heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : nullptr;
    if (!p) p = heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_calloc(n, size, MALLOC_CAP_8BIT);
    return p;
}
void tlsFree(void* p) { heap_caps_free(p); }

void setup() {
    mbedtls_platform_set_calloc_free(tlsCalloc, tlsFree);
    Serial.begin(115200);
    delay(200);
    Serial.printf("\nGrok Bot %s, PSRAM %u bytes free\n", GROKBOT_VERSION, (unsigned)ESP.getFreePsram());

    panel::begin();
    frame = new GFXcanvas16(panel::WIDTH, panel::HEIGHT);  // 300 KB: lands in PSRAM
    if (frame->getBuffer() == nullptr) Serial.println("[display] no memory for the frame buffer");
    u8.begin(*frame);
    benchmark();
    Serial.printf("[touch] %s\n", touch::begin() ? "ok" : "not answering");

    config.load();
    audio::setVolume(config.volume);
    Serial.printf("[audio] %s\n", audio::begin() ? "ok" : "codec not answering");
    Serial.printf("[wake] %s\n", wake::begin() ? "ready" : "model not available (tap to talk still works)");
    applyMic();
    grok::begin();
    home::configure(config.haUrl, config.haToken);
    tuya::configure(config.tuyaRegion, config.tuyaId, config.tuyaSecret);
    assistant::begin();
    assistant::setSpeaker(alarmSpeak);
    calendar::begin();
    calendar::setUrl(config.calendarUrl);
    intercom::begin();
    applyIntercom();
    setenv("TZ", config.timezone.c_str(), 1);
    tzset();
    panel::setBrightness(config.brightness);

    const uint64_t mac = ESP.getEfuseMac();
    char id[8];
    snprintf(id, sizeof id, "%06x", (unsigned)((mac >> 24) & 0xFFFFFF));
    apName = String("GrokBot-") + id;
    apPass = hotspotPassword();

    render();

    WiFi.mode(WIFI_STA);
    WiFi.setHostname("grokbot");
    WiFi.setSleep(false);  // modem sleep adds latency to streamed audio
    fillParams();
    for (WiFiManagerParameter* p : {&pIntro, &pKey, &pSignOut, &pName, &pVoice, &pPersona, &pFollow, &pWake, &pChimes,
                                    &pCaptions, &pSearch, &pVol, &pBright, &pTz, &pH24, &pFlip, &pCalIntro, &pCal,
                                    &pLead, &pTuyaIntro, &pTuyaDc, &pTuyaId, &pTuyaSecret, &pHaIntro, &pHaUrl,
                                    &pHaToken, &pIcIntro, &pDevName, &pHouse, &pDropIn}) {
        wm.addParameter(p);
    }
    const char* menu[] = {"param", "wifi", "info", "restart"};
    wm.setMenu(menu, 4);
    wm.setParamsPage(true);
    wm.setTitle("Grok Bot");
    wm.setSaveParamsCallback(onSaveParams);
    wm.setConfigPortalBlocking(false);
    wm.setConnectTimeout(60);
    // Its own subnet: the default 192.168.4.1 clashes with home networks on 192.168.4.x.
    wm.setAPStaticIPConfig(IPAddress(10, 42, 0, 1), IPAddress(10, 42, 0, 1), IPAddress(255, 255, 255, 0));
    wm.setDebugOutput(false);
    // With WiFi already saved, a failed join must not leave the device on the setup hotspot: close it after
    // 3 minutes and keep retrying the saved network (see keepWifi()).
    if (wm.getWiFiIsSaved()) wm.setConfigPortalTimeout(180);
    portalByUser = !wm.getWiFiIsSaved();
    if (wm.autoConnect(apName.c_str(), apPass.c_str())) onConnected();
}

void loop() {
    wm.process();
    // Development, on the serial port: "t" starts a conversation, as a tap on the agent does; "p<text>" and a
    // newline starts one with <text> as the user's first message (tests the tools without speaking).
    // Intercom: "h<code>" sets a house code until restart, "d<name>" drops in, "a" records an announcement,
    // "x" hangs up.
    while (Serial.available()) {
        const int c = Serial.read();
        if (c == 't' && onMainScreen() && !grok::active()) talk();
        if (c == 'h') {
            String code = Serial.readStringUntil('\n');
            code.trim();
            intercom::configure(deviceName(), code, config.allowDropIn);
            Serial.println("[intercom] house code set until restart");
        }
        if (c == 'd') {
            String who = Serial.readStringUntil('\n');
            who.trim();
            const String m = intercom::match(who);
            if (m.length()) intercom::dropIn(m);
            else Serial.printf("[intercom] no device matches '%s' (online: %s)\n", who.c_str(), intercom::devices().c_str());
        }
        if (c == 'a') intercom::announce();
        if (c == 'x') intercom::hangUp();
        if (c == 'p') {
            String text = Serial.readStringUntil('\n');
            text.trim();
            if (onMainScreen() && !grok::active() && text.length()) talk(text);
        }
    }
    // The hotspot opened by itself (saved WiFi slow to join) closes once WiFi is back.
    if (wm.getConfigPortalActive() && !portalByUser && WiFi.status() == WL_CONNECTED) {
        wm.stopConfigPortal();
        forceFull = true;
    }
    if (!wm.getConfigPortalActive()) portalByUser = false;
    keepWifi();
    if (!online && WiFi.status() == WL_CONNECTED && !wm.getConfigPortalActive()) onConnected();
    if (online && WiFi.status() != WL_CONNECTED) {
        online = false;
        grok::end();
    }
    if (keyCheckPending && online) {
        keyCheckPending = false;
        keyState = checkKey(config.apiKey);
        forceFull = true;
    }

    handleTouch();
    assistant::loop();
    intercom::loop(onMainScreen() && !grok::active(), !config.muted);
    {
        const String n = intercom::takeNotice();
        if (n.length()) showNotice(n);
    }
    if (wake::heard() && !intercomBusy()) {
        if (assistant::ringing()) assistant::dismiss();  // "Hey Grok" stops the alarm
        else if (onMainScreen() && !grok::active()) talk();
    }
    // A reminder or meeting that is due: Grok says it, or the alarm rings if it can't.
    String prompt, shown;
    if (!grok::active() && !audio::playing() && !intercomBusy() && assistant::takeAnnouncement(prompt, shown)) {
        Serial.printf("[assistant] announcing: %s\n", shown.c_str());
        if (canTalk() && onMainScreen()) {
            if (config.chimes) audio::chime(audio::Chime::Attention);
            talk(prompt);
        } else {
            assistant::ringFor(shown);
        }
    }
    render();
}
