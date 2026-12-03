#!/usr/bin/env python3
"""ytm-radio: the YouTube Music desktop app on this Mac -> an MP3 radio stream for GTA6-FM on a PS5.

  ytm-capture (app sound, s16le 48 kHz)  ->  ffmpeg (MP3 192k)  ->  this server  ->  GTA6-FM "Custom" station

Paths (port 8010 by default):
  /ytm    the stream
  /next   skip to the next song, then the stream   (a GTA6-FM station: tune to it = next song)
  /prev   previous song, then the stream
  /status JSON, for checking from a browser

YouTube Music follows the car radio: it plays while the PS5 is taking the stream and pauses when the PS5 stops taking
it (you got out of the car, or tuned to another station), and the PS5 is never disconnected while it waits.

Song control and titles use the app's "API Server" plugin (pear-devs/pear-desktop, formerly th-ch/youtube-music).
Standard library only. Run:  python3 ytm_radio.py   (see README.md)
"""
import argparse
import collections
import json
import os
import shutil
import socket
import socketserver
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
BITRATE = 192                       # kbit/s
BPS = BITRATE * 1000 // 8           # bytes per second of MP3
METAINT = 16000                     # ICY: audio bytes between title blocks
PORT = 8010                         # set from --port
FFMPEG = "ffmpeg"                   # set in main()
_cover = {"url": None, "png": b""}
_cover_lock = threading.Lock()


def cover_png(url):
    """The song's cover as a 256x256 PNG (for GTA6-FM's PS5 notification), cached for the current song."""
    with _cover_lock:
        if url and url != _cover["url"]:
            try:
                img = urllib.request.urlopen(url, timeout=6).read()
                r = subprocess.run([FFMPEG, "-hide_banner", "-loglevel", "error", "-i", "pipe:0", "-vf",
                                    "scale=256:256:force_original_aspect_ratio=increase,crop=256:256",
                                    "-frames:v", "1", "-f", "image2pipe", "-c:v", "png", "pipe:1"],
                                   input=img, capture_output=True, timeout=10)
                if r.returncode == 0 and r.stdout:
                    _cover["url"], _cover["png"] = url, r.stdout
            except Exception as e:
                log(f"cover: {e}")
        return _cover["png"] if url == _cover["url"] else b""
QUEUE_MAX = BPS * 2                 # per listener: at most 2 s waiting here (older data is dropped)
BURST = BPS // 2                    # a new listener first gets the last 0.5 s, so it starts at once
STALL_S = 2.0                       # a listener that keeps us dropping data for this long is "not listening"


def log(*a):
    print(time.strftime("%H:%M:%S"), *a, flush=True)


