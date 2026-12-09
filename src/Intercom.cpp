// Protocol (version 1). Every packet, UDP or TCP:
//   "GB" 0x01 <type> | nonce: sender id (4) boot id (4) counter (4) | AES-128-GCM ciphertext | tag (16)
// The 4 header bytes are the GCM additional data. Key: the first 16 bytes of SHA-256("grokbot-intercom-v1|" +
// house code). Numbers are little-endian. Plaintexts:
//   HELLO    flags (bit 0 reply please, bit 1 drop-in allowed), unix time (4), name
//   CALL     call id (4), unix time (4)          ACCEPT, HANGUP, PING   call id (4)
//   BUSY     call id (4), reason (1: in use, 2: microphone off, 3: drop-in not allowed)
//   AUDIO    call id (4), sequence (4), 16 kHz 16-bit mono PCM (20 ms)
//   ANNOUNCE (TCP, after a 4-byte length) name length (1), name, unix time (4), intro samples (4),
//            recording samples (4), intro PCM, recording PCM; answered with one byte 'K'
#include "Intercom.h"

#include <WiFi.h>
#include <WiFiUdp.h>
#include <esp_heap_caps.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <time.h>

#include <algorithm>
#include <atomic>
#include <vector>

#include "Audio.h"
#include "Wake.h"

namespace intercom {
namespace {

enum Type : uint8_t { HELLO = 1, CALL, ACCEPT, BUSY, AUDIO, HANGUP, PING, ANNOUNCE };
enum Reason : uint8_t { IN_USE = 1, MUTED, NO_DROP_IN };

constexpr size_t HDR = 4, NONCE = 12, TAG = 16, OVERHEAD = HDR + NONCE + TAG;
constexpr size_t FRAME = 320;  // 20 ms of audio per packet
constexpr uint32_t HELLO_EVERY_MS = 30000, PEER_TTL_MS = 95000;
constexpr uint32_t CALL_RETRY_MS = 400, CALL_ANSWER_MS = 4000, PING_EVERY_MS = 1000, LINK_LOST_MS = 6000;
constexpr uint32_t MAX_CALL_MS = 60 * 60 * 1000UL;
constexpr uint32_t HANGOVER_MS = 700;  // keep sending this long after speech, so word endings aren't cut
constexpr int PREROLL = 10;            // frames kept from before speech starts (200 ms)
constexpr float VAD_MIN_RMS = 200;     // raw microphone level that can count as speech (speech ~300-600)
constexpr int32_t SEND_GAIN = 6;       // the microphone is quiet; limited per frame so it doesn't clip
constexpr uint32_t REC_WAIT_MS = 8000, REC_END_SILENCE_MS = 1500, REC_MAX_MS = 20000;
constexpr size_t REC_MAX = audio::RATE * REC_MAX_MS / 1000 + audio::RATE;
constexpr size_t INTRO_MAX = audio::RATE * 6;
constexpr size_t BLOB_MAX = 64 + (REC_MAX + INTRO_MAX) * 2 + OVERHEAD;
constexpr size_t MAX_INCOMING = 3;

struct Peer {
    uint32_t id = 0;
    String name;
    IPAddress ip;
    uint16_t port = 0;
    uint32_t seenMs = 0;
    bool dropIn = true;
    uint32_t boot = 0, counter = 0;  // the last packet's, against replays
};

struct Incoming {
    String from;
    int16_t* pcm = nullptr;  // intro then recording
    size_t intro = 0, total = 0;
};

SemaphoreHandle_t lock = nullptr;
// Settings, under lock.
String myName, houseCode;
bool allowDrop = true;
std::atomic<bool> rekey{false};
// Task only.
mbedtls_gcm_context gcm;
bool keyed = false;
uint32_t myId = 0, myBoot = 0, counter = 0;
WiFiUDP udp;
WiFiServer server(PORT);
bool netUp = false;
uint32_t lastHelloMs = 0;
uint8_t rxBuf[1600], txBuf[1600], plain[1600];

std::vector<Peer> peers;  // under lock
std::atomic<bool> idleNow{false}, micNow{false};
String notice;  // under lock

// Drop-in.
std::atomic<Call> callSt{Call::None};
String callPeer, wantPeer;  // under lock
std::atomic<bool> dropReq{false}, hangReq{false};
uint32_t callId = 0, callPeerId = 0;
IPAddress callIp;
uint16_t callPort = 0;
uint32_t callStartMs = 0, lastRxMs = 0, lastPingMs = 0, lastCallTxMs = 0, txSeq = 0, rxSeq = 0;
bool talking = false;
uint32_t lastVoiceMs = 0;
int16_t (*preroll)[FRAME] = nullptr;  // PREROLL frames, in PSRAM
int prerollN = 0, prerollHead = 0;
float noiseFloor = 150;
struct {
    uint32_t frames, sent, sumRms, peakRms;
    uint32_t lastLogMs;
} micStats;

// Announcements.
std::atomic<Rec> recSt{Rec::None};
std::atomic<bool> recStopReq{false};
int16_t* recBuf = nullptr;
size_t recN = 0;
uint32_t recStartMs = 0;
int16_t* introBuf = nullptr;
std::atomic<size_t> introN{0};
std::atomic<bool> introOk{false};
std::vector<Incoming> incoming;  // under lock
bool playing = false;            // loop task
uint32_t playEndPos = 0;
String playingFrom;  // under lock

struct Lock {
    Lock() { xSemaphoreTake(lock, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(lock); }
};

void setNotice(const String& s) {
    Lock l;
    notice = s;
    Serial.printf("[intercom] %s\n", s.c_str());
}

uint32_t now32() { return (uint32_t)time(nullptr); }

// Clocks agree to within 2 minutes (or one of them isn't set yet): an old packet replayed later is refused.
bool fresh(uint32_t t) {
    const uint32_t n = now32();
    if (n < 1700000000 || t < 1700000000) return true;
    return (int32_t)(n - t) < 120 && (int32_t)(t - n) < 120;
}

void setKey(const String& code) {
    uint8_t h[32];
    const String s = "grokbot-intercom-v1|" + code;
    mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const uint8_t*)s.c_str(), s.length(), h);
    if (keyed) mbedtls_gcm_free(&gcm);
    mbedtls_gcm_init(&gcm);
    keyed = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, h, 128) == 0;
}

