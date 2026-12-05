// ES8311 set-up follows Espressif's es8311 component (esp-bsp / esp-idf examples, Apache-2.0): reset, MCLK from
// its pin at 256 x 16 kHz, slave I2S with 16-bit words, DAC and output stage powered. The I2S side uses the
// legacy driver of the Arduino ESP32 core 2.x.
#include "Audio.h"

#include <Arduino.h>
#include <Wire.h>
#include <driver/i2s.h>
#include <math.h>

#include <atomic>

namespace audio {
namespace {

constexpr uint8_t CODEC = 0x18;
constexpr int PIN_MCLK = 17, PIN_BCLK = 18, PIN_WS = 21, PIN_DOUT = 15, PIN_DIN = 16;
constexpr int PIN_AMP = 1;  // speaker amplifier, low = on
constexpr i2s_port_t PORT = I2S_NUM_0;

constexpr uint32_t RING = RATE * 60;           // one minute of queued speech, in PSRAM (1.9 MB)
constexpr uint32_t PREBUFFER = RATE * 3 / 10;  // start once 300 ms is queued (rides out WiFi hiccups)...
constexpr uint32_t PREBUFFER_MS = 400;         // ...or this long after the first sample (short clips)
constexpr uint32_t AMP_OFF_AFTER_MS = 500;     // silence before the amplifier goes off

bool ready = false;
uint8_t volume = 70;
volatile bool micOn = false;

int16_t* ring = nullptr;
std::atomic<uint32_t> head{0};  // free-running sample counters: producer writes head, player moves tail
std::atomic<uint32_t> tail{0};
std::atomic<bool> flushReq{false};
std::atomic<uint32_t> flushTo{0};  // stop() drops what was queued up to here, not what comes after
volatile bool ampOn = false;
volatile uint32_t soundMs = 0;
volatile uint8_t outLevel = 0;

// DAC volume (register 0x32, 0.5 dB steps, 0xBF = 0 dB): 100% is 0 dB, each percent 0.3 dB less (1% = -30 dB).
uint8_t volumeReg(uint8_t percent) { return percent == 0 ? 0 : 0xBF - (100 - percent) * 60 / 100; }

bool write(uint8_t reg, uint8_t v) {
    Wire.beginTransmission(CODEC);
    Wire.write(reg);
    Wire.write(v);
    return Wire.endTransmission() == 0;
}

uint8_t read(uint8_t reg) {
    Wire.beginTransmission(CODEC);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0 || Wire.requestFrom(CODEC, (uint8_t)1) != 1) return 0;
    return Wire.read();
}

bool codecInit() {
    if (!write(0x00, 0x1F)) return false;  // reset
    delay(20);
    write(0x00, 0x00);
    write(0x00, 0x80);  // power on, slave mode
    write(0x01, 0x3F);  // all clocks on, MCLK from the MCLK pin
    // Clock dividers for MCLK 4.096 MHz, 16 kHz: pre_div 1, x1, adc/dac div 1, single speed, LRCK 256, BCLK /4.
    write(0x02, (read(0x02) & 0x07) | (0 << 5) | (0 << 3));
    write(0x03, 0x10);
    write(0x04, 0x10);
    write(0x05, 0x00);
    write(0x06, (read(0x06) & 0xC0) | 0x03);  // SCLK not inverted, BCLK divider 4
    write(0x07, read(0x07) & 0xC0);
    write(0x08, 0xFF);
    write(0x09, 0x0C);  // serial in: I2S, 16-bit
    write(0x0A, 0x0C);  // serial out: I2S, 16-bit
    write(0x0D, 0x01);  // analog power up
    write(0x0E, 0x02);  // PGA and ADC modulator on
    write(0x12, 0x00);  // DAC on
    write(0x13, 0x10);  // output to the headphone/amp driver
    write(0x1C, 0x6A);  // ADC: equaliser bypass, DC offset removed
    write(0x37, 0x08);  // DAC equaliser bypass
    write(0x14, 0x1A);  // analog microphone in, PGA on
    write(0x16, 0x07);  // microphone gain 42 dB
    write(0x17, 0x00);  // ADC muted until the microphone is turned on
    return true;
}

void writeSilence(int ms) {
    static int16_t zeros[256 * 2] = {0};
    int frames = RATE * ms / 1000;
    while (frames > 0) {
        const int n = frames > 256 ? 256 : frames;
        size_t done;
        i2s_write(PORT, zeros, n * 4, &done, portMAX_DELAY);
        frames -= n;
    }
}

void ampOff() {
    writeSilence(120);  // flush the DMA buffers before the amplifier goes off
    digitalWrite(PIN_AMP, HIGH);
    i2s_zero_dma_buffer(PORT);
    ampOn = false;
    outLevel = 0;
}

// Drains the ring into I2S. The I2S write blocks, which paces this task at the sample rate.
void player(void*) {
    static int16_t st[256 * 2];
    uint32_t firstMs = 0, idleSince = 0, underruns = 0, played = 0;
    bool waiting = false;
    float smooth = 0;
    for (;;) {
        if (flushReq.exchange(false)) {
            const uint32_t to = flushTo.load();
            if ((int32_t)(to - tail.load()) > 0) {
                Serial.printf("[audio] stop: %u ms of queued speech dropped\n", (unsigned)((to - tail.load()) * 1000 / RATE));
                tail.store(to);
            }
            waiting = false;
        }
        const uint32_t avail = head.load() - tail.load();
        if (!ampOn) {
            if (avail == 0) {
                waiting = false;
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            if (!waiting) {
                waiting = true;
                firstMs = millis();
            }
            if (avail < PREBUFFER && millis() - firstMs < PREBUFFER_MS) {
                vTaskDelay(pdMS_TO_TICKS(5));
                continue;
            }
            waiting = false;
            digitalWrite(PIN_AMP, LOW);
            ampOn = true;
            writeSilence(50);  // let the amplifier wake before the first word
        }
        if (avail == 0) {  // a gap in the stream, or the end of it
            if (!idleSince) {
                idleSince = millis();
                underruns++;
            }
            if (millis() - idleSince > AMP_OFF_AFTER_MS) {
                // Every gap but the last was the network falling behind the speech.
                Serial.printf("[audio] played %u ms, %u gaps\n", (unsigned)(played * 1000 / RATE), (unsigned)(underruns - 1));
                played = 0;
                underruns = 0;
                ampOff();
                idleSince = 0;
                smooth = 0;
            } else {
                writeSilence(10);
                smooth *= 0.7f;
                outLevel = (uint8_t)smooth;
            }
            continue;
        }
        idleSince = 0;
        const uint32_t n = avail > 256 ? 256 : avail;
        const uint32_t t = tail.load();
        float sum = 0;
        for (uint32_t i = 0; i < n; i++) {
            const int16_t v = ring[(t + i) % RING];
            st[2 * i] = st[2 * i + 1] = v;
            sum += (float)v * v;
        }
        tail.store(t + n);
        played += n;
        // Loudness for the animation: RMS on a rough log scale, smoothed.
        const float rms = sqrtf(sum / n);
        const float lvl = rms < 50 ? 0 : fminf(255.f, (log10f(rms) - 1.7f) * 120.f);
        smooth = lvl > smooth ? lvl : smooth * 0.85f + lvl * 0.15f;
        outLevel = (uint8_t)smooth;
        soundMs = millis();
        size_t done;
        i2s_write(PORT, st, n * 4, &done, portMAX_DELAY);
    }
}

void tone(float hz, int ms, float amp) {
    static int16_t buf[256];
    const int total = RATE * ms / 1000, fade = RATE / 200;  // 5 ms fades
    for (int i = 0; i < total;) {
        int n = 0;
        for (; n < 256 && i < total; n++, i++) {
            float env = 1;
            if (i < fade) env = (float)i / fade;
            if (total - i < fade) env = (float)(total - i) / fade;
            buf[n] = (int16_t)(sinf(2 * PI * hz * i / RATE) * amp * env * 32767);
        }
        play(buf, n);
    }
}

}  // namespace

bool begin() {
    pinMode(PIN_AMP, OUTPUT);
    digitalWrite(PIN_AMP, HIGH);
    ring = (int16_t*)ps_malloc(RING * sizeof(int16_t));
    if (!ring) return false;

    i2s_config_t cfg = {};
    cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_RX);
    cfg.sample_rate = RATE;
    cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
    cfg.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
    cfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
    cfg.intr_alloc_flags = 0;
    cfg.dma_buf_count = 8;
    cfg.dma_buf_len = 256;
    cfg.use_apll = false;
    cfg.tx_desc_auto_clear = true;
    cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    if (i2s_driver_install(PORT, &cfg, 0, nullptr) != ESP_OK) return false;
    i2s_pin_config_t pins = {};
    pins.mck_io_num = PIN_MCLK;
    pins.bck_io_num = PIN_BCLK;
    pins.ws_io_num = PIN_WS;
    pins.data_out_num = PIN_DOUT;
    pins.data_in_num = PIN_DIN;
    if (i2s_set_pin(PORT, &pins) != ESP_OK) return false;
    delay(10);  // MCLK running before the codec is set up

