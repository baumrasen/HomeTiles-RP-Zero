#!/usr/bin/env bash
# One-command cross-build & .deb packager for Raspberry Pi Zero 1 (armhf/ARMv6)
# and Raspberry Pi Zero 2 W (arm64/ARMv8) using podman or docker.
#
# Usage:
#   ./platform/linux/packaging/build-rpi-deb.sh [armhf|arm64|all] [--distro=trixie|bullseye] [--rebuild-image]
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
PACKAGING_DIR="${REPO_ROOT}/platform/linux/packaging"
DISTRO="trixie"

TARGET="all"
REBUILD_IMAGE=0

for arg in "$@"; do
  case "$arg" in
    armhf|arm64|all) TARGET="$arg" ;;
    --distro=trixie|--distro=bullseye) DISTRO="${arg#*=}" ;;
    --rebuild-image) REBUILD_IMAGE=1 ;;
    -h|--help)
      echo "Usage: $0 [armhf|arm64|all] [--distro=trixie|bullseye] [--rebuild-image]"
      exit 0
      ;;
    *)
      echo "Unknown argument: $arg" >&2
      echo "Usage: $0 [armhf|arm64|all] [--distro=trixie|bullseye] [--rebuild-image]" >&2
      exit 1
      ;;
  esac
done

IMAGE="hometiles-cross:${DISTRO}"
if [[ "$DISTRO" == "bullseye" ]]; then
  CONTAINERFILE="${PACKAGING_DIR}/Containerfile.cross-bullseye"
  GCC_MAJOR="10"
  BUILD_SUFFIX="-bullseye"
  DEB_REV="1+bullseye"
else
  CONTAINERFILE="${PACKAGING_DIR}/Containerfile.cross"
  GCC_MAJOR="14"
  BUILD_SUFFIX=""
  DEB_REV="1"
fi

if command -v podman >/dev/null 2>&1; then
  CTR="podman"
  VOL_OPT=":Z"
elif command -v docker >/dev/null 2>&1; then
  CTR="docker"
  VOL_OPT=""
else
  echo "Error: neither podman nor docker is installed." >&2
  exit 1
fi

if [[ "$REBUILD_IMAGE" -eq 1 ]] || ! "$CTR" image exists "$IMAGE" >/dev/null 2>&1; then
  echo "[Cross] Building container image ${IMAGE}..."
  "$CTR" build -t "$IMAGE" -f "${CONTAINERFILE}" "${PACKAGING_DIR}"
fi

EXTRA_CMAKE_ARGS=()
if [[ -d "${REPO_ROOT}/build/third_party/lvgl" ]]; then
  EXTRA_CMAKE_ARGS+=("-DHOMETILES_LVGL_DIR=/work/build/third_party/lvgl")
fi
if [[ -d "${REPO_ROOT}/build/third_party/ArduinoJson" ]]; then
  EXTRA_CMAKE_ARGS+=("-DHOMETILES_ARDUINOJSON_DIR=/work/build/third_party/ArduinoJson")
fi

build_arch() {
  local arch="$1"
  local build_dir=""
  local toolchain=""
  local env_args=()
  local sysroot_args=()

  if [[ "$arch" == "armhf" ]]; then
    build_dir="build/linux-rpz1${BUILD_SUFFIX}"
    toolchain="/work/platform/linux/toolchains/rpi-zero1-armv6.cmake"
    sysroot_args=("-DRPI_SYSROOT=/opt/sysroot-armv6" "-DRPI_GCC_MAJOR=${GCC_MAJOR}")
    env_args=(
      "-e" "PKG_CONFIG_DIR="
      "-e" "PKG_CONFIG_LIBDIR=/opt/sysroot-armv6/usr/lib/arm-linux-gnueabihf/pkgconfig"
      "-e" "PKG_CONFIG_SYSROOT_DIR=/opt/sysroot-armv6"
    )
  elif [[ "$arch" == "arm64" ]]; then
    build_dir="build/linux-rpz2${BUILD_SUFFIX}"
    toolchain="/work/platform/linux/toolchains/rpi-zero2-aarch64.cmake"
    env_args=(
      "-e" "PKG_CONFIG_DIR="
      "-e" "PKG_CONFIG_LIBDIR=/usr/lib/aarch64-linux-gnu/pkgconfig:/usr/share/pkgconfig"
    )
  else
    echo "Unsupported arch: $arch" >&2
    exit 1
  fi

  echo "[Cross] Building ${arch} (${DISTRO}) (.deb)..."
  "$CTR" run --rm \
    -v "${REPO_ROOT}:/work${VOL_OPT}" \
    -w /work \
    "${env_args[@]}" \
    "$IMAGE" \
    bash -c "
      set -euo pipefail
      cmake -S platform/linux -B ${build_dir} -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE=${toolchain} \
        ${sysroot_args[*]:-} \
        ${EXTRA_CMAKE_ARGS[*]:-} \
        -DHOMETILES_ENABLE_SDL=OFF
      cmake --build ${build_dir} --target hometiles-linux
      bash platform/linux/packaging/build-deb.sh --binary=${build_dir}/hometiles-linux --arch=${arch} --revision=${DEB_REV}
    "
}

if [[ "$TARGET" == "armhf" || "$TARGET" == "all" ]]; then
  build_arch armhf
fi
if [[ "$TARGET" == "arm64" || "$TARGET" == "all" ]]; then
  build_arch arm64
fi
