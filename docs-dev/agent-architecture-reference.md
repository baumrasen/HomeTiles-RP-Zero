# HomeTiles Agent Codebase Reference

This document summarizes how the HomeTiles repository currently works (baseline: `v0.9.10`) so agents can navigate subsystems, data flows, threading boundaries, and build/test tooling accurately.

> **Document hierarchy (do not duplicate):**
> - [AGENTS.md](../AGENTS.md) — authoritative agent rules, tile/popup contracts, and commit/release policy.
> - [PROJECT_CONTEXT.md](../PROJECT_CONTEXT.md) — live baseline, active work, rejected approaches, and hardware validation status.
> - [ARCHITECTURE.md](../ARCHITECTURE.md) — contributor ownership boundaries, audited risks, and refactoring priorities.
> - `docs-dev/*.md` — protocol deep dives (`bridge-link.md`, `command-encryption.md`, `audio-stream.md`, `calendar.md`, `images.md`).

---

## 1. System Overview

HomeTiles is an embedded smart-home touch-panel firmware for **ESP32-P4** and **ESP32-S3** boards built on **Arduino/ESP-IDF** and **LVGL 9.6.0**. It connects to Home Assistant through the HomeTiles Bridge (over MQTT or a direct encrypted TCP link), serves a browser-based Web Admin UI on port 80, and supports 32 compile-time device profiles (`tools/device-profiles.json`).

### Top-level directory map

| Path | Role |
| --- | --- |
| `HomeTiles.ino` | Application entry point: boot sequence (`setup()`), operating modes, deferred actions, and main `loop()` cadence. |
| `src/core/` | Hardware HAL (`hardware/`), display/LVGL/DMA2D (`display/`), power/sleep (`power/`), NVS settings (`config/`), i18n (`i18n/`), crypto (`security/`), OTA/metadata (`firmware/`), PSRAM helpers (`memory/`), diagnostics (`diagnostics/`). |
| `src/devices/` | 32 compile-time board profiles, panel/touch/SDIO drivers, shared P4 DSI/PPA helpers (`common/`), `Device::Profile` contract. |
| `src/tiles/` | Persistent tile storage & layouts (`config/`), MDI icon store & lookup (`icons/`), runtime state queues & shared rendering (`runtime/`). |
| `src/types/` | Stable `TileType` IDs (`tile_type.h`), capability/routing policies (`tile_type_policy.h`), central registry (`types_registry.*`), and per-type modules (`src/types/<type>/`). |
| `src/ui/` | Screen/tab/gesture coordinator (`ui_manager.*`), unified tile grid & folder caches (`tabs/tiles/`), settings UI (`tabs/settings/`), popups (`popups/`), screensaver (`screensaver/`), status/head bar (`status/`), timers (`timers/`), navigation (`navigation/`), shared visual helpers (`shared/`). |
| `src/network/` | Transport abstraction (`transport/`), single-owner network/MQTT manager (`network_manager.*`), direct Bridge TCP link (`link/`), vendored `PubSubClient` (`vendor/`), MQTT topic routing/handlers (`mqtt/`), Bridge metadata/config (`bridge/`), encrypted command channel (`secure/`). |
| `src/video/` | Remote camera stream receiver/decoder (`camera_stream.*`, `camera_transport.*`, `tcp_ack_*`) and opt-in MIPI-CSI local camera (`local_camera/`). |
| `src/audio/` | I2S/I2C audio codecs (`es7210`, `es8311`, `es8388`), speaker playback (`speaker.*`), Helix MP3 decoder (`helix_mp3/`), wake-word engine (`wakeword/`). |
| `src/web/` | Port-80 Web Admin server (`server/`), AP setup portal (`setup/`), modular browser editor sources (`admin/`), assembled/minified assets (`assets/`, `generated/`). |
| `tools/` | Build scripts, `device-profiles.json`, Web asset/icon/font generators, and host test suites (`tools/tests/<domain>/`). |

---

## 2. Concurrency & Thread Ownership

HomeTiles uses a strict **single-owner** concurrency model on FreeRTOS:

1. **Main Arduino Loop Task (`ARDUINO_RUNNING_CORE`, 16 KB stack)**
   - Sole owner of LVGL (`lv_timer_handler()`), all UI widgets, folder caches, NVS/LittleFS writes, HTTP servers (`webAdminServer`, `webConfigServer`), and application-level MQTT topic handlers.
   - Never shares LVGL calls with background workers.
