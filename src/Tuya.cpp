#include "Tuya.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <mbedtls/md.h>
#include <sys/time.h>

#include <vector>

#include "DigiCertCAs.h"

namespace tuya {
namespace {

SemaphoreHandle_t lock = nullptr;
String host, clientId, secret;
String token;
uint32_t tokenUntilMs = 0;

struct Device {
    String id, name, category;
};
std::vector<Device> known;  // from the last device list: names to ids

const char* hostFor(String r) {
    r.toLowerCase();
    r.trim();
    if (r == "us" || r.indexOf("western america") >= 0) return "openapi.tuyaus.com";
    if (r == "eu" || r.indexOf("central europe") >= 0) return "openapi.tuyaeu.com";
    if (r == "we" || r.indexOf("western europe") >= 0) return "openapi-weaz.tuyaeu.com";
    if (r == "in" || r.indexOf("india") >= 0) return "openapi.tuyain.com";
    if (r == "sg" || r.indexOf("singapore") >= 0) return "openapi-sg.iotbing.com";
    if (r == "cn" || r.indexOf("china") >= 0) return "openapi.tuyacn.com";
    return "openapi-ueaz.tuyaus.com";  // "ue", Eastern America
}

String hex(const uint8_t* b, size_t n, bool upper) {
    static const char* lo = "0123456789abcdef";
    static const char* up = "0123456789ABCDEF";
    const char* d = upper ? up : lo;
    String s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; i++) {
        s += d[b[i] >> 4];
        s += d[b[i] & 15];
    }
    return s;
}

String sha256(const String& s) {
    uint8_t out[32];
    mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const uint8_t*)s.c_str(), s.length(), out);
    return hex(out, 32, false);
}

String hmac(const String& key, const String& msg) {
    uint8_t out[32];
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const uint8_t*)key.c_str(), key.length(),
                    (const uint8_t*)msg.c_str(), msg.length(), out);
    return hex(out, 32, true);
}

String millisNow() {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    char b[24];
    snprintf(b, sizeof b, "%lld", (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000);
    return b;
}

// One signed request. path includes any query, with its keys already in alphabetical order.
int request(const char* method, const String& path, const String& body, String& resp, bool tokenRequest) {
    const String t = millisNow();
    const String stringToSign = String(method) + "\n" + sha256(body) + "\n\n" + path;
    const String sign = hmac(secret, clientId + (tokenRequest ? String() : token) + t + stringToSign);
    WiFiClientSecure tls;
    tls.setCACert(DIGICERT_CAS);
    HTTPClient http;
    http.setTimeout(10000);
    http.setConnectTimeout(6000);
    if (!http.begin(tls, "https://" + host + path)) return -1;
    http.addHeader("client_id", clientId);
    http.addHeader("sign", sign);
    http.addHeader("t", t);
    http.addHeader("sign_method", "HMAC-SHA256");
    http.addHeader("lang", "en");
    if (!tokenRequest) http.addHeader("access_token", token);
    if (body.length()) http.addHeader("Content-Type", "application/json");
    const int code = http.sendRequest(method, body);
    resp = code > 0 ? http.getString() : String();
    http.end();
    return code;
}

// Fails with a sentence for Grok in err.
bool ensureToken(String& err) {
    if (token.length() && (int32_t)(tokenUntilMs - millis()) > 60000) return true;
    String resp;
    const int code = request("GET", "/v1.0/token?grant_type=1", "", resp, true);
    if (code != 200) {
        err = code > 0 ? "Tuya's cloud answered HTTP " + String(code) + "." : "Couldn't reach Tuya's cloud.";
        return false;
    }
    JsonDocument d;
    if (deserializeJson(d, resp) || !(d["success"] | false)) {
        const String msg = d["msg"] | "unknown error";
        Serial.printf("[tuya] token refused: %s\n", resp.c_str());
        err = "Tuya refused the Access ID or Secret saved on this device (" + msg + ").";
        return false;
    }
    token = d["result"]["access_token"] | "";
    tokenUntilMs = millis() + (uint32_t)(d["result"]["expire_time"] | 7200) * 1000;
    Serial.println("[tuya] got an access token");
    return true;
}

// A service call with the token; on success fills doc with the response. Retries once if the token was refused.
bool call(const char* method, const String& path, const String& body, JsonDocument& doc, String& err) {
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!ensureToken(err)) return false;
        String resp;
        const uint32_t t0 = millis();
        const int code = request(method, path, body, resp, false);
        Serial.printf("[tuya] %s %s: HTTP %d, %u bytes in %u ms (internal RAM free %u)\n", method, path.c_str(), code,
                      (unsigned)resp.length(), (unsigned)(millis() - t0),
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        if (code <= 0) {
            err = "Couldn't reach Tuya's cloud.";
            return false;
        }
        doc.clear();
        if (deserializeJson(doc, resp)) {
            err = "Tuya's answer couldn't be read.";
            return false;
        }
        if (doc["success"] | false) return true;
        const int c = doc["code"] | 0;
        const String msg = doc["msg"] | "unknown error";
        Serial.printf("[tuya] error %d: %s\n", c, msg.c_str());
        if (c == 1010 || c == 1011) {  // token invalid or expired
            token = "";
            continue;
        }
        err = "Tuya said: " + msg + " (code " + String(c) + ")";
        if (c == 28841105 || msg.indexOf("No permission") >= 0 || msg.indexOf("permission deny") >= 0)
            err += ". The cloud project may need the IoT Core service, or its trial renewed, on platform.tuya.com.";
        return false;
    }
    err = "Tuya kept refusing the access token.";
    return false;
}

