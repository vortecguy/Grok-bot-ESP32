#include "Assistant.h"

#include <ArduinoJson.h>
#include <Preferences.h>

#include <algorithm>
#include <deque>
#include <set>
#include <vector>

#include "Audio.h"
#include "Calendar.h"
#include "Config.h"
#include "Grok.h"
#include "Home.h"
#include "Intercom.h"
#include "Tuya.h"

namespace assistant {
namespace {

constexpr size_t MAX_TIMERS = 8, MAX_REMINDERS = 30;
constexpr uint32_t RING_PERIOD_MS = 5000;          // three beeps, then quiet: "stop" / "thank you" heard in the gaps
constexpr int RINGS_BETWEEN_SAYS = 2;              // beep rounds between spoken "your eggs timer is done"
constexpr uint32_t QUIET_AFTER_SPEECH_MS = 1500;   // before beeping again after Grok has spoken
constexpr uint32_t RING_FOR_MS = 5 * 60 * 1000UL;  // then it gives up
constexpr uint32_t ALERT_SHOW_MS = 10 * 60 * 1000UL;

struct Timer {
    String name;
    uint32_t endMs;
    uint32_t totalSec;
};
struct Reminder {
    time_t at;
    String text;
};
struct Announcement {
    String prompt, shown;
};

SemaphoreHandle_t lock = nullptr;
std::vector<Timer> timers;
std::vector<Reminder> reminders;
std::deque<Announcement> announcements;
std::set<std::pair<uint32_t, time_t>> meetingsAlerted;
bool isRinging = false;
uint32_t ringStartMs = 0, lastRingMs = 0;
int ringsSinceSay = 0;
bool sayNext = false;  // the next turn of the alarm is spoken, not beeped
String ringSay;        // what Grok says: "Your eggs timer is done." ("" = beeps only)
bool (*speaker)(const String& prompt) = nullptr;

void startRinging(uint32_t ms, const String& say) {  // with the lock held
    if (!isRinging) {
        ringStartMs = ms;
        lastRingMs = ms - RING_PERIOD_MS;
        ringsSinceSay = 0;
        sayNext = false;
    }
    isRinging = true;
    ringSay = say;
}
String alert;  // shown on the status line
uint32_t alertUntil = 0;

struct Lock {
    Lock() { xSemaphoreTake(lock, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(lock); }
};

void saveReminders() {  // with the lock held
    JsonDocument d;
    JsonArray a = d.to<JsonArray>();
    for (const Reminder& r : reminders) {
        JsonObject o = a.add<JsonObject>();
        o["t"] = (int64_t)r.at;
        o["x"] = r.text;
    }
    String s;
    serializeJson(d, s);
    Preferences p;
    p.begin("grokbot", false);
    p.putString("rem", s);
    p.end();
}

String clockText(time_t t) {
    struct tm lt;
    localtime_r(&t, &lt);
    char b[16];
    if (config.use24h) snprintf(b, sizeof b, "%02d:%02d", lt.tm_hour, lt.tm_min);
    else snprintf(b, sizeof b, "%d:%02d %s", lt.tm_hour % 12 ? lt.tm_hour % 12 : 12, lt.tm_min, lt.tm_hour < 12 ? "AM" : "PM");
    return b;
}

// "Friday, December 4 at 3:00 PM"; "today"/"tomorrow" when it is.
String whenText(time_t t) {
    const time_t now = time(nullptr);
    struct tm a, b;
    localtime_r(&t, &a);
    localtime_r(&now, &b);
    char day[40];
    strftime(day, sizeof day, "%A, %B %d", &a);
    String d = day;
    if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) d = "today";
    else {
        const time_t tomorrow = now + 86400;
        struct tm c;
        localtime_r(&tomorrow, &c);
        if (a.tm_year == c.tm_year && a.tm_yday == c.tm_yday) d = "tomorrow";
    }
    return d + " at " + clockText(t);
}

String duration(uint32_t sec) {
    char b[16];
    if (sec >= 3600) snprintf(b, sizeof b, "%u:%02u:%02u", (unsigned)(sec / 3600), (unsigned)(sec / 60 % 60), (unsigned)(sec % 60));
    else snprintf(b, sizeof b, "%u:%02u", (unsigned)(sec / 60), (unsigned)(sec % 60));
    return b;
}

String spokenDuration(uint32_t sec) {
    String s;
    if (sec >= 3600) s += String(sec / 3600) + (sec / 3600 == 1 ? " hour " : " hours ");
    if (sec % 3600 >= 60) s += String(sec % 3600 / 60) + (sec % 3600 / 60 == 1 ? " minute " : " minutes ");
    if (sec % 60 || sec == 0) s += String(sec % 60) + (sec % 60 == 1 ? " second" : " seconds");
    s.trim();
    return s;
}

String result(const String& msg) {
    JsonDocument d;
    d["result"] = msg;
    String s;
    serializeJson(d, s);
    return s;
}

bool parseWhen(const char* s, time_t& out) {
    int y, mo, d, h, mi;
    if (sscanf(s, "%d-%d-%d%*c%d:%d", &y, &mo, &d, &h, &mi) != 5) return false;
    struct tm t = {};
    t.tm_year = y - 1900;
    t.tm_mon = mo - 1;
    t.tm_mday = d;
    t.tm_hour = h;
    t.tm_min = mi;
    t.tm_isdst = -1;
    out = mktime(&t);
    return out > 0;
}

// ---- Tools -----------------------------------------------------------------------------------------------------

String setTimer(JsonDocument& a) {
    const long sec = a["seconds"] | 0L;
    String name = a["name"] | "";
    name.trim();
    if (sec <= 0 || sec > 24 * 3600) return result("Error: the timer must be between 1 second and 24 hours.");
    Lock l;
    if (timers.size() >= MAX_TIMERS) return result("Error: there are already 8 timers running.");
    if (name.isEmpty()) name = timers.empty() ? "Timer" : "Timer " + String(timers.size() + 1);
    for (const Timer& t : timers)
        if (t.name.equalsIgnoreCase(name)) name += " " + String(timers.size() + 1);
    timers.push_back({name, millis() + (uint32_t)sec * 1000, (uint32_t)sec});
    Serial.printf("[assistant] timer \"%s\" for %ld s\n", name.c_str(), sec);
    return result("Started a " + spokenDuration(sec) + " timer named \"" + name + "\". It will ring on the device.");
}

String listTimers() {
    Lock l;
    if (timers.empty()) return result("No timers are running.");
    String s = "Running timers: ";
    for (const Timer& t : timers) {
        const uint32_t left = (int32_t)(t.endMs - millis()) > 0 ? (t.endMs - millis() + 999) / 1000 : 0;
        s += "\"" + t.name + "\" has " + spokenDuration(left) + " left (of " + spokenDuration(t.totalSec) + "); ";
    }
    return result(s);
}

String cancelTimer(JsonDocument& a) {
    String name = a["name"] | "";
    name.trim();
    Lock l;
    if (timers.empty()) return result("There were no timers running.");
    if (name.isEmpty() || name.equalsIgnoreCase("all")) {
        if (timers.size() > 1 && name.isEmpty())
            return result("Error: several timers are running; say which one, or pass \"all\".");
        const size_t n = timers.size();
        timers.clear();
        return result("Cancelled " + String(n) + (n == 1 ? " timer." : " timers."));
    }
    String lower = name;
    lower.toLowerCase();
    for (size_t i = 0; i < timers.size(); i++) {
        String t = timers[i].name;
        t.toLowerCase();
        if (t.indexOf(lower) >= 0 || lower.indexOf(t) >= 0) {
            const String n = timers[i].name;
            timers.erase(timers.begin() + i);
            return result("Cancelled the \"" + n + "\" timer.");
        }
    }
    return result("Error: no timer is named \"" + name + "\".");
}

String addReminder(JsonDocument& a) {
    String text = a["text"] | "";
    text.trim();
    if (text.isEmpty()) return result("Error: say what the reminder is for.");
    time_t at = 0;
    const time_t now = time(nullptr);
    if (now < 1700000000) return result("Error: the device doesn't know the time yet.");
    if (a["in_minutes"].is<float>() || a["in_minutes"].is<int>()) {
        at = now + (time_t)((a["in_minutes"] | 0.0f) * 60);
    } else if (!parseWhen(a["when"] | "", at)) {
        return result("Error: give \"when\" as YYYY-MM-DD HH:MM in local time, or \"in_minutes\".");
    }
    if (at <= now) return result("Error: that time has already passed. It is now " + whenText(now) + ".");
    Lock l;
    if (reminders.size() >= MAX_REMINDERS) return result("Error: there are already 30 reminders.");
    reminders.push_back({at, text});
    std::sort(reminders.begin(), reminders.end(), [](const Reminder& x, const Reminder& y) { return x.at < y.at; });
    saveReminders();
    Serial.printf("[assistant] reminder at %ld: %s\n", (long)at, text.c_str());
    return result("Reminder set for " + whenText(at) + ": \"" + text + "\".");
}

String listReminders() {
    Lock l;
    if (reminders.empty()) return result("No reminders are set.");
    String s;
    for (const Reminder& r : reminders) s += whenText(r.at) + ": \"" + r.text + "\"; ";
    return result(s);
}

String cancelReminder(JsonDocument& a) {
    String what = a["text"] | "";
    what.trim();
    what.toLowerCase();
    Lock l;
    if (reminders.empty()) return result("There were no reminders.");
    if (what == "all") {
        const size_t n = reminders.size();
        reminders.clear();
        saveReminders();
        return result("Removed all " + String(n) + " reminders.");
    }
    for (size_t i = 0; i < reminders.size(); i++) {
        String t = reminders[i].text;
        t.toLowerCase();
        if (what.length() && (t.indexOf(what) >= 0 || what.indexOf(t) >= 0)) {
            const String gone = reminders[i].text;
            reminders.erase(reminders.begin() + i);
            saveReminders();
            return result("Removed the reminder \"" + gone + "\".");
        }
    }
    return result("Error: no reminder matches \"" + what + "\". Use list_reminders to see them.");
}

String getCalendar(JsonDocument& a) {
    if (!calendar::configured()) return result("The calendar isn't connected. It can be added on the device's settings page.");
    int days = a["days"] | 1;
    if (days < 1) days = 1;
    if (days > 7) days = 7;
    const time_t now = time(nullptr);
    struct tm lt;
    localtime_r(&now, &lt);
    lt.tm_hour = lt.tm_min = lt.tm_sec = 0;
    lt.tm_isdst = -1;
    const time_t from = mktime(&lt), to = from + days * 86400;
    String s = "It is now " + whenText(now) + ". ";
    int n = 0;
    for (const ics::Event& e : calendar::events()) {
        if (e.end <= from || e.start >= to) continue;
        char day[24];
        struct tm st;
        localtime_r(&e.start, &st);
        strftime(day, sizeof day, "%a %b %d", &st);
        s += String(day) + ", ";
        s += e.allDay ? String("all day") : clockText(e.start) + " to " + clockText(e.end);
        s += ": " + String(e.title.c_str());
        if (!e.location.empty()) s += " (" + String(e.location.c_str()) + ")";
        s += "; ";
        if (++n >= 40) break;
    }
    if (!n) s += "Nothing on the calendar " + String(days == 1 ? "today." : "in that period.");
    const String st = calendar::status();
    if (st.startsWith("couldn") || st.startsWith("Google") || st.startsWith("the calendar")) s += " (Note: " + st + ")";
    return result(s);
}

}  // namespace

void begin() {
    lock = xSemaphoreCreateMutex();
    Preferences p;
    p.begin("grokbot", true);
    const String s = p.isKey("rem") ? p.getString("rem", "[]") : String("[]");
    p.end();
    JsonDocument d;
    if (!deserializeJson(d, s)) {
        for (JsonObject o : d.as<JsonArray>()) reminders.push_back({(time_t)(o["t"] | (int64_t)0), o["x"] | ""});
    }
    Serial.printf("[assistant] %u reminders loaded\n", (unsigned)reminders.size());
}

String functionsJson() {
    String f = R"JSON([
{"type":"function","name":"set_timer","description":"Start a countdown timer, e.g. for cooking. It rings on the device when done.","parameters":{"type":"object","properties":{"seconds":{"type":"integer","description":"Length in seconds"},"name":{"type":"string","description":"Short label such as 'pasta' (optional)"}},"required":["seconds"]}},
{"type":"function","name":"list_timers","description":"List running timers and the time left on each.","parameters":{"type":"object","properties":{}}},
{"type":"function","name":"cancel_timer","description":"Cancel a running timer by name, or all timers with name 'all'.","parameters":{"type":"object","properties":{"name":{"type":"string"}}}},
{"type":"function","name":"add_reminder","description":"Set a reminder. The device announces it at that time. Give either 'when' (local date and time) or 'in_minutes'.","parameters":{"type":"object","properties":{"text":{"type":"string","description":"What to remind the user of"},"when":{"type":"string","description":"Local time as YYYY-MM-DD HH:MM (24-hour)"},"in_minutes":{"type":"number","description":"Minutes from now"}},"required":["text"]}},
{"type":"function","name":"list_reminders","description":"List the reminders that are set.","parameters":{"type":"object","properties":{}}},
{"type":"function","name":"cancel_reminder","description":"Remove a reminder by a word from its text, or all with 'all'.","parameters":{"type":"object","properties":{"text":{"type":"string"}},"required":["text"]}},
{"type":"function","name":"get_calendar","description":"Read the user's calendar (meetings and events) from the start of today.","parameters":{"type":"object","properties":{"days":{"type":"integer","description":"How many days, 1 (today) to 7"}}}},
{"type":"function","name":"end_conversation","description":"End the conversation and stop listening. Call it when the user says stop, thank you, thanks, that's all, never mind, goodbye or otherwise signals they are done.","parameters":{"type":"object","properties":{}}})JSON";
    if (tuya::configured())
        f += R"JSON(,
{"type":"function","name":"smart_home_devices","description":"List the user's Smart Life devices with their current state (status codes and values, e.g. switch_led=true, bright_value_v2=500).","parameters":{"type":"object","properties":{}}},
{"type":"function","name":"smart_home_functions","description":"What a Smart Life device can be set to: its command codes with types and value ranges. Use before setting brightness, colour, temperature or modes.","parameters":{"type":"object","properties":{"device":{"type":"string","description":"The device's name"}},"required":["device"]}},
{"type":"function","name":"smart_home_control","description":"Send commands to a Smart Life device, e.g. turn it on or off ({code:'switch_led',value:'true'} for lights, 'switch_1' or 'switch' for plugs and switches), set brightness ('bright_value_v2', usually 10-1000). Values are strings: 'true', 'false', a number, or text.","parameters":{"type":"object","properties":{"device":{"type":"string","description":"The device's name"},"commands":{"type":"array","items":{"type":"object","properties":{"code":{"type":"string"},"value":{"type":"string"}},"required":["code","value"]}}},"required":["device","commands"]}})JSON";
    if (home::configured())
        f += R"JSON(,
{"type":"function","name":"home_assistant","description":"Control or check the user's smart home devices (lights, plugs, switches, fans, thermostats, locks, covers, scenes) through Home Assistant. Pass one short plain-English command, e.g. 'turn off the kitchen lights', 'set the living room to 50 percent', 'is the garage door open'.","parameters":{"type":"object","properties":{"command":{"type":"string"}},"required":["command"]}})JSON";
    if (intercom::enabled())
        f += R"JSON(,
{"type":"function","name":"intercom_devices","description":"List the other Grok Bot devices in the home that are online, by name.","parameters":{"type":"object","properties":{}}},
{"type":"function","name":"drop_in","description":"Drop in on another Grok Bot in the home: opens a two-way audio call to it at once. Use when the user says 'drop in on <name>' or 'call the <name>'. The conversation with you ends and the call starts.","parameters":{"type":"object","properties":{"device":{"type":"string","description":"The device's name, e.g. Kitchen"}},"required":["device"]}},
{"type":"function","name":"make_announcement","description":"Make an announcement on every other Grok Bot in the home in the user's own voice. Use when the user says 'announce' or 'make an announcement'. Don't ask what to announce: after a tone the device records what the user says next and sends it.","parameters":{"type":"object","properties":{}}})JSON";
    f += "]";
    return f;
}