2. **Network / MQTT Worker Task (`mqttWorker`, opposite core, 12 KB PSRAM stack, `tskIDLE_PRIORITY`)**
   - Sole owner of `BridgeTransportClient` (wrapping `PubSubClient` and `BridgeLinkClient`) and its `NetworkClient` socket.
   - Communicates with the loop task exclusively through:
     - **Inbound queue**: bounded pointer queue (PSRAM payloads) drained on the loop task.
     - **Outbound queues**: separate lanes for control/priority, normal publish, large-buffer publish, and single-slot zero-copy stream publish (used by local camera).
     - **Volatile single-writer flags** (connect status, post-connect pending, disconnect/reconfigure/OTA/recovery requests).
3. **Specialized Workers**
   - `buildUI` (24 KB stack, boot-only): constructs the initial LVGL tree while `setup()` waits on a task notification.
   - **Camera worker** (`src/video/camera_stream.*`): owns stream socket + JPEG decode; exchanges frames with the loop via protected buffer states (`Free`, `Writing`, `Ready`, `Presenting`, `Displayed`).
   - **Local camera worker** (`src/video/local_camera/`): probes MIPI-CSI sensor and streams JPEGs via `mqttStreamPublishSubmit()`.
   - **Media artwork worker**: downloads/decodes cover art off-loop; loop attaches descriptors and frees LVGL-referenced images.
   - **Audio / Wake-word tasks** (`src/audio/`): handle I2S speaker playback (`HTAUD/1` PCM / Helix MP3) and microphone wake-word detection.

### End-to-end data flows

```text
Inbound HA state:
  HA / Bridge -> mqttWorker -> inbound queue -> loop mqtt_process_inbound_queue()
    -> Bridge metadata/state cache -> per-type update queue -> widget binding -> LVGL

User touch action:
  LVGL event -> validated command (optional X25519 seal) -> outbound queue
    -> mqttWorker -> Bridge -> Home Assistant

Web Admin edit:
  Browser editor (draft/autosave) -> HTTP POST -> web_admin_* handler
    -> TileConfig / ConfigManager (LittleFS / NVS) -> pending reload flag
    -> loop tiles_process_reload_requests() -> device UI + browser preview
```

---

## 3. Boot Sequence & Operating Modes (`HomeTiles.ino`)

### Startup order (`setup()`)
1. Configure UART TX buffer (`4096 B` on non-USB-CDC boards) and S3 PSRAM allocation threshold (`>32 B` → PSRAM).
2. Confirm running OTA partition (`esp_ota_mark_app_valid_cancel_rollback()`).
3. `BoardHAL::init()` → LittleFS (`Device::initLittleFS()`) + `mdi_icon_store::begin()` → `CrashLog::logBootDiagnostics()`.
4. Optional SD card init + one-time SD-to-LittleFS migration.
5. `displayManager.init()` (allocates LVGL draw buffers, preferring a fast internal-SRAM band, fallback PSRAM) + panel black warmup where required.
6. NVS init → `tile_renderer_init_cold_storage()` (PSRAM) → `configManager.load()` (or new-panel default seeding).
7. Apply boot-time layout (`grid_layout::apply()`), settings parking, and theme (`ui_theme::set()`), then load `haBridgeConfig`, `tileConfig`, `screensaverConfig`, and `hardwareIo`.
8. Apply screen orientation (`displayManager.applyShownScreen()` + rotation) and show `BootSplash` (kept visible ≥ 2.5 s).
9. `powerManager.init()` and block sleep for 60 s until initial Bridge sync arrives (`allowSleep()` on first `applyJson()`).
10. Hide splash, disable LVGL invalidation, run `buildUI` task, preload screensaver, update status bar, resume first-start setup if needed, re-enable invalidation, and present the completed UI in one transition.
11. Initialize `mqttTopics`, `local_camera`, `command_channel`, `speaker`, `message_settings`, then `networkManager.init()` and start `mqtt_worker_task`.
12. Reset activity timer and start `loop_stall` diagnostics.

