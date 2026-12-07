#!/usr/bin/env python3
"""camlab web interface: live view + pan/tilt for the YIIOT CB201 running the camlab SD firmware.

Browsers can't play RTSP, so this server pulls the camera's RTSP stream with ffmpeg,
re-encodes it to MJPEG and serves it to any number of viewers. Camera control requests are
forwarded to the camera's whitelisted /cgi-bin/ctl endpoint.

Usage:  python3 server.py [--camera 10.0.0.140] [--port 8090] [--bind 0.0.0.0]
Needs:  Python 3.8+, ffmpeg on PATH. No third-party packages.
"""
import argparse
import json
import subprocess
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

STATIC = Path(__file__).resolve().parent / "static"
JSON = "application/json"
DIRS = ("left", "right", "up", "down")
ON_OFF = ("on", "off")
DAY_NIGHT = ("day", "night")


def _int_in(lo, hi):
    def check(v):
        return v.isdigit() and lo <= int(v) <= hi
    return check


# Camera API (camd) commands this server will forward, with a validator per parameter.
CAM_CMDS = {
    "status": {},
    "stop": {},
    "move": {"dir": lambda v: v in DIRS},
    "step": {"dir": lambda v: v in DIRS, "deg": _int_in(1, 90)},
    "speed": {"v": _int_in(1, 200)},
    "light": {"v": lambda v: v in ON_OFF or _int_in(0, 100)(v)},
    "irled": {"v": lambda v: v in ON_OFF},
    "filter": {"v": lambda v: v in DAY_NIGHT},
    "mode": {"v": lambda v: v in DAY_NIGHT},
    "flip": {"v": lambda v: v in ("0", "1")},
}
BOUNDARY = "camlabframe"
IDLE_STOP_SECONDS = 20


class StreamHub:
    """One ffmpeg process per quality, shared by all viewers; started on demand, stopped when idle."""

    def __init__(self, name, rtsp_url, fps, width):
        self.name, self.rtsp_url, self.fps, self.width = name, rtsp_url, fps, width
        self.cond = threading.Condition()
        self.frame = None          # latest JPEG bytes
        self.seq = 0               # increments per frame
        self.viewers = 0
        self.last_wanted = 0.0
        self.proc = None
        self.thread = None
        self.error = ""
        self.frame_times = []

    # --- lifecycle -------------------------------------------------------------------
    def want(self):
        with self.cond:
            self.last_wanted = time.time()
            if self.thread is None or not self.thread.is_alive():
                self.thread = threading.Thread(target=self._run, name=f"hub-{self.name}", daemon=True)
                self.thread.start()

    def _idle(self):
        return self.viewers == 0 and time.time() - self.last_wanted > IDLE_STOP_SECONDS

    def _run(self):
        backoff = 1
        while not self._idle():
            cmd = [
                "ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin",
                "-rtsp_transport", "tcp", "-timeout", "5000000",
                "-i", self.rtsp_url, "-an",
                # Always output 16:9: the camera's small stream is 640x480 (the full 16:9 view squeezed
                # to 4:3 - the only sub-stream size its scaler handles cleanly), so stretch it back.
                "-vf", f"fps={self.fps},scale={self.width}:{self.width * 9 // 16},setsar=1",
                "-q:v", "5", "-f", "mjpeg", "pipe:1",
            ]
            try:
                proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            except FileNotFoundError:
                self.error = "ffmpeg not found on PATH"
                return
            self.proc = proc
            # Use the local `proc` from here on: stop_streams() may clear self.proc from another thread.
            got_frame = self._pump(proc)
            self._kill()
            try:
                err = proc.stderr.read().decode("utf-8", "replace").strip()
            except (OSError, ValueError):
                err = ""
            if self._idle():
                break
            self.error = err.splitlines()[-1] if err else "stream ended"
            backoff = 1 if got_frame else min(backoff * 2, 15)
            time.sleep(backoff)
        self._kill()
        with self.cond:
            self.frame = None
            self.cond.notify_all()

    def _pump(self, proc):
        """Split ffmpeg's concatenated JPEG output into frames."""
        buf = b""
        got = False
        while True:
            if self._idle():
                return got
            chunk = proc.stdout.read1(65536) if hasattr(proc.stdout, "read1") else proc.stdout.read(65536)
            if not chunk:
                return got
            buf += chunk
            while True:
                start = buf.find(b"\xff\xd8")
                end = buf.find(b"\xff\xd9", start + 2) if start != -1 else -1
                if start == -1 or end == -1:
                    if start > 0:
                        buf = buf[start:]
                    break
                jpg, buf = buf[start:end + 2], buf[end + 2:]
                got = True
                now = time.time()
                with self.cond:
                    self.frame = jpg
                    self.seq += 1
                    self.error = ""
                    self.frame_times = [t for t in self.frame_times if now - t < 5] + [now]
                    self.cond.notify_all()

    def _kill(self):
        p, self.proc = self.proc, None
        if p and p.poll() is None:
            p.terminate()
            try:
                p.wait(timeout=3)
            except subprocess.TimeoutExpired:
                p.kill()

    # --- consumers -------------------------------------------------------------------
    def next_frame(self, after_seq, timeout=10.0):
        with self.cond:
            self.cond.wait_for(lambda: self.seq != after_seq and self.frame is not None, timeout=timeout)
            return self.seq, self.frame

    def stats(self):
        with self.cond:
            n = len(self.frame_times)
            span = self.frame_times[-1] - self.frame_times[0] if n > 1 else 0
            return {
                "running": self.thread is not None and self.thread.is_alive(),
                "viewers": self.viewers,
                "fps": round((n - 1) / span, 1) if span > 0 else 0.0,
                "error": self.error,
            }