String instructions() {
    String s =
        " You can set timers and reminders on this device with your tools; it rings or tells the user when they are "
        "due. Use list_timers for how much time is left.";
    if (calendar::configured()) {
        s += " You can read the user's calendar with get_calendar.";
        if (config.meetingLeadMin) s += " The device also announces each meeting " + String(config.meetingLeadMin) + " minutes before it starts.";
    } else {
        s += " The user's calendar isn't connected yet: if asked, say it can be added on the device's settings page.";
    }
    if (tuya::configured())
        s += " You control the user's Smart Life devices: call smart_home_devices to find a device's name, state and "
             "codes, then smart_home_control. Confirm briefly what you did.";
    else if (home::configured())
        s += " You control the user's smart home with home_assistant: pass their request as a short command and "
             "say briefly what happened.";
    else
        s += " No smart home is connected yet: if asked, say Smart Life can be added on the device's settings page.";
    if (intercom::enabled()) {
        const String others = intercom::devices();
        s += " This device is called " + intercom::name() + ". " +
             (others.length() ? "The other Grok Bots in the home online now: " + others + "."
                              : String("No other Grok Bots in the home are online right now.")) +
             " Use drop_in for 'drop in on <name>' and make_announcement for 'announce': for those, say nothing "
             "yourself unless the tool tells you to.";
    }
    s += " When the user says stop, thank you, thanks, that's all, never mind or goodbye, call end_conversation: "
         "after thanks you may first say just \"You're welcome\", after stop say nothing.";
    return s;
}

