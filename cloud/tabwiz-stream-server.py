#!/usr/bin/env python3
"""TabWizDE stream server: a computer's (or a Google Colab session's) programs on the tablet as apps.

Runs on: Google Colab (a virtual screen, programs installed with apt, its GPU encodes the picture),
a Linux PC with X11, or Windows. (A Linux PC on Wayland - Fedora GNOME - gives no screen to ffmpeg: use the
"PC (Remote Desktop)" mode of Power Cloud with GNOME's own Remote Desktop instead.)

The picture: H.264 (baseline, zero latency: the tablet's two cores decode it) in MPEG-TS over HTTP, 20-60 fps,
the size of the tablet's window. The touches and keys come back as small HTTP posts (xdotool / pynput).
Over the Internet: a Cloudflare quick tunnel (no account); the tablet finds it with a short pairing code
(ntfy.sh), or the address is typed in.

    python3 tabwiz-stream-server.py [--colab] [--port 8722] [--no-tunnel]
"""
import argparse, base64, glob, json, os, platform, random, re, secrets, shutil, signal, string, subprocess, sys, threading, time, urllib.request
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
from urllib.parse import urlparse, parse_qs

WIN = platform.system() == "Windows"
ap = argparse.ArgumentParser()
ap.add_argument("--colab", action="store_true", help="a virtual screen (Xvfb) and apt installs (Google Colab)")
ap.add_argument("--port", type=int, default=8722)
ap.add_argument("--no-tunnel", action="store_true", help="only the local network, no Cloudflare tunnel")
ap.add_argument("--size", default="1280x752")
A = ap.parse_args()
TOKEN = secrets.token_urlsafe(12)
DISPLAY = ":1" if A.colab else os.environ.get("DISPLAY", ":0")
W, H = (int(v) for v in A.size.split("x"))
STATE = {"xvfb": None, "apps": {}, "front": None, "log": []}

def log(*a):
    s = " ".join(str(x) for x in a); print(s, flush=True); STATE["log"] = (STATE["log"] + [s])[-200:]

def sh(cmd, **kw):
    return subprocess.run(cmd, shell=True, capture_output=True, text=True, **kw)

# ------------------------------------------------------------------ the screen (Colab: a virtual one)
def start_screen():
    if not A.colab: return
    if not shutil.which("Xvfb"):
        log("installing the virtual screen, ffmpeg, xdotool (one minute)...")
        sh("apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq xvfb xdotool ffmpeg openbox pulseaudio x11-utils "
           "xdg-utils dbus-x11 fonts-noto fonts-noto-color-emoji >/dev/null")
    STATE["xvfb"] = subprocess.Popen(["Xvfb", DISPLAY, "-screen", "0", f"{W}x{H}x24", "-nolisten", "tcp"], stderr=subprocess.DEVNULL)
    os.environ["DISPLAY"] = DISPLAY
    time.sleep(1.5)
    subprocess.Popen(["openbox"], stderr=subprocess.DEVNULL)                       # every window full size, no title bars
    os.makedirs(os.path.expanduser("~/.config/openbox"), exist_ok=True)
    with open(os.path.expanduser("~/.config/openbox/rc.xml"), "w") as f:
        f.write('<?xml version="1.0"?><openbox_config xmlns="http://openbox.org/3.4/rc"><applications><application class="*">'
                '<decor>no</decor><maximized>yes</maximized></application></applications></openbox_config>')
    sh("openbox --reconfigure")
    sh("pulseaudio -D --exit-idle-time=-1 --system=false 2>/dev/null; pactl load-module module-null-sink sink_name=tabwiz 2>/dev/null; pactl set-default-sink tabwiz 2>/dev/null")
    log("virtual screen", DISPLAY, f"{W}x{H}")

# ------------------------------------------------------------------ the picture
def encoder(kbps, fps):
    gpu = shutil.which("nvidia-smi") and "h264_nvenc" in sh("ffmpeg -hide_banner -encoders").stdout
    if gpu:   # Colab's GPU: almost no processor time per frame
        return ["-c:v", "h264_nvenc", "-preset", "p1", "-tune", "ull", "-profile:v", "baseline", "-zerolatency", "1", "-rc", "cbr",
                "-b:v", f"{kbps}k", "-maxrate", f"{kbps}k", "-bufsize", f"{kbps // 2}k", "-g", str(fps * 2), "-bf", "0"]
    return ["-c:v", "libx264", "-preset", "ultrafast", "-tune", "zerolatency", "-profile:v", "baseline", "-b:v", f"{kbps}k",
            "-maxrate", f"{kbps}k", "-bufsize", f"{kbps // 2}k", "-g", str(fps * 2), "-bf", "0", "-x264-params", "slice-max-size=1400"]

def grab(fps, w, h):
    if WIN:
        return ["-f", "gdigrab", "-framerate", str(fps), "-draw_mouse", "1", "-i", "desktop"]
    return ["-f", "x11grab", "-framerate", str(fps), "-draw_mouse", "1", "-i", os.environ.get("DISPLAY", DISPLAY)]