### Main `loop()` operating modes (in dispatch order)
1. **Deferred actions**: hotspot toggle, Wi-Fi reconnect/disconnect, HA re-pair, GitHub OTA auto-retry/check/install, icon-file download/upload, reboot.
2. **Web OTA Mode** (`webAdminOtaInProgress()`): suspends display & touch input, services only `webAdminServer.handle()`.
3. **AP / Setup Mode** (`webConfigServer.isRunning()`): stops Web Admin, services LVGL, popups, folder switches, reloads, `webConfigServer.handle()`, with a 10-minute timeout.
4. **Display Sleep Mode** (`powerManager.isInSleep()`): display off, services network/Web Admin/MQTT/local camera/speaker/timers/messages/statusbar/energy, drains all tile queues (`TileUpdateBudget::DrainAll`), polls touch every 20 ms to wake.
5. **Active Mode**:
   - Popup open & shell sync (`process_popup_open()`, `sync_popup_shell()`).
   - Background state & Bridge/visible cache refreshes (paused while camera, popup first-frame, high-perf, or recent Web Admin activity is active).
   - Local sensors, popup queues (sensor/weather/energy/camera), bounded tile update queues (`TileUpdateBudget::Active`; paused up to `1500 ms` while a finger is held down so sliders/scrolls stay smooth), theme/layout reload requests.
   - `lv_timer_handler()`, then deferred folder switch (`tiles_process_pending_folder_switch()`).
   - `delay(1)` → `webAdminServer.handle()`.
   - Post-connect setup, navigation/camera/speaker/timer/head-stack/message/security services, `mqtt_process_inbound_queue()` (bounded 8/4 per pass on S3, unlimited/4 on P4), dynamic slots reload, `networkManager.update()` (every 5th loop).
   - Periodic status bar / NTP / memory watermark logging.

---

## 4. Hardware Abstraction & Device Profiles

- **Compile-time selection**: `src/devices/device_select.h` and `src/devices/active_device.h` select exactly one `DeviceImpl` per build, exposing `Device::Profile` (`screen_width`, `screen_height`, `grid_cols`, `grid_rows`, `grid_gap`, `backlight_input_min`, rotation mode, `Capabilities`, `HardwareIoProfile`).
- **`BoardHAL` (`src/core/hardware/board_hal.*`)**: thin facade over `Device::*` for display push/DMA/rotation/sleep/wake, brightness, touch polling, SD card, and restart.
- **Host catalog**: `tools/device-profiles.json` + `tools/device-catalog.js` define all 32 profiles (ESP32-P4 and ESP32-S3 boards plus 2 layout-test profiles), silicon revisions, transport variants, and installer metadata.
- **Flash-write guards**:
  - `Device::ScopedStorageWrite`: resynchronizes continuous RGB scanout on ESP32-S3 after flash writes.
  - `local_camera::ScopedStorageHold`: pauses built-in MIPI-CSI camera streaming during LittleFS/NVS writes to prevent P4 interrupt-WDT resets.

---

## 5. Configuration & Storage

| Store | Owner | Contents |
| --- | --- | --- |
| **NVS (`Preferences`)** | `ConfigManager` (`src/core/config/`) | Wi-Fi/Ethernet/static IP, MQTT/Bridge settings, language, timezone/POSIX rule, theme, layout, display brightness/rotation/sleep/screensaver, edge swipes, parental-control PIN (`settings_access_record.h`), OTA retry state, pairing keys. |
| **LittleFS (primary)** | `TileConfig` (`src/tiles/config/`) | `PackedTileV7` binary tile grids, folder hierarchy, multi-layout placements (`/_tile_grids/layouts.json`), sidecars (`/_tile_titles`, `/_tile_icon_colors`, `/_tile_weather_sensors`, `/_tile_flow_entities`, long entity IDs), MDI icon pack (`/_mdi_icons_<px>.bin`), `/crashlog.txt`, screensaver files. |
| **SD Card (optional)** | `Device::sdFS()` | Screenshots, user images, legacy migration source. |

- **Layouts (`grid_layout.h`)**: 3 modes (`0` classic, `1` head bar landscape, `2` head bar upright). Folder slot capacity supports up to 64 entries (`grid_slots.h`) so layout-hidden tiles keep their metadata.

---

## 6. Tile System, UI & Popups

