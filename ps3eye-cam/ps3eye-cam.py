#!/usr/bin/env python3
"""PlayStation Eye (OV534) live MJPEG camera server for STM32MP157 / OpenSTLinux.

Reads /dev/video0 via GStreamer (v4l2src -> jpegenc), keeps the latest JPEG
frame in memory and serves:
  GET /              minimal HTML stream viewer
  GET /stream        multipart/x-mixed-replace MJPEG stream
  GET /snapshot.jpg  latest JPEG snapshot
  GET /health        JSON status

Pure Python stdlib, zero extra Python dependencies (uses system gst-launch-1.0).
"""
from __future__ import annotations

import json
import os
import select
import signal
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

DEVICE = os.environ.get("PS3EYE_DEVICE", "/dev/video0")
WIDTH = int(os.environ.get("PS3EYE_WIDTH", "640"))
HEIGHT = int(os.environ.get("PS3EYE_HEIGHT", "480"))
FPS = int(os.environ.get("PS3EYE_FPS", "15"))
QUALITY = int(os.environ.get("PS3EYE_QUALITY", "75"))
PORT = int(os.environ.get("PS3EYE_PORT", "8017"))
STALL_TIMEOUT_S = float(os.environ.get("PS3EYE_STALL_TIMEOUT_S", "8.0"))

GST_PIPELINE = [
    "gst-launch-1.0", "-q",
    "v4l2src", f"device={DEVICE}",
    "!", f"video/x-raw,width={WIDTH},height={HEIGHT},framerate={FPS}/1",
    "!", "videoconvert",
    "!", "jpegenc", f"quality={QUALITY}",
    "!", "fdsink", "fd=1",
]

_lock = threading.Condition()
_latest: bytes | None = None
_frame_id = 0
_frame_times: list[float] = []
_stop_ev = threading.Event()


def _camera_reader() -> None:
    global _latest, _frame_id
    while not _stop_ev.is_set():
        proc = None
        err_lines: list[str] = []
        try:
            proc = subprocess.Popen(
                GST_PIPELINE,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                bufsize=0,
            )
            print(f"[ps3eye-cam] gst pipeline started pid={proc.pid}", flush=True)
            assert proc.stdout is not None and proc.stderr is not None

            def _drain_err(stream) -> None:
                try:
                    for line in iter(stream.readline, b""):
                        txt = line.decode("utf-8", "replace").strip()
                        if txt:
                            err_lines.append(txt)
                            del err_lines[:-5]
                except Exception:
                    pass

            threading.Thread(target=_drain_err, args=(proc.stderr,), daemon=True).start()
            buf = bytearray()
            while not _stop_ev.is_set():
                ready, _, _ = select.select([proc.stdout], [], [], STALL_TIMEOUT_S)
                if not ready:
                    print(
                        f"[ps3eye-cam] stall watchdog: no frame data for {STALL_TIMEOUT_S:.0f}s, restarting gst",
                        flush=True,
                    )
                    break
                chunk = os.read(proc.stdout.fileno(), 65536)
                if not chunk:
                    break
                buf.extend(chunk)
                while True:
                    start = buf.find(b"\xff\xd8")
                    if start < 0:
                        if len(buf) > 1:
                            del buf[:-1]
                        break
                    end = buf.find(b"\xff\xd9", start + 2)
                    if end < 0:
                        if start > 0:
                            del buf[:start]
                        break
                    jpeg = bytes(buf[start:end + 2])
                    del buf[:end + 2]
                    now = time.time()
                    with _lock:
                        _latest = jpeg
                        _frame_id += 1
                        _frame_times.append(now)
                        if len(_frame_times) > 120:
                            del _frame_times[:-120]
                        _lock.notify_all()
        except Exception as exc:
            print(f"[ps3eye-cam] reader error: {exc}", flush=True)
        finally:
            if proc is not None:
                try:
                    proc.kill()
                    proc.wait(timeout=2)
                    print(
                        f"[ps3eye-cam] gst exited rc={proc.returncode} err={err_lines[-3:]}",
                        flush=True,
                    )
                except Exception:
                    pass
        if not _stop_ev.is_set():
            time.sleep(1.0)