def audio_in():
    if WIN or not shutil.which("pactl") or sh("pactl info").returncode: return []
    src = "tabwiz.monitor" if A.colab else "@DEFAULT_MONITOR@"
    return ["-f", "pulse", "-fragment_size", "1024", "-i", src]

# ------------------------------------------------------------------ input (xdotool / pynput)
_pyn = None
def inp(ev):
    t = ev.get("t")
    if WIN:
        global _pyn
        if _pyn is None:
            from pynput import mouse, keyboard
            _pyn = (mouse.Controller(), keyboard.Controller(), mouse.Button, keyboard.Key)
        m, k, B, K = _pyn
        if t in ("m", "d", "u"): m.position = (int(ev["x"]), int(ev["y"]))
        if t == "d": m.press(B.right if ev.get("b") == 3 else B.left)
        if t == "u": m.release(B.right if ev.get("b") == 3 else B.left)
        if t == "w": m.scroll(0, int(ev.get("dy", 0)))
        if t == "text": k.type(ev["s"])
        if t == "k":
            key = getattr(K, ev["key"].lower(), None) or ev["key"]
            (k.press if ev.get("down", True) else k.release)(key)
        return
    env = dict(os.environ, DISPLAY=os.environ.get("DISPLAY", DISPLAY))
    if t == "m": subprocess.run(["xdotool", "mousemove", str(int(ev["x"])), str(int(ev["y"]))], env=env)
    elif t in ("d", "u"):
        subprocess.run(["xdotool", "mousemove", str(int(ev["x"])), str(int(ev["y"])), "mousedown" if t == "d" else "mouseup", str(ev.get("b", 1))], env=env)
    elif t == "w": subprocess.run(["xdotool", "click", "--repeat", str(abs(int(ev["dy"]))), "4" if ev["dy"] > 0 else "5"], env=env)
    elif t == "text": subprocess.run(["xdotool", "type", "--delay", "8", ev["s"]], env=env)
    elif t == "k": subprocess.run(["xdotool", "keydown" if ev.get("down", True) else "keyup", ev["key"]], env=env)

# ------------------------------------------------------------------ programs
CATALOG = [  # (apt package, name) installed in the Colab session on request
    ("gimp", "GIMP"), ("inkscape", "Inkscape"), ("libreoffice", "LibreOffice"), ("blender", "Blender"), ("krita", "Krita"),
    ("audacity", "Audacity"), ("kdenlive", "Kdenlive"), ("chromium-browser", "Chromium"), ("firefox", "Firefox"), ("code", "VS Code"),
    ("thunderbird", "Thunderbird"), ("vlc", "VLC"), ("freecad", "FreeCAD"), ("kicad", "KiCad"), ("octave", "GNU Octave"),
    ("xfce4-terminal", "Terminal"), ("thunar", "Files"), ("obs-studio", "OBS Studio"), ("darktable", "darktable"), ("musescore3", "MuseScore")]

def icon_b64(name):
    for p in glob.glob(f"/usr/share/icons/hicolor/128x128/apps/{name}.png") + glob.glob(f"/usr/share/icons/hicolor/*/apps/{name}.png") + \
             glob.glob(f"/usr/share/pixmaps/{name}.png"):
        try: return base64.b64encode(open(p, "rb").read()).decode()
        except OSError: pass
    return ""

def apps():
    out = []
    for d in glob.glob("/usr/share/applications/*.desktop"):
        try: t = open(d, encoding="utf-8", errors="ignore").read()
        except OSError: continue
        if re.search(r"^NoDisplay=true", t, re.M) or "[Desktop Entry]" not in t: continue
        n = re.search(r"^Name=(.+)$", t, re.M); e = re.search(r"^Exec=(.+)$", t, re.M); ic = re.search(r"^Icon=(.+)$", t, re.M)
        if not (n and e) or re.search(r"^Terminal=true", t, re.M): continue
        out.append({"id": os.path.basename(d)[:-8], "name": n.group(1), "exec": re.sub(r"%[a-zA-Z]", "", e.group(1)).strip(),
                    "icon": icon_b64(ic.group(1).strip()) if ic else ""})
    return sorted(out, key=lambda a: a["name"].lower())

def launch(aid):
    for a in apps():
        if a["id"] == aid:
            subprocess.Popen(a["exec"], shell=True, env=dict(os.environ, DISPLAY=os.environ.get("DISPLAY", DISPLAY)), start_new_session=True)
            STATE["front"] = aid; log("started", a["name"]); return True
    return False

def install(pkg):
    if not A.colab: return "Installing works in the Colab session only"
    if pkg == "code":
        r = sh("wget -qO /tmp/code.deb 'https://code.visualstudio.com/sha/download?build=stable&os=linux-deb-x64' && apt-get install -y -qq /tmp/code.deb")
    else:
        r = sh(f"DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends {pkg}")
    return "ok" if r.returncode == 0 else (r.stderr or r.stdout)[-400:]

