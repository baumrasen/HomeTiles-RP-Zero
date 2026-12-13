# HomeTiles Linux / Raspberry Pi Zero Port (`platform/linux/`)

Native Linux port of HomeTiles using **LVGL 9.6.0**, **DRM/KMS (`vc4-kms-v3d`)** for HDMI output, **Linux `evdev`** for USB/HID touchscreens, a single-owner **MQTT / Bridge Link** worker thread, and an embedded **Web Admin** HTTP server.

## Dual-Resolution Strategy (Smart Default)

- **Option B (`--resolution=1080p`)**: Native `1920×1080` rendering (`7×4` head-bar / `8×5` classic grid) — automatic default on **Raspberry Pi Zero 2 W** (multi-core).
- **Option A (`--resolution=720p`)**: Logical `1280×720` rendering (`5×3` head-bar / `6×4` classic grid) scaled in hardware to `1920×1080` HDMI by `vc4-kms-v3d` — automatic default on **Raspberry Pi Zero 1 / W** (single-core).
- **Smart Default (`--resolution=auto`)**: Automatically picks Option A on Pi Zero 1 and Option B on Pi Zero 2 W; manually overridable anytime via Web Admin, `linux.conf`, or CLI.

## Desktop Development (Fedora / Debian / Ubuntu)

```bash
# Fedora:
sudo dnf install -y cmake ninja-build gcc-c++ pkg-config SDL2-devel libdrm-devel
# Debian / Ubuntu:
sudo apt install -y cmake ninja-build g++ pkg-config libsdl2-dev libdrm-dev

cmake -S platform/linux -B build/linux-host -G Ninja
cmake --build build/linux-host
ctest --test-dir build/linux-host --output-on-failure

# Run locally with SDL2 preview + Web Admin on http://localhost:8080/
./build/linux-host/hometiles-linux --backend=sdl --resolution=1080p
```

For offline builds, pass `-DHOMETILES_LVGL_DIR=/path/to/lvgl -DHOMETILES_ARDUINOJSON_DIR=/path/to/ArduinoJson`.

## Raspberry Pi Zero 1 & Zero 2 W Deployment

### 1. Enable DRM/KMS (`vc4-kms-v3d`)

For smooth HDMI output, hardware `720p → 1080p` scaling (Option A on Pi Zero 1), and DPMS display sleep, `vc4-kms-v3d` must be active (providing `/dev/dri/card0`):
- **Raspberry Pi OS (Bookworm/Trixie):** enabled by default in `/boot/firmware/config.txt`.
- **DietPi:** disabled by default — uncomment `dtoverlay=vc4-kms-v3d,noaudio` (or `dtoverlay=vc4-kms-v3d` for HDMI audio) in `/boot/firmware/config.txt` (or enable KMS/DRM via `dietpi-config` → Display Options) and **reboot**. Verify with `ls /dev/dri`.

*(Without `/dev/dri`, `hometiles-linux` falls back to `/dev/fb0` without hardware plane scaling.)*

### 2. Install & Start

Run the idempotent installer on the Pi:

```bash
bash platform/linux/packaging/install-rpi.sh
```

This builds a Release binary, creates the unprivileged `hometiles` system user (`video`, `render`, `input` groups), installs:
- `/usr/local/bin/hometiles-linux`
- `/etc/hometiles/linux.conf` (from `packaging/linux.conf.example`)
- `/etc/udev/rules.d/99-hometiles-input.rules`
- `/etc/systemd/system/hometiles.service` (Web Admin on port 80 via `CAP_NET_BIND_SERVICE`)

## Building `.deb` Packages for Raspberry Pi (Cross-Compile on PC)

Build genuine **ARMv6 (`armhf`, Pi Zero 1/W)** and **ARMv8 (`arm64`, Pi Zero 2 W)** `.deb` packages directly on your x86_64 Linux PC using `podman` or `docker`:

```bash
# Build both armhf (Pi Zero 1) and arm64 (Pi Zero 2 W):
./platform/linux/packaging/build-rpi-deb.sh all

# Or build a single target:
./platform/linux/packaging/build-rpi-deb.sh armhf
./platform/linux/packaging/build-rpi-deb.sh arm64

# Install on Raspberry Pi OS / DietPi:
sudo dpkg -i hometiles-linux_*_armhf.deb   # Pi Zero 1 / 32-bit OS
sudo dpkg -i hometiles-linux_*_arm64.deb   # Pi Zero 2 W / 64-bit OS
```

*(If you already built a binary directly on a Raspberry Pi, you can package it with `./platform/linux/packaging/build-deb.sh --binary=build/linux-rpi/hometiles-linux`.)*

## Cross-Compilation Presets

- **Pi Zero 1 / W (32-bit ARMv6, also runs on Pi Zero 2 W 32-bit OS):**
  ```bash
  cmake -S platform/linux -B build/linux-rpz1 -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=platform/linux/toolchains/rpi-zero1-armv6.cmake \
    -DRPI_SYSROOT=/path/to/rpi-bookworm-armhf-sysroot
  ```
- **Pi Zero 2 W (64-bit ARMv8 / Cortex-A53 + NEON):**
  ```bash
  cmake -S platform/linux -B build/linux-rpz2 -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=platform/linux/toolchains/rpi-zero2-aarch64.cmake \
    -DRPI_SYSROOT=/path/to/rpi-bookworm-arm64-sysroot
  ```
