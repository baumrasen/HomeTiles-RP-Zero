#!/usr/bin/env bash
# Idempotent build & install script for Raspberry Pi OS (Pi Zero 1 32-bit & Pi Zero 2 W 32/64-bit).
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
BUILD_DIR="${REPO_ROOT}/build/linux-rpi"

echo "[HomeTiles] Installing build dependencies..."
sudo apt-get update
sudo apt-get install -y cmake ninja-build g++ pkg-config libdrm-dev git

echo "[HomeTiles] Configuring Release build..."
cmake -S "${REPO_ROOT}/platform/linux" -B "${BUILD_DIR}" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DHOMETILES_ENABLE_SDL=OFF

echo "[HomeTiles] Building hometiles-linux..."
cmake --build "${BUILD_DIR}" --target hometiles-linux

echo "[HomeTiles] Installing binary, udev rule, config, and systemd unit..."
if ! id -u hometiles >/dev/null 2>&1; then
  sudo useradd --system --home-dir /var/lib/hometiles --shell /usr/sbin/nologin hometiles
fi
sudo usermod -aG video,render,input hometiles

sudo install -d -o hometiles -g hometiles /etc/hometiles /var/lib/hometiles
sudo install -m 0755 "${BUILD_DIR}/hometiles-linux" /usr/local/bin/hometiles-linux
if [[ ! -f /etc/hometiles/linux.conf ]]; then
  sudo install -m 0644 -o hometiles -g hometiles \
    "${REPO_ROOT}/platform/linux/packaging/linux.conf.example" /etc/hometiles/linux.conf
fi
sudo install -m 0644 \
  "${REPO_ROOT}/platform/linux/packaging/99-hometiles-input.rules" \
  /etc/udev/rules.d/99-hometiles-input.rules
sudo install -m 0644 \
  "${REPO_ROOT}/platform/linux/packaging/hometiles.service" \
  /etc/systemd/system/hometiles.service

sudo udevadm control --reload-rules
sudo udevadm trigger
sudo systemctl daemon-reload
sudo systemctl enable --now hometiles.service

echo "[HomeTiles] Installed and started. Check status with: systemctl status hometiles"
