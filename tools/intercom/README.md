# Intercom peer for a computer

`peer.py` makes a Mac (or any computer with Python) act as another Grok Bot for drop-in and announcements, so the
feature can be tried with one board. It speaks the protocol in `src/Intercom.cpp`.

```sh
uvx --with cryptography --with numpy --with sounddevice python tools/intercom/peer.py --name Mac
```

It asks for the house code (the one on the devices' settings pages), or reads `GROKBOT_HOUSE_CODE`. Then:

| Command | What it does |
|---|---|
| `list` | Grok Bots heard on the network |
| `call Kitchen` | drop in on Kitchen, through this computer's microphone and speakers |
| `hangup` | end the call |
| `announce 5` | record 5 s from the microphone and announce it |
| `say Dinner is ready` | announce that sentence, spoken by macOS `say` |
| `talk Hello` | during a call, send that sentence as if you said it |

Drop-ins from the devices are answered at once. Announcements are played and saved as WAV files.

`--no-audio` uses neither microphone nor speakers: call audio and announcements are saved as WAV files in
`--save-dir`. macOS asks once for microphone permission for the terminal app.
