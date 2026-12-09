// User settings, kept in NVS (Preferences). WiFi credentials are kept by WiFiManager/the WiFi stack.
#pragma once

#include <Arduino.h>

struct Config {
    String apiKey;                 // xAI API key (console.x.ai); empty = not signed in
    String agentName = "Grok";     // shown on the screen and used in Grok's instructions
    String voice = "ara";          // Grok voice id (ara, eve, rex, sal, leo, ...)
    String persona;                // extra instructions appended to the built-in ones
    String timezone = "CST6CDT,M3.2.0,M11.1.0";  // POSIX TZ, default US Central
    bool use24h = false;
    uint8_t volume = 70;           // speaker, percent
    uint8_t brightness = 80;       // percent
    uint8_t followUpSec = 16;       // discussion mode: keep listening this long after Grok answers
    bool muted = false;            // microphone off (red icon)
    bool wakeWord = true;          // listen for "Hey Grok" (otherwise tap the agent to talk)
    bool chimes = true;            // short tones when listening starts and ends
    bool captions = true;          // show what Grok says on the screen
    bool webSearch = true;         // let Grok search the web and X while answering
    bool flip = false;             // turn the picture 180 degrees
    String calendarUrl;            // Google Calendar "secret address in iCal format"; empty = no calendar
    uint8_t meetingLeadMin = 5;    // announce meetings this many minutes before they start (0 = off)
    String tuyaRegion = "ue";      // Tuya data center: ue (Eastern America), us (Western America), eu, we, in, sg, cn
    String tuyaId;                 // Tuya cloud project Access ID
    String tuyaSecret;             // and Access Secret
    String haUrl;                  // Home Assistant, e.g. http://homeassistant.local:8123; empty = none
    String haToken;                // Home Assistant long-lived access token
    String deviceName;             // for drop-in and announcements ("Kitchen"); empty = "Grok Bot" + id
    String houseCode;              // shared by the Grok Bots of one home; empty = drop-in and announcements off
    bool allowDropIn = true;       // others may drop in on this device

    bool hasKey() const { return apiKey.length() > 0; }
    void load();
    void save() const;
};

extern Config config;