String kind(const String& category) {
    static const char* const map[][2] = {
        {"dj", "light"}, {"dd", "light strip"}, {"xdd", "ceiling light"}, {"fwd", "ambient light"},
        {"dc", "string lights"}, {"tgq", "dimmer"}, {"tgkg", "dimmer switch"}, {"kg", "switch"},
        {"cz", "plug"}, {"pc", "power strip"}, {"cl", "curtain"}, {"clkg", "curtain switch"},
        {"fs", "fan"}, {"fsd", "ceiling fan light"}, {"kt", "air conditioner"}, {"wk", "thermostat"},
        {"qn", "heater"}, {"jsq", "humidifier"}, {"cs", "dehumidifier"}, {"kj", "air purifier"},
        {"sd", "robot vacuum"}, {"ms", "lock"}, {"mcs", "door sensor"}, {"pir", "motion sensor"},
        {"wsdcg", "temperature and humidity sensor"}, {"sp", "camera"}, {"ckmkzq", "garage door"},
        {"bh", "kettle"}, {"wnykq", "IR remote"}, {"infrared_ac", "IR air conditioner"}, {"sgbj", "siren"}};
    for (auto& m : map)
        if (category == m[0]) return m[1];
    return category;
}

// Finds a device by name (exact, then contained either way) or id. Fills the list first if needed.
const Device* find(const String& want, String& err) {
    if (known.empty()) devices();
    String w = want;
    w.trim();
    w.toLowerCase();
    for (const Device& d : known)
        if (d.id == want) return &d;
    for (const Device& d : known) {
        String n = d.name;
        n.toLowerCase();
        if (n == w) return &d;
    }
    const Device* hit = nullptr;
    int hits = 0;
    for (const Device& d : known) {
        String n = d.name;
        n.toLowerCase();
        if (w.length() && (n.indexOf(w) >= 0 || w.indexOf(n) >= 0)) {
            hit = &d;
            hits++;
        }
    }
    if (hits == 1) return hit;
    String names;
    for (const Device& d : known) names += (names.length() ? ", " : "") + d.name;
    err = hits > 1 ? "Several devices match \"" + want + "\": say which. Devices: " + names
                   : "No device is called \"" + want + "\". Devices: " + names;
    return nullptr;
}

}  // namespace

void configure(const String& region, const String& accessId, const String& sec) {
    if (!lock) lock = xSemaphoreCreateMutex();
    xSemaphoreTake(lock, portMAX_DELAY);
    host = hostFor(region);
    String id = accessId, s = sec;
    id.trim();
    s.trim();
    if (id != clientId || s != secret) {
        token = "";
        known.clear();
    }
    clientId = id;
    secret = s;
    xSemaphoreGive(lock);
}

bool configured() {
    if (!lock) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    const bool c = clientId.length() && secret.length();
    xSemaphoreGive(lock);
    return c;
}

