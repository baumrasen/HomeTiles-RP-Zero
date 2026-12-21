cmake_minimum_required(VERSION 3.16)
project(hometiles_linux LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

get_filename_component(HOMETILES_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

include(FetchContent)
find_package(Threads REQUIRED)
find_package(PkgConfig QUIET)

# Optional external dependency directories for offline builds; otherwise fetch exact pinned versions.
set(HOMETILES_LVGL_DIR "" CACHE PATH "Path to an existing LVGL 9.6.0 checkout")
set(HOMETILES_ARDUINOJSON_DIR "" CACHE PATH "Path to an existing ArduinoJson 7.4.3 checkout")

option(HOMETILES_ENABLE_FBDEV "Enable Linux framebuffer (/dev/fb0) backend" ON)
option(HOMETILES_ENABLE_EVDEV "Enable Linux evdev HID touchscreen driver" ON)
option(HOMETILES_ENABLE_DRM "Enable Linux DRM/KMS (vc4-kms-v3d) backend if libdrm is available" ON)
option(HOMETILES_ENABLE_SDL "Enable SDL2 desktop preview backend if SDL2 is available" ON)

set(HOMETILES_HAS_DRM 0)
set(HOMETILES_HAS_SDL 0)
set(HOMETILES_HAS_FBDEV 0)
set(HOMETILES_HAS_EVDEV 0)

if(HOMETILES_ENABLE_FBDEV AND EXISTS "/usr/include/linux/fb.h")
  set(HOMETILES_HAS_FBDEV 1)
elseif(HOMETILES_ENABLE_FBDEV AND CMAKE_CROSSCOMPILING)
  set(HOMETILES_HAS_FBDEV 1)
endif()

if(HOMETILES_ENABLE_EVDEV AND EXISTS "/usr/include/linux/input.h")
  set(HOMETILES_HAS_EVDEV 1)
elseif(HOMETILES_ENABLE_EVDEV AND CMAKE_CROSSCOMPILING)
  set(HOMETILES_HAS_EVDEV 1)
endif()

if(HOMETILES_ENABLE_DRM AND PkgConfig_FOUND)
  pkg_check_modules(LIBDRM IMPORTED_TARGET libdrm)
  if(LIBDRM_FOUND)
    set(HOMETILES_HAS_DRM 1)
  endif()
endif()

if(HOMETILES_ENABLE_SDL AND PkgConfig_FOUND)
  pkg_check_modules(SDL2 IMPORTED_TARGET sdl2)
  if(SDL2_FOUND)
    set(HOMETILES_HAS_SDL 1)
  endif()
endif()

message(STATUS "HomeTiles Linux backends: DRM=${HOMETILES_HAS_DRM} FBDEV=${HOMETILES_HAS_FBDEV} SDL=${HOMETILES_HAS_SDL} EVDEV=${HOMETILES_HAS_EVDEV}")

configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/linux_build_config.h.in"
  "${CMAKE_CURRENT_BINARY_DIR}/generated/linux_build_config.h"
  @ONLY
)

set(LV_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf_linux.h" CACHE STRING "" FORCE)
set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf_linux.h" CACHE STRING "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)

if(HOMETILES_LVGL_DIR AND EXISTS "${HOMETILES_LVGL_DIR}/CMakeLists.txt")
  message(STATUS "Using local LVGL checkout: ${HOMETILES_LVGL_DIR}")
  add_subdirectory("${HOMETILES_LVGL_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/lvgl_build")
  set(HOMETILES_LVGL_SRC_DIR "${HOMETILES_LVGL_DIR}/src")
else()
  FetchContent_Declare(
    lvgl
    GIT_REPOSITORY https://github.com/lvgl/lvgl.git
    GIT_TAG v9.6.0
    GIT_SHALLOW TRUE
  )
  FetchContent_MakeAvailable(lvgl)
  set(HOMETILES_LVGL_SRC_DIR "${lvgl_SOURCE_DIR}/src")
endif()

target_include_directories(lvgl PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_BINARY_DIR}/generated"
)
target_compile_definitions(lvgl PUBLIC
  LV_CONF_INCLUDE_SIMPLE
  LV_CONF_PATH="${CMAKE_CURRENT_SOURCE_DIR}/lv_conf_linux.h"
)

if(HOMETILES_HAS_DRM)
  target_link_libraries(lvgl PUBLIC PkgConfig::LIBDRM)
endif()
if(HOMETILES_HAS_SDL)
  target_link_libraries(lvgl PUBLIC PkgConfig::SDL2)