# ---------------------------------------------------------------- YouTube Music app API
class YTM:
    def __init__(self, base, token_file):
        self.base = base.rstrip("/")
        self.token_file = token_file
        self.token = None
        if os.path.exists(token_file):
            self.token = open(token_file).read().strip() or None
        self.title = ""
        self.paused = None          # None = unknown (app not reachable)
        self.lock = threading.Lock()
        self.auth_tried = False

    def _req(self, method, path, body=None, timeout=5):
        data = json.dumps(body).encode() if body is not None else (b"" if method == "POST" else None)
        r = urllib.request.Request(self.base + path, data=data, method=method)
        if data is not None:
            r.add_header("Content-Type", "application/json")
        if self.token:
            r.add_header("Authorization", "Bearer " + self.token)
        with urllib.request.urlopen(r, timeout=timeout) as resp:
            raw = resp.read()
            return resp.status, (json.loads(raw) if raw.strip() else None)

    def call(self, method, path, body=None):
        try:
            return self._req(method, path, body)
        except urllib.error.HTTPError as e:
            if e.code in (401, 403):
                self.authorize()
                try:
                    return self._req(method, path, body)
                except Exception as e2:
                    log("YT Music API:", method, path, "failed after authorizing:", e2)
                    return None, None
            log("YT Music API:", method, path, "HTTP", e.code)
        except Exception as e:
            if self.paused is not None:
                log("YT Music API not reachable (is the app running with the API Server plugin on?):", e)
            self.paused = None
        return None, None

    def authorize(self):
        """AUTH_AT_FIRST: the app shows an 'allow ytm-radio?' dialog once; the token is kept in .ytm-token."""
        with self.lock:
            if self.auth_tried and time.time() - self.auth_tried < 60:
                return                       # at most one dialog a minute (e.g. after you clicked Deny)
            self.auth_tried = time.time()
            log("asking the YouTube Music app for access: click Allow in the app's dialog")
            try:
                self.token = None
                _, j = self._req("POST", "/auth/ytm-radio", timeout=120)
                self.token = (j or {}).get("accessToken")
                if self.token:
                    with open(self.token_file, "w") as f:
                        f.write(self.token)
                    os.chmod(self.token_file, 0o600)
                    log("access granted, token saved")
            except Exception as e:
                log("authorization failed:", e, "(or set the plugin's auth to 'No authorization')")

    def poll(self):
        st, j = self.call("GET", "/api/v1/song")
        if st == 204:
            self.title, self.paused, self.song = "", True, {}
        elif st == 200 and j:
            artist, title = (j.get("artist") or "").strip(), (j.get("title") or "").strip()
            self.title = f"{artist} - {title}" if artist and title else (title or artist)
            self.paused = bool(j.get("isPaused"))
            self.song = j

    song = {}

    def toggle(self):
        self.call("POST", "/api/v1/toggle-play")

    def like(self):
        self.call("POST", "/api/v1/like")

    def volume(self):
        st, j = self.call("GET", "/api/v1/volume")
        return (j or {}).get("state") if st == 200 else None

    def set_volume(self, v):
        self.call("POST", "/api/v1/volume", {"volume": max(0, min(100, int(v)))})

    def play(self):
        self.call("POST", "/api/v1/play")

    def pause(self):
        self.call("POST", "/api/v1/pause")

    def next(self):
        self.call("POST", "/api/v1/next")

    def prev(self):
        self.call("POST", "/api/v1/previous")


# ---------------------------------------------------------------- listeners
class Listener:
    def __init__(self, sock, addr, icy):
        self.sock, self.addr, self.icy = sock, addr, icy
        self.q = collections.deque()
        self.qbytes = 0
        self.cv = threading.Condition()
        self.alive = True
        self.dropping_since = None   # when we last started having to drop data for it
        self.since_meta = 0
        self.sent_title = None
        self.connected = time.time()

    def push(self, chunk):
        with self.cv:
            self.q.append(chunk)
            self.qbytes += len(chunk)
            dropped = False
            while self.qbytes > QUEUE_MAX and len(self.q) > 1:
                self.qbytes -= len(self.q.popleft())
                dropped = True
            if dropped:
                if self.dropping_since is None:
                    self.dropping_since = time.time()
            elif self.qbytes < QUEUE_MAX // 2:
                self.dropping_since = None
            self.cv.notify()

    def listening(self):
        d = self.dropping_since
        return self.alive and (d is None or time.time() - d < STALL_S)


def ps5_status(ip, port, timeout=0.6):
    """GTA6-FM's control port: "status" -> "playing 1/12 vol 35 mode car <title>". None = no answer."""
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as u:
            u.settimeout(timeout)
            u.sendto(b"status", (ip, port))
            return u.recvfrom(512)[0].decode("utf-8", "replace")
    except OSError:
        return None


