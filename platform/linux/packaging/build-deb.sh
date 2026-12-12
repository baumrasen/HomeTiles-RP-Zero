#!/usr/bin/env bash
# Build a Debian/Raspberry Pi OS .deb package for hometiles-linux.
# Works with dpkg-deb when available and falls back to ar + tar on non-Debian hosts (e.g. Fedora).
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
PACKAGING_DIR="${REPO_ROOT}/platform/linux/packaging"

BINARY=""
ARCH=""
VERSION=""
REVISION="1"
OUT_DIR="${REPO_ROOT}/build/packages"

usage() {
  cat <<EOF
Usage: $0 [options]
  --binary=<path>    Path to compiled hometiles-linux binary
  --arch=<arch>      Debian architecture: armhf | arm64 | amd64 (auto-detected from binary if omitted)
  --version=<ver>    Package version (default: extracted from version.txt)
  --revision=<rev>   Debian package revision (default: 1)
  --out-dir=<dir>    Output directory for the .deb file (default: build/packages)
  -h, --help         Show this help
EOF
}

for arg in "$@"; do
  case "$arg" in
    --binary=*)   BINARY="${arg#*=}" ;;
    --arch=*)     ARCH="${arg#*=}" ;;
    --version=*)  VERSION="${arg#*=}" ;;
    --revision=*) REVISION="${arg#*=}" ;;
    --out-dir=*)  OUT_DIR="${arg#*=}" ;;
    -h|--help)    usage; exit 0 ;;
    *)            echo "Unknown option: $arg" >&2; usage; exit 1 ;;
  esac
done

# Auto-locate binary if not explicitly provided.
if [[ -z "$BINARY" ]]; then
  for candidate in \
    "${REPO_ROOT}/build/linux-rpi/hometiles-linux" \
    "${REPO_ROOT}/build/linux-rpz1/hometiles-linux" \
    "${REPO_ROOT}/build/linux-rpz2/hometiles-linux" \
    "${REPO_ROOT}/build/linux-host/hometiles-linux"; do
    if [[ -x "$candidate" ]]; then
      BINARY="$candidate"
      break
    fi
  done
fi

if [[ -z "$BINARY" || ! -f "$BINARY" ]]; then
  echo "Error: hometiles-linux binary not found. Build it first or pass --binary=<path>." >&2
  exit 1
fi

# Extract version from version.txt (#define FW_VERSION "vX.Y.Z").
if [[ -z "$VERSION" ]]; then
  VERSION="$(sed -n 's/^#define FW_VERSION "v\?\([^"]*\)"/\1/p' "${REPO_ROOT}/version.txt" | head -n 1)"
  if [[ -z "$VERSION" ]]; then
    VERSION="0.0.0"
  fi
fi

# Auto-detect Debian architecture from ELF header if not provided.
if [[ -z "$ARCH" ]]; then
  if command -v readelf >/dev/null 2>&1; then
    ELF_MACHINE="$(readelf -h "$BINARY" 2>/dev/null | awk -F: '/Machine:/ {print $2}')"
    case "$ELF_MACHINE" in
      *AArch64*) ARCH="arm64" ;;
      *ARM*)     ARCH="armhf" ;;
      *X86-64*)  ARCH="amd64" ;;
    esac
  fi
  if [[ -z "$ARCH" ]]; then
    case "$(uname -m)" in
      aarch64)     ARCH="arm64" ;;
      armv6l|armv7l) ARCH="armhf" ;;
      x86_64)      ARCH="amd64" ;;
      *)           ARCH="armhf" ;;
    esac
  fi
fi

PKG_NAME="hometiles-linux"
FULL_VER="${VERSION}-${REVISION}"
DEB_FILE="${OUT_DIR}/${PKG_NAME}_${FULL_VER}_${ARCH}.deb"

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

mkdir -p \
  "${STAGE}/DEBIAN" \
  "${STAGE}/usr/local/bin" \
  "${STAGE}/etc/hometiles" \
  "${STAGE}/etc/udev/rules.d" \
  "${STAGE}/etc/systemd/system" \
  "${STAGE}/var/lib/hometiles"