String call(const String& name, const String& args, bool& end) {
    JsonDocument a;
    deserializeJson(a, args);  // a missing or broken argument object reads as empty
    Serial.printf("[assistant] %s %s\n", name.c_str(), args.c_str());
    String r;
    if (name == "set_timer") r = setTimer(a);
    else if (name == "list_timers") r = listTimers();
    else if (name == "cancel_timer") r = cancelTimer(a);
    else if (name == "add_reminder") r = addReminder(a);
    else if (name == "list_reminders") r = listReminders();
    else if (name == "cancel_reminder") r = cancelReminder(a);
    else if (name == "get_calendar") r = getCalendar(a);
    else if (name == "smart_home_devices") r = result(tuya::devices());
    else if (name == "smart_home_functions") r = result(tuya::functions(a["device"] | ""));
    else if (name == "smart_home_control") {
        String cmds;
        serializeJson(a["commands"], cmds);
        r = result(tuya::control(a["device"] | "", cmds));
    } else if (name == "home_assistant") r = result(home::command(a["command"] | ""));
    else if (name == "intercom_devices") {
        const String d = intercom::devices();
        r = result(d.length() ? "Online: " + d + "." : String("No other Grok Bots are online."));
    } else if (name == "drop_in") {
        const String want = a["device"] | "";
        const String m = intercom::match(want);
        const String d = intercom::devices();
        if (m.isEmpty()) {
            r = result("No Grok Bot called '" + want + "' is online. " +
                       (d.length() ? "Online: " + d + "." : String("No other Grok Bots are online.")));
        } else {
            intercom::dropIn(m);
            end = true;
            r = result("Dropping in on " + m + ".");
        }
    } else if (name == "make_announcement") {
        if (intercom::devices().isEmpty()) {
            r = result("No other Grok Bots are online to hear an announcement.");
        } else {
            intercom::announce();
            end = true;
            size_t max = 0;
            int16_t* buf = intercom::introBuffer(max);
            if (!intercom::introReady() && buf) {
                // Grok's reply to this becomes the spoken intro the other devices play; the user doesn't hear it.
                grok::captureNextReply(buf, max, intercom::introDone);
                r = result("Say exactly these words and nothing else: \"Announcement from " + intercom::name() + ".\"");
            } else {
                r = result("Recording the announcement.");
            }
        }
    } else if (name == "end_conversation") {
        end = true;
        r = result("Ending the conversation.");
    } else r = result("Error: no tool named " + name + ".");
    Serial.printf("[assistant] -> %s\n", r.c_str());
    return r;
}

