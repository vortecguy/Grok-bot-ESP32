// A streaming iCalendar (RFC 5545) reader for the events in a time window: enough of the format for Google
// Calendar's "secret address in iCal format" feed. Plain C++ (no Arduino), so it is tested on the host.
//
// Handled: line unfolding, DTSTART/DTEND/DURATION-less events (one hour, or one day if all-day), UTC, floating
// and TZID times (TZID is taken to be the device's own time zone), all-day events, RRULE with FREQ
// DAILY/WEEKLY/MONTHLY/YEARLY, INTERVAL, COUNT, UNTIL, BYDAY (with ordinals for MONTHLY), BYMONTHDAY, WKST,
// EXDATE, RECURRENCE-ID overrides (moved or cancelled instances), STATUS:CANCELLED.
#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ics {

struct Event {
    time_t start = 0, end = 0;
    bool allDay = false;
    std::string title, location;
    uint32_t uid = 0;  // hash of the UID
    bool recurring = false;  // an instance of a repeating series
};

class Parser {
public:
    // Keeps events that overlap [from, to].
    Parser(time_t from, time_t to) : from_(from), to_(to) {}
    void feed(const char* data, size_t n);
    // Call once at the end: applies overrides and sorts by start.
    std::vector<Event> finish();
    size_t vevents() const { return vevents_; }

private:
    struct Raw {
        std::string dtstart, dtstartParams, dtend, dtendParams, summary, location, rrule, recurId, recurIdParams,
            uid, status;
        std::vector<std::pair<std::string, std::string>> exdates;  // params, value
    };
    void line(const std::string& l);
    void endEvent();
    void expand(const Raw& r, const Event& base, int64_t dur, const std::set<time_t>& ex);
    void add(const Event& e);

    time_t from_, to_;
    std::string phys_, logical_;
    bool inEvent_ = false;
    int depth_ = 0;  // nested components inside VEVENT (VALARM)
    Raw raw_;
    std::vector<Event> out_;
    std::set<std::pair<uint32_t, time_t>> overridden_;  // instances replaced by a RECURRENCE-ID event
    size_t vevents_ = 0;
};

// Exposed for tests.
bool parseTime(const std::string& value, const std::string& params, time_t& t, bool& allDay);
uint32_t hash(const std::string& s);

}  // namespace ics