install -m 0755 "$BINARY" "${STAGE}/usr/local/bin/hometiles-linux"
install -m 0644 "${PACKAGING_DIR}/linux.conf.example" "${STAGE}/etc/hometiles/linux.conf"
install -m 0644 "${PACKAGING_DIR}/99-hometiles-input.rules" "${STAGE}/etc/udev/rules.d/99-hometiles-input.rules"
install -m 0644 "${PACKAGING_DIR}/hometiles.service" "${STAGE}/etc/systemd/system/hometiles.service"

INSTALLED_SIZE="$(du -sk "${STAGE}/usr" "${STAGE}/etc" | awk '{sum += $1} END {print sum}')"

cat > "${STAGE}/DEBIAN/control" <<EOF
Package: ${PKG_NAME}
Version: ${FULL_VER}
Section: misc
Priority: optional
Architecture: ${ARCH}
Maintainer: HomeTiles Contributors <noreply@hometiles.local>
Depends: libc6, libstdc++6, libdrm2
Installed-Size: ${INSTALLED_SIZE}
Description: HomeTiles Smart Home Touch Panel for Linux / Raspberry Pi Zero
 Native LVGL 9.6 touch panel for Home Assistant using DRM/KMS (vc4-kms-v3d)
 HDMI output and Linux evdev HID touchscreen input, with automatic 720p/1080p
 mode selection for Raspberry Pi Zero 1 and Zero 2 W.
EOF

cat > "${STAGE}/DEBIAN/conffiles" <<EOF
/etc/hometiles/linux.conf
EOF

cat > "${STAGE}/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e

if ! id -u hometiles >/dev/null 2>&1; then
  useradd --system --home-dir /var/lib/hometiles --shell /usr/sbin/nologin hometiles
fi
for grp in video render input; do
  if getent group "$grp" >/dev/null 2>&1; then
    usermod -aG "$grp" hometiles || true
  fi
done

mkdir -p /etc/hometiles /var/lib/hometiles
chown -R hometiles:hometiles /etc/hometiles /var/lib/hometiles

if command -v udevadm >/dev/null 2>&1; then
  udevadm control --reload-rules || true
  udevadm trigger || true
fi

if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
  systemctl daemon-reload || true
  systemctl enable hometiles.service || true
  systemctl restart hometiles.service || true
fi
EOF

cat > "${STAGE}/DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -e

if [ "$1" = "remove" ] && [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
  systemctl stop hometiles.service || true
  systemctl disable hometiles.service || true
fi
EOF

cat > "${STAGE}/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e

if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
  systemctl daemon-reload || true
fi

if [ "$1" = "purge" ]; then
  rm -rf /var/lib/hometiles
fi
EOF

chmod 0755 "${STAGE}/DEBIAN/postinst" "${STAGE}/DEBIAN/prerm" "${STAGE}/DEBIAN/postrm"

mkdir -p "$OUT_DIR"

if command -v dpkg-deb >/dev/null 2>&1; then
  dpkg-deb --build --root-owner-group "$STAGE" "$DEB_FILE"
else
  # Pure POSIX fallback using tar + gzip + ar (standard Debian .deb format).
  AR_STAGE="$(mktemp -d)"
  trap 'rm -rf "$STAGE" "$AR_STAGE"' EXIT
  printf '2.0\n' > "${AR_STAGE}/debian-binary"
  tar --owner=0 --group=0 -C "${STAGE}/DEBIAN" -czf "${AR_STAGE}/control.tar.gz" .
  tar --owner=0 --group=0 -C "${STAGE}" --exclude='./DEBIAN' -czf "${AR_STAGE}/data.tar.gz" ./usr ./etc ./var
  rm -f "$DEB_FILE"
  (cd "$AR_STAGE" && ar rcs "$DEB_FILE" debian-binary control.tar.gz data.tar.gz)
fi

echo "[Package] Built: ${DEB_FILE}"
ls -lh "$DEB_FILE"
sha256sum "$DEB_FILE"
