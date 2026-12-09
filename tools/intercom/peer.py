#!/usr/bin/env python3
"""A Grok Bot intercom peer for a computer: drop in on Grok Bots, take their drop-ins, send and hear announcements.

Speaks the protocol in src/Intercom.cpp. Run it on the same network as the devices:

    uvx --with cryptography --with numpy --with sounddevice python tools/intercom/peer.py --name Mac

The house code is asked for (or read from GROKBOT_HOUSE_CODE); it is never passed on the command line. Commands:

    list                     devices heard
    call <name>              drop in on a device (talk through this computer's microphone and speakers)
    hangup                   end the call
    announce <seconds>       record an announcement from the microphone and send it to every device
    say <text>               send <text> (spoken by macOS 'say') as an announcement
    talk <text>              during a call, send <text> spoken by 'say' as if you said it
    quit

With --no-audio nothing is played or recorded: incoming call audio and announcements are saved as WAV files in
--save-dir, and 'call' sends silence (use 'talk' to say something). Useful for testing without a microphone.
"""
import argparse
import getpass
import hashlib
import os
import queue
import random
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import wave

from cryptography.hazmat.primitives.ciphers.aead import AESGCM

PORT = 47820
RATE = 16000
FRAME = 320
HELLO, CALL, ACCEPT, BUSY, AUDIO, HANGUP, PING, ANNOUNCE = range(1, 9)
REASONS = {1: "is busy", 2: "has its microphone off", 3: "doesn't allow drop-in"}


