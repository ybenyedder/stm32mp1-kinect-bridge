#!/usr/bin/env sh
# 1-command installer for STM32MP157 / OpenSTLinux
# Installs udev rules, kinect-mjpeg ARM binary, ps3eye-cam.py, and systemd services.
#
# Usage:
#   sudo sh install-openstlinux.sh [--kinect | --ps3eye | --all]
#   curl -fsSL https://raw.githubusercontent.com/ybenyedder/stm32mp1-kinect-bridge/main/install-openstlinux.sh | sudo sh
set -eu

REPO="${REPO:-ybenyedder/stm32mp1-kinect-bridge}"
BRANCH="${BRANCH:-main}"
RELEASE_TAG="${RELEASE_TAG:-latest}"
RAW_BASE="https://raw.githubusercontent.com/${REPO}/${BRANCH}"

INSTALL_KINECT=1
INSTALL_PS3EYE=1

for arg in "$@"; do
    case "$arg" in
        --kinect) INSTALL_KINECT=1; INSTALL_PS3EYE=0 ;;
        --ps3eye) INSTALL_KINECT=0; INSTALL_PS3EYE=1 ;;
        --all)    INSTALL_KINECT=1; INSTALL_PS3EYE=1 ;;
        -h|--help)
            echo "Usage: $0 [--kinect | --ps3eye | --all]"
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            exit 1
            ;;
    esac
done

if [ "$(id -u)" -ne 0 ]; then
    echo "Error: run this installer as root (e.g. sudo sh $0)" >&2
    exit 1
fi

SCRIPT_DIR=""
if [ -n "${0:-}" ] && [ -f "$0" ]; then
    SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
fi

fetch_file() {
    local_rel="$1"
    dest="$2"
    if [ -n "${SCRIPT_DIR}" ] && [ -f "${SCRIPT_DIR}/${local_rel}" ]; then
        cp "${SCRIPT_DIR}/${local_rel}" "${dest}"
    else
        curl -fsSL "${RAW_BASE}/${local_rel}" -o "${dest}"
    fi
}

echo "[install] Installing udev rules..."
mkdir -p /etc/udev/rules.d /usr/local/bin /etc/systemd/system
fetch_file "udev/51-kinect-v1.rules" "/etc/udev/rules.d/51-kinect-v1.rules"
if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules || true
    udevadm trigger || true
fi

if [ "${INSTALL_KINECT}" -eq 1 ]; then
    echo "[install] Installing kinect-mjpeg (ARMv7hf)..."
    if [ -n "${SCRIPT_DIR}" ] && [ -f "${SCRIPT_DIR}/kinect-mjpeg/build/kinect-mjpeg-armhf" ]; then
        cp "${SCRIPT_DIR}/kinect-mjpeg/build/kinect-mjpeg-armhf" /usr/local/bin/kinect-mjpeg
    else
        if [ "${RELEASE_TAG}" = "latest" ]; then
            BIN_URL="https://github.com/${REPO}/releases/latest/download/kinect-mjpeg-armhf"
        else
            BIN_URL="https://github.com/${REPO}/releases/download/${RELEASE_TAG}/kinect-mjpeg-armhf"
        fi
        curl -fsSL "${BIN_URL}" -o /usr/local/bin/kinect-mjpeg
    fi
    chmod 0755 /usr/local/bin/kinect-mjpeg
    fetch_file "kinect-mjpeg/kinect-mjpeg.service" "/etc/systemd/system/kinect-mjpeg.service"
fi

if [ "${INSTALL_PS3EYE}" -eq 1 ]; then
    echo "[install] Installing ps3eye-cam..."
    fetch_file "ps3eye-cam/ps3eye-cam.py" "/usr/local/bin/ps3eye-cam.py"
    chmod 0755 /usr/local/bin/ps3eye-cam.py
    fetch_file "ps3eye-cam/ps3eye-cam.service" "/etc/systemd/system/ps3eye-cam.service"
fi

if command -v systemctl >/dev/null 2>&1; then
    systemctl daemon-reload
    if [ "${INSTALL_KINECT}" -eq 1 ]; then
        systemctl enable --now kinect-mjpeg.service || true
        echo "[install] kinect-mjpeg enabled on port 8018 (http://<board-ip>:8018/)"
    fi
    if [ "${INSTALL_PS3EYE}" -eq 1 ]; then
        systemctl enable --now ps3eye-cam.service || true
        echo "[install] ps3eye-cam enabled on port 8017 (http://<board-ip>:8017/)"
    fi
fi

echo "[install] Done."
