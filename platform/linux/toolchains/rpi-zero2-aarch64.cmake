# CMake cross-compilation toolchain for Raspberry Pi Zero 2 W (64-bit Raspberry Pi OS)
# Targets Cortex-A53 with ARMv8-A + NEON/SIMD for maximum LVGL and JPEG decode performance.
#
# Usage:
#   cmake -S platform/linux -B build/linux-rpz2 \
#     -DCMAKE_TOOLCHAIN_FILE=platform/linux/toolchains/rpi-zero2-aarch64.cmake \
#     -DRPI_SYSROOT=/path/to/rpi-bookworm-arm64-sysroot

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)

set(RPI_ARMV8_FLAGS "-mcpu=cortex-a53 -mtune=cortex-a53")
set(CMAKE_C_FLAGS_INIT "${RPI_ARMV8_FLAGS}")
set(CMAKE_CXX_FLAGS_INIT "${RPI_ARMV8_FLAGS}")

if(DEFINED RPI_SYSROOT AND NOT "${RPI_SYSROOT}" STREQUAL "")
  set(CMAKE_SYSROOT "${RPI_SYSROOT}")
  set(CMAKE_FIND_ROOT_PATH "${RPI_SYSROOT}")
  set(ENV{PKG_CONFIG_DIR} "")
  set(ENV{PKG_CONFIG_LIBDIR} "${RPI_SYSROOT}/usr/lib/aarch64-linux-gnu/pkgconfig:${RPI_SYSROOT}/usr/share/pkgconfig")
  set(ENV{PKG_CONFIG_SYSROOT_DIR} "${RPI_SYSROOT}")
else()
  set(ENV{PKG_CONFIG_DIR} "")
  set(ENV{PKG_CONFIG_LIBDIR} "/usr/lib/aarch64-linux-gnu/pkgconfig:/usr/share/pkgconfig")
endif()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
