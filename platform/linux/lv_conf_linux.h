/**
 * @file lv_conf_linux.h
 * LVGL 9.6.0 configuration for the HomeTiles Linux / Raspberry Pi Zero port.
 */

#if 1

#ifndef LV_CONF_H
#define LV_CONF_H

#include "linux_build_config.h"

/* Color format: RGB565 matches HomeTiles assets and minimizes memory bandwidth on Pi Zero. */
#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_RGB565

/* Use standard C library allocator and string/printf routines on Linux. */
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB

#define LV_DEF_REFR_PERIOD 16
#define LV_DPI_DEF 130

/* Operating system integration */
#define LV_USE_OS LV_OS_NONE

/* Drawing engine */
#define LV_DRAW_BUF_STRIDE_ALIGN 1
#define LV_DRAW_BUF_ALIGN 4
#define LV_USE_DRAW_SW 1
#define LV_DRAW_SW_SUPPORT_RGB565 1
#define LV_DRAW_SW_SUPPORT_RGB565_SWAPPED 1
#define LV_DRAW_SW_SUPPORT_RGB888 1
#define LV_DRAW_SW_SUPPORT_XRGB8888 1
#define LV_DRAW_SW_SUPPORT_ARGB8888 1
#define LV_DRAW_SW_SUPPORT_A8 1
#define LV_DRAW_SW_DRAW_UNIT_CNT 1
#define LV_DRAW_SW_COMPLEX 1

/* Image cache & decoder (required for A8 graph and gauge/look masks) */
#define LV_CACHE_DEF_SIZE (4 * 1024 * 1024U)
#define LV_IMAGE_HEADER_CACHE_DEF_CNT 32
#define LV_BIN_DECODER_RAM_LOAD 1

/* Logging */
#define LV_USE_LOG 1
#define LV_LOG_LEVEL LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF 1

/* Asserts */
#define LV_USE_ASSERT_NULL 1
#define LV_USE_ASSERT_MALLOC 1

/* Fonts enabled for Phase 1 bring-up (HomeTiles custom fonts join in Phase 2). */
#define LV_FONT_FMT_TXT_LARGE 1
#define LV_USE_FONT_COMPRESSED 1
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_24 1
#define LV_FONT_MONTSERRAT_32 1
#define LV_FONT_DEFAULT &lv_font_montserrat_20

/* Text */
#define LV_TXT_ENC LV_TXT_ENC_UTF8

/* Widgets & decoders used by HomeTiles */
#define LV_USE_SNAPSHOT 1
#define LV_USE_TJPGD 1
#define LV_USE_LODEPNG 1
#define LV_USE_ARC 1
#define LV_USE_BAR 1
#define LV_USE_BUTTON 1
#define LV_USE_BUTTONMATRIX 1
#define LV_USE_CANVAS 1
#define LV_USE_CHECKBOX 1
#define LV_USE_DROPDOWN 1
#define LV_USE_IMAGE 1
#define LV_USE_KEYBOARD 1
#define LV_USE_LABEL 1
#define LV_USE_LINE 1
#define LV_USE_LIST 1
#define LV_USE_ROLLER 1
#define LV_USE_SCALE 1
#define LV_USE_SLIDER 1
#define LV_USE_SPINNER 1
#define LV_USE_SWITCH 1
#define LV_USE_TEXTAREA 1

/* Themes & Layouts */
#define LV_USE_THEME_DEFAULT 1
#define LV_THEME_DEFAULT_DARK 1
#define LV_USE_FLEX 1
#define LV_USE_GRID 1

/* Linux Display & Input Backends (detected by CMake) */
#if HOMETILES_HAS_DRM
#define LV_USE_LINUX_DRM 1
#else
#define LV_USE_LINUX_DRM 0
#endif

#if HOMETILES_HAS_FBDEV
#define LV_USE_LINUX_FBDEV 1
#define LV_LINUX_FBDEV_BSD 0
#define LV_LINUX_FBDEV_RENDER_MODE LV_DISPLAY_RENDER_MODE_PARTIAL
#define LV_LINUX_FBDEV_BUFFER_COUNT 2
#define LV_LINUX_FBDEV_BUFFER_SIZE 60
#else
#define LV_USE_LINUX_FBDEV 0
#endif

#if HOMETILES_HAS_SDL
#define LV_USE_SDL 1
#define LV_SDL_INCLUDE_PATH <SDL2/SDL.h>
#define LV_SDL_RENDER_MODE LV_DISPLAY_RENDER_MODE_DIRECT
#define LV_SDL_BUF_COUNT 1
#define LV_SDL_FULLSCREEN 0
#define LV_SDL_DIRECT_EXIT 1
#else
#define LV_USE_SDL 0
#endif

/* We implement a dedicated evdev HID touch driver with resolution/rotation normalization. */
#define LV_USE_EVDEV 0

#endif /* LV_CONF_H */
#endif