String devices() {
    if (!configured()) return "Smart Life isn't set up on this device.";
    xSemaphoreTake(lock, portMAX_DELAY);
    std::vector<Device> found;
    String out, err, lastRowKey;
    bool more = true;
    for (int page = 0; more && page < 10; page++) {
        String path = "/v1.0/iot-01/associated-users/devices";
        path += lastRowKey.length() ? "?last_row_key=" + lastRowKey + "&size=50" : String("?size=50");
        JsonDocument d;
        if (!call("GET", path, "", d, err)) {
            xSemaphoreGive(lock);
            return found.empty() ? err : out + " (the list may be incomplete: " + err + ")";
        }
        for (JsonObject dev : d["result"]["devices"].as<JsonArray>()) {
            const String id = dev["id"] | "", name = dev["name"] | "", cat = dev["category"] | "";
            found.push_back({id, name, cat});
            out += name + " (" + kind(cat) + (dev["online"] | false ? "" : ", offline") + "): ";
            int n = 0;
            for (JsonObject st : dev["status"].as<JsonArray>()) {
                String v;
                serializeJson(st["value"], v);
                if (v.length() > 40) continue;  // colour data and other blobs
                out += String(n++ ? ", " : "") + (const char*)(st["code"] | "") + "=" + v;
                if (n >= 12) break;
            }
            out += "\n";
        }
        more = d["result"]["has_more"] | false;
        lastRowKey = d["result"]["last_row_key"] | "";
        if (lastRowKey.isEmpty()) more = false;
    }
    known = found;
    xSemaphoreGive(lock);
    Serial.printf("[tuya] %u devices\n", (unsigned)found.size());
    if (found.empty()) return "No devices are linked to the Tuya cloud project. Link the Smart Life account under the project's Devices tab.";
    return out;
}

String functions(const String& device) {
    if (!configured()) return "Smart Life isn't set up on this device.";
    String err;
    const Device* d = find(device, err);
    if (!d) return err;
    xSemaphoreTake(lock, portMAX_DELAY);
    JsonDocument doc;
    const bool ok = call("GET", "/v1.0/iot-03/devices/" + d->id + "/functions", "", doc, err);
    String out = d->name + " can be set with: ";
    if (ok) {
        for (JsonObject f : doc["result"]["functions"].as<JsonArray>()) {
            out += String((const char*)(f["code"] | "")) + " (" + (const char*)(f["type"] | "") + " " +
                   (const char*)(f["values"] | "") + "); ";
        }
    }
    xSemaphoreGive(lock);
    return ok ? out : err;
}

String control(const String& device, const String& commandsJson) {
    if (!configured()) return "Smart Life isn't set up on this device.";
    String err;
    const Device* d = find(device, err);
    if (!d) return err;
    // Grok gives values as strings: "true"/"false" -> booleans, numbers -> numbers, the rest stays a string.
    JsonDocument in;
    if (deserializeJson(in, commandsJson) || !in.is<JsonArray>()) return "The commands weren't a valid list.";
    JsonDocument body;
    JsonArray cmds = body["commands"].to<JsonArray>();
    for (JsonObject c : in.as<JsonArray>()) {
        JsonObject o = cmds.add<JsonObject>();
        o["code"] = c["code"] | "";
        JsonVariant v = c["value"];
        if (v.is<const char*>()) {
            const String s = v.as<const char*>();
            char* end = nullptr;
            const double num = strtod(s.c_str(), &end);
            if (s.equalsIgnoreCase("true")) o["value"] = true;
            else if (s.equalsIgnoreCase("false")) o["value"] = false;
            else if (s.length() && end && *end == 0) {
                if (num == (long)num) o["value"] = (long)num;
                else o["value"] = num;
            } else if (s.startsWith("{")) {
                JsonDocument obj;
                if (!deserializeJson(obj, s)) o["value"] = obj.as<JsonVariant>();
                else o["value"] = s;
            } else o["value"] = s;
        } else {
            o["value"] = v;
        }
    }
    String b;
    serializeJson(body, b);
    xSemaphoreTake(lock, portMAX_DELAY);
    JsonDocument doc;
    const bool ok = call("POST", "/v1.0/iot-03/devices/" + d->id + "/commands", b, doc, err);
    xSemaphoreGive(lock);
    Serial.printf("[tuya] %s %s: %s\n", d->name.c_str(), b.c_str(), ok ? "done" : err.c_str());
    if (!ok) return err;
    return "Done: sent " + b + " to " + d->name + ".";
}

}  // namespace tuya