size_t seal(uint8_t type, const uint8_t* pt, size_t n, uint8_t* out) {
    out[0] = 'G';
    out[1] = 'B';
    out[2] = 1;
    out[3] = type;
    uint8_t* nonce = out + HDR;
    counter++;
    memcpy(nonce, &myId, 4);
    memcpy(nonce + 4, &myBoot, 4);
    memcpy(nonce + 8, &counter, 4);
    if (mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, n, nonce, NONCE, out, HDR, pt, out + HDR + NONCE, TAG,
                                  out + HDR + NONCE + n))
        return 0;
    return n + OVERHEAD;
}

// The plaintext's length, or -1 if the packet isn't ours or doesn't verify.
int unseal(const uint8_t* in, size_t n, uint8_t& type, uint8_t* pt, uint32_t& sender, uint32_t& boot, uint32_t& ctr) {
    if (n < OVERHEAD || in[0] != 'G' || in[1] != 'B' || in[2] != 1) return -1;
    type = in[3];
    const uint8_t* nonce = in + HDR;
    memcpy(&sender, nonce, 4);
    memcpy(&boot, nonce + 4, 4);
    memcpy(&ctr, nonce + 8, 4);
    if (sender == myId) return -1;  // our own broadcast
    const size_t m = n - OVERHEAD;
    if (mbedtls_gcm_auth_decrypt(&gcm, m, nonce, NONCE, in, HDR, in + n - TAG, TAG, in + HDR + NONCE, pt)) return -1;
    return (int)m;
}

void sendTo(const IPAddress& ip, uint16_t port, uint8_t type, const uint8_t* pt, size_t n) {
    const size_t m = seal(type, pt, n, txBuf);
    if (!m) return;
    udp.beginPacket(ip, port);
    udp.write(txBuf, m);
    udp.endPacket();
}

void sendId(const IPAddress& ip, uint16_t port, uint8_t type, uint32_t id) {
    sendTo(ip, port, type, (const uint8_t*)&id, 4);
}

