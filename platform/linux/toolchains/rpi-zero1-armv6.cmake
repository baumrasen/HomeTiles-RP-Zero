# CMake cross-compilation toolchain for Raspberry Pi Zero 1 / Zero W (32-bit Raspberry Pi OS)
# Uses ARMv6ZK + VFPv2 hard-float flags so the binary runs on Pi Zero 1 AND Pi Zero 2 W (32-bit OS).
#
# Usage:
#   cmake -S platform/linux -B build/linux-rpz1 \
#     -DCMAKE_TOOLCHAIN_FILE=platform/linux/toolchains/rpi-zero1-armv6.cmake \
#     -DRPI_SYSROOT=/path/to/rpi-bookworm-armhf-sysroot

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)

set(CMAKE_C_COMPILER arm-linux-gnueabihf-gcc)
set(CMAKE_CXX_COMPILER arm-linux-gnueabihf-g++)

set(RPI_ARMV6_FLAGS "-marm -march=armv6zk -mcpu=arm1176jzf-s -mfpu=vfp -mfloat-abi=hard")
set(CMAKE_C_FLAGS_INIT "${RPI_ARMV6_FLAGS}")
set(CMAKE_CXX_FLAGS_INIT "${RPI_ARMV6_FLAGS}")

if(DEFINED RPI_SYSROOT AND NOT "${RPI_SYSROOT}" STREQUAL "")
  if(NOT DEFINED RPI_GCC_MAJOR OR "${RPI_GCC_MAJOR}" STREQUAL "")
    set(RPI_GCC_MAJOR "14")
  endif()
  set(CMAKE_SYSROOT "${RPI_SYSROOT}")
  set(CMAKE_FIND_ROOT_PATH "${RPI_SYSROOT}")
  # Force GCC to pick ARMv6 crt*.o, libgcc.a, and libstdc++ from the Raspbian sysroot
  # instead of Debian's ARMv7 cross-toolchain runtime objects.
  set(RPI_ARMV6_LINK_FLAGS "-B${RPI_SYSROOT}/usr/lib/gcc/arm-linux-gnueabihf/${RPI_GCC_MAJOR} -B${RPI_SYSROOT}/usr/lib/arm-linux-gnueabihf -L${RPI_SYSROOT}/usr/lib/gcc/arm-linux-gnueabihf/${RPI_GCC_MAJOR} -L${RPI_SYSROOT}/usr/lib/arm-linux-gnueabihf -L${RPI_SYSROOT}/lib/arm-linux-gnueabihf")
  set(CMAKE_C_FLAGS_INIT "${RPI_ARMV6_FLAGS} -isystem ${RPI_SYSROOT}/usr/include/arm-linux-gnueabihf -isystem ${RPI_SYSROOT}/usr/include")
  set(CMAKE_CXX_FLAGS_INIT "${RPI_ARMV6_FLAGS} -isystem ${RPI_SYSROOT}/usr/include/arm-linux-gnueabihf/c++/${RPI_GCC_MAJOR} -isystem ${RPI_SYSROOT}/usr/include/c++/${RPI_GCC_MAJOR} -isystem ${RPI_SYSROOT}/usr/include/arm-linux-gnueabihf -isystem ${RPI_SYSROOT}/usr/include")
  set(CMAKE_EXE_LINKER_FLAGS_INIT "${RPI_ARMV6_LINK_FLAGS}")
  set(ENV{PKG_CONFIG_DIR} "")
  set(ENV{PKG_CONFIG_LIBDIR} "${RPI_SYSROOT}/usr/lib/arm-linux-gnueabihf/pkgconfig:${RPI_SYSROOT}/usr/share/pkgconfig")
  set(ENV{PKG_CONFIG_SYSROOT_DIR} "${RPI_SYSROOT}")
else()
  set(ENV{PKG_CONFIG_DIR} "")
  set(ENV{PKG_CONFIG_LIBDIR} "/usr/lib/arm-linux-gnueabihf/pkgconfig:/usr/share/pkgconfig")
endif()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
