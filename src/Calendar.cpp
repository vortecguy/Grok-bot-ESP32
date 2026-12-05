#include "Calendar.h"

#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include "Grok.h"
#include "RootCAs.h"

namespace calendar {
namespace {

constexpr uint32_t REFRESH_MS = 10 * 60 * 1000UL;
constexpr uint32_t RETRY_MS = 60 * 1000UL;

SemaphoreHandle_t lock = nullptr;
String url, lastStatus = "not set up";
std::vector<ics::Event> cache;
volatile bool fetchNow = false;

// HTTPClient::writeToStream wants a Stream; it undoes chunked transfer encoding on the way.
class Sink : public Stream {
public:
    explicit Sink(ics::Parser& p) : p_(p) {}
    size_t write(uint8_t c) override {
        p_.feed((const char*)&c, 1);
        return 1;
    }
    size_t write(const uint8_t* b, size_t n) override {
        p_.feed((const char*)b, n);
        bytes += n;
        return n;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}
    size_t bytes = 0;

private:
    ics::Parser& p_;
};

String currentUrl() {
    xSemaphoreTake(lock, portMAX_DELAY);
    String u = url;
    xSemaphoreGive(lock);
    if (u.startsWith("webcal://")) u = "https://" + u.substring(9);
    return u;
}

void setStatus(const String& s) {
    xSemaphoreTake(lock, portMAX_DELAY);
    lastStatus = s;
    xSemaphoreGive(lock);
    Serial.printf("[calendar] %s\n", s.c_str());
}

bool fetch() {
    const String u = currentUrl();
    if (u.isEmpty()) return true;
    const time_t now = time(nullptr);
    if (now < 1700000000) return false;  // no clock yet
    const uint32_t t0 = millis();
    WiFiClientSecure tls;
    tls.setCACert(ROOT_CAS);  // calendar.google.com: Google Trust Services
    HTTPClient http;
    http.setTimeout(20000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    if (!http.begin(tls, u)) {
        setStatus("the calendar address isn't a valid https link");
        return true;
    }
    const int code = http.GET();
    if (code != 200) {
        http.end();
        setStatus(code == 404 ? "Google says the calendar address doesn't exist (404). Copy it again."
                  : code > 0  ? "the calendar server answered HTTP " + String(code)
                              : "couldn't reach the calendar (" + HTTPClient::errorToString(code) + ")");
        return false;
    }
    ics::Parser parser(now - 86400, now + 8 * 86400);
    Sink sink(parser);
    const int wrote = http.writeToStream(&sink);
    http.end();
    if (wrote < 0) {
        setStatus("calendar download broke off (" + HTTPClient::errorToString(wrote) + ")");
        return false;
    }
    std::vector<ics::Event> ev = parser.finish();
    const size_t n = ev.size();
    xSemaphoreTake(lock, portMAX_DELAY);
    cache.swap(ev);
    xSemaphoreGive(lock);
    char when[16];
    strftime(when, sizeof when, "%H:%M", localtime(&now));
    setStatus(String(n) + " events in the next 8 days (of " + String(parser.vevents()) + " in " +
              String(sink.bytes / 1024) + " KB), read at " + when + " in " + String(millis() - t0) + " ms");
    return true;
}

void run(void*) {
    uint32_t next = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (fetchNow) {
            fetchNow = false;
            next = millis();
        }
        if ((int32_t)(millis() - next) < 0) continue;
        // Not during a conversation: one TLS connection at a time keeps internal RAM free for the audio.
        if (WiFi.status() != WL_CONNECTED || grok::active()) continue;
        next = millis() + (fetch() ? REFRESH_MS : RETRY_MS);
    }
}

}  // namespace

void begin() {
    lock = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(run, "calendar", 16384, nullptr, 1, nullptr, 0);
}

void setUrl(const String& u) {
    xSemaphoreTake(lock, portMAX_DELAY);
    const bool changed = u != url;
    url = u;
    if (changed) {
        cache.clear();
        lastStatus = u.isEmpty() ? "not set up" : "fetching";
    }
    xSemaphoreGive(lock);
    if (changed) fetchNow = true;
}

bool configured() {
    xSemaphoreTake(lock, portMAX_DELAY);
    const bool c = url.length() > 0;
    xSemaphoreGive(lock);
    return c;
}

std::vector<ics::Event> events() {
    xSemaphoreTake(lock, portMAX_DELAY);
    std::vector<ics::Event> e = cache;
    xSemaphoreGive(lock);
    return e;
}

String status() {
    xSemaphoreTake(lock, portMAX_DELAY);
    String s = lastStatus;
    xSemaphoreGive(lock);
    return s;
}

}  // namespace calendar
