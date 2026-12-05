#include "Ics.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace ics {
namespace {

constexpr size_t MAX_LINE = 2048;     // longer lines (descriptions, attendee lists) are cut: we don't use them
constexpr int MAX_STEPS = 20000;      // per recurring event, against malformed rules
constexpr size_t MAX_EVENTS = 400;

// Days since 1970-01-01 for a civil date, and back (Howard Hinnant's algorithms).
int64_t daysFromCivil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

void civilFromDays(int64_t z, int& y, int& m, int& d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = (int)(doy - (153 * mp + 2) / 5 + 1);
    m = (int)(mp < 10 ? mp + 3 : mp - 9);
    y = (int)(yoe + era * 400 + (m <= 2));
}

int weekday(int64_t days) {  // 0 = Sunday
    const int w = (int)((days + 4) % 7);
    return w < 0 ? w + 7 : w;
}

int daysInMonth(int y, int m) {
    static const int n[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return n[m - 1];
}

// A moment as a civil date plus seconds into the day, in UTC or in local (device) time.
struct Moment {
    int64_t days = 0;
    int tod = 0;
    bool utc = false;
    bool allDay = false;
};

time_t toTime(int64_t days, int tod, bool utc) {
    if (utc) return (time_t)(days * 86400 + tod);
    int y, m, d;
    civilFromDays(days, y, m, d);
    struct tm t = {};
    t.tm_year = y - 1900;
    t.tm_mon = m - 1;
    t.tm_mday = d;
    t.tm_hour = tod / 3600;
    t.tm_min = tod / 60 % 60;
    t.tm_sec = tod % 60;
    t.tm_isdst = -1;
    return mktime(&t);
}

bool parseMoment(const std::string& v, const std::string& params, Moment& out) {
    if (v.size() < 8) return false;
    for (int i = 0; i < 8; i++)
        if (v[i] < '0' || v[i] > '9') return false;
    const int y = atoi(v.substr(0, 4).c_str()), m = atoi(v.substr(4, 2).c_str()), d = atoi(v.substr(6, 2).c_str());
    if (m < 1 || m > 12 || d < 1 || d > 31) return false;
    out.days = daysFromCivil(y, (unsigned)m, (unsigned)d);
    out.tod = 0;
    out.utc = false;
    out.allDay = v.size() == 8 || params.find("VALUE=DATE;") != std::string::npos ||
                 (params.size() >= 10 && params.compare(params.size() - 10, 10, "VALUE=DATE") == 0);
    if (v.size() >= 15 && v[8] == 'T') {
        out.allDay = false;
        out.tod = atoi(v.substr(9, 2).c_str()) * 3600 + atoi(v.substr(11, 2).c_str()) * 60 + atoi(v.substr(13, 2).c_str());
        out.utc = v.size() >= 16 && v[15] == 'Z';
    }
    return true;
}

std::string unescape(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            const char c = s[++i];
            o += (c == 'n' || c == 'N') ? ' ' : c;
        } else {
            o += s[i];
        }
    }
    return o;
}

// "FREQ=WEEKLY;BYDAY=MO,WE" -> value of one part, or "".
std::string rulePart(const std::string& rule, const char* key) {
    const std::string k = std::string(key) + "=";
    size_t p = 0;
    while (p < rule.size()) {
        const size_t e = rule.find(';', p);
        const std::string part = rule.substr(p, e == std::string::npos ? std::string::npos : e - p);
        if (part.compare(0, k.size(), k) == 0) return part.substr(k.size());
        if (e == std::string::npos) break;
        p = e + 1;
    }
    return "";
}

std::vector<std::string> split(const std::string& s, char c) {
    std::vector<std::string> out;
    size_t p = 0;
    while (p <= s.size()) {
        const size_t e = s.find(c, p);
        out.push_back(s.substr(p, e == std::string::npos ? std::string::npos : e - p));
        if (e == std::string::npos) break;
        p = e + 1;
    }
    return out;
}

int dayCode(const std::string& s) {  // "SU".."SA" -> 0..6
    static const char* names[] = {"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
    for (int i = 0; i < 7; i++)
        if (s == names[i]) return i;
    return -1;
}

}  // namespace

uint32_t hash(const std::string& s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) h = (h ^ c) * 16777619u;
    return h;
}

bool parseTime(const std::string& value, const std::string& params, time_t& t, bool& allDay) {
    Moment m;
    if (!parseMoment(value, params, m)) return false;
    t = toTime(m.days, m.tod, m.utc);
    allDay = m.allDay;
    return true;
}

void Parser::feed(const char* data, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const char c = data[i];
        if (c == '\r') continue;
        if (c != '\n') {
            if (phys_.size() < MAX_LINE) phys_ += c;
            continue;
        }
        // A physical line: a leading space or tab continues the previous logical line.
        if (!phys_.empty() && (phys_[0] == ' ' || phys_[0] == '\t')) {
            if (logical_.size() < MAX_LINE) logical_.append(phys_, 1, std::string::npos);
        } else {
            if (!logical_.empty()) line(logical_);
            logical_ = phys_;
        }
        phys_.clear();
    }
}

