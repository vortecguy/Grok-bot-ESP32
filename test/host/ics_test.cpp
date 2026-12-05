// Host test for the iCalendar reader: c++ -std=c++17 -I../../src ics_test.cpp ../../src/Ics.cpp && ./a.out
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "Ics.h"

static int failures = 0;
#define CHECK(c)                                                    \
    do {                                                            \
        if (!(c)) {                                                 \
            printf("FAIL line %d: %s\n", __LINE__, #c);             \
            failures++;                                             \
        }                                                           \
    } while (0)

static time_t local(int y, int mo, int d, int h, int mi) {
    struct tm t = {};
    t.tm_year = y - 1900;
    t.tm_mon = mo - 1;
    t.tm_mday = d;
    t.tm_hour = h;
    t.tm_min = mi;
    t.tm_isdst = -1;
    return mktime(&t);
}

static const char* FEED =
    "BEGIN:VCALENDAR\r\n"
    "VERSION:2.0\r\n"
    "BEGIN:VTIMEZONE\r\nTZID:America/Chicago\r\nBEGIN:STANDARD\r\nDTSTART:19701101T020000\r\nEND:STANDARD\r\n"
    "END:VTIMEZONE\r\n"
    // 1: a one-off in UTC: 16:00Z = 10:00 CST
    "BEGIN:VEVENT\r\nUID:one@x\r\nDTSTART:20261204T160000Z\r\nDTEND:20261204T163000Z\r\n"
    "SUMMARY:Dentist\\, Dr. Lee\r\nLOCATION:Main St\r\nEND:VEVENT\r\n"
    // 2: weekly Mon/Wed/Fri standup since 2024, minus Monday the 7th, Wednesday the 9th moved to 11:00
    "BEGIN:VEVENT\r\nUID:standup@x\r\nDTSTART;TZID=America/Chicago:20240101T093000\r\n"
    "DTEND;TZID=America/Chicago:20240101T094500\r\nRRULE:FREQ=WEEKLY;BYDAY=MO,WE,FR\r\n"
    "EXDATE;TZID=America/Chicago:20261207T093000\r\nSUMMARY:Stand \r\n up\r\n"
    "BEGIN:VALARM\r\nACTION:DISPLAY\r\nDESCRIPTION:ignored\r\nTRIGGER:-P0DT0H10M0S\r\nEND:VALARM\r\n"
    "END:VEVENT\r\n"
    "BEGIN:VEVENT\r\nUID:standup@x\r\nRECURRENCE-ID;TZID=America/Chicago:20261209T093000\r\n"
    "DTSTART;TZID=America/Chicago:20261209T110000\r\nDTEND;TZID=America/Chicago:20261209T111500\r\n"
    "SUMMARY:Stand up (moved)\r\nEND:VEVENT\r\n"
    // 3: daily, three times from the 3rd: the 3rd (before the window), 4th, 5th
    "BEGIN:VEVENT\r\nUID:pills@x\r\nDTSTART;TZID=America/Chicago:20261203T070000\r\n"
    "DTEND;TZID=America/Chicago:20261203T071500\r\nRRULE:FREQ=DAILY;COUNT=3\r\nSUMMARY:Pills\r\nEND:VEVENT\r\n"
    // 4: second Tuesday of the month: December 8th
    "BEGIN:VEVENT\r\nUID:board@x\r\nDTSTART;TZID=America/Chicago:20250114T140000\r\n"
    "DTEND;TZID=America/Chicago:20250114T150000\r\nRRULE:FREQ=MONTHLY;BYDAY=2TU\r\nSUMMARY:Board\r\nEND:VEVENT\r\n"
    // 5: all day on the 5th
    "BEGIN:VEVENT\r\nUID:bday@x\r\nDTSTART;VALUE=DATE:20261205\r\nDTEND;VALUE=DATE:20261206\r\n"
    "SUMMARY:Birthday\r\nEND:VEVENT\r\n"
    // 6: cancelled
    "BEGIN:VEVENT\r\nUID:gone@x\r\nDTSTART:20261204T200000Z\r\nSTATUS:CANCELLED\r\nSUMMARY:Gone\r\nEND:VEVENT\r\n"
    // 7: a series that ended in 2025
    "BEGIN:VEVENT\r\nUID:old@x\r\nDTSTART;TZID=America/Chicago:20250101T120000\r\n"
    "RRULE:FREQ=DAILY;UNTIL=20250301T000000Z\r\nSUMMARY:Old\r\nEND:VEVENT\r\n"
    // 8: every other week on Thursday since 2026-11-26: Dec 10 (not Dec 3, which is before the window)
    "BEGIN:VEVENT\r\nUID:biweekly@x\r\nDTSTART;TZID=America/Chicago:20261126T080000\r\n"
    "DTEND;TZID=America/Chicago:20261126T083000\r\nRRULE:FREQ=WEEKLY;INTERVAL=2;BYDAY=TH\r\nSUMMARY:Biweekly\r\n"
    "END:VEVENT\r\n"
    "END:VCALENDAR\r\n";

int main() {
    setenv("TZ", "CST6CDT,M3.2.0,M11.1.0", 1);
    tzset();
    const time_t now = local(2026, 12, 4, 8, 0);  // Friday
    ics::Parser p(now - 86400, now + 8 * 86400);
    // Feed in awkward pieces, as the network does.
    const size_t len = strlen(FEED);
    for (size_t i = 0; i < len; i += 7) p.feed(FEED + i, len - i < 7 ? len - i : 7);
    const auto ev = p.finish();

    for (const auto& e : ev) {
        char b[32];
        strftime(b, sizeof b, "%a %b %d %H:%M", localtime(&e.start));
        printf("  %s  %-20s %s%s\n", b, e.title.c_str(), e.allDay ? "(all day) " : "", e.location.c_str());
    }
    auto has = [&](const char* title, time_t t) {
        for (const auto& e : ev)
            if (e.title == title && e.start == t) return true;
        return false;
    };
    auto countOf = [&](const char* title) {
        int n = 0;
        for (const auto& e : ev) n += e.title == title;
        return n;
    };
    CHECK(has("Dentist, Dr. Lee", local(2026, 12, 4, 10, 0)));
    CHECK(has("Stand up", local(2026, 12, 4, 9, 30)));
    CHECK(!has("Stand up", local(2026, 12, 7, 9, 30)));   // EXDATE
    CHECK(!has("Stand up", local(2026, 12, 9, 9, 30)));   // moved
    CHECK(has("Stand up (moved)", local(2026, 12, 9, 11, 0)));
    CHECK(has("Stand up", local(2026, 12, 11, 9, 30)));
    CHECK(countOf("Stand up") == 2);  // Fri 4th and Fri 11th (Mon 7th excluded, Wed 9th moved)
    CHECK(!has("Pills", local(2026, 12, 3, 7, 0)));
    CHECK(has("Pills", local(2026, 12, 4, 7, 0)));  // the window opens at 8:00 on the 3rd
    CHECK(has("Pills", local(2026, 12, 5, 7, 0)));
    CHECK(countOf("Pills") == 2);
    CHECK(has("Board", local(2026, 12, 8, 14, 0)));
    CHECK(countOf("Board") == 1);
    CHECK(countOf("Birthday") == 1);
    CHECK(countOf("Gone") == 0);
    CHECK(countOf("Old") == 0);
    CHECK(has("Biweekly", local(2026, 12, 10, 8, 0)));
    CHECK(countOf("Biweekly") == 1);
    printf("%zu events from %zu VEVENTs, %s\n", ev.size(), p.vevents(), failures ? "FAILED" : "all checks passed");
    return failures ? 1 : 0;
}