void sendHello(const IPAddress& ip, uint16_t port, bool wantReply) {
    String nm;
    bool drop;
    {
        Lock l;
        nm = myName;
        drop = allowDrop;
    }
    uint8_t b[64];
    b[0] = (wantReply ? 1 : 0) | (drop ? 2 : 0);
    const uint32_t t = now32();
    memcpy(b + 1, &t, 4);
    const size_t len = std::min<size_t>(nm.length(), 40);
    memcpy(b + 5, nm.c_str(), len);
    sendTo(ip, port, HELLO, b, 5 + len);
}

String lower(String s) {
    s.toLowerCase();
    s.trim();
    if (s.startsWith("the ")) s = s.substring(4);
    return s;
}

// ---- Drop-in ---------------------------------------------------------------------------------------------------

void vadReset() {
    talking = false;
    lastVoiceMs = 0;
    prerollN = prerollHead = 0;
    noiseFloor = 150;
    micStats = {};
    micStats.lastLogMs = millis();
}

// Speech or not, from the raw level against a slowly tracked noise floor.
bool voice(const int16_t* f, uint32_t& rmsOut) {
    float s = 0;
    for (size_t i = 0; i < FRAME; i++) s += (float)f[i] * f[i];
    const float rms = sqrtf(s / FRAME);
    noiseFloor = rms < noiseFloor ? noiseFloor * 0.9f + rms * 0.1f : noiseFloor * 0.998f + rms * 0.002f;
    rmsOut = (uint32_t)rms;
    return rms > std::max(VAD_MIN_RMS, noiseFloor * 3.f);
}

void sendFrame(int16_t* f) {
    int32_t peak = 1;
    for (size_t i = 0; i < FRAME; i++) peak = std::max<int32_t>(peak, std::abs((int32_t)f[i]));
    const int32_t gain = std::max<int32_t>(1, std::min<int32_t>(SEND_GAIN, 30000 / peak));
    uint8_t* p = plain;
    memcpy(p, &callId, 4);
    txSeq++;
    memcpy(p + 4, &txSeq, 4);
    int16_t* out = (int16_t*)(p + 8);
    for (size_t i = 0; i < FRAME; i++) out[i] = (int16_t)(f[i] * gain);
    sendTo(callIp, callPort, AUDIO, p, 8 + FRAME * 2);
    micStats.sent++;
}

void goLive(bool caller) {
    callSt = Call::Live;
    callStartMs = lastRxMs = millis();
    lastPingMs = 0;
    txSeq = rxSeq = 0;
    vadReset();
    audio::chime(caller ? audio::Chime::Listen : audio::Chime::Attention);
    wake::startCapture();  // the chime itself is left out: the capture skips what the speaker plays
    String who;
    {
        Lock l;
        who = callPeer;
    }
    Serial.printf("[intercom] drop-in with %s (%s) live\n", who.c_str(), callIp.toString().c_str());
}

void endCall(const String& why, bool tellPeer) {
    const Call was = callSt.load();
    if (was == Call::None) return;
    if (tellPeer)
        for (int i = 0; i < 3; i++) sendId(callIp, callPort, HANGUP, callId);
    if (was == Call::Live) {
        wake::stopCapture();
        audio::chime(audio::Chime::Done);
        Serial.printf("[intercom] call over after %u s\n", (unsigned)((millis() - callStartMs) / 1000));
    }
    callSt = Call::None;
    if (why.length()) setNotice(why);
}

void startCalling() {
    String want;
    {
        Lock l;
        want = wantPeer;
    }
    Peer target;
    bool found = false;
    {
        Lock l;
        for (const Peer& p : peers)
            if (lower(p.name) == lower(want) && millis() - p.seenMs < PEER_TTL_MS) {
                target = p;
                found = true;
            }
    }
    if (!found) return setNotice(want + " isn't online");
    callId = esp_random();
    callPeerId = target.id;
    callIp = target.ip;
    callPort = target.port;
    {
        Lock l;
        callPeer = target.name;
    }
    callSt = Call::Calling;
    callStartMs = millis();
    lastCallTxMs = 0;
    Serial.printf("[intercom] calling %s at %s\n", target.name.c_str(), target.ip.toString().c_str());
}

