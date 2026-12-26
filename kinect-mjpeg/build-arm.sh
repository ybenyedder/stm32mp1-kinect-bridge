#!/usr/bin/env bash
# Cross-compile kinect-mjpeg for ARMv7hf (STM32MP157 / OpenSTLinux) or native host
# using `zig cc` with libfreenect + libusb + stb_image_write statically linked.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
THIRD_PARTY="${SCRIPT_DIR}/third_party"
BUILD_DIR="${SCRIPT_DIR}/build"

# Default target: STM32MP157 (ARMv7-A hard-float, OpenSTLinux glibc >= 2.34).
# Override with TARGET=native for host x86_64/aarch64 builds.
TARGET="${TARGET:-arm-linux-gnueabihf.2.34}"

LIBFREENECT_COMMIT="09a1f098040d00e6070c18174904547ec31d2774"
LIBUSB_COMMIT="ceb19cc19b30f7933b14109ad328f562a5d97dec"

if ! command -v zig >/dev/null 2>&1; then
    echo "Error: 'zig' is required for zero-sysroot ARM cross-compilation." >&2
    echo "Install Zig (https://ziglang.org/download/) or your distro's 'zig' package." >&2
    exit 1
fi

mkdir -p "${THIRD_PARTY}" "${BUILD_DIR}"

fetch_repo() {
    local name="$1" url="$2" commit="$3"
    local dir="${THIRD_PARTY}/${name}"
    if [ ! -d "${dir}/.git" ]; then
        echo "[build] Fetching ${name} @ ${commit:0:10}..."
        git clone --filter=blob:none --no-checkout "${url}" "${dir}"
        git -C "${dir}" fetch --depth 1 origin "${commit}"
        git -C "${dir}" checkout --detach "${commit}"
    fi
}

fetch_repo "libfreenect" "https://github.com/OpenKinect/libfreenect.git" "${LIBFREENECT_COMMIT}"
fetch_repo "libusb" "https://github.com/libusb/libusb.git" "${LIBUSB_COMMIT}"

CC_ARGS=(-O2 -s -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers)
if [ "${TARGET}" != "native" ]; then
    CC_ARGS=(-target "${TARGET}" "${CC_ARGS[@]}")
    OUT_BIN="${BUILD_DIR}/kinect-mjpeg-armhf"
else
    OUT_BIN="${BUILD_DIR}/kinect-mjpeg"
fi

echo "[build] Compiling ${OUT_BIN} (target=${TARGET})..."
zig cc "${CC_ARGS[@]}" \
    -I"${SCRIPT_DIR}" \
    -I"${THIRD_PARTY}/libfreenect/include" \
    -I"${THIRD_PARTY}/libfreenect/src" \
    -I"${THIRD_PARTY}/libusb/libusb" \
    -I"${THIRD_PARTY}/libusb/libusb/os" \
    "${SCRIPT_DIR}/kinect_mjpeg.c" \
    "${THIRD_PARTY}/libfreenect/src/core.c" \
    "${THIRD_PARTY}/libfreenect/src/tilt.c" \
    "${THIRD_PARTY}/libfreenect/src/cameras.c" \
    "${THIRD_PARTY}/libfreenect/src/flags.c" \
    "${THIRD_PARTY}/libfreenect/src/audio.c" \
    "${THIRD_PARTY}/libfreenect/src/loader.c" \
    "${THIRD_PARTY}/libfreenect/src/registration.c" \
    "${THIRD_PARTY}/libfreenect/src/usb_libusb10.c" \
    "${THIRD_PARTY}/libusb/libusb/core.c" \
    "${THIRD_PARTY}/libusb/libusb/descriptor.c" \
    "${THIRD_PARTY}/libusb/libusb/hotplug.c" \
    "${THIRD_PARTY}/libusb/libusb/io.c" \
    "${THIRD_PARTY}/libusb/libusb/strerror.c" \
    "${THIRD_PARTY}/libusb/libusb/sync.c" \
    "${THIRD_PARTY}/libusb/libusb/os/events_posix.c" \
    "${THIRD_PARTY}/libusb/libusb/os/threads_posix.c" \
    "${THIRD_PARTY}/libusb/libusb/os/linux_usbfs.c" \
    "${THIRD_PARTY}/libusb/libusb/os/linux_netlink.c" \
    -lpthread -lm \
    -o "${OUT_BIN}"

echo "[build] Built: ${OUT_BIN}"
file "${OUT_BIN}" || true
ls -lh "${OUT_BIN}"