### Tile types & registry
- **Stable persisted IDs** (`src/types/tile_type.h`): `0` Empty through `30` Timer (`3` Key, `6` Image, `11` Counter, `13` Radar are retired and keep their numeric IDs).
- **Policies (`src/types/tile_type_policy.h`)**: explicitly separate entity persistence, cached state, popup-mode support, MQTT routing/subscription, icon refresh, and screensaver eligibility.
- **Registry (`src/types/types_registry.cpp`)**: maps each `TileType` to its `TileTypeDescriptor` (renderer, HTTP request handler, Web HTML/CSS/JS emitters, browser `load/save/reset` hooks, default color).
- **Live update budgets (`src/tiles/runtime/tile_update_service.h`)**: bounded per-loop batches in Active mode (e.g., Sensor 6, Switch 6, Climate 4, Cover 4, Binary Sensor 4, Weather 4, Media 2) and full drain in Sleep mode.

### UI & Popups
- **Unified Tile Grid (`src/ui/tabs/tiles/tab_tiles_unified.*`)**: manages active grid, cached hidden folders (4 on S3, 10 on P4), navigation, reloads, and `enqueue_cached_tile_state()`.
- **Themes & Visuals (`src/ui/shared/`)**: Dark, Light, and scheduled Auto themes via `ui_theme` + `SurfaceScope`; shared OKLCH color helpers (`tone_color.h`), rounded corner masks (`rounded_corners.h`), unit typography (`value_unit.h`), and graphs (`area_graph.h`).
- **Popups (`src/ui/popups/`)**: preloaded/reused LVGL trees using shared geometry (`popup_layout.h`, `popup_shell.*`). Sliders use optimistic local updates, remote-echo suppression while dragging, throttled publishes, and guaranteed final publish on release.
- **Icons (`src/tiles/icons/`)**: 445 built-in MDI icons + full 7,447-icon pack in LittleFS with PSRAM raw cache and glyph cache (`glyph_cache.c`).
- **Localization (`src/core/i18n/i18n.*`)**: single `Strings`/`LocaleProfile` table for `en`, `de`, `fr`, `pl`, `cs`, `es`, `sk`, `ru`, consumed by both firmware UI and Web Admin.

---

## 7. Networking, Bridge Link & Security

- **Transports (`src/network/transport/`)**: Wi-Fi (native on S3; ESP-Hosted C6 over SDIO on P4) or native Ethernet. On P4, Ethernet and Wi-Fi STA are mutually exclusive at boot to protect internal DMA RAM; P4 also includes ESP-Hosted RPC liveness probing (`probeWifiDriverHealth`) and DMA-starvation recovery.
- **Dual Bridge Transport (`BridgeTransportClient`)**:
  - **MQTT** (`src/network/vendor/pubsubclient/`): vendored with cooperative `vTaskDelay()` yields in packet reads; dynamic buffer sizing (16 KB normal, 24 KB when media tiles are configured, temporary large buffer for history/energy/bridge responses).
  - **Direct Bridge Link** (`src/network/link/`, TCP port 8140): replaces MQTT once a Bridge address is paired; uses fixed receive buffer, encrypted frames, and streaming receive for large payloads (`docs-dev/bridge-link.md`).
- **Pairing & Command Encryption (`src/network/secure/`, `src/core/security/`)**: X25519 key exchange with 6-digit code (`docs-dev/command-encryption.md`), mDNS advertisement (`pair=1` TXT flag) and IP-based pairing endpoints (`GET/POST /api/link`). Sealed commands protect sensitive device tiles (Lock, Alarm, Fan, etc.).

---

## 8. Web Admin & Browser Editor

- **HTTP Server (`src/web/server/web_admin.cpp`, port 80)**:
  - Route handlers split by domain under `src/web/server/handlers/` (`web_admin_handlers.cpp`, `web_admin_tiles.cpp`, `web_admin_files.cpp`, `web_admin_diagnostics.cpp`, `web_admin_screensaver.cpp`, `web_admin_hardware_io.cpp`, `web_admin_ota.cpp`).
  - Optional password protection (`src/web/server/auth/`): PBKDF2 (300k iterations), session cookies, and `X-HomeTiles-CSRF` header validation, including chunked upload guards.
  - `WebSendPacer`: writes in 4 KB chunks and pauses when lwIP internal TCP backlog exceeds 24 KB.
  - Built-in middleware logs requests taking ≥ 300 ms or dropping internal minimum heap by ≥ 16 KB.