class Radio:
    def __init__(self, ytm, follow, ctl_port=9112):
        self.ytm = ytm
        self.follow = follow
        self.ctl_port = ctl_port
        self.listeners = []
        self.lock = threading.Lock()
        self.backlog = collections.deque()      # last BURST bytes, for new listeners
        self.backlog_bytes = 0
        self.was_listening = False
        self.bytes_in = 0

    # MP3 from ffmpeg -> every listener
    def feed(self, chunk):
        self.bytes_in += len(chunk)
        with self.lock:
            self.backlog.append(chunk)
            self.backlog_bytes += len(chunk)
            while self.backlog_bytes - len(self.backlog[0]) >= BURST:
                self.backlog_bytes -= len(self.backlog.popleft())
            ls = list(self.listeners)
        for l in ls:
            l.push(chunk)

    ps5_ip = None                               # the last PS5 that tuned in (for the phone remote's station buttons)

    def ps5_cmd(self, c):
        """A GTA6-FM command over UDP 9112: "next" / "prev" (station), "vol N", "status"."""
        if not self.ps5_ip:
            return None
        if c == "status":
            return ps5_status(self.ps5_ip, self.ctl_port)
        try:
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as u:
                u.sendto(c.encode(), (self.ps5_ip, self.ctl_port))
        except OSError:
            pass
        return None

    def add(self, l):
        self.ps5_ip = l.addr[0]
        with self.lock:
            for c in self.backlog:
                l.push(c)
            self.listeners.append(l)

    def remove(self, l):
        with self.lock:
            if l in self.listeners:
                self.listeners.remove(l)

    def listening(self):
        """True if a PS5 on our stream is playing it. Asks GTA6-FM itself (UDP 9112 "status" -> "playing ..." or
        "paused ...": paused = on foot / tuned away); if it doesn't answer, falls back to whether it still reads
        the stream (slower: the PS5 can buffer many seconds)."""
        with self.lock:
            # a player on this Mac (a test with curl or a browser) is not the PS5
            ls = [l for l in self.listeners if l.alive and not l.addr[0].startswith("127.")]
        for l in ls:
            st = ps5_status(l.addr[0], self.ctl_port)
            if st is not None:
                if st.startswith("playing"):
                    return True
            elif l.listening():
                return True
        return False

    def serve_listener(self, l):
        """Sends the queue to the PS5, with the song title every METAINT bytes (ICY metadata)."""
        try:
            while l.alive:
                with l.cv:
                    while not l.q and l.alive:
                        l.cv.wait(1.0)
                    if not l.q:
                        continue
                    chunk = l.q.popleft()
                    l.qbytes -= len(chunk)
                if not l.icy:
                    l.sock.sendall(chunk)
                    continue
                while chunk:
                    n = min(len(chunk), METAINT - l.since_meta)
                    l.sock.sendall(chunk[:n])
                    chunk = chunk[n:]
                    l.since_meta += n
                    if l.since_meta == METAINT:
                        l.since_meta = 0
                        l.sock.sendall(self.meta_block(l))
        except OSError:
            pass
        finally:
            l.alive = False
            self.remove(l)
            try:
                l.sock.close()
            except OSError:
                pass
            log(f"PS5 {l.addr[0]} disconnected after {time.time() - l.connected:.0f} s")

    def meta_block(self, l):
        t = self.ytm.title or "YT Music"
        if t == l.sent_title:
            return b"\x00"
        l.sent_title = t
        # GTA6-FM cuts the title at the first ' : use a typographic apostrophe instead
        text = "StreamTitle='" + t.replace("'", "’") + "';"
        b = text.encode("utf-8")[: 255 * 16]
        n = (len(b) + 15) // 16
        return bytes([n]) + b + b"\x00" * (n * 16 - len(b))

    # follow the car radio: play while listening, pause when not
    def follower(self):
        quiet_since = None
        n = 0
        now_listening = False
        while True:
            self.ytm.poll()
            if n % 2 == 0:                   # ask GTA6-FM every 2 s (it logs every "status" in its radio.log)
                now_listening = self.listening()
            n += 1
            if now_listening:
                quiet_since = None
                if not self.was_listening:
                    log("PS5 is listening" + (": play" if self.follow else ""))
                    if self.follow and self.ytm.paused:
                        self.ytm.play()
                    self.was_listening = True
            elif self.was_listening:
                quiet_since = quiet_since or time.time()
                if time.time() - quiet_since > 1.0:
                    log("PS5 stopped listening" + (": pause" if self.follow else ""))
                    if self.follow and self.ytm.paused is False:
                        self.ytm.pause()
                    self.was_listening = False
            time.sleep(1.0)