void callTick() {
    const uint32_t ms = millis();
    if (hangReq.exchange(false)) endCall("", true);
    if (dropReq.load() && idleNow && callSt == Call::None && recSt == Rec::None && !playing) {
        dropReq = false;
        startCalling();
    }
    const Call c = callSt.load();
    if (c == Call::Calling) {
        if (ms - callStartMs > CALL_ANSWER_MS) {
            String who;
            {
                Lock l;
                who = callPeer;
            }
            callSt = Call::None;
            return setNotice(who + " didn't answer");
        }
        if (ms - lastCallTxMs > CALL_RETRY_MS) {
            lastCallTxMs = ms;
            uint8_t b[8];
            const uint32_t t = now32();
            memcpy(b, &callId, 4);
            memcpy(b + 4, &t, 4);
            sendTo(callIp, callPort, CALL, b, 8);
        }
        return;
    }
    if (c != Call::Live) return;
    if (ms - lastRxMs > LINK_LOST_MS) return endCall("The drop-in connection was lost", false);
    if (ms - callStartMs > MAX_CALL_MS) return endCall("Drop-in ended after an hour", true);
    if (ms - lastPingMs > PING_EVERY_MS) {
        lastPingMs = ms;
        sendId(callIp, callPort, PING, callId);
    }
    static int16_t f[FRAME];
    while (wake::available() >= FRAME) {
        wake::takeCaptured(f, FRAME);
        uint32_t rms;
        const bool v = voice(f, rms);
        micStats.frames++;
        micStats.sumRms += rms;
        micStats.peakRms = std::max(micStats.peakRms, rms);
        if (v) lastVoiceMs = ms;
        if (lastVoiceMs && ms - lastVoiceMs < HANGOVER_MS) {
            if (!talking) {  // speech starts: send the moment before it too
                talking = true;
                for (int i = 0; i < prerollN; i++) sendFrame(preroll[(prerollHead + PREROLL - prerollN + i) % PREROLL]);
                prerollN = 0;
            }
            sendFrame(f);
        } else {
            talking = false;
            memcpy(preroll[prerollHead], f, FRAME * 2);
            prerollHead = (prerollHead + 1) % PREROLL;
            prerollN = std::min(prerollN + 1, PREROLL);
        }
    }
    if (ms - micStats.lastLogMs > 10000 && micStats.frames) {
        Serial.printf("[intercom] mic: typical %u, loudest %u, noise %.0f; sent %u of %u frames\n",
                      (unsigned)(micStats.sumRms / micStats.frames), (unsigned)micStats.peakRms, noiseFloor,
                      (unsigned)micStats.sent, (unsigned)micStats.frames);
        const uint32_t keep = micStats.lastLogMs;
        micStats = {};
        micStats.lastLogMs = keep + 10000;
    }
}

// ---- Packets ---------------------------------------------------------------------------------------------------