- **Browser JS Assembly (`src/web/admin/bundle.json`)**:
  - 51 ordered JS source units (shared editor under `src/web/admin/`, per-type logic under `src/types/<type>/admin*.js`).
  - `tools/lib/admin-bundle.mjs` concatenates them into `src/web/assets/admin.js`.
  - `tools/generate-web-assets.mjs` strips comments/whitespace via pinned Terser (`compress: false`, `mangle: false`), verifies AST equivalence with Acorn, and writes gzipped C++ headers to `src/web/generated/*.inc`.

---

## 9. Camera, Media & Audio Pipelines

- **Remote Camera (`src/video/camera_stream.*`)**: connects to Bridge `tcp-ack-v1` stream (32 KB chunks ×2, 8 KB ×1 after error), decodes JPEG in hardware on P4 or `tjpgd` on S3, and presents via popup or direct fullscreen framebuffer (`displayBeginFullFrames()`).
- **Local Camera (`src/video/local_camera/`)**: opt-in MIPI-CSI support (`ov02c10`, `ov5647`, `sc202cs`, `sc2336`) publishing JPEGs via `mqttStreamPublishSubmit()`.
- **Audio & Voice (`src/audio/`)**: I2C/I2S codecs (`es7210`, `es8311`, `es8388`), Bridge PCM audio (`HTAUD/1`, lip-synced with camera), Helix MP3 playback, and local wake-word detection feeding Home Assistant voice timers (`src/ui/timers/`).

---

## 10. Build, Test & Verification Workflow

- **Host dependencies**: `npm ci --ignore-scripts` (pins `acorn`, `esptool-js`, `terser`).
- **Host test suite**: `node tools/run-tests.mjs [filter]` recursively discovers `tools/tests/<area>/test-*.mjs` across `audio`, `build`, `core`, `devices`, `display`, `network`, `tiles`, `ui`, and `web`.
- **Web assets**: after editing `src/web/admin/` or `src/types/*/admin*.js`, regenerate with `node tools/generate-web-assets.mjs` and verify with `--check`; run `node --check src/web/assets/admin.js`.
- **Firmware build**: `node tools/fast-build-check.mjs --build-path <cache>` before building; incremental local builds via `tools/build-firmware-local.ps1` / `tools/fast-build.mjs`; compare BIN sizes with `tools/compare-firmware-size.mjs`.

---

## 11. Platform Coupling vs. Portable Boundaries

When adapting or extending HomeTiles for a new platform (for example, Linux / Raspberry Pi Zero):

- **ESP32/Arduino-coupled layers** (must be replaced or shimmed):
  - `HomeTiles.ino` (`setup`/`loop`, FreeRTOS tasks, `esp_ota_*`, `esp_heap_caps`, `millis()`/`delay()`).
  - `src/devices/*` and `src/core/hardware/board_hal.*` (SPI/RGB/MIPI-DSI display, touch, backlight, SD/LittleFS).
  - `src/core/config/config_manager.*` (NVS `Preferences`), `src/core/memory/psram_*`, `src/core/firmware/github_update.*`.
  - `src/network/transport/*`, `src/network/network_manager.*` (`WiFi`, `NetworkClient`, ESP-Hosted), `src/web/server/*` (`WebServer`).
  - Hardware-accelerated P4 paths (PPA rotation, HW JPEG decoder, MIPI-CSI sensors, I2S codecs).
- **Conceptually portable layers** (high reuse value with Arduino `String`/FS shims):
  - Tile type IDs, policies, geometry, and models (`src/types/`, `src/tiles/config/grid_layout.h`, `tile_geometry.h`).
  - LVGL 9.6.0 renderers, themes, layouts, and popups (`src/ui/`, `src/types/*/renderer.cpp`).
  - Central i18n (`src/core/i18n/`), MDI icon store format (`/_mdi_icons_<px>.bin`).
  - Bridge Link / MQTT JSON contracts, X25519 command encryption (`src/core/security/`, `src/network/secure/`), and the Web Admin frontend (`src/web/admin/`).
