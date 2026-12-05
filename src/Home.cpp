#include "Home.h"

#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>

#include "LetsEncryptCAs.h"
#include "RootCAs.h"

namespace home {
namespace {

SemaphoreHandle_t lock = nullptr;  // made by configure(), which setup() calls first
String baseUrl, token;

// "http://homeassistant.local:8123" -> the same with the .local name looked up over mDNS: the ESP32's DNS
// resolver doesn't do .local names.
String resolveLocal(const String& url) {
    const int s = url.indexOf("://");
    if (s < 0) return url;
    const int hostStart = s + 3;
    int hostEnd = hostStart;
    while (hostEnd < (int)url.length() && url[hostEnd] != ':' && url[hostEnd] != '/') hostEnd++;
    const String host = url.substring(hostStart, hostEnd);
    if (!host.endsWith(".local")) return url;
    const IPAddress ip = MDNS.queryHost(host.substring(0, host.length() - 6), 3000);
    if (ip == IPAddress()) return url;
    return url.substring(0, hostStart) + ip.toString() + url.substring(hostEnd);
}

}  // namespace

void configure(const String& url, const String& tok) {
    if (!lock) lock = xSemaphoreCreateMutex();
    String u = url;
    u.trim();
    while (u.endsWith("/")) u.remove(u.length() - 1);
    if (u.length() && !u.startsWith("http://") && !u.startsWith("https://")) u = "http://" + u;
    xSemaphoreTake(lock, portMAX_DELAY);
    baseUrl = u;
    token = tok;
    token.trim();
    xSemaphoreGive(lock);
}

bool configured() {
    xSemaphoreTake(lock, portMAX_DELAY);
    const bool c = baseUrl.length() && token.length();
    xSemaphoreGive(lock);
    return c;
}

String command(const String& text) {
    xSemaphoreTake(lock, portMAX_DELAY);
    String url = baseUrl, tok = token;
    xSemaphoreGive(lock);
    if (url.isEmpty() || tok.isEmpty()) return "Home Assistant isn't set up on this device.";
    const bool https = url.startsWith("https://");
    if (!https) url = resolveLocal(url);
    url += "/api/conversation/process";

    WiFiClient plain;
    WiFiClientSecure tls;
    static String cas;
    if (cas.isEmpty()) cas = String(LETSENCRYPT_CAS) + ROOT_CAS;
    tls.setCACert(cas.c_str());
    HTTPClient http;
    http.setTimeout(10000);
    http.setConnectTimeout(5000);
    const bool ok = https ? http.begin(tls, url) : http.begin(plain, url);
    if (!ok) return "The Home Assistant address on this device isn't valid.";
    http.addHeader("Authorization", "Bearer " + tok);
    http.addHeader("Content-Type", "application/json");
    JsonDocument req;
    req["text"] = text;
    req["language"] = "en";
    String body;
    serializeJson(req, body);
    const uint32_t t0 = millis();
    const int code = http.POST(body);
    const String resp = code > 0 ? http.getString() : String();
    http.end();
    Serial.printf("[home] \"%s\": HTTP %d in %u ms\n", text.c_str(), code, (unsigned)(millis() - t0));
    if (code == 401) return "Home Assistant refused the access token saved on this device.";
    if (code <= 0) return "Couldn't reach Home Assistant at " + baseUrl + " (" + HTTPClient::errorToString(code) + ").";
    if (code != 200) return "Home Assistant answered with an error (HTTP " + String(code) + ").";

    JsonDocument filter;
    filter["response"]["speech"]["plain"]["speech"] = true;
    filter["response"]["response_type"] = true;
    filter["response"]["data"]["code"] = true;
    JsonDocument d;
    if (deserializeJson(d, resp, DeserializationOption::Filter(filter))) return "Home Assistant's answer couldn't be read.";
    const char* speech = d["response"]["speech"]["plain"]["speech"] | "";
    const char* type = d["response"]["response_type"] | "";
    Serial.printf("[home] %s: %s\n", type, speech);
    String out = String("Home Assistant (") + type + "): " + speech;
    if (!strcmp(type, "error") && !strcmp(d["response"]["data"]["code"] | "", "no_intent_match"))
        out += " (It didn't understand the command. Try the device's name as it appears in Home Assistant.)";
    return out;
}

}  // namespace home