void handle(const IPAddress& ip, uint16_t port, uint8_t type, const uint8_t* p, int n, uint32_t sender, uint32_t boot,
            uint32_t ctr) {
    bool known = false, replay = false;
    String senderName;
    {
        Lock l;
        for (Peer& pe : peers) {
            if (pe.id != sender) continue;
            known = true;
            if (pe.boot == boot && (int32_t)(ctr - pe.counter) <= 0) replay = true;
            if (!replay) {
                pe.boot = boot;
                pe.counter = ctr;
                pe.ip = ip;
                pe.port = port;
                pe.seenMs = millis();
            }
            senderName = pe.name;
        }
        if (!known) {
            Peer pe;
            pe.id = sender;
            pe.ip = ip;
            pe.port = port;
            pe.seenMs = millis();
            pe.boot = boot;
            pe.counter = ctr;
            peers.push_back(pe);
        }
    }
    if (replay) return;
    if (!known && type != HELLO) sendHello(ip, port, true);  // learn its name
    uint32_t id = 0;
    if (n >= 4) memcpy(&id, p, 4);
    const bool fromCall = callSt != Call::None && sender == callPeerId && id == callId;
    if (fromCall) lastRxMs = millis();

    switch (type) {
        case HELLO: {
            if (n < 5) return;
            uint32_t t;
            memcpy(&t, p + 1, 4);
            if (!fresh(t)) return;
            const String nm = String((const char*)p + 5).substring(0, n - 5);
            {
                Lock l;
                for (Peer& pe : peers)
                    if (pe.id == sender) {
                        if (pe.name != nm) Serial.printf("[intercom] found %s at %s\n", nm.c_str(), ip.toString().c_str());
                        pe.name = nm;
                        pe.dropIn = p[0] & 2;
                    }
            }
            if (p[0] & 1) sendHello(ip, port, false);
            break;
        }
        case CALL: {
            if (n < 8) return;
            uint32_t t;
            memcpy(&t, p + 4, 4);
            if (!fresh(t)) return;
            if (callSt == Call::Live && sender == callPeerId && id == callId) {  // our ACCEPT was lost
                sendId(ip, port, ACCEPT, id);
                return;
            }
            const bool crossing = callSt == Call::Calling && sender == callPeerId;  // both dropped in at once
            uint8_t b[5];
            memcpy(b, &id, 4);
            bool drop;
            {
                Lock l;
                drop = allowDrop;
            }
            if (!crossing && (callSt != Call::None || !idleNow || recSt != Rec::None || playing)) b[4] = IN_USE;
            else if (!micNow) b[4] = MUTED;
            else if (!drop) b[4] = NO_DROP_IN;
            else b[4] = 0;
            if (b[4]) {
                sendTo(ip, port, BUSY, b, 5);
                Serial.printf("[intercom] %s tried to drop in: refused (%d)\n", senderName.c_str(), b[4]);
                return;
            }
            callId = id;
            callPeerId = sender;
            callIp = ip;
            callPort = port;
            {
                Lock l;
                callPeer = senderName.length() ? senderName : String("another Grok Bot");
            }
            sendId(ip, port, ACCEPT, id);
            goLive(crossing);
            break;
        }
        case ACCEPT:
            if (callSt == Call::Calling && fromCall) goLive(true);
            break;
        case BUSY:
            if (callSt == Call::Calling && fromCall && n >= 5) {
                String who;
                {
                    Lock l;
                    who = callPeer;
                }
                callSt = Call::None;
                setNotice(p[4] == MUTED       ? who + "'s microphone is off"
                          : p[4] == NO_DROP_IN ? who + " doesn't allow drop-in"
                                               : who + " is busy");
            }
            break;
        case AUDIO:
            if (callSt == Call::Live && fromCall && n > 8) {
                uint32_t seq;
                memcpy(&seq, p + 4, 4);
                if (rxSeq && (int32_t)(seq - rxSeq) <= 0) return;  // late or repeated
                rxSeq = seq;
                audio::play((const int16_t*)(p + 8), (n - 8) / 2);
            }
            break;
        case HANGUP:
            if (fromCall) {
                String who;
                {
                    Lock l;
                    who = callPeer;
                }
                endCall(who + " hung up", false);
            }
            break;
        case PING:
            break;
    }
}

void drainUdp() {
    for (int i = 0; i < 64; i++) {
        const int n = udp.parsePacket();
        if (n <= 0) return;
        const IPAddress ip = udp.remoteIP();
        const uint16_t port = udp.remotePort();
        const int got = udp.read(rxBuf, sizeof rxBuf);
        if (got != n) continue;  // too big for us: not ours
        uint8_t type;
        uint32_t sender, boot, ctr;
        const int m = unseal(rxBuf, got, type, plain, sender, boot, ctr);
        if (m < 0 || type == ANNOUNCE) continue;
        plain[m] = 0;  // HELLO's name ends here
        handle(ip, port, type, plain, m, sender, boot, ctr);
    }
}

// ---- Announcements ---------------------------------------------------------------------------------------------