# ---------------------------------------------------------------- phone remote page (open http://<mac-ip>:8010/)
REMOTE_HTML = r"""<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
<meta name="apple-mobile-web-app-capable" content="yes"><meta name="mobile-web-app-capable" content="yes">
<meta name="theme-color" content="#111"><title>YT Music remote</title>
<style>
 :root{color-scheme:dark}
 body{margin:0;font:16px/1.35 -apple-system,system-ui,sans-serif;background:#111;color:#eee;
      display:flex;flex-direction:column;align-items:center;min-height:100vh;padding:env(safe-area-inset-top) 16px 24px;box-sizing:border-box}
 .art{width:min(78vw,340px);aspect-ratio:1;border-radius:14px;background:#222 center/cover;margin:20px 0 14px}
 h1{font-size:20px;margin:0;text-align:center} .sub{color:#aaa;text-align:center;margin:4px 0 10px}
 .bar{width:min(86vw,380px);height:4px;background:#333;border-radius:2px;overflow:hidden}
 .bar i{display:block;height:100%;width:0;background:#f33}
 .t{width:min(86vw,380px);display:flex;justify-content:space-between;color:#888;font-size:12px;margin-top:4px}
 .row{display:flex;gap:18px;align-items:center;justify-content:center;margin:18px 0}
 button{background:#222;color:#eee;border:0;border-radius:50%;width:68px;height:68px;font-size:26px;touch-action:manipulation}
 button.big{width:88px;height:88px;font-size:34px;background:#eee;color:#111}
 button:active{transform:scale(.94)} button.sm{width:auto;height:44px;border-radius:22px;padding:0 18px;font-size:15px}
 label{display:flex;align-items:center;gap:10px;width:min(86vw,380px);color:#aaa;font-size:14px;margin:6px 0}
 input[type=range]{flex:1;accent-color:#f33}
 .card{border-top:1px solid #2a2a2a;margin-top:16px;padding-top:10px;width:min(86vw,380px)}
 .card h2{font-size:13px;color:#888;font-weight:600;margin:0 0 4px;text-transform:uppercase;letter-spacing:.06em}
 .st{font-size:13px;color:#888;text-align:center;min-height:1.3em}
</style></head><body>
<div class="art" id="art"></div>
<h1 id="ti">YT Music</h1><div class="sub" id="ar">&nbsp;</div>
<div class="bar"><i id="pb"></i></div><div class="t"><span id="el">0:00</span><span id="du">0:00</span></div>
<div class="row">
 <button onclick="cmd('prev')" aria-label="Previous song">&#9198;</button>
 <button class="big" id="pp" onclick="cmd('toggle')" aria-label="Play or pause">&#9654;</button>
 <button onclick="cmd('next')" aria-label="Next song">&#9197;</button>
</div>
<div class="row"><button class="sm" onclick="cmd('like')">&#9829; Like</button></div>
<label>Song volume <input type="range" id="vol" min="0" max="100" onchange="cmd('vol','&v='+this.value)"></label>
<div class="card" id="car"><h2>Car radio (PS5)</h2>
 <div class="row" style="margin:8px 0">
  <button class="sm" onclick="cmd('station_prev')">&#9664; Station</button>
  <button class="sm" onclick="cmd('station_next')">Station &#9654;</button>
 </div>
 <label>Radio volume <input type="range" id="rvol" min="0" max="100" value="35" onchange="cmd('radiovol','&v='+this.value)"></label>
</div>
<div class="st" id="st"></div>
<script>
let now={},t0=0;
const $=id=>document.getElementById(id), mm=s=>{s=Math.max(0,Math.floor(s||0));return Math.floor(s/60)+':'+String(s%60).padStart(2,'0')};
async function cmd(c,extra=''){
  if(navigator.vibrate)navigator.vibrate(15);
  try{const r=await fetch('/api/cmd?c='+c+extra,{method:'POST'});const j=await r.json();if(j.vol!=null)$('vol').value=j.vol}catch(e){}
  poll();
}
async function poll(){
  try{
    const r=await fetch('/api/now',{cache:'no-store'});now=await r.json();t0=Date.now();
    $('ti').textContent=now.title||(now.app?'Nothing playing':'YouTube Music app not reachable');
    $('ar').textContent=[now.artist,now.album].filter(Boolean).join(' · ')||' ';
    $('art').style.backgroundImage=now.image?'url("'+now.image.replace(/"/g,'')+'")':'';
    $('pp').innerHTML=now.paused===false?'&#10074;&#10074;':'&#9654;';
    $('car').style.display=now.ps5?'':'none';
    $('st').textContent=now.on_air?'On air in the car':(now.ps5?'Car radio not on YT Music':'Waiting for the PS5');
  }catch(e){$('st').textContent='Mac not reachable'}
}
function tick(){
  const el=(now.elapsed||0)+(now.paused===false?(Date.now()-t0)/1000:0), d=now.duration||0;
  $('el').textContent=mm(Math.min(el,d||el));$('du').textContent=mm(d);$('pb').style.width=d?Math.min(100,el/d*100)+'%':'0';
}
fetch('/api/cmd?c=getvol',{method:'POST'}).then(r=>r.json()).then(j=>{if(j.vol!=null)$('vol').value=j.vol}).catch(()=>{});
poll();setInterval(poll,2000);setInterval(tick,500);
</script></body></html>
"""