void Parser::line(const std::string& l) {
    // NAME;PARAM=..;PARAM="a:b":VALUE: the value starts at the first colon outside quotes.
    size_t colon = std::string::npos;
    bool quoted = false;
    for (size_t i = 0; i < l.size(); i++) {
        if (l[i] == '"') quoted = !quoted;
        else if (l[i] == ':' && !quoted) {
            colon = i;
            break;
        }
    }
    if (colon == std::string::npos) return;
    const std::string head = l.substr(0, colon), value = l.substr(colon + 1);
    const size_t semi = head.find(';');
    const std::string name = head.substr(0, semi);
    const std::string params = semi == std::string::npos ? "" : head.substr(semi + 1);

    if (name == "BEGIN") {
        if (value == "VEVENT") {
            inEvent_ = true;
            depth_ = 0;
            raw_ = Raw();
        } else if (inEvent_) {
            depth_++;
        }
        return;
    }
    if (name == "END") {
        if (inEvent_ && depth_ > 0) depth_--;
        else if (inEvent_ && value == "VEVENT") {
            endEvent();
            inEvent_ = false;
        }
        return;
    }
    if (!inEvent_ || depth_ > 0) return;
    if (name == "DTSTART") raw_.dtstart = value, raw_.dtstartParams = params;
    else if (name == "DTEND") raw_.dtend = value, raw_.dtendParams = params;
    else if (name == "SUMMARY") raw_.summary = unescape(value);
    else if (name == "LOCATION") raw_.location = unescape(value);
    else if (name == "RRULE") raw_.rrule = value;
    else if (name == "RECURRENCE-ID") raw_.recurId = value, raw_.recurIdParams = params;
    else if (name == "UID") raw_.uid = value;
    else if (name == "STATUS") raw_.status = value;
    else if (name == "EXDATE") raw_.exdates.emplace_back(params, value);
}

void Parser::add(const Event& e) {
    if (out_.size() < MAX_EVENTS) out_.push_back(e);
}

void Parser::endEvent() {
    vevents_++;
    const Raw& r = raw_;
    Moment start;
    if (!parseMoment(r.dtstart, r.dtstartParams, start)) return;
    Event e;
    e.uid = hash(r.uid);
    e.allDay = start.allDay;
    e.title = r.summary.empty() ? "(no title)" : r.summary;
    e.location = r.location;
    e.start = toTime(start.days, start.tod, start.utc);
    Moment end;
    if (parseMoment(r.dtend, r.dtendParams, end)) e.end = toTime(end.days, end.tod, end.utc);
    else e.end = e.start + (e.allDay ? 86400 : 3600);
    const int64_t dur = std::max<int64_t>(0, (int64_t)(e.end - e.start));
    const bool cancelled = r.status == "CANCELLED";

    if (!r.recurId.empty()) {  // replaces one instance of a recurring event
        time_t orig;
        bool ad;
        if (parseTime(r.recurId, r.recurIdParams, orig, ad)) overridden_.insert({e.uid, orig});
        if (!cancelled && e.end >= from_ && e.start <= to_) add(e);
        return;
    }
    if (cancelled) return;
    if (r.rrule.empty()) {
        if (e.end >= from_ && e.start <= to_) add(e);
        return;
    }
    std::set<time_t> ex;
    for (const auto& pv : r.exdates) {
        for (const std::string& v : split(pv.second, ',')) {
            time_t t;
            bool ad;
            if (parseTime(v, pv.first, t, ad)) ex.insert(t);
        }
    }
    expand(r, e, dur, ex);
}

