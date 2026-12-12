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

Ensure `vc4-kms-v3d` is enabled in `/boot/firmware/config.txt` (default on Raspberry Pi OS Bookworm/Trixie), then run the idempotent installer on the Pi:

```bash
bash platform/linux/packaging/install-rpi.sh
```

This builds a Release binary, creates the unprivileged `hometiles` system user (`video`, `render`, `input` groups), installs:
- `/usr/local/bin/hometiles-linux`
- `/etc/hometiles/linux.conf` (from `packaging/linux.conf.example`)
- `/etc/udev/rules.d/99-hometiles-input.rules`
- `/etc/systemd/system/hometiles.service` (Web Admin on port 80 via `CAP_NET_BIND_SERVICE`)

## Building a `.deb` Package

```bash
bash platform/linux/packaging/build-deb.sh --binary=build/linux-rpi/hometiles-linux
# Install on Raspberry Pi OS:
sudo apt install ./build/packages/hometiles-linux_*_armhf.deb
```

Works with `dpkg-deb` on Debian/Raspberry Pi OS and falls back to `ar` + `tar` on Fedora/other Linux hosts. Architecture (`armhf`, `arm64`, `amd64`) is auto-detected from the ELF binary (overridable via `--arch=`).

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