void receiveAnnouncement() {
    WiFiClient c = server.available();
    if (!c) return;
    if (callSt == Call::Live) {  // reading it would stall the call's audio
        c.stop();
        return;
    }
    c.setTimeout(10);
    uint32_t len = 0;
    uint8_t* buf = nullptr;
    uint8_t* out = nullptr;
    const uint32_t t0 = millis();
    do {
        if (c.readBytes((uint8_t*)&len, 4) != 4 || len < OVERHEAD || len > BLOB_MAX) break;
        buf = (uint8_t*)ps_malloc(len);
        out = (uint8_t*)ps_malloc(len);
        if (!buf || !out) break;
        if (c.readBytes(buf, len) != len) break;
        uint8_t type;
        uint32_t sender, boot, ctr;
        const int m = unseal(buf, len, type, out, sender, boot, ctr);
        if (m < 14 || type != ANNOUNCE) break;
        const uint8_t nameLen = out[0];
        if (1 + nameLen + 12 > (size_t)m) break;
        String from;
        for (int i = 0; i < nameLen; i++) from += (char)out[1 + i];
        uint32_t t, intro, rec;
        memcpy(&t, out + 1 + nameLen, 4);
        memcpy(&intro, out + 5 + nameLen, 4);
        memcpy(&rec, out + 9 + nameLen, 4);
        const size_t pcmAt = 13 + nameLen;
        if (!fresh(t) || pcmAt + (size_t)(intro + rec) * 2 != (size_t)m) break;
        Incoming in;
        in.from = from.length() ? from : String("another Grok Bot");
        in.intro = intro;
        in.total = intro + rec;
        in.pcm = (int16_t*)ps_malloc(in.total * 2 + 2);  // aligned for playback
        if (!in.pcm) break;
        memcpy(in.pcm, out + pcmAt, in.total * 2);
        c.write('K');
        {
            Lock l;
            if (incoming.size() < MAX_INCOMING) {
                incoming.push_back(in);
                in.pcm = nullptr;
            }
        }
        free(in.pcm);
        Serial.printf("[intercom] announcement from %s: %.1f s (received in %u ms)\n", in.from.c_str(),
                      rec / (float)audio::RATE, (unsigned)(millis() - t0));
    } while (false);
    free(buf);
    free(out);
    c.stop();
}

void sendAnnouncement() {
    std::vector<Peer> to;
    String nm;
    {
        Lock l;
        nm = myName;
        for (const Peer& p : peers)
            if (p.name.length() && millis() - p.seenMs < PEER_TTL_MS) to.push_back(p);
    }
    if (to.empty()) return setNotice("No other Grok Bots are online");
    const size_t intro = introOk ? introN.load() : 0;
    const size_t nameLen = std::min<size_t>(nm.length(), 40);
    const size_t len = 13 + nameLen + (intro + recN) * 2;
    uint8_t* pt = (uint8_t*)ps_malloc(len);
    uint8_t* sealed = (uint8_t*)ps_malloc(len + OVERHEAD);
    int ok = 0;
    if (pt && sealed) {
        pt[0] = nameLen;
        memcpy(pt + 1, nm.c_str(), nameLen);
        const uint32_t t = now32(), i32 = intro, r32 = recN;
        memcpy(pt + 1 + nameLen, &t, 4);
        memcpy(pt + 5 + nameLen, &i32, 4);
        memcpy(pt + 9 + nameLen, &r32, 4);
        memcpy(pt + 13 + nameLen, introBuf, intro * 2);
        memcpy(pt + 13 + nameLen + intro * 2, recBuf, recN * 2);
        const uint32_t m = seal(ANNOUNCE, pt, len, sealed);
        for (const Peer& p : to) {
            WiFiClient c;
            const uint32_t t0 = millis();
            if (!m || !c.connect(p.ip, PORT, 2000)) {
                Serial.printf("[intercom] announcement: %s didn't answer\n", p.name.c_str());
                continue;
            }
            c.setTimeout(5);
            bool sent = c.write((const uint8_t*)&m, 4) == 4;
            for (size_t off = 0; sent && off < m; off += 4096) {
                const size_t k = std::min<size_t>(4096, m - off);
                sent = c.write(sealed + off, k) == k;
            }
            uint8_t ack = 0;
            if (sent && c.readBytes(&ack, 1) == 1 && ack == 'K') ok++;
            Serial.printf("[intercom] announcement to %s: %s in %u ms\n", p.name.c_str(), ack == 'K' ? "ok" : "failed",
                          (unsigned)(millis() - t0));
            c.stop();
        }
    }
    free(pt);
    free(sealed);
    if (ok == 0) setNotice("The announcement couldn't be sent");
    else setNotice("Announcement sent to " + String(ok) + (ok == 1 ? " device" : " devices"));
}