void Parser::expand(const Raw& r, const Event& base, int64_t dur, const std::set<time_t>& ex) {
    Moment s;
    parseMoment(r.dtstart, r.dtstartParams, s);
    const std::string freq = rulePart(r.rrule, "FREQ");
    int interval = atoi(rulePart(r.rrule, "INTERVAL").c_str());
    if (interval < 1) interval = 1;
    const std::string countS = rulePart(r.rrule, "COUNT");
    const long count = countS.empty() ? -1 : atol(countS.c_str());
    time_t until = 0;
    bool hasUntil = false;
    {
        const std::string u = rulePart(r.rrule, "UNTIL");
        bool ad;
        if (!u.empty() && parseTime(u, "", until, ad)) {
            hasUntil = true;
            if (ad) until += 86399;  // a date: through the end of that day
        }
    }
    // BYDAY: (ordinal, weekday); ordinal 0 = every such day.
    std::vector<std::pair<int, int>> byDay;
    for (const std::string& d : split(rulePart(r.rrule, "BYDAY"), ',')) {
        if (d.size() < 2) continue;
        const int wd = dayCode(d.substr(d.size() - 2));
        if (wd < 0) continue;
        byDay.emplace_back(d.size() > 2 ? atoi(d.substr(0, d.size() - 2).c_str()) : 0, wd);
    }
    std::vector<int> byMonthDay;
    for (const std::string& d : split(rulePart(r.rrule, "BYMONTHDAY"), ','))
        if (!d.empty()) byMonthDay.push_back(atoi(d.c_str()));
    const int wkst = rulePart(r.rrule, "WKST") == "SU" ? 0 : 1;

    long n = 0;
    int steps = 0;
    // Returns false once the series is over (or past the window).
    auto emit = [&](int64_t day) -> bool {
        if (day < s.days) return true;
        const time_t t = toTime(day, s.tod, s.utc);
        if (hasUntil && t > until) return false;
        if (count >= 0 && n >= count) return false;
        n++;
        if (t > to_) return false;
        if (t + dur >= from_ && !ex.count(t) && !overridden_.count({base.uid, t})) {
            Event e = base;
            e.recurring = true;
            e.start = t;
            e.end = t + dur;
            add(e);
        }
        return true;
    };

    int y0, m0, d0;
    civilFromDays(s.days, y0, m0, d0);
    if (freq == "DAILY") {
        for (int64_t k = 0; steps++ < MAX_STEPS; k++) {
            const int64_t day = s.days + k * interval;
            bool ok = byDay.empty();
            for (auto& bd : byDay) ok = ok || bd.second == weekday(day);
            if (ok && !emit(day)) break;
            if (toTime(day, s.tod, s.utc) > to_) break;
        }
    } else if (freq == "WEEKLY") {
        std::vector<int> days;  // offsets from the week's start
        if (byDay.empty()) days.push_back((weekday(s.days) - wkst + 7) % 7);
        for (auto& bd : byDay) days.push_back((bd.second - wkst + 7) % 7);
        std::sort(days.begin(), days.end());
        const int64_t week0 = s.days - (weekday(s.days) - wkst + 7) % 7;
        bool done = false;
        for (int64_t p = 0; !done && steps++ < MAX_STEPS; p++) {
            const int64_t ws = week0 + p * 7 * interval;
            for (int off : days)
                if (!emit(ws + off)) {
                    done = true;
                    break;
                }
            if (toTime(ws, s.tod, s.utc) > to_) break;
        }
    } else if (freq == "MONTHLY" || freq == "YEARLY") {
        const bool yearly = freq == "YEARLY";
        bool done = false;
        for (int64_t p = 0; !done && steps++ < MAX_STEPS; p++) {
            const int64_t mi = (int64_t)y0 * 12 + (m0 - 1) + p * interval * (yearly ? 12 : 1);
            const int y = (int)(mi / 12), m = (int)(mi % 12) + 1;
            const int dim = daysInMonth(y, m);
            const int64_t first = daysFromCivil(y, (unsigned)m, 1);
            std::vector<int> mdays;
            if (!yearly && !byMonthDay.empty()) {
                for (int d : byMonthDay) {
                    const int dd = d > 0 ? d : dim + d + 1;
                    if (dd >= 1 && dd <= dim) mdays.push_back(dd);
                }
            } else if (!yearly && !byDay.empty()) {
                for (auto& bd : byDay) {
                    std::vector<int> all;
                    for (int d = 1; d <= dim; d++)
                        if (weekday(first + d - 1) == bd.second) all.push_back(d);
                    if (bd.first == 0) mdays.insert(mdays.end(), all.begin(), all.end());
                    else if (bd.first > 0 && bd.first <= (int)all.size()) mdays.push_back(all[bd.first - 1]);
                    else if (bd.first < 0 && -bd.first <= (int)all.size()) mdays.push_back(all[all.size() + bd.first]);
                }
            } else if (d0 <= dim) {
                mdays.push_back(d0);
            }
            std::sort(mdays.begin(), mdays.end());
            for (int d : mdays)
                if (!emit(first + d - 1)) {
                    done = true;
                    break;
                }
            if (toTime(first, 0, s.utc) > to_) break;
        }
    } else {  // unknown frequency: the first instance only
        emit(s.days);
    }
}

std::vector<Event> Parser::finish() {
    if (!phys_.empty()) feed("\n", 1);
    if (!logical_.empty()) line(logical_);
    logical_.clear();
    // Overrides can come after the series they change: drop the series instances they replace.
    std::vector<Event> keep;
    for (const Event& e : out_)
        if (!(e.recurring && overridden_.count({e.uid, e.start}))) keep.push_back(e);
    std::sort(keep.begin(), keep.end(), [](const Event& a, const Event& b) { return a.start < b.start; });
    out_.clear();
    return keep;
}

}  // namespace ics