class Handler(BaseHTTPRequestHandler):
    server_version = "camlab/1.0"
    hubs = {}
    camera = ""

    def log_message(self, fmt, *args):  # quieter log: skip the high-volume stream/status lines
        if "/stream.mjpg" in self.path or "/api/status" in self.path:
            return
        super().log_message(fmt, *args)

    def _send(self, code, body, ctype="text/plain; charset=utf-8", extra=None):
        data = body if isinstance(body, bytes) else body.encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        url = urllib.parse.urlsplit(self.path)
        q = urllib.parse.parse_qs(url.query)
        route = url.path
        if route == "/stream.mjpg":
            return self._stream(q.get("q", ["sd"])[0])
        if route == "/snapshot.jpg":
            return self._snapshot(q.get("q", ["hd"])[0])
        if route == "/api/status":
            return self._status()
        if route == "/":
            route = "/index.html"
        return self._static(route)

    def do_POST(self):
        url = urllib.parse.urlsplit(self.path)
        if url.path == "/api/ctl":
            q = {k: v[0] for k, v in urllib.parse.parse_qs(url.query).items()}
            return self._ctl(q)
        self._send(HTTPStatus.NOT_FOUND, "not found")

    # --- routes ----------------------------------------------------------------------
    def _static(self, route):
        path = (STATIC / route.lstrip("/")).resolve()
        if STATIC not in path.parents or not path.is_file():
            return self._send(HTTPStatus.NOT_FOUND, "not found")
        ctype = {".html": "text/html; charset=utf-8", ".js": "text/javascript; charset=utf-8",
                 ".css": "text/css; charset=utf-8", ".svg": "image/svg+xml"}.get(path.suffix, "application/octet-stream")
        self._send(HTTPStatus.OK, path.read_bytes(), ctype)

    def _hub(self, q):
        return self.hubs.get(q) or self.hubs["sd"]

    def _stream(self, q):
        hub = self._hub(q)
        hub.want()
        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", f"multipart/x-mixed-replace; boundary={BOUNDARY}")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Connection", "close")
        self.end_headers()
        with hub.cond:
            hub.viewers += 1
        seq = -1
        try:
            while True:
                hub.want()
                new_seq, frame = hub.next_frame(seq)
                if frame is None or new_seq == seq:
                    continue  # no frame yet; keep waiting (client sees "connecting")
                seq = new_seq
                self.wfile.write(
                    f"--{BOUNDARY}\r\nContent-Type: image/jpeg\r\nContent-Length: {len(frame)}\r\n\r\n".encode()
                    + frame + b"\r\n")
                self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, TimeoutError):
            pass
        finally:
            with hub.cond:
                hub.viewers -= 1
                hub.last_wanted = time.time()

    def _snapshot(self, q):
        hub = self._hub(q)
        hub.want()
        _, frame = hub.next_frame(-1, timeout=15)
        if frame is None:
            return self._send(HTTPStatus.SERVICE_UNAVAILABLE, "no frame from camera yet")
        name = time.strftime("camlab-%Y%m%d-%H%M%S.jpg")
        self._send(HTTPStatus.OK, frame, "image/jpeg", {"Content-Disposition": f'inline; filename="{name}"'})

    def _camera_call(self, params, timeout=5):
        """Call camd's /api with already-validated parameters; returns (http_status, dict)."""
        url = f"http://{self.camera}:8080/api?{urllib.parse.urlencode(params)}"
        try:
            with urllib.request.urlopen(url, timeout=timeout) as r:
                return r.status, json.loads(r.read())
        except urllib.error.HTTPError as e:  # camd answers 400 with a JSON error
            try:
                return e.code, json.loads(e.read())
            except ValueError:
                return e.code, {"ok": False, "error": f"camera returned {e.code}"}

    def _ctl(self, q):
        cmd = q.get("cmd", "")
        spec = CAM_CMDS.get(cmd)
        if spec is None:
            return self._send(HTTPStatus.BAD_REQUEST, json.dumps({"ok": False, "error": "unknown command"}), JSON)
        params = {"cmd": cmd}
        for name, valid in spec.items():
            v = q.get(name, "")
            if not valid(v):
                return self._send(HTTPStatus.BAD_REQUEST, json.dumps({"ok": False, "error": f"bad {name}"}), JSON)
            params[name] = v
        try:
            code, body = self._camera_call(params)
        except (OSError, ValueError) as e:  # OSError includes URLError and timeouts
            return self._send(HTTPStatus.BAD_GATEWAY, json.dumps({"ok": False, "error": str(e)}), JSON)
        self._send(HTTPStatus.OK if code == 200 else HTTPStatus.BAD_GATEWAY, json.dumps(body), JSON)

    def _status(self):
        try:
            _, cam = self._camera_call({"cmd": "status"}, timeout=3)
            cam["reachable"] = bool(cam.get("ok"))
        except (OSError, ValueError) as e:
            cam = {"reachable": False, "error": str(e)}
        body = {"camera": cam, "streams": {k: h.stats() for k, h in self.hubs.items()}, "camera_ip": self.camera}
        self._send(HTTPStatus.OK, json.dumps(body), JSON)