void finishRecording(uint32_t lastVoice) {
    wake::stopCapture();
    // Trim the silence that ended it (keep 300 ms), then bring it up to a good level.
    const size_t tail = (size_t)(millis() - lastVoice) * audio::RATE / 1000;
    const size_t keep = audio::RATE * 3 / 10;
    if (tail > keep && recN > tail - keep) recN -= tail - keep;
    int32_t peak = 1;
    for (size_t i = 0; i < recN; i++) peak = std::max<int32_t>(peak, std::abs((int32_t)recBuf[i]));
    const float gain = std::min(10.f, 24000.f / peak);
    for (size_t i = 0; i < recN; i++) recBuf[i] = (int16_t)(recBuf[i] * gain);
    audio::chime(audio::Chime::Done);
    Serial.printf("[intercom] announcement recorded: %.1f s, gain %.1f\n", recN / (float)audio::RATE, gain);
    recSt = Rec::Sending;
    sendAnnouncement();
    recSt = Rec::None;
}

void recTick() {
    const Rec r = recSt.load();
    if (r == Rec::Pending) {
        if (!idleNow || callSt != Call::None || playing) return;
        if (!micNow) {
            recSt = Rec::None;
            return setNotice("The microphone is off");
        }
        recN = 0;
        recStartMs = millis();
        recStopReq = false;
        vadReset();
        audio::chime(audio::Chime::Listen);
        wake::startCapture();
        recSt = Rec::Waiting;
        Serial.println("[intercom] recording an announcement");
        return;
    }
    if (r != Rec::Waiting && r != Rec::Recording) return;
    static int16_t f[FRAME];
    while (wake::available() >= FRAME) {
        wake::takeCaptured(f, FRAME);
        uint32_t rms;
        const bool v = voice(f, rms);
        if (recSt == Rec::Waiting) {
            memcpy(preroll[prerollHead], f, FRAME * 2);
            prerollHead = (prerollHead + 1) % PREROLL;
            prerollN = std::min(prerollN + 1, PREROLL);
            if (!v) continue;
            for (int i = 0; i < prerollN; i++) {
                memcpy(recBuf + recN, preroll[(prerollHead + PREROLL - prerollN + i) % PREROLL], sizeof f);
                recN += FRAME;
            }
            lastVoiceMs = millis();
            recSt = Rec::Recording;
            continue;
        }
        if (recN + FRAME <= REC_MAX) {
            memcpy(recBuf + recN, f, sizeof f);
            recN += FRAME;
        }
        if (v) lastVoiceMs = millis();
    }
    const uint32_t ms = millis();
    if (recSt == Rec::Waiting) {
        if (recStopReq.exchange(false) || ms - recStartMs > REC_WAIT_MS) {
            wake::stopCapture();
            audio::chime(audio::Chime::Done);
            recSt = Rec::None;
            setNotice("No announcement was recorded");
        }
        return;
    }
    const bool tapped = recStopReq.exchange(false);
    if (tapped || ms - lastVoiceMs > REC_END_SILENCE_MS || ms - recStartMs > REC_MAX_MS || recN + FRAME > REC_MAX)
        finishRecording(tapped ? ms : lastVoiceMs);
}

// ---- Task ------------------------------------------------------------------------------------------------------

void run(void*) {
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5));
        if (rekey.exchange(false)) {
            String code;
            {
                Lock l;
                code = houseCode;
            }
            if (code.length()) setKey(code);
            else keyed = false;
            lastHelloMs = 0;
        }
        if (!keyed || WiFi.status() != WL_CONNECTED) {
            if (callSt != Call::None) endCall("", false);
            if (netUp) {
                udp.stop();
                server.end();
                netUp = false;
            }
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        if (!netUp) {
            netUp = udp.begin(PORT);
            server.begin(PORT);
            server.setNoDelay(true);
            lastHelloMs = 0;
            Serial.printf("[intercom] listening on port %u\n", PORT);
        }
        if (!lastHelloMs || millis() - lastHelloMs > HELLO_EVERY_MS) {
            sendHello(WiFi.broadcastIP(), PORT, !lastHelloMs);
            lastHelloMs = millis();
        }
        drainUdp();
        if (callSt != Call::Live) receiveAnnouncement();
        callTick();
        recTick();
    }
}

}  // namespace

