# Grok Bot ESP32

**[Project page](https://vortecguy.github.io/Grok-bot-ESP32/)** · [Flyer and user guide (PDF)](docs/Grok-Bot-flyer.pdf) · [Download firmware](../../releases/latest) · [Flash instructions](#flash-a-release)

A "Hey Grok" voice assistant on the Freenove **FNK0104N** (ESP32-S3, 3.5" 480x320 touch screen, ES8311 codec with
microphone and speaker). Grok runs in xAI's cloud over its realtime voice API; the wake word runs on the device.
It answers questions (with web and X search), sets cooking timers, keeps reminders, announces calendar meetings
and controls Smart Life lights and plugs.

<p>
<img src="docs/img/10_idle.png" width="240" alt="Waiting for Hey Grok">
<img src="docs/img/12_listening.png" width="240" alt="Listening, microphone green">
<img src="docs/img/14_speaking_2.png" width="240" alt="Answering, with a caption">
</p>
<p>
<img src="docs/img/16_timers.png" width="240" alt="Three timers, one ringing">
<img src="docs/img/02_hotspot.png" width="240" alt="WiFi setup QR code">
<img src="docs/img/03_sign_in.png" width="240" alt="Sign-in QR code for the settings page">
</p>

> **For educational purposes only.** Grok Bot is a personal hobby project shared so others can learn from it. It is
> not a product and is **not supported in any way**: no help, fixes, updates or warranty. Use it at your own risk,
> and never rely on it for medication, safety or emergency alerts. Not affiliated with or endorsed by xAI, X,
> Freenove, Tuya, Smart Life, Google or Amazon.

Status: **0.1.0, running on the board** (December 2026).

## Features

| Feature | How |
|---|---|
| WiFi | WiFiManager. First boot opens hotspot `GrokBot-xxxxxx`; the screen shows a QR code that joins it. Hold the screen 6 s to reopen it. |
| Sign in | Once online without a key, the screen shows a QR code for the device's settings page (`http://<ip>/param`, also `grokbot.local`). Paste an xAI API key from console.x.ai; the device checks it with `GET /v1/api-key` and shows the sign-in screen again if xAI rejects it. |
| Agent + name | The Chief of Staff character (orange rounded hexagon, two pill eyes), animated per state; the agent name shows under it while listening, thinking or talking. Captions of Grok's reply below, revealed in step with the speech (setting). |
| Microphone icon | Top left. Gray = idle (wake word armed), green = in a conversation (from the wake word until it hangs up), red with a slash = muted. Tap it to mute/unmute; persisted. |
| Tap the agent | Starts listening without the wake word. While Grok talks, a tap stops it and listens. Hold 1 s to hang up. |
| Discussion mode | After each answer it keeps listening for `followUpSec` (default 16 s) for a follow-up, then hangs up with a tone. "Stop", "thank you", "that's all" and the like end it at once (matched on the device, and Grok can also call `end_conversation`). |
| Timers | "Set a 5 minute timer for eggs". Shown top right. When one finishes: beeps, then Grok says "Your eggs timer is done", then two rounds of beeps with the mic open, and again, for up to 5 minutes. "Stop" or "thank you", a tap, or "Hey Grok" (when no conversation is open) silences it. Kept in RAM. |
| Reminders | "Remind me at 3 pm tomorrow to call the plumber" / "in 20 minutes". Kept in NVS; Grok announces them when due. |
| Calendar | The Google Calendar "secret address in iCal format", pasted on the settings page. Read every 10 minutes (`src/Ics.*`, `src/Calendar.*`); Grok announces meetings `lead` minutes before (default 5) and answers "what's on my calendar". |
| Smart home | **Smart Life / Tuya cloud:** a cloud project on platform.tuya.com (data center matching your app account's region) with the Smart Life app linked by QR code; paste its Access ID and Secret on the settings page. Grok lists devices, looks up what each accepts, and sends commands (`src/Tuya.*`). **Or Home Assistant:** URL + long-lived token; commands go to HA's conversation API (Assist). |
| Web search | xAI's `web_search` and `x_search` tools, on by default. |
| Drop-in | "Drop in on Kitchen": a two-way call to another Grok Bot in the home, connected at once (the other side chimes and shows who it is). Works like a speakerphone: speech is sent while someone talks, and each device's mic pauses while its speaker plays. Tap to hang up. Each device can refuse drop-ins (setting). |
| Announcements | "Make an announcement": after a tone it records your voice until you stop (or tap), then every other Grok Bot plays a chime, "Announcement from Office" in Grok's voice, and your recording. |

## Layout

| Path | What |
|---|---|
| `src/main.cpp` | Start-up, WiFi, settings page, sign-in, touch, screen pacing |
| `src/Grok.*` | Realtime client: `wss://api.x.ai/v1/realtime?model=grok-voice-latest`, 16 kHz PCM both ways, server VAD, discussion-mode timers |
| `src/Wake.*` | The only microphone reader: "Hey Grok" detector when idle, capture buffer during a conversation (dropped while the speaker plays: no echo cancelling) |
| `src/Audio.*` | ES8311 codec: mic in, streamed speech out (1-minute PSRAM ring), chimes |
| `src/Ui.*` | All drawing. **The agent's look is in the "Look" block and `drawAgent()`** |
| `src/Panel.*`, `src/Touch.*` | Display (with a region push for animation) and touch |
| `src/Config.*` | Settings in NVS |
| `src/Assistant.*` | Grok's function tools (timers, reminders, calendar, Home Assistant, end conversation), the alarm, announcements |
| `src/Ics.*`, `src/Calendar.*` | iCalendar reader (RRULE, EXDATE, overrides; tested by `test/host/ics_test.cpp`) and the fetch task |
| `src/Tuya.*` | Tuya cloud OpenAPI client (signed requests, token cache, device list, functions, commands) |
| `src/Home.*` | Home Assistant conversation API client |
| `src/Intercom.*` | Drop-in and announcements on the local network: UDP discovery and calls, TCP announcements, AES-128-GCM with a key from the house code |
| `tools/intercom/peer.py` | A computer as another Grok Bot, for testing drop-in and announcements with one board |
| `src/Ws.*` | Our WebSocket client (replaces IDF 4.4's, which overflowed on xAI's long Cloudflare headers) |
| `include/RootCAs.h` | GTS Root R1/R4 + GlobalSign Root CA (api.x.ai's and Google Calendar's chain) |
| `include/LetsEncryptCAs.h` | ISRG Root X1/X2, for Home Assistant over https |
| `include/DigiCertCAs.h` | DigiCert Global Root G2, for Tuya's cloud |
| `lib/` | TFLite Micro, ESP-NN, micro frontend (wake word), Nayuki qrcodegen (MIT) |
| `tools/wake/` | Wake word training (`gen_grok.sh` + the shared microWakeWord pipeline) |
| `test/host/` | `make -C test/host preview` renders every screen to `test/host/build/*.png` |

## Secrets

None are in this repository or the firmware. The xAI key, WiFi, Tuya Access ID/Secret, calendar address and
Home Assistant token are entered on the device's settings page and kept in its NVS flash.

## Flash a release

Each release has `GrokBot-ESP32-<version>-full.bin` (bootloader, partitions and app, flashed at 0x0) and
`-app.bin` (the app alone, for 0x10000, which keeps saved settings). The full image erases the saved WiFi and keys:

```sh
esptool.py --chip esp32s3 write_flash 0x0 GrokBot-ESP32-v0.1.0-full.bin
```

## Build and flash

PlatformIO isn't installed globally; run it through uv:

```sh
~/.local/bin/uvx --from platformio pio run -e fnk0104n                 # build
~/.local/bin/uvx --from platformio pio run -e fnk0104n -t upload       # flash (board on USB-C)
~/.local/bin/uvx --from platformio pio device monitor                  # serial log
```

## Drop-in and announcements

Give every Grok Bot a name and the same house code on its settings page. Devices find each other on the local
network by UDP broadcast (port 47820) and talk directly; nothing goes through xAI. Every packet is encrypted and
authenticated with AES-128-GCM under a key made from the house code, so other devices on the network can't join,
listen or send announcements. The protocol is described at the top of `src/Intercom.cpp`.

Testing with one board: run a computer as a second device with `tools/intercom/peer.py` (see its README).

## Found on the hardware

- **Partial screen updates must be whole panel rows.** The ST77922 garbles a window narrower than the panel,
  so `panel::pushRegion` sends the landscape column band 116..363 as full-width portrait rows.
- **Audio deltas are large** (~80 KB of base64, about 2 s of speech each). They are decoded straight out of the
  message (`handleAudioDelta` in `src/Grok.cpp`); everything else goes through ArduinoJson with a PSRAM
  allocator. Parsing them as JSON in internal RAM failed and dropped seconds of speech.
- **xAI sends an answer several times faster than it is spoken**, each piece of transcript just before its
  audio. Captions are tied to the audio stream position and revealed as it plays.
- **TLS memory.** Two TLS connections at once (Grok's WebSocket and a Tuya request) ran internal RAM out
  and left Grok unable to connect. mbedTLS now allocates its buffers in PSRAM (`tlsCalloc` in `src/main.cpp`).
- **Speed:** `src/Ui.cpp` and `src/Panel.cpp` build with `-O2` (pragma); drawing the character went from
  30 ms to 10 ms. A frame takes about 19 ms to draw and 13 ms to send while active (`[bench]` and `[ui]` log
  lines). The panel transfer, not the CPU, now limits the frame rate.
- **Wake word:** detections scored 137-255 against a cutoff of 133; near misses reached 127.

## Still open

- **Echo.** No echo cancelling: the microphone is not sent while Grok answers, so you can't interrupt by voice;
  tap instead.
- **Calendar time zones.** An event's TZID is taken to be the device's own time zone; events created in another
  zone (with a TZID rather than UTC) would be off by the difference.
- **Development hooks** on the serial port: `t` starts a conversation, `p<text>` starts one with <text> as the
  first message (tests the tools without speaking). Intercom: `h<code>` sets a house code until restart,
  `d<name>` drops in, `a` records an announcement, `x` hangs up.
- **Drop-in speech detection** uses a fixed level (raw RMS 200, or 3x the noise floor). Quiet speakers across a
  room may need it lower; room noise above it keeps the other side's microphone paused.

## Rebuilding the wake word model

On a Linux machine with an NVIDIA GPU, after `tools/wake/setup.sh` and `get_data.py` in `/opt/wake-train`:

```sh
mkdir -p /opt/wake-train/grok && ln -s /opt/wake-train/data /opt/wake-train/grok/data
bash tools/wake/gen_grok.sh
python train_wake.py --root /opt/wake-train/grok
cp /opt/wake-train/grok/trained/wakeword/tflite_stream_state_internal_quant/stream_state_internal_quant.tflite src/voice/hey_grok.tflite
```

The wake word training data has mixed licences, so the model is for non-commercial personal use.
