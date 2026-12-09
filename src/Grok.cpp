// The realtime protocol follows xAI's Voice Agent docs (docs.x.ai, model-capabilities/audio/voice-agent), which use
// the OpenAI realtime event names. Transport: our own WebSocket client (Ws.h), driven entirely from the grok
// task: it reads, sends the microphone and runs the conversation's timers in one loop.
#include "Grok.h"

#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <mbedtls/base64.h>

#include <algorithm>
#include <atomic>

#include "Audio.h"
#include "RootCAs.h"
#include "Wake.h"
#include "Ws.h"

namespace grok {
namespace {

constexpr const char* HOST = "api.x.ai";
constexpr const char* PATH = "/v1/realtime?model=grok-voice-latest";
constexpr size_t SEND_SAMPLES = audio::RATE / 10;   // 100 ms per input_audio_buffer.append
constexpr int32_t MIC_GAIN = 8;                       // applied to what is sent to Grok (see pumpMic)
constexpr uint32_t CONNECT_TIMEOUT_MS = 12000;
constexpr uint32_t SETUP_TIMEOUT_MS = 4000;         // session.updated; audio waits in the capture buffer
constexpr uint32_t FIRST_TURN_TIMEOUT_MS = 8000;    // nothing said after the wake word
constexpr uint32_t THINK_TIMEOUT_MS = 30000;
constexpr uint32_t MAX_CONVERSATION_MS = 15 * 60 * 1000UL;
constexpr uint32_t ERROR_SHOW_MS = 4000;

std::atomic<State> st{State::Idle};
std::atomic<bool> startReq{false}, endReq{false}, interruptReq{false};
std::atomic<bool> wsConnected{false}, wsClosed{false}, sessionReady{false};
std::atomic<bool> speakingUser{false}, responseDone{false}, heardAny{false};
std::atomic<bool> responding{false};  // response.created .. response.done: the mic is not sent meanwhile
bool toolOutputs = false;  // function results were sent: ask for the rest of the answer when this response ends
bool endAfter = false;     // Grok called end_conversation: hang up once its answer has played
bool continueThenEnd = false;  // a tool ended the conversation but wants Grok's reply to its result first
bool quietEnd = false;         // no closing tone (something else takes over the speaker)
// captureNextReply(): the next reply's audio goes into a buffer instead of the speaker.
std::atomic<bool> divertArmed{false}, divertOn{false};
int16_t* divertBuf = nullptr;
size_t divertMax = 0, divertN = 0;
void (*divertDone)(size_t) = nullptr;
std::atomic<bool> sayReq{false};
String sayText;            // under lock
uint32_t audioBytes = 0;              // received in the current response, for the log
std::atomic<uint32_t> capVersion{0};

Session pending, cur;
SemaphoreHandle_t lock = nullptr;  // caption and error text
String captionText, errText;
// Captions follow the speech: xAI sends the answer much faster than it is spoken, so each piece of transcript
// is tied to the audio stream position at which it arrived (its audio follows it), and revealed as that
// audio plays.
struct Mark {
    uint16_t chars;  // caption length when this group of text started
    uint32_t pos;    // audio::queuedPos() then
};
constexpr size_t MAX_MARKS = 256, MAX_CAPTION = 4000;
Mark marks[MAX_MARKS];
size_t nMarks = 0;
String order;  // "t" transcript / "a" audio arrival order, for the log

Ws ws;
uint8_t* pcm = nullptr;  // decoded audio (PSRAM)
size_t pcmCap = 0;
uint8_t oddByte = 0;
bool haveOdd = false;

uint32_t phaseMs = 0;   // when the current state began
uint32_t talkStartMs = 0;
uint32_t errorMs = 0;

void setState(State s) {
    if (st.load() != s) {
        st = s;
        phaseMs = millis();
    }
}

void setError(const String& e) {
    xSemaphoreTake(lock, portMAX_DELAY);
    errText = e;
    xSemaphoreGive(lock);
    Serial.printf("[grok] error: %s\n", e.c_str());
}

bool grow(void*& buf, size_t& cap, size_t need) {
    if (need <= cap) return true;
    size_t n = cap ? cap : 16384;
    while (n < need) n *= 2;
    void* p = ps_realloc(buf, n);
    if (!p) return false;
    buf = p;
    cap = n;
    return true;
}

void playBase64(const char* b64, size_t len) {
    if (!len) return;
    void* p = pcm;
    if (!grow(p, pcmCap, len * 3 / 4 + 4)) return;
    pcm = (uint8_t*)p;
    size_t off = 0, out = 0;
    if (haveOdd) pcm[off++] = oddByte;  // a delta that split a sample
    const int rc = mbedtls_base64_decode(pcm + off, pcmCap - off, &out, (const unsigned char*)b64, len);
    if (rc != 0) {
        Serial.printf("[grok] audio delta not decoded (%d), %u chars lost\n", rc, (unsigned)len);
        return;
    }
    out += off;
    haveOdd = out & 1;
    if (haveOdd) oddByte = pcm[out - 1];
    if (divertOn) {
        const size_t n = std::min(out / 2, divertMax - divertN);
        memcpy(divertBuf + divertN, pcm, n * 2);
        divertN += n;
        return;
    }
    audio::play((const int16_t*)pcm, out / 2);  // PCM16 little-endian, as the ESP32 is
}

// ArduinoJson's working memory in PSRAM: internal RAM can't hold xAI's larger messages.
struct SpiRamAllocator : ArduinoJson::Allocator {
    void* allocate(size_t n) override { return ps_malloc(n); }
    void deallocate(void* p) override { free(p); }
    void* reallocate(void* p, size_t n) override { return ps_realloc(p, n); }
};
SpiRamAllocator spiram;

// Audio deltas are large (~80 KB of base64, about 2 s of speech each): they skip the JSON parser and the
// base64 is decoded straight out of the message. Returns false if the message isn't a complete audio delta.
bool handleAudioDelta(char* json, size_t len) {
    static const char TYPE[] = "\"type\":\"response.output_audio.delta\"";
    const char* head = (const char*)memmem(json, len < 200 ? len : 200, TYPE, sizeof TYPE - 1);
    if (!head) return false;
    char* end = json + len;
    while (end > json && (end[-1] == ' ' || end[-1] == '\n' || end[-1] == '\r')) end--;
    if (end == json || end[-1] != '}') return false;  // not all here yet
    static const char KEY[] = "\"delta\"";
    char* k = (char*)memmem(json, len, KEY, sizeof KEY - 1);
    if (!k) return false;
    char* v = k + sizeof KEY - 1;
    while (v < end && (*v == ' ' || *v == ':')) v++;
    if (v >= end || *v != '"') return false;
    char* b = ++v;
    char* q = b;
    for (char* r = b; r < end && *r != '"'; r++) {  // drop JSON escapes ("\/"), which base64 never needs
        if (*r != '\\') *q++ = *r;
    }
    if (st.load() == State::Thinking || st.load() == State::Listening) setState(State::Speaking);
    const size_t n = q - b;
    audioBytes += n * 3 / 4;
    if (order.length() < 60) order += 'a';
    playBase64(b, n);
    return true;
}

bool send(const char* s, size_t n);

// "Stop." / "Thank you!" said on its own ends the conversation at once, without waiting for Grok to decide to.
bool isGoodbye(const char* said) {
    String s;
    for (const char* p = said; *p; p++) {
        const char c = tolower((unsigned char)*p);
        if (isalpha((unsigned char)c) || c == ' ') s += c;
    }
    s.trim();
    while (s.indexOf("  ") >= 0) s.replace("  ", " ");
    static const char* const BYE[] = {"stop", "stop it", "stop talking", "thank you", "thanks", "thank you very much",
                                      "thanks a lot", "ok thanks", "okay thanks", "ok thank you", "okay thank you",
                                      "thats all", "that is all", "thats it", "never mind", "nevermind", "goodbye",
                                      "bye", "no thanks", "no thank you", "cancel", "be quiet", "quiet", "shut up",
                                      "thank you grok", "thanks grok", "stop grok", "all done", "im done",
                                      "were done", "nothing", "nothing else", "no thats all", "no thats it"};
    for (const char* b : BYE)
        if (s == b) return true;
    return false;
}

DeserializationError handleMessage(char* json, size_t len) {
    if (handleAudioDelta(json, len)) return DeserializationError::Ok;
    JsonDocument doc(&spiram);
    // session.updated echoes the tools' JSON schemas back, deeper than ArduinoJson's default limit of 10
    const DeserializationError err = deserializeJson(doc, (const char*)json, len, DeserializationOption::NestingLimit(40));
    if (err) return err;
    const char* type = doc["type"] | "";
    if (strstr(type, ".delta") == nullptr) Serial.printf("[grok] %6u %s\n", (unsigned)millis(), type);
    if (!strcmp(type, "response.output_audio.delta")) {
        if (st.load() == State::Thinking || st.load() == State::Listening) setState(State::Speaking);
        const char* d = doc["delta"] | "";
        const size_t n = strlen(d);
        audioBytes += n * 3 / 4;
        playBase64(d, n);
    } else if (!strcmp(type, "response.output_audio_transcript.done")) {
        Serial.printf("[grok] said: %s\n", (const char*)(doc["transcript"] | ""));
    } else if (!strcmp(type, "response.output_audio_transcript.delta")) {
        const char* d = doc["delta"] | "";
        xSemaphoreTake(lock, portMAX_DELAY);
        if (captionText.length() + strlen(d) < MAX_CAPTION) {
            const uint32_t pos = audio::queuedPos();
            if ((nMarks == 0 || marks[nMarks - 1].pos != pos) && nMarks < MAX_MARKS)
                marks[nMarks++] = {(uint16_t)captionText.length(), pos};
            captionText += d;
        }
        if (order.length() < 60) order += 't';
        xSemaphoreGive(lock);
        capVersion++;
    } else if (!strcmp(type, "input_audio_buffer.speech_started")) {
        speakingUser = true;
        heardAny = true;
        if (st.load() == State::Speaking) {
            Serial.println("[grok] barge-in: the server heard speech while Grok was talking");
            audio::stop();
        }
        setState(State::Listening);
    } else if (!strcmp(type, "input_audio_buffer.speech_stopped")) {
        speakingUser = false;
        responseDone = false;  // the previous answer's: wait for this turn's
        setState(State::Thinking);
    } else if (!strcmp(type, "response.created")) {
        responseDone = false;
        responding = true;
        audioBytes = 0;
        haveOdd = false;
        xSemaphoreTake(lock, portMAX_DELAY);
        captionText = "";
        nMarks = 0;
        order = "";
        xSemaphoreGive(lock);
        capVersion++;
        if (st.load() == State::Listening && !speakingUser) setState(State::Thinking);
        if (divertArmed.exchange(false)) {
            divertN = 0;
            divertOn = true;
        }
    } else if (!strcmp(type, "response.function_call_arguments.done")) {
        const String name = doc["name"] | "";
        const String callId = doc["call_id"] | "";
        const String args = doc["arguments"] | "{}";
        if (name == "web_search" || name == "x_search") return DeserializationError::Ok;  // run by xAI itself
        bool end = false;
        const String out = cur.tool ? cur.tool(name, args, end) : String("{\"result\":\"Not available\"}");
        if (end && divertArmed) {  // say something into the capture buffer, then hang up quietly
            endAfter = continueThenEnd = quietEnd = true;
        }
        if (end && !continueThenEnd) {
            endAfter = true;
            if (cur.onGoodbye) cur.onGoodbye();
        } else {
            JsonDocument r;
            r["type"] = "conversation.item.create";
            r["item"]["type"] = "function_call_output";
            r["item"]["call_id"] = callId;
            r["item"]["output"] = out;
            String s;
            serializeJson(r, s);
            send(s.c_str(), s.length());
            toolOutputs = true;
        }
    } else if (!strcmp(type, "response.done")) {
        if (toolOutputs && (!endAfter || continueThenEnd)) {  // the answer continues with the function results
            toolOutputs = false;
            continueThenEnd = false;
            static const char CREATE[] = "{\"type\":\"response.create\"}";
            send(CREATE, sizeof CREATE - 1);
            Serial.println("[grok] function results sent, answer continues");
            return DeserializationError::Ok;  // still responding
        }
        responseDone = true;
        responding = false;
        if (divertOn.exchange(false) && divertDone) divertDone(divertN);
        const char* status = doc["response"]["status"] | "";
        Serial.printf("[grok] response %s, %u ms of audio, arrival order %s\n", status,
                      (unsigned)(audioBytes / 2 * 1000 / audio::RATE), order.c_str());
        if (!strcmp(status, "failed")) {
            const char* why = doc["response"]["status_details"]["error"]["message"] | "Grok couldn't answer";
            setError(why);
        }
    } else if (!strcmp(type, "session.updated")) {
        sessionReady = true;
    } else if (!strcmp(type, "conversation.item.input_audio_transcription.completed")) {
        const char* said = doc["transcript"] | "";
        Serial.printf("[grok] you: %s\n", said);
        if (isGoodbye(said)) {
            Serial.println("[grok] the user ended the conversation");
            if (cur.onGoodbye) cur.onGoodbye();
            static const char CANCEL[] = "{\"type\":\"response.cancel\"}";
            send(CANCEL, sizeof CANCEL - 1);
            endReq = true;
        }
    } else if (!strcmp(type, "error")) {
        const char* m = doc["error"]["message"] | (doc["message"] | "Grok reported an error");
        Serial.printf("[grok] server error: %s\n", m);
        if (!sessionReady) {  // the set-up was refused: nothing will work
            setError(m);
            wsClosed = true;
        }
    }
    return DeserializationError::Ok;
}

void onMessage(char* msg, size_t len) {
    const DeserializationError err = handleMessage(msg, len);
    if (err) Serial.printf("[grok] message not parsed (%s, %u bytes): %.60s\n", err.c_str(), (unsigned)len, msg);
}

bool send(const char* s, size_t n) {
    return ws.sendText(s, n);
}

void sendSessionUpdate() {
    JsonDocument d;
    d["type"] = "session.update";
    JsonObject s = d["session"].to<JsonObject>();
    s["instructions"] = cur.instructions;
    s["voice"] = cur.voice;
    s["turn_detection"]["type"] = "server_vad";
    JsonObject a = s["audio"].to<JsonObject>();
    a["input"]["format"]["type"] = "audio/pcm";
    a["input"]["format"]["rate"] = audio::RATE;
    a["output"]["format"]["type"] = "audio/pcm";
    a["output"]["format"]["rate"] = audio::RATE;
    JsonArray t = s["tools"].to<JsonArray>();
    if (cur.webSearch) {
        t.add<JsonObject>()["type"] = "web_search";
        t.add<JsonObject>()["type"] = "x_search";
    }
    JsonDocument fns;
    if (cur.functions.length() && !deserializeJson(fns, cur.functions))
        for (JsonVariant f : fns.as<JsonArray>()) t.add(f);
    else if (cur.functions.length()) Serial.println("[grok] the function definitions aren't valid JSON");
    String out;
    serializeJson(d, out);
    send(out.c_str(), out.length());
}

// Sends what the microphone has captured, 100 ms per message.
// What the microphone sent during a conversation, logged at the end: tells "Grok didn't hear" from "too quiet".
struct {
    uint32_t sent, chunks, sumRms, peakRms, loudChunks;
} micStats;

void pumpMic() {
    static int16_t samples[SEND_SAMPLES];
    static char* out = nullptr;
    static const char PRE[] = "{\"type\":\"input_audio_buffer.append\",\"audio\":\"";
    constexpr size_t B64 = (SEND_SAMPLES * 2 + 2) / 3 * 4;
    if (!out) out = (char*)ps_malloc(sizeof PRE + B64 + 8);
    if (!out) return;
    while (wake::available() >= SEND_SAMPLES) {
        wake::takeCaptured(samples, SEND_SAMPLES);
        // No echo cancelling: while Grok answers, the server would take room noise or Grok's own voice for the
        // user talking and cancel the answer. The microphone is not sent until the answer has finished playing.
        if (responding || st.load() == State::Speaking) continue;
        {
            float sum = 0;
            for (int16_t v : samples) sum += (float)v * v;
            const uint32_t rms = (uint32_t)sqrtf(sum / SEND_SAMPLES);
            micStats.sent += SEND_SAMPLES;
            micStats.sumRms += rms;
            micStats.chunks++;
            if (rms > micStats.peakRms) micStats.peakRms = rms;
            if (rms > 300) micStats.loudChunks++;
            // The microphone is quiet (speech from across a desk peaks around 500 of 32767, ~2% of full scale)
            // and the server's voice detection missed it. Up to 8x, less when a chunk would clip.
            int32_t peak = 1;
            for (int16_t v : samples) peak = std::max<int32_t>(peak, std::abs((int32_t)v));
            const int32_t gain = std::max<int32_t>(1, std::min<int32_t>(MIC_GAIN, 24000 / peak));
            for (int16_t& v : samples) v = (int16_t)(v * gain);
        }
        memcpy(out, PRE, sizeof PRE - 1);
        size_t n = 0;
        mbedtls_base64_encode((unsigned char*)out + sizeof PRE - 1, B64 + 1, &n, (const unsigned char*)samples,
                              SEND_SAMPLES * 2);
        size_t len = sizeof PRE - 1 + n;
        out[len++] = '"';
        out[len++] = '}';
        if (!send(out, len)) break;
    }
}

// Adds a text message as the user's turn and asks Grok to answer it (announcements, the alarm).
void sendPrompt(const String& text) {
    JsonDocument m;
    m["type"] = "conversation.item.create";
    m["item"]["type"] = "message";
    m["item"]["role"] = "user";
    JsonObject c = m["item"]["content"].to<JsonArray>().add<JsonObject>();
    c["type"] = "input_text";
    c["text"] = text;
    String out;
    serializeJson(m, out);
    send(out.c_str(), out.length());
    static const char CREATE[] = "{\"type\":\"response.create\"}";
    send(CREATE, sizeof CREATE - 1);
    responding = true;
    responseDone = false;
    setState(State::Thinking);
}

void hangUp() {
    wake::stopCapture();
    ws.close();
    wsConnected = wsClosed = sessionReady = speakingUser = false;
}

void finish(bool error) {
    hangUp();
    divertArmed = false;
    if (divertOn.exchange(false) && divertDone) divertDone(divertN);
    if (error) {
        audio::stop();
        if (cur.chimes) audio::chime(audio::Chime::Error);
        errorMs = millis();
        setState(State::Error);
    } else {
        if (cur.chimes && !quietEnd) audio::chime(audio::Chime::Done);
        setState(State::Idle);
    }
    Serial.printf("[grok] conversation over (%s)\n", error ? "error" : "ok");
    Serial.printf("[grok] mic sent %.1f s, level typical %u, loudest %u, %u%% of it above 300\n",
                  micStats.sent / (float)audio::RATE, micStats.chunks ? micStats.sumRms / micStats.chunks : 0,
                  micStats.peakRms, micStats.chunks ? micStats.loudChunks * 100 / micStats.chunks : 0);
}

// Opens the connection (blocking, up to CONNECT_TIMEOUT_MS; the screen shows Connecting meanwhile).
void connect() {
    cur = pending;
    wsConnected = wsClosed = sessionReady = speakingUser = responseDone = heardAny = responding = false;
    toolOutputs = endAfter = continueThenEnd = quietEnd = false;
    divertArmed = divertOn = false;
    sayReq = false;
    micStats = {};
    haveOdd = false;
    xSemaphoreTake(lock, portMAX_DELAY);
    captionText = errText = "";
    nMarks = 0;
    xSemaphoreGive(lock);
    capVersion++;
    talkStartMs = millis();
    setState(State::Connecting);

    int status = 0;
    String err;
    const String headers = "Authorization: Bearer " + cur.apiKey + "\r\n";
    if (!ws.connect(HOST, PATH, headers, ROOT_CAS, CONNECT_TIMEOUT_MS, status, err)) {
        Serial.printf("[grok] connection failed: %s (internal RAM free %u, largest block %u)\n", err.c_str(),
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        if (status == 401 || status == 403) setError("xAI didn't accept the API key");
        else if (status == 429) setError("xAI says: too many requests. Try again shortly");
        else if (status) setError("Grok answered with an error (HTTP " + String(status) + ")");
        else setError("Couldn't reach Grok");
        finish(true);
        return;
    }
    Serial.printf("[grok] connected in %u ms (internal RAM free %u, largest block %u)\n", (unsigned)(millis() - talkStartMs),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    wsConnected = true;
}

void run(void*) {
    bool setupSent = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10));
        if (ws.open() && !ws.poll(onMessage)) wsClosed = true;
        const State s = st.load();

        if (startReq.exchange(false) && (s == State::Idle || s == State::Error)) {
            wake::startCapture();
            if (pending.chimes && pending.prompt.isEmpty()) audio::chime(audio::Chime::Listen);
            setupSent = false;
            connect();
            continue;
        }
        if (s == State::Error) {
            if (millis() - errorMs > ERROR_SHOW_MS) setState(State::Idle);
            continue;
        }
        if (s == State::Idle) continue;

        if (endReq.exchange(false)) {
            audio::stop();
            finish(false);
            continue;
        }
        if (interruptReq.exchange(false) && s == State::Speaking) {
            Serial.println("[grok] interrupted by a tap");
            responding = false;
            audio::stop();
            static const char CANCEL[] = "{\"type\":\"response.cancel\"}";
            send(CANCEL, sizeof CANCEL - 1);
            setState(State::Listening);
        }
        if (wsClosed) {
            if (errorText().isEmpty()) setError("Connection to Grok lost");
            finish(true);
            continue;
        }

        if (s == State::Connecting) {
            if (wsConnected && !setupSent) {
                sendSessionUpdate();
                setupSent = true;
            }
            if (setupSent && (sessionReady || millis() - phaseMs > SETUP_TIMEOUT_MS)) {
                Serial.printf("[grok] session %s after %u ms\n", sessionReady ? "ready" : "assumed ready",
                              (unsigned)(millis() - talkStartMs));
                sessionReady = true;
                setState(State::Listening);
                if (cur.prompt.length()) sendPrompt(cur.prompt);  // an announcement: Grok speaks first
            } else if (millis() - phaseMs > CONNECT_TIMEOUT_MS) {
                setError("Grok didn't answer the connection");
                finish(true);
            }
            continue;
        }

        pumpMic();

        const uint32_t inPhase = millis() - phaseMs;
        if (millis() - talkStartMs > MAX_CONVERSATION_MS) {
            finish(false);
        } else if ((s == State::Speaking || s == State::Thinking) && responseDone && !responding &&
                   !audio::speaking()) {
            if (endAfter) finish(false);  // Grok called end_conversation
            else setState(State::Listening);  // discussion mode: listen for a follow-up
        } else if (s == State::Listening && !speakingUser && !responding && sayReq.exchange(false)) {
            xSemaphoreTake(lock, portMAX_DELAY);
            const String t = sayText;
            xSemaphoreGive(lock);
            sendPrompt(t);
        } else if (s == State::Listening && !speakingUser) {
            const uint32_t limit = heardAny ? cur.followUpSec * 1000UL : FIRST_TURN_TIMEOUT_MS;
            if (inPhase > limit && !(cur.keepOpen && cur.keepOpen())) finish(false);
        } else if (s == State::Thinking && inPhase > THINK_TIMEOUT_MS) {
            setError("Grok didn't answer");
            finish(true);
        }
    }
}

}  // namespace