void begin() {
    lock = xSemaphoreCreateMutex();
    myId = (uint32_t)(ESP.getEfuseMac() >> 16);
    myBoot = esp_random();
    recBuf = (int16_t*)ps_malloc(REC_MAX * 2);
    introBuf = (int16_t*)ps_malloc(INTRO_MAX * 2);
    preroll = (int16_t(*)[FRAME])ps_malloc(PREROLL * FRAME * 2);
    xTaskCreatePinnedToCore(run, "intercom", 8192, nullptr, 3, nullptr, 0);
}

void configure(const String& name, const String& code, bool drop) {
    String n = name;
    n.trim();
    String c = code;
    c.trim();
    Lock l;
    if (n != myName) introOk = false;  // the intro says the name
    if (c != houseCode) {
        rekey = true;
        peers.clear();
    }
    myName = n;
    houseCode = c;
    allowDrop = drop;
    lastHelloMs = 0;  // tell the others at once
}

bool enabled() {
    Lock l;
    return houseCode.length() > 0;
}

String name() {
    Lock l;
    return myName;
}

String devices() {
    Lock l;
    String s;
    for (const Peer& p : peers)
        if (p.name.length() && millis() - p.seenMs < PEER_TTL_MS) s += (s.length() ? ", " : "") + p.name;
    return s;
}

String match(const String& wanted) {
    const String w = lower(wanted);
    if (w.isEmpty()) return "";
    Lock l;
    String partial;
    int partials = 0;
    for (const Peer& p : peers) {
        if (p.name.isEmpty() || millis() - p.seenMs >= PEER_TTL_MS) continue;
        const String n = lower(p.name);
        if (n == w) return p.name;
        if (n.indexOf(w) >= 0 || w.indexOf(n) >= 0) {
            partial = p.name;
            partials++;
        }
    }
    return partials == 1 ? partial : String();
}

void loop(bool idle, bool micOn) {
    idleNow = idle;
    micNow = micOn;
    if (playing && (int32_t)(audio::playedPos() - playEndPos) >= 0 && !audio::playing()) playing = false;
    if (playing || !idle || callSt != Call::None || recSt != Rec::None || audio::playing()) return;
    Incoming in;
    {
        Lock l;
        if (incoming.empty()) return;
        in = incoming.front();
        incoming.erase(incoming.begin());
        playingFrom = in.from;
    }
    Serial.printf("[intercom] playing the announcement from %s\n", in.from.c_str());
    audio::chime(audio::Chime::Attention);
    static const int16_t gap[audio::RATE / 5] = {0};
    if (in.intro) {
        audio::play(in.pcm, in.intro);
        audio::play(gap, sizeof gap / 2);
    }
    audio::play(in.pcm + in.intro, in.total - in.intro);
    playEndPos = audio::queuedPos();
    playing = true;
    free(in.pcm);
}

void dropIn(const String& device) {
    {
        Lock l;
        wantPeer = device;
    }
    dropReq = true;
}

void hangUp() {
    dropReq = false;
    hangReq = true;
}

Call call() { return callSt.load(); }

String peer() {
    Lock l;
    return callPeer;
}

bool hearingPeer() { return callSt == Call::Live && audio::speaking(); }

void announce() {
    if (recSt == Rec::None) recSt = Rec::Pending;
}

void stopRecording() { recStopReq = true; }
Rec recording() { return recSt.load(); }
bool introReady() { return introOk; }

int16_t* introBuffer(size_t& maxSamples) {
    maxSamples = introBuf ? INTRO_MAX : 0;
    return introBuf;
}

void introDone(size_t samples) {
    introN = samples;
    introOk = samples > audio::RATE / 4;
    Serial.printf("[intercom] intro captured: %.1f s\n", samples / (float)audio::RATE);
}

bool playingAnnouncement() { return playing; }

String announcementFrom() {
    Lock l;
    return playingFrom;
}

String takeNotice() {
    Lock l;
    String s = notice;
    notice = "";
    return s;
}

}  // namespace intercom