class Peer:
    def __init__(self, args, code):
        self.args = args
        self.name = args.name
        self.aes = AESGCM(hashlib.sha256(("grokbot-intercom-v1|" + code).encode()).digest()[:16])
        self.my_id = random.getrandbits(32)
        self.boot = random.getrandbits(32)
        self.counter = 0
        self.lock = threading.Lock()
        self.peers = {}  # id -> dict(name, addr, seen, boot, counter)
        self.call = None  # dict(id, peer, addr, state, since, last_rx, seq, rx_seq)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        self.sock.bind(("", PORT))
        self.play_q = queue.Queue()
        self.rx_audio = []  # --no-audio: what the other side said during the call
        self.audio = None
        if not args.no_audio:
            import numpy as np
            import sounddevice as sd

            self.np, self.sd = np, sd

    # ---- packets ----
    def seal(self, typ, pt):
        with self.lock:
            self.counter = (self.counter + 1) & 0xFFFFFFFF
            nonce = struct.pack("<III", self.my_id, self.boot, self.counter)
        hdr = bytes([ord("G"), ord("B"), 1, typ])
        return hdr + nonce + self.aes.encrypt(nonce, pt, hdr)

    def unseal(self, data):
        if len(data) < 32 or data[:3] != b"GB\x01":
            return None
        hdr, nonce = data[:4], data[4:16]
        sender, boot, ctr = struct.unpack("<III", nonce)
        if sender == self.my_id:
            return None
        try:
            pt = self.aes.decrypt(nonce, data[16:], hdr)
        except Exception:
            return None
        return data[3], pt, sender, boot, ctr

    def send(self, addr, typ, pt):
        self.sock.sendto(self.seal(typ, pt), addr)

    def hello(self, addr, want_reply):
        flags = (1 if want_reply else 0) | 2
        self.send(addr, HELLO, struct.pack("<BI", flags, int(time.time())) + self.name.encode()[:40])

    def broadcast_hello(self, want_reply):
        self.hello(("255.255.255.255", PORT), want_reply)

    # ---- receiving ----
    def rx_loop(self):
        while True:
            data, addr = self.sock.recvfrom(2048)
            r = self.unseal(data)
            if not r:
                continue
            typ, pt, sender, boot, ctr = r
            with self.lock:
                p = self.peers.get(sender)
                if p and p["boot"] == boot and ((ctr - p["counter"]) & 0xFFFFFFFF) >= 0x80000000:
                    continue  # replay
                if not p:
                    p = self.peers[sender] = {"name": "", "addr": addr, "seen": 0, "boot": boot, "counter": ctr}
                p.update(addr=addr, seen=time.time(), boot=boot, counter=ctr)
            if not p["name"] and typ != HELLO:
                self.hello(addr, True)
            cid = struct.unpack("<I", pt[:4])[0] if len(pt) >= 4 else 0
            c = self.call
            from_call = c and c["peer"] == sender and c["id"] == cid
            if from_call:
                c["last_rx"] = time.time()
            if typ == HELLO:
                name = pt[5:].decode(errors="replace")
                if name != p["name"]:
                    print(f"\n[found {name} at {addr[0]}]", flush=True)
                p["name"] = name
                if pt[0] & 1:
                    self.hello(addr, False)
            elif typ == CALL:
                if c and c["state"] == "live" and from_call:
                    self.send(addr, ACCEPT, struct.pack("<I", cid))
                elif c:
                    self.send(addr, BUSY, struct.pack("<IB", cid, 1))
                else:
                    self.call = {"id": cid, "peer": sender, "addr": addr, "state": "live", "since": time.time(),
                                 "last_rx": time.time(), "seq": 0, "rx_seq": 0}
                    self.send(addr, ACCEPT, struct.pack("<I", cid))
                    print(f"\n[{p['name'] or 'a Grok Bot'} dropped in - type 'hangup' to end]", flush=True)
                    self.start_call_audio()
            elif typ == ACCEPT and from_call and c["state"] == "calling":
                c["state"] = "live"
                c["last_rx"] = time.time()
                print(f"\n[connected to {p['name']}]", flush=True)
                self.start_call_audio()
            elif typ == BUSY and from_call:
                print(f"\n[{p['name']} {REASONS.get(pt[4], 'refused')}]", flush=True)
                self.call = None
            elif typ == AUDIO and from_call and c["state"] == "live":
                seq = struct.unpack("<I", pt[4:8])[0]
                if c["rx_seq"] and ((seq - c["rx_seq"]) & 0xFFFFFFFF) >= 0x80000000:
                    continue
                c["rx_seq"] = seq
                if self.args.no_audio:
                    self.rx_audio.append(pt[8:])
                else:
                    self.play_q.put(pt[8:])
            elif typ == HANGUP and from_call:
                print(f"\n[{p['name']} hung up]", flush=True)
                self.end_call(tell=False)

    def tick_loop(self):
        last_hello = 0
        while True:
            now = time.time()
            if now - last_hello > 30:
                self.broadcast_hello(last_hello == 0)
                last_hello = now
            c = self.call
            if c:
                if c["state"] == "calling":
                    if now - c["since"] > 4:
                        print(f"\n[{self.peer_name(c['peer'])} didn't answer]", flush=True)
                        self.call = None
                    else:
                        self.send(c["addr"], CALL, struct.pack("<II", c["id"], int(now)))
                elif now - c["last_rx"] > 6:
                    print("\n[connection lost]", flush=True)
                    self.end_call(tell=False)
                else:
                    self.send(c["addr"], PING, struct.pack("<I", c["id"]))
            time.sleep(0.4 if c and c["state"] == "calling" else 1.0)

    def peer_name(self, pid):
        p = self.peers.get(pid)
        return p["name"] if p and p["name"] else "the device"

    # ---- calls ----
    def start_call(self, name):
        if self.call:
            return print("already in a call")
        with self.lock:
            match = [(i, p) for i, p in self.peers.items() if p["name"].lower() == name.lower()]
        if not match:
            return print(f"no device called {name}; try 'list'")
        pid, p = match[0]
        self.call = {"id": random.getrandbits(32), "peer": pid, "addr": p["addr"], "state": "calling",
                     "since": time.time(), "last_rx": time.time(), "seq": 0, "rx_seq": 0}
        self.rx_audio = []
        print(f"calling {p['name']}...")

    def send_frame(self, pcm16):
        c = self.call
        if not c or c["state"] != "live":
            return
        c["seq"] = (c["seq"] + 1) & 0xFFFFFFFF
        self.send(c["addr"], AUDIO, struct.pack("<II", c["id"], c["seq"]) + pcm16)

    def end_call(self, tell=True):
        c = self.call
        if not c:
            return
        if tell:
            for _ in range(3):
                self.send(c["addr"], HANGUP, struct.pack("<I", c["id"]))
        self.call = None
        if self.args.no_audio and self.rx_audio:
            path = os.path.join(self.args.save_dir, f"call-{int(time.time())}.wav")
            write_wav(path, b"".join(self.rx_audio))
            print(f"[saved what they said to {path}]")
        self.rx_audio = []

    def start_call_audio(self):
        if self.args.no_audio:
            return
        threading.Thread(target=self.call_audio, daemon=True).start()

    def call_audio(self):
        """Speakerphone: the microphone is sent while it hears speech and nothing is playing."""
        np, sd = self.np, self.sd
        playing_until = [0.0]
        hangover = [0.0]

        def mic_cb(indata, frames, t, status):
            if time.time() < playing_until[0]:
                return
            rms = float(np.sqrt(np.mean(indata.astype(np.float32) ** 2)))
            if rms > self.args.vad:
                hangover[0] = time.time() + 0.7
            if time.time() < hangover[0]:
                self.send_frame(indata.astype("<i2").tobytes())

        with sd.InputStream(samplerate=RATE, channels=1, dtype="int16", blocksize=FRAME, callback=mic_cb), \
                sd.OutputStream(samplerate=RATE, channels=1, dtype="int16") as out:
            while self.call:
                try:
                    pcm = self.play_q.get(timeout=0.2)
                except queue.Empty:
                    continue
                playing_until[0] = time.time() + 0.4
                out.write(np.frombuffer(pcm, dtype="<i2").reshape(-1, 1))

    def talk(self, text):
        c = self.call
        if not c or c["state"] != "live":
            return print("not in a call")
        pcm = tts(text)
        for i in range(0, len(pcm), FRAME * 2):
            self.send_frame(pcm[i:i + FRAME * 2].ljust(FRAME * 2, b"\0"))
            time.sleep(FRAME / RATE)

    # ---- announcements ----
    def tcp_server(self):
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind(("", PORT))
        srv.listen(4)
        while True:
            conn, addr = srv.accept()
            threading.Thread(target=self.receive_announcement, args=(conn, addr), daemon=True).start()

    def receive_announcement(self, conn, addr):
        with conn:
            conn.settimeout(10)
            try:
                n = struct.unpack("<I", recv_exact(conn, 4))[0]
                if n > 4_000_000:
                    return
                r = self.unseal(recv_exact(conn, n))
                if not r or r[0] != ANNOUNCE:
                    return
                pt = r[1]
                ln = pt[0]
                name = pt[1:1 + ln].decode(errors="replace")
                _, intro, rec = struct.unpack("<III", pt[1 + ln:13 + ln])
                pcm = pt[13 + ln:]
                conn.sendall(b"K")
            except (OSError, struct.error):
                return
        print(f"\n[announcement from {name}: {rec / RATE:.1f} s, intro {intro / RATE:.1f} s]", flush=True)
        path = os.path.join(self.args.save_dir, f"announcement-{int(time.time())}.wav")
        write_wav(path, pcm[:intro * 2] + b"\0" * (RATE // 5 * 2) + pcm[intro * 2:])
        print(f"[saved to {path}]", flush=True)
        if not self.args.no_audio:
            self.sd.play(self.np.frombuffer(pcm, dtype="<i2"), RATE, blocking=False)

    def announce(self, pcm, intro=b""):
        sealed = None
        with self.lock:
            targets = [(p["name"], p["addr"][0]) for p in self.peers.values()
                       if p["name"] and time.time() - p["seen"] < 95]
        if not targets:
            return print("no devices online")
        name = self.name.encode()[:40]
        pt = bytes([len(name)]) + name + struct.pack("<III", int(time.time()), len(intro) // 2, len(pcm) // 2)
        sealed = self.seal(ANNOUNCE, pt + intro + pcm)
        for dev, ip in targets:
            try:
                with socket.create_connection((ip, PORT), timeout=3) as s:
                    s.sendall(struct.pack("<I", len(sealed)) + sealed)
                    s.settimeout(10)
                    ok = s.recv(1) == b"K"
                print(f"announcement to {dev}: {'ok' if ok else 'no answer'}")
            except OSError as e:
                print(f"announcement to {dev}: {e}")

    def record(self, seconds):
        if self.args.no_audio:
            return print("can't record with --no-audio; use 'say <text>'")
        print(f"recording {seconds} s...")
        a = self.sd.rec(int(seconds * RATE), samplerate=RATE, channels=1, dtype="int16")
        self.sd.wait()
        return a.astype("<i2").tobytes()


def recv_exact(conn, n):
    buf = b""
    while len(buf) < n:
        chunk = conn.recv(min(65536, n - len(buf)))
        if not chunk:
            raise OSError("closed")
        buf += chunk
    return buf


def write_wav(path, pcm):
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(pcm)


def tts(text):
    """16 kHz mono PCM of text spoken by macOS 'say'."""
    with tempfile.TemporaryDirectory() as d:
        aiff, wav = os.path.join(d, "s.aiff"), os.path.join(d, "s.wav")
        subprocess.run(["say", "-o", aiff, text], check=True)
        subprocess.run(["afconvert", "-f", "WAVE", "-d", "LEI16@16000", "-c", "1", aiff, wav], check=True)
        with wave.open(wav) as w:
            return w.readframes(w.getnframes())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--name", default="Mac", help="this computer's name, as the devices will see it")
    ap.add_argument("--no-audio", action="store_true", help="don't use the microphone or speakers")
    ap.add_argument("--save-dir", default=".", help="where received audio is saved")
    ap.add_argument("--vad", type=float, default=400, help="microphone level that counts as speech")
    args = ap.parse_args()
    code = os.environ.get("GROKBOT_HOUSE_CODE") or getpass.getpass("House code: ")
    peer = Peer(args, code)
    for target in (peer.rx_loop, peer.tick_loop, peer.tcp_server):
        threading.Thread(target=target, daemon=True).start()
    print(f"'{args.name}' on port {PORT}. Commands: list, call <name>, hangup, announce <s>, say <text>, "
          "talk <text>, quit")
    for line in sys.stdin:
        cmd, _, rest = line.strip().partition(" ")
        if cmd == "list":
            with peer.lock:
                for p in peer.peers.values():
                    if p["name"]:
                        print(f"  {p['name']:20} {p['addr'][0]:15} seen {time.time() - p['seen']:.0f} s ago")
        elif cmd == "call":
            peer.start_call(rest)
        elif cmd == "hangup":
            peer.end_call()
        elif cmd == "announce":
            pcm = peer.record(float(rest or 5))
            if pcm:
                peer.announce(pcm, tts(f"Announcement from {args.name}."))
        elif cmd == "say":
            peer.announce(tts(rest), tts(f"Announcement from {args.name}."))
        elif cmd == "talk":
            peer.talk(rest)
        elif cmd in ("quit", "exit"):
            peer.end_call()
            break
        elif cmd:
            print("commands: list, call <name>, hangup, announce <seconds>, say <text>, talk <text>, quit")


if __name__ == "__main__":
    main()