endif()

if(HOMETILES_ARDUINOJSON_DIR AND EXISTS "${HOMETILES_ARDUINOJSON_DIR}/src/ArduinoJson.h")
  message(STATUS "Using local ArduinoJson checkout: ${HOMETILES_ARDUINOJSON_DIR}")
  set(ARDUINOJSON_INCLUDE_DIR "${HOMETILES_ARDUINOJSON_DIR}/src")
else()
  FetchContent_Declare(
    arduinojson
    GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git
    GIT_TAG v7.4.3
    GIT_SHALLOW TRUE
  )
  FetchContent_MakeAvailable(arduinojson)
  set(ARDUINOJSON_INCLUDE_DIR "${arduinojson_SOURCE_DIR}/src")
endif()

# HomeTiles UI fonts, full 7,447-icon MDI fonts, weather icon fonts, and glyph cache.
file(GLOB HOMETILES_FONT_SOURCES "${HOMETILES_REPO_ROOT}/src/fonts/*.c")
list(FILTER HOMETILES_FONT_SOURCES EXCLUDE REGEX "mdi_icons_(32|40|48)\\.c$")
list(APPEND HOMETILES_FONT_SOURCES
  "${HOMETILES_REPO_ROOT}/tools/mdi-fonts/mdi_icons_32.c"
  "${HOMETILES_REPO_ROOT}/tools/mdi-fonts/mdi_icons_40.c"
  "${HOMETILES_REPO_ROOT}/tools/mdi-fonts/mdi_icons_48.c"
)
file(GLOB_RECURSE HOMETILES_TYPE_WEB_SOURCES
  "${HOMETILES_REPO_ROOT}/src/types/*/web_*.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/*/web.cpp"
)

# Phase 2, 3 & 4: Linux shims + HomeTiles core, shared UI, tile renderers, networking, crypto, Web Admin.
add_library(hometiles_linux_core STATIC
  runtime_config.cpp
  runtime_bridge.cpp
  weather_detail_tile.cpp
  weather_anim.cpp
  linux_audio.cpp
  weather_icon_packs.cpp
  link_pairing.cpp
  bridge_worker.cpp
  web_server_linux.cpp
  web_admin_linux_stubs.cpp
  drivers/display_backend.cpp
  drivers/input_evdev.cpp
  shims/shims.cpp
  shims/network_shims.cpp
  shims/web_server_shim.cpp
  shims/x25519_linux.cpp
  "${HOMETILES_REPO_ROOT}/src/devices/device.cpp"
  "${HOMETILES_REPO_ROOT}/src/devices/linux_rpz/device_linux_rpz.cpp"
  "${HOMETILES_REPO_ROOT}/src/core/config/config_manager.cpp"
  "${HOMETILES_REPO_ROOT}/src/core/config/pin_access.cpp"
  "${HOMETILES_REPO_ROOT}/src/core/i18n/i18n.cpp"
  "${HOMETILES_REPO_ROOT}/src/core/security/ht_crypto.cpp"
  "${HOMETILES_REPO_ROOT}/src/core/security/secure_random.cpp"
  "${HOMETILES_REPO_ROOT}/src/network/link/link_config.cpp"
  "${HOMETILES_REPO_ROOT}/src/network/link/bridge_link_client.cpp"
  "${HOMETILES_REPO_ROOT}/src/network/bridge/ha_bridge_config.cpp"
  "${HOMETILES_REPO_ROOT}/src/network/mqtt/mqtt_topics.cpp"
  "${HOMETILES_REPO_ROOT}/src/network/vendor/pubsubclient/PubSubClient.cpp"
  "${HOMETILES_REPO_ROOT}/src/tiles/config/tile_config.cpp"
  "${HOMETILES_REPO_ROOT}/src/tiles/config/tile_layouts.cpp"
  "${HOMETILES_REPO_ROOT}/src/tiles/config/new_panel_tiles.cpp"
  "${HOMETILES_REPO_ROOT}/src/tiles/icons/mdi_icons.cpp"
  "${HOMETILES_REPO_ROOT}/src/tiles/icons/mdi_icon_cache.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/shared/area_join.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/shared/card_cover.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/shared/kept_shadow.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/shared/rounded_corners.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/shared/tabular_digits.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/shared/ui_surface_style.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/shared/value_unit.cpp"
  "${HOMETILES_REPO_ROOT}/src/audio/audio_out.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/pixelanim/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/timer/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/popup_shell.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/screensaver/screensaver_config.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/screensaver/screensaver_places.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/status/panel_messages.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/status/message_settings.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/status/message_banner.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/timers/voice_timers.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/popup_open.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/sensor/sensor_popup.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/weather/weather_popup.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/energy/energy_popup.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/calendar/calendar_store.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/calendar/calendar_tile.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/calendar/calendar_popup.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/binary_sensor/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/binary_sensor/binary_sensor_popup.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/switch/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/light/light_popup.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/scene/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/climate/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/climate/climate_popup.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/cover/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/cover/cover_popup.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/value/value_control.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/number/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/select/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/datetime/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/media/artwork_scale.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/media/content_layout.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/media/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/media/tile_extras.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/media/media_popup.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/media/media_browse.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/device/device_control.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/device/device_tile.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/device/device_popup.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/vacuum/vacuum_control.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/vacuum/vacuum_tile.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/vacuum/vacuum_map.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/vacuum/vacuum_popup.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/pin/pin_popup.cpp"
  "${HOMETILES_REPO_ROOT}/src/network/bridge/bridge_images.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/camera/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/camera/picture.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/popups/camera/camera_popup.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/clock/clock_face.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/clock/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/text/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/empty/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/navigate/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/sensor/look_view.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/sensor/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/weather/weather_icons.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/weather/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/power_flow/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/buffer_tank/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/dual_graph/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/dual_graph/web_handler.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/dual_graph/web_html.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/dual_graph/web_scripts.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/dual_graph/web_styles.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/energy_chart/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/energy_chart/web_handler.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/energy_chart/web_html.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/energy_chart/web_scripts.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/energy_chart/web_styles.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/energy/renderer.cpp"
  "${HOMETILES_REPO_ROOT}/src/types/types_registry.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/web_admin.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/web_admin_utils.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/assets/web_admin_assets.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/assets/web_admin_fonts.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/auth/web_admin_auth.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/handlers/web_admin_audio.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/handlers/web_admin_auth_handlers.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/handlers/web_admin_handler_utils.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/handlers/web_admin_handlers.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/handlers/web_admin_notifications.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/handlers/web_admin_screensaver.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/handlers/web_admin_tiles.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/render/tile_icon_colors_html.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/render/web_admin_html.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/render/web_admin_scripts.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/render/web_admin_security_html.cpp"
  "${HOMETILES_REPO_ROOT}/src/web/server/render/web_admin_styles.cpp"
  ${HOMETILES_TYPE_WEB_SOURCES}
  "${HOMETILES_REPO_ROOT}/src/ui/screensaver/screensaver_places.cpp"
  "${HOMETILES_REPO_ROOT}/src/ui/startup/hometiles_logo.cpp"
  ${HOMETILES_FONT_SOURCES}
)