    if (!codecInit()) return false;
    write(0x32, volumeReg(volume));
    write(0x17, micOn ? 0xBF : 0x00);
    xTaskCreatePinnedToCore(player, "speaker", 4096, nullptr, 5, nullptr, 0);
    ready = true;
    return true;
}

void setVolume(uint8_t percent) {
    volume = percent > 100 ? 100 : percent;
    if (ready) write(0x32, volumeReg(volume));
}

void setMic(bool on) {
    micOn = on;
    if (ready) write(0x17, on ? 0xBF : 0x00);  // ADC volume 0 dB, or muted
}

size_t readMic(int16_t* stereo, size_t frames, uint32_t waitMs) {
    if (!ready || !micOn) return 0;
    size_t got = 0;
    i2s_read(PORT, stereo, frames * 4, &got, pdMS_TO_TICKS(waitMs));
    return got / 4;
}

size_t play(const int16_t* mono, size_t n) {
    if (!ready) return 0;
    const uint32_t h = head.load(), t = tail.load();
    const uint32_t space = RING - (h - t);
    if (n > space) n = space;
    for (size_t i = 0; i < n; i++) ring[(h + i) % RING] = mono[i];
    head.store(h + n);
    return n;
}

void stop() {
    flushTo = head.load();
    flushReq = true;
}

bool playing() { return ampOn || head.load() != tail.load(); }

bool speaking() { return head.load() != tail.load() || millis() - soundMs < 200; }

uint32_t queuedPos() { return head.load(); }
uint32_t playedPos() { return tail.load(); }

uint32_t lastSoundMs() { return soundMs; }

uint8_t level() { return outLevel; }

void chime(Chime c) {
    switch (c) {
        case Chime::Listen: tone(880, 70, 0.18f); tone(1320, 90, 0.18f); break;
        case Chime::Done: tone(1320, 70, 0.14f); tone(880, 90, 0.14f); break;
        case Chime::Error: tone(330, 220, 0.2f); break;
        case Chime::Alarm:
            for (int i = 0; i < 3; i++) {
                tone(1568, 140, 0.35f);
                tone(0, 90, 0);  // silence
            }
            break;
        case Chime::Attention: tone(988, 120, 0.25f); tone(0, 60, 0); tone(1319, 120, 0.25f); tone(0, 60, 0); tone(1568, 180, 0.25f); break;
    }
}

}  // namespace audio