# ---------------------------------------------------------------- HTTP (HTTP/1.0, like Icecast)
def make_handler(radio):
    class H(socketserver.BaseRequestHandler):
        def handle(self):
            s = self.request
            s.settimeout(10)
            data = b""
            while b"\r\n\r\n" not in data and len(data) < 8192:
                b = s.recv(1024)
                if not b:
                    return
                data += b
            head = data.split(b"\r\n\r\n", 1)[0].decode("latin-1").split("\r\n")
            parts = head[0].split(" ")
            path = parts[1].split("?")[0] if len(parts) > 1 else "/"
            hdrs = {k.strip().lower(): v.strip() for k, _, v in (h.partition(":") for h in head[1:])}
            icy = hdrs.get("icy-metadata") == "1"
            addr = self.client_address

            if path == "/status":
                body = json.dumps({
                    "listeners": [{"ip": l.addr[0], "listening": l.listening(), "queued_bytes": l.qbytes}
                                  for l in list(radio.listeners)],
                    "song": radio.ytm.title, "app_paused": radio.ytm.paused,
                    "mp3_bytes_in": radio.bytes_in, "follow": radio.follow,
                    "ip": lan_ip(), "port": PORT,
                }, indent=1).encode()
                s.sendall(b"HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n\r\n" + body)
                return
            # ---- phone remote: a page + two small JSON calls (no Icy header: a browser, not GTA6-FM)
            if path in ("/", "/remote") and not icy and "mozilla" in hdrs.get("user-agent", "").lower():
                body = REMOTE_HTML.encode()
                s.sendall(b"HTTP/1.0 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-cache\r\n"
                          + f"Content-Length: {len(body)}\r\n\r\n".encode() + body)
                return
            if path == "/api/now":
                y = radio.ytm
                sg = y.song or {}
                body = json.dumps({
                    "title": sg.get("title") or "", "artist": sg.get("artist") or "", "album": sg.get("album") or "",
                    "image": sg.get("imageSrc") or "", "paused": y.paused, "elapsed": sg.get("elapsedSeconds") or 0,
                    "duration": sg.get("songDuration") or 0, "app": y.paused is not None,
                    "ps5": bool(radio.ps5_ip), "on_air": any(l.alive for l in list(radio.listeners)),
                }).encode()
                s.sendall(b"HTTP/1.0 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-cache\r\n\r\n" + body)
                return
            if path == "/cover.png":
                png = cover_png((radio.ytm.song or {}).get("imageSrc") or "")
                if not png:
                    s.sendall(b"HTTP/1.0 404 Not Found\r\n\r\n")
                    return
                s.sendall(b"HTTP/1.0 200 OK\r\nContent-Type: image/png\r\nCache-Control: no-cache\r\n"
                          + f"Content-Length: {len(png)}\r\n\r\n".encode() + png)
                return
            if path == "/api/cmd":
                q = dict(p.partition("=")[::2] for p in (parts[1].split("?", 1) + [""])[1].split("&") if p)
                c, y, out = q.get("c", ""), radio.ytm, {"ok": True}
                if c == "toggle": y.toggle()
                elif c == "next": y.next()
                elif c == "prev": y.prev()
                elif c == "like": y.like()
                elif c == "vol": y.set_volume(q.get("v", "50"))
                elif c == "getvol": out["vol"] = y.volume()
                elif c in ("station_next", "station_prev"): radio.ps5_cmd(c.split("_")[1])
                elif c == "radiovol": radio.ps5_cmd("vol " + str(max(0, min(100, int(q.get("v", "35"))))))
                else: out = {"ok": False}
                if c in ("toggle", "next", "prev"):
                    time.sleep(0.3)
                    y.poll()
                s.sendall(b"HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n\r\n" + json.dumps(out).encode())
                return
            if path not in ("/", "/ytm", "/next", "/prev"):
                s.sendall(b"HTTP/1.0 404 Not Found\r\n\r\n")
                return

            log(f"PS5 {addr[0]} tuned in: {path}")
            if path == "/next":
                threading.Thread(target=radio.ytm.next, daemon=True).start()
            elif path == "/prev":
                threading.Thread(target=radio.ytm.prev, daemon=True).start()

            s.settimeout(None)
            # small send buffer: when the PS5 stops reading we notice in seconds, not minutes
            s.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 32 * 1024)
            s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            resp = ("HTTP/1.0 200 OK\r\nContent-Type: audio/mpeg\r\nicy-name: YT Music\r\n"
                    f"icy-br: {BITRATE}\r\nCache-Control: no-cache\r\n")
            if icy:
                resp += f"icy-metaint: {METAINT}\r\n"
            s.sendall((resp + "\r\n").encode())
            l = Listener(s, addr, icy)
            radio.add(l)
            radio.serve_listener(l)

    return H