def make_server(camera="10.0.0.140", port=8090, bind="127.0.0.1", sd_fps=15, hd_fps=15):
    """Build the HTTP server (not started). port=0 picks a free port: see srv.server_address."""
    Handler.camera = camera
    Handler.hubs = {
        "sd": StreamHub("sd", f"rtsp://{camera}:554/vs1", sd_fps, 640),
        "hd": StreamHub("hd", f"rtsp://{camera}:554/vs0", hd_fps, 1280),
    }
    srv = ThreadingHTTPServer((bind, port), Handler)
    srv.daemon_threads = True
    return srv


def stop_streams():
    """Stop any running ffmpeg processes (call on shutdown)."""
    for hub in Handler.hubs.values():
        hub.last_wanted = 0
        hub.viewers = 0
        hub._kill()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--camera", default="10.0.0.140", help="camera IP (default 10.0.0.140)")
    ap.add_argument("--port", type=int, default=8090)
    ap.add_argument("--bind", default="127.0.0.1", help="address to listen on (0.0.0.0 = whole network)")
    ap.add_argument("--sd-fps", type=int, default=15)
    ap.add_argument("--hd-fps", type=int, default=15)
    a = ap.parse_args()

    srv = make_server(a.camera, a.port, a.bind, a.sd_fps, a.hd_fps)
    print(f"camlab web UI on http://{a.bind}:{srv.server_address[1]}/  (camera {a.camera})", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        stop_streams()


if __name__ == "__main__":
    main()