void loop() {
    const uint32_t ms = millis();
    const time_t now = time(nullptr);
    Lock l;
    // Timers
    String done;
    for (size_t i = 0; i < timers.size();) {
        if ((int32_t)(ms - timers[i].endMs) >= 0) {
            done += (done.length() ? ", " : "") + timers[i].name;
            timers.erase(timers.begin() + i);
        } else {
            i++;
        }
    }
    if (done.length()) {
        Serial.printf("[assistant] timer done: %s\n", done.c_str());
        const bool several = done.indexOf(',') >= 0;
        alert = done + (several ? " are done" : " is done");
        alertUntil = ms + ALERT_SHOW_MS;
        String lower = done;
        lower.toLowerCase();
        const String said = lower.startsWith("timer") && !several ? String("Your timer is done.")
                            : "Your " + done + (several ? " timers are done." : " timer is done.");
        startRinging(ms, "(Sent by the device, not said by the user.) A timer finished. Say only: \"" + said + "\"");
    }
    // Reminders
    if (now > 1700000000) {
        bool changed = false;
        while (!reminders.empty() && reminders.front().at <= now) {
            const Reminder r = reminders.front();
            reminders.erase(reminders.begin());
            changed = true;
            if (now - r.at > 6 * 3600) continue;  // the device was off when it was due: too late to matter
            announcements.push_back({"(Sent by the device, not said by the user.) The reminder the user asked for "
                                     "is due now: \"" + r.text + "\". Tell them in one short sentence.",
                                     "Reminder: " + r.text});
        }
        if (changed) saveReminders();
    }
    // Meetings
    static uint32_t lastMeetingCheck = 0;
    if (config.meetingLeadMin && now > 1700000000 && ms - lastMeetingCheck > 5000) {
        lastMeetingCheck = ms;
        const time_t lead = config.meetingLeadMin * 60;
        for (const ics::Event& e : calendar::events()) {
            if (e.allDay || e.start <= now || e.start - lead > now) continue;
            if (!meetingsAlerted.insert({e.uid, e.start}).second) continue;
            const long mins = (e.start - now + 59) / 60;
            String p = "(Sent by the device, not said by the user.) The user's calendar event \"" + String(e.title.c_str()) +
                       "\" starts in " + String(mins) + (mins == 1 ? " minute" : " minutes") + ", at " + clockText(e.start);
            if (!e.location.empty()) p += ", location: " + String(e.location.c_str());
            p += ". Tell them in one short sentence.";
            announcements.push_back({p, String(e.title.c_str()) + " at " + clockText(e.start)});
        }
        for (auto it = meetingsAlerted.begin(); it != meetingsAlerted.end();)
            it = it->second < now - 86400 ? meetingsAlerted.erase(it) : std::next(it);
    }
    // The alarm: beep-beep-beep every few seconds, not over a conversation.
    if (isRinging) {
        if (ms - ringStartMs > RING_FOR_MS) {
            isRinging = false;
            Serial.println("[assistant] alarm gave up");
        } else if ((!grok::active() || (grok::state() == grok::State::Listening && !grok::userSpeaking())) &&
                   !audio::playing() && ms - audio::lastSoundMs() > QUIET_AFTER_SPEECH_MS &&
                   ms - lastRingMs >= RING_PERIOD_MS) {
            // A round of beeps, and after the first one and then every RINGS_BETWEEN_SAYS rounds, Grok says which
            // timer it is. A conversation stays open meanwhile, so "stop" or "thank you" in the gaps ends it (the
            // microphone isn't sent while the speaker plays).
            lastRingMs = ms;
            if (sayNext && ringSay.length() && speaker && speaker(ringSay)) {
                Serial.println("[assistant] alarm: saying which timer");
                sayNext = false;
                ringsSinceSay = 0;
            } else {
                audio::chime(audio::Chime::Alarm);
                ringsSinceSay++;
                if (ringsSinceSay == 1 && ms - ringStartMs < RING_PERIOD_MS * 2) sayNext = true;  // after the first
                else if (ringsSinceSay >= RINGS_BETWEEN_SAYS) sayNext = true;
            }
        }
    }
    if (alert.length() && (int32_t)(ms - alertUntil) > 0 && !isRinging) alert = "";
}

bool ringing() {
    Lock l;
    return isRinging;
}

void dismiss() {
    Lock l;
    if (isRinging) Serial.println("[assistant] alarm stopped");
    isRinging = false;
    alert = "";
}

String alertLine() {
    Lock l;
    if (isRinging) return alert + "  -  tap to stop";
    return alert;
}

String timersText() {
    Lock l;
    String s;
    for (const Timer& t : timers) {
        const uint32_t left = (int32_t)(t.endMs - millis()) > 0 ? (t.endMs - millis() + 999) / 1000 : 0;
        if (s.length()) s += "\n";
        s += t.name + " " + duration(left);
    }
    return s;
}

bool takeAnnouncement(String& prompt, String& shown) {
    Lock l;
    if (announcements.empty() || isRinging) return false;
    prompt = announcements.front().prompt;
    shown = announcements.front().shown;
    announcements.pop_front();
    alert = shown;
    alertUntil = millis() + ALERT_SHOW_MS;
    return true;
}

void ringFor(const String& shown) {
    Lock l;
    alert = shown;
    alertUntil = millis() + ALERT_SHOW_MS;
    startRinging(millis(), "");
}

void setSpeaker(bool (*speak)(const String& prompt)) { speaker = speak; }

}  // namespace assistant