# ------------------------------------------------------------------ HTTP
class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def ok(self, q): return q.get("token", [""])[0] == TOKEN
    def js(self, obj, code=200):
        b = json.dumps(obj).encode(); self.send_response(code); self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(b))); self.end_headers(); self.wfile.write(b)
    def do_GET(self):
        u = urlparse(self.path); q = parse_qs(u.query)
        if not self.ok(q): return self.js({"error": "wrong token"}, 403)
        if u.path == "/hello": return self.js({"name": platform.node(), "colab": A.colab, "gpu": bool(shutil.which("nvidia-smi")), "size": [W, H]})
        if u.path == "/apps": return self.js({"apps": apps(), "catalog": [{"pkg": p, "name": n} for p, n in CATALOG]})
        if u.path == "/video.ts": return self.video(q)
        return self.js({"error": "not found"}, 404)
    def do_POST(self):
        u = urlparse(self.path); q = parse_qs(u.query)
        if not self.ok(q): return self.js({"error": "wrong token"}, 403)
        n = int(self.headers.get("Content-Length", 0)); body = json.loads(self.rfile.read(n) or b"{}")
        if u.path == "/input":
            for ev in body.get("ev", []):
                try: inp(ev)
                except Exception as e: log("input:", e)
            return self.js({"ok": True})
        if u.path == "/launch": return self.js({"ok": launch(body.get("id", ""))})
        if u.path == "/install": return self.js({"result": install(re.sub(r"[^a-z0-9.+-]", "", body.get("pkg", "")))})
        return self.js({"error": "not found"}, 404)
    def video(self, q):
        fps = max(10, min(60, int(q.get("fps", ["30"])[0]))); kbps = max(300, min(20000, int(q.get("kbps", ["3000"])[0])))
        w = int(q.get("w", [W])[0]) // 2 * 2; h = int(q.get("h", [H])[0]) // 2 * 2
        au = audio_in() if q.get("audio", ["1"])[0] == "1" else []
        cmd = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-fflags", "nobuffer", "-probesize", "32", *grab(fps, w, h), *au,
               "-vf", f"scale={w}:{h}:flags=fast_bilinear,format=yuv420p", *encoder(kbps, fps)]
        if au: cmd += ["-c:a", "aac", "-b:a", "96k", "-ac", "2"]
        cmd += ["-flush_packets", "1", "-muxdelay", "0", "-f", "mpegts", "pipe:1"]
        log(f"picture: {w}x{h} {fps} fps {kbps} kb/s", "GPU" if "h264_nvenc" in cmd else "CPU", "+ sound" if au else "")
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, bufsize=0)
        self.send_response(200); self.send_header("Content-Type", "video/mp2t"); self.send_header("Cache-Control", "no-cache")
        self.send_header("Transfer-Encoding", "chunked"); self.end_headers()
        try:
            while True:
                b = p.stdout.read(16384)
                if not b: break
                self.wfile.write(b"%x\r\n" % len(b) + b + b"\r\n"); self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError): pass
        finally: p.kill()

# ------------------------------------------------------------------ the tunnel and the pairing code
def tunnel(port):
    exe = shutil.which("cloudflared") or "/tmp/cloudflared"
    if not os.path.exists(exe):
        arch = {"x86_64": "amd64", "AMD64": "amd64", "aarch64": "arm64"}.get(platform.machine(), "amd64")
        url = f"https://github.com/cloudflare/cloudflared/releases/latest/download/cloudflared-{'windows' if WIN else 'linux'}-{arch}{'.exe' if WIN else ''}"
        urllib.request.urlretrieve(url, exe); os.chmod(exe, 0o755)
    p = subprocess.Popen([exe, "tunnel", "--no-autoupdate", "--url", f"http://127.0.0.1:{port}"], stderr=subprocess.PIPE, text=True)
    for line in p.stderr:
        m = re.search(r"https://[a-z0-9-]+\.trycloudflare\.com", line)
        if m: return m.group(0)
    return None

def pair(url):
    code = "".join(random.choice("ABCDEFGHJKLMNPQRSTUVWXYZ23456789") for _ in range(8))
    try:
        urllib.request.urlopen(urllib.request.Request(f"https://ntfy.sh/tabwiz-{code}", data=json.dumps({"url": url, "token": TOKEN}).encode(),
                                                      headers={"Cache": "yes", "X-Tags": "tabwiz"}), timeout=15)
        return code
    except Exception as e:
        log("pairing code not available:", e); return None

if __name__ == "__main__":
    start_screen()
    srv = ThreadingHTTPServer(("0.0.0.0", A.port), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    lan = sh("hostname -I").stdout.split()[0] if not WIN and sh("hostname -I").stdout.strip() else "this-pc"
    print("\n" + "=" * 60)
    print(f" On the same Wi-Fi:  http://{lan}:{A.port}   token: {TOKEN}")
    if not A.no_tunnel:
        url = tunnel(A.port)
        if url:
            code = pair(url)
            print(f" Over the Internet:  {url}   token: {TOKEN}")
            if code: print(f"\n   >>> Power Cloud pairing code:  {code}  <<<\n   (type it in Power Cloud on the tablet)")
    print("=" * 60 + "\n Keep this running. Stop: Ctrl+C (Colab: the stop button).", flush=True)
    try:
        while True: time.sleep(3600)
    except KeyboardInterrupt:
        pass