class Server(socketserver.ThreadingMixIn, socketserver.TCPServer):
    daemon_threads = True
    allow_reuse_address = True


# ---------------------------------------------------------------- audio pipeline
def find_ffmpeg():
    for c in (shutil.which("ffmpeg"), "/opt/homebrew/bin/ffmpeg", "/usr/local/bin/ffmpeg"):
        if c and os.access(c, os.X_OK):
            return c
    return "ffmpeg"


def pipeline(radio, bundle_id, cap_bin, ffmpeg):
    if not os.path.exists(cap_bin):
        sys.exit("ytm-capture is missing: build it with  swiftc -O -swift-version 5 ytm-capture.swift -o ytm-capture")
    import array
    sck = False                     # False: muted Core Audio tap (silent on the Mac); True: ScreenCaptureKit
    while True:
        cap = subprocess.Popen([cap_bin] + (["--sck"] if sck else []) + [bundle_id], stdout=subprocess.PIPE)
        stuck = []
        enc = subprocess.Popen(
            [ffmpeg, "-hide_banner", "-loglevel", "error", "-f", "s16le", "-ar", "48000", "-ac", "2", "-i", "pipe:0",
             "-c:a", "libmp3lame", "-b:a", f"{BITRATE}k", "-ar", "48000", "-f", "mp3", "-id3v2_version", "0",
             "-write_xing", "0", "-flush_packets", "1", "pipe:1"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE)

        def pump(cap=cap, enc=enc):
            # PCM goes through here so a capture stuck on silence can be noticed: if YouTube Music says it is
            # playing but nothing but silence comes for 10 s, the capture is restarted (it attached to an app
            # that was still starting, or to one that quit).
            silent_since = None
            while True:
                b = cap.stdout.read(19200)                      # 0.1 s
                if not b:
                    break
                try:
                    enc.stdin.write(b)
                except OSError:
                    break
                a = array.array("h", b[: len(b) // 2 * 2])
                loud = len(a) and (max(a) > 64 or min(a) < -64)
                playing = radio.ytm.paused is False
                if loud or not playing:
                    silent_since = None
                elif silent_since is None:
                    silent_since = time.time()
                elif time.time() - silent_since > 10:
                    log("capture is silent while YouTube Music plays: restarting the capture")
                    stuck.append(1)
                    cap.kill()
                    break
            try:
                enc.stdin.close()
            except OSError:
                pass

        threading.Thread(target=pump, daemon=True).start()
        while True:
            b = enc.stdout.read1(4096) if hasattr(enc.stdout, "read1") else enc.stdout.read(4096)
            if not b:
                break
            radio.feed(b)
        if stuck:                   # silent: try the other way of recording next time
            sck = not sck
            log("next capture: " + ("ScreenCaptureKit (YouTube Music is heard on the Mac too)" if sck
                                     else "muted process tap"))
        log("audio pipeline ended; restarting in 2 s")
        for p in (cap, enc):
            p.kill()
        time.sleep(2)


def lan_ip():
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("192.0.2.1", 9))          # no packet is sent; picks the LAN interface
        return s.getsockname()[0]
    except OSError:
        return "<this-mac-ip>"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=8010)
    ap.add_argument("--api", default="http://127.0.0.1:26538", help="YouTube Music app API Server address")
    ap.add_argument("--app", default="com.github.th-ch.youtube-music", help="bundle id of the app to capture")
    ap.add_argument("--no-follow", action="store_true", help="don't play/pause the app when the PS5 listens or stops")
    ap.add_argument("--ctl-port", type=int, default=9112, help="GTA6-FM's UDP control port on the PS5")
    ap.add_argument("--stations", action="store_true", help="print the YT Music lines for the PS5's stations.txt and exit")
    ap.add_argument("--data-dir", default=HERE, help="folder for the app's access token (.ytm-token)")
    ap.add_argument("--ffmpeg", default=None, help="path to ffmpeg (default: found on PATH or in Homebrew)")
    ap.add_argument("--capture", default=os.path.join(HERE, "ytm-capture"), help="path to ytm-capture")
    ap.add_argument("--own-group", action="store_true",
                    help="run in its own process group (used by YT Radio.app, which stops the whole group)")
    a = ap.parse_args()
    global PORT, FFMPEG
    PORT = a.port
    FFMPEG = a.ffmpeg or find_ffmpeg()
    if a.own_group:
        os.setpgrp()

    if a.stations:
        ip = lan_ip()
        print(f"# YT Music via ytm-radio on {ip}:{a.port}. GTA6-FM sorts stations by name and starts on the first:\n"
              f"# on \"!1 YT Music\", R1 + D-pad Right = next song, R1 + D-pad Left = previous song.\n"
              f"!1 YT Music=http://{ip}:{a.port}/ytm\n"
              f"!2 YT Music next song=http://{ip}:{a.port}/next\n"
              f"~ YT Music previous song=http://{ip}:{a.port}/prev")
        return

    os.makedirs(a.data_dir, exist_ok=True)
    ytm = YTM(a.api, os.path.join(a.data_dir, ".ytm-token"))
    radio = Radio(ytm, follow=not a.no_follow, ctl_port=a.ctl_port)
    srv = Server(("0.0.0.0", a.port), make_handler(radio))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    threading.Thread(target=radio.follower, daemon=True).start()
    ip = lan_ip()
    log(f"ytm-radio on http://{ip}:{a.port}/ytm   (next: /next, previous: /prev, status: /status)")
    log(f"PHONE REMOTE: open http://{ip}:{a.port}/ on your phone (same Wi-Fi), then Add to Home Screen")
    log("PS5 stations.txt lines:")
    log(f"  !1 YT Music=http://{ip}:{a.port}/ytm")
    log(f"  !2 YT Music next song=http://{ip}:{a.port}/next")
    log(f"  ~ YT Music previous song=http://{ip}:{a.port}/prev")
    try:
        pipeline(radio, a.app, a.capture, FFMPEG)
    except KeyboardInterrupt:
        log("stopped")


if __name__ == "__main__":
    main()