# Shims MUST precede repo root so <Arduino.h>, <FS.h>, <Preferences.h>, etc. resolve to Linux shims.
target_include_directories(hometiles_linux_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/shims"
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_BINARY_DIR}/generated"
  "${ARDUINOJSON_INCLUDE_DIR}"
  "${HOMETILES_LVGL_SRC_DIR}"
  "${HOMETILES_REPO_ROOT}"
)
target_compile_definitions(hometiles_linux_core PUBLIC
  HOMETILES_CI_TARGET=1
  DEVICE_LINUX_RPZ=1
  HOMETILES_LINUX=1
  ARDUINOJSON_ENABLE_ARDUINO_STRING=1
)
target_link_libraries(hometiles_linux_core PUBLIC
  lvgl
  Threads::Threads
)
if(HOMETILES_HAS_DRM)
  target_link_libraries(hometiles_linux_core PUBLIC PkgConfig::LIBDRM)
endif()
if(HOMETILES_HAS_SDL)
  target_link_libraries(hometiles_linux_core PUBLIC PkgConfig::SDL2)
endif()

add_executable(hometiles-linux
  main.cpp
)
target_link_libraries(hometiles-linux PRIVATE hometiles_linux_core)

# Host unit tests (no display hardware required).
enable_testing()
add_executable(test_linux_runtime
  tests/test_linux_runtime.cpp
)
target_link_libraries(test_linux_runtime PRIVATE hometiles_linux_core)
add_test(NAME test_linux_runtime COMMAND test_linux_runtime)
add_test(NAME smoke_1080p COMMAND hometiles-linux --backend=headless --resolution=1080p --smoke-test)
add_test(NAME smoke_720p COMMAND hometiles-linux --backend=headless --resolution=720p --smoke-test)