void begin() {
    lock = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(run, "grok", 16384, nullptr, 4, nullptr, 1);  // room for the TLS handshake
}

bool start(const Session& s) {
    if (active() || startReq) return false;
    pending = s;
    startReq = true;
    return true;
}

void interrupt() { interruptReq = true; }

void say(const String& prompt) {
    xSemaphoreTake(lock, portMAX_DELAY);
    sayText = prompt;
    xSemaphoreGive(lock);
    sayReq = true;
}
void end() { endReq = true; }

void captureNextReply(int16_t* buf, size_t maxSamples, void (*done)(size_t samples)) {
    divertBuf = buf;
    divertMax = maxSamples;
    divertDone = done;
    divertArmed = buf && maxSamples;
}
State state() { return st.load(); }

bool active() {
    const State s = st.load();
    return s != State::Idle && s != State::Error;
}

bool userSpeaking() { return speakingUser; }

String errorText() {
    xSemaphoreTake(lock, portMAX_DELAY);
    String e = errText;
    xSemaphoreGive(lock);
    return e;
}

String caption() {
    xSemaphoreTake(lock, portMAX_DELAY);
    const uint32_t played = audio::playedPos();
    const size_t len = captionText.length();
    size_t reveal = 0;
    for (size_t i = 0; i < nMarks; i++) {
        if ((int32_t)(played - marks[i].pos) < 0) break;
        // Group i is spoken between its own position and the next group's (or the end of the queue).
        const size_t endChar = i + 1 < nMarks ? marks[i + 1].chars : len;
        const uint32_t endPos = i + 1 < nMarks ? marks[i + 1].pos : audio::queuedPos();
        const uint32_t span = endPos - marks[i].pos;
        const float frac = span ? fminf(1.f, (float)(played - marks[i].pos) / span) : 1.f;
        reveal = marks[i].chars + (size_t)((endChar - marks[i].chars) * frac);
    }
    const char* s = captionText.c_str();
    while (reveal < len && s[reveal] != ' ') reveal++;  // whole words
    String c = captionText.substring(0, reveal);
    xSemaphoreGive(lock);
    return c;
}

uint32_t captionVersion() { return capVersion; }

}  // namespace grok