def _stats() -> dict:
    with _lock:
        now = time.time()
        recent = [t for t in _frame_times if now - t <= 5.0]
        fps = (len(recent) - 1) / (recent[-1] - recent[0]) if len(recent) >= 2 else 0.0
        age = (now - _frame_times[-1]) if _frame_times else None
        return {
            "status": "ok" if _latest is not None else "starting",
            "device": DEVICE,
            "width": WIDTH,
            "height": HEIGHT,
            "fps": round(fps, 1),
            "frames": _frame_id,
            "last_frame_age_s": round(age, 2) if age is not None else None,
            "stream_path": "/stream",
            "snapshot_path": "/snapshot.jpg",
        }


INDEX_HTML = """<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>PlayStation Eye (OV534) — Live Stream</title>
<style>
  html,body{margin:0;height:100%;background:#0a0d14;color:#e2e8f0;font-family:system-ui,sans-serif}
  .wrap{display:flex;flex-direction:column;align-items:center;justify-content:center;min-height:100%;gap:12px;padding:16px;box-sizing:border-box}
  h1{font-size:16px;font-weight:600;color:#cbd5e1;margin:0}
  img{max-width:100%;max-height:80vh;border-radius:8px;border:1px solid #1e293b;background:#000}
  .meta{font-size:12px;color:#94a3b8;display:flex;gap:14px;flex-wrap:wrap;justify-content:center}
  a{color:#7dd3fc;text-decoration:none} a:hover{text-decoration:underline}
</style></head><body><div class="wrap">
<h1>PlayStation Eye (OV534)</h1>
<img src="/stream" alt="Live stream">
<div class="meta"><span id="st">Connecting...</span><a href="/snapshot.jpg">snapshot.jpg</a><a href="/health">health</a></div>
</div>
<script>
const st = document.getElementById('st');
async function poll(){
  try{
    const r = await fetch('/health', {cache:'no-store'});
    const j = await r.json();
    st.textContent = `${j.width}x${j.height} · ${j.fps} fps · #${j.frames}`;
  }catch(e){ st.textContent = 'Offline'; }
}
poll(); setInterval(poll, 2000);
</script>
</body></html>
"""


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt: str, *args) -> None:
        if self.path not in ("/health", "/stream"):
            print(f"[ps3eye-cam] {self.address_string()} {fmt % args}", flush=True)

    def _send(self, code: int, ctype: str, body: bytes) -> None:
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_GET(self) -> None:  # noqa: N802
        path = self.path.split("?", 1)[0]
        if path in ("/", "/index.html"):
            self._send(200, "text/html; charset=utf-8", INDEX_HTML.encode("utf-8"))
            return
        if path == "/health":
            self._send(200, "application/json", json.dumps(_stats()).encode("utf-8"))
            return
        if path in ("/snapshot.jpg", "/snapshot", "/jpg"):
            deadline = time.time() + 3.0
            with _lock:
                while _latest is None and time.time() < deadline:
                    _lock.wait(0.25)
                frame = _latest
            if frame is None:
                self._send(503, "text/plain", b"camera starting")
                return
            self._send(200, "image/jpeg", frame)
            return
        if path == "/stream":
            self.send_response(200)
            self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=frame")
            self.send_header("Cache-Control", "no-cache, no-store, must-revalidate")
            self.send_header("Pragma", "no-cache")
            self.send_header("Connection", "close")
            self.send_header("Access-Control-Allow-Origin", "*")
            self.end_headers()
            last_id = -1
            try:
                while not _stop_ev.is_set():
                    with _lock:
                        while _frame_id == last_id and not _stop_ev.is_set():
                            if not _lock.wait(2.0):
                                break
                        frame = _latest
                        last_id = _frame_id
                    if frame is None:
                        time.sleep(0.1)
                        continue
                    header = (
                        b"--frame\r\nContent-Type: image/jpeg\r\n"
                        + f"Content-Length: {len(frame)}\r\n\r\n".encode()
                    )
                    self.wfile.write(header)
                    self.wfile.write(frame)
                    self.wfile.write(b"\r\n")
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError, OSError):
                return
            return
        self._send(404, "text/plain", b"not found")


class Server(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def main() -> int:
    threading.Thread(target=_camera_reader, daemon=True).start()
    srv = Server(("0.0.0.0", PORT), Handler)

    def _on_sig(_sig, _frame) -> None:
        _stop_ev.set()
        threading.Thread(target=srv.shutdown, daemon=True).start()

    signal.signal(signal.SIGTERM, _on_sig)
    signal.signal(signal.SIGINT, _on_sig)

    print(f"[ps3eye-cam] Listening on http://0.0.0.0:{PORT} ({DEVICE} {WIDTH}x{HEIGHT}@{FPS}fps)", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        _stop_ev.set()
        srv.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
