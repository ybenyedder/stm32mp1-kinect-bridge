# stm32mp1-kinect-bridge

Lightweight, zero-bloat network streaming servers for **Microsoft Kinect v1 (Xbox 360)** and **Sony PlayStation Eye (OV534)** on **STM32MP157 / OpenSTLinux** (and any ARMv7hf Linux board).

No AI UI, no heavy frameworks — just clean raw RGB, 3D millimeter depth, hardware tilt/LED HTTP endpoints, and plug-and-play `systemd` + `udev` setup.

---

## What's Inside

### 1. `kinect-mjpeg` — Standalone C server for Kinect v1 (Xbox 360)
- Single statically-linked ARMv7hf binary (`libfreenect` + `libusb` + `stb_image_write.h`, only `libc` and `libm` required at runtime).
- Streams **320×240 RGB** and **320×240 true millimeter 3D depth** simultaneously (works identically in pitch darkness).
- Minimal HTTP endpoints on port **`8018`** (override with `KINECT_PORT`):

| Endpoint | Description |
|---|---|
| `GET /` | Minimal side-by-side live RGB + Depth viewer |
| `GET /stream` | RGB MJPEG stream (`multipart/x-mixed-replace`) |
| `GET /depth` | 3D depth grayscale MJPEG stream |
| `GET /snapshot.jpg` | Latest RGB JPEG snapshot (`?depth=1` for depth JPEG) |
| `GET /depth.raw` | Raw `320×240` `uint16` little-endian depth buffer in **millimeters** (153,600 bytes) |
| `GET /tilt?deg=0` / `?delta=5` | Motor tilt control (clamped `-30°..+30°`) |
| `GET /led?mode=green` | LED control (`green`, `yellow`, `red`, `blink`, `off`) |
| `GET /health` | JSON status (resolution, luma, tilt angle, frame counters) |

### 2. `ps3eye-cam` — Zero-dependency Python MJPEG server for PlayStation Eye (OV534)
- Uses Python standard library + system `gst-launch-1.0` (`v4l2src` → `jpegenc`) with an automatic stall watchdog.
- Endpoints on port **`8017`** (`PS3EYE_PORT`, `PS3EYE_DEVICE`, `PS3EYE_WIDTH`, `PS3EYE_HEIGHT`, `PS3EYE_FPS`, `PS3EYE_QUALITY`):
  - `GET /`, `GET /stream`, `GET /snapshot.jpg`, `GET /health`
- Includes an optional `ps3eye_proxy.py` TCP keepalive proxy (pure stdlib) for forwarding the stream to another network interface.

### 3. OpenSTLinux 1-Command Installer + `udev` + `systemd`
- `udev/51-kinect-v1.rules` — USB permissions for Kinect v1 (`045e:02ae/02ad/02b0/...`) and PlayStation Eye (`1415:2000`).
- `install-openstlinux.sh` — installs udev rules, binaries/scripts, and systemd units on a clean OpenSTLinux image.

---

## Hardware Requirements

- **Board**: STM32MP157C-DK2 / STM32MP157F-DK2 running official **OpenSTLinux** (glibc ≥ 2.34).
- **Kinect v1 (Xbox 360)**: requires the **12V USB power adapter** (USB port alone cannot power the Kinect camera + tilt motor).
- **PlayStation Eye**: standard USB 2.0 (`gspca_ov534` kernel module enabled in OpenSTLinux).

---

## Quick Install on OpenSTLinux (1 Command)

Run directly on the STM32MP157 board:

```sh
# Install both Kinect v1 and PlayStation Eye services
curl -fsSL https://raw.githubusercontent.com/ybenyedder/stm32mp1-kinect-bridge/main/install-openstlinux.sh | sudo sh
```

Or install only one of them:

```sh
# Kinect v1 only
curl -fsSL https://raw.githubusercontent.com/ybenyedder/stm32mp1-kinect-bridge/main/install-openstlinux.sh | sudo sh -s -- --kinect

# PlayStation Eye only
curl -fsSL https://raw.githubusercontent.com/ybenyedder/stm32mp1-kinect-bridge/main/install-openstlinux.sh | sudo sh -s -- --ps3eye
```

Check service status:

```sh
systemctl status kinect-mjpeg.service
systemctl status ps3eye-cam.service
```

---

## Cross-Compiling `kinect-mjpeg` From Source

Requires **`zig`** (used as a zero-sysroot ARM C cross-compiler), `git`, and `curl`:

```sh
cd kinect-mjpeg

# Build ARMv7hf binary for STM32MP157 -> kinect-mjpeg/build/kinect-mjpeg-armhf
./build-arm.sh

# Or build native host binary -> kinect-mjpeg/build/kinect-mjpeg
TARGET=native ./build-arm.sh
```

`build-arm.sh` automatically fetches pinned revisions of `libfreenect` and `libusb` (`stb_image_write.h` is vendored) into `kinect-mjpeg/third_party/` (gitignored) and statically links them.

---

## Reading Raw 3D Depth in Python

```python
import urllib.request
import numpy as np

raw = urllib.request.urlopen("http://<board-ip>:8018/depth.raw", timeout=3).read()
depth_mm = np.frombuffer(raw, dtype=np.uint16).reshape(240, 320)
valid = (depth_mm >= 450) & (depth_mm <= 4500)
print(f"Median distance: {np.median(depth_mm[valid]) / 1000:.2f} m")
```

---

## Licenses

- This repository's code (`kinect_mjpeg.c`, `ps3eye-cam.py`, `ps3eye_proxy.py`, scripts): **MIT License** ([LICENSE](LICENSE)).
- Third-party libraries fetched at build time by `build-arm.sh`:
  - [OpenKinect/libfreenect](https://github.com/OpenKinect/libfreenect) — Apache-2.0 / GPL-2.0
  - [libusb/libusb](https://github.com/libusb/libusb) — LGPL-2.1
  - [nothings/stb (`stb_image_write.h`, vendored in `kinect-mjpeg/`)](https://github.com/nothings/stb) — MIT / Public Domain
