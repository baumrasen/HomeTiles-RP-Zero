#include <Arduino.h>
#include <WebServer.h>
#include <WiFi.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

#include <lvgl.h>

#include "bridge_worker.h"
#include "link_pairing.h"
#include "runtime_bridge.h"

#include "src/core/config/config_manager.h"
#include "src/core/diagnostics/crash_log.h"
#include "src/core/display/display_manager.h"
#include "src/core/hardware/board_hal.h"
#include "src/io/hardware_io.h"
#include "src/network/bridge/bridge_images.h"
#include "src/network/bridge/entity_search.h"
#include "src/network/mqtt/mqtt_handlers.h"
#include "src/network/network_manager.h"
#include "src/network/secure/command_channel.h"
#include "src/network/transport/network_transport.h"
#include "src/network/transport/usb_ethernet_backend.h"
#include "src/tiles/icons/mdi_icon_store.h"
#include "src/tiles/runtime/tile_renderer.h"
#include "src/types/binary_sensor/renderer.h"
#include "src/types/calendar/calendar_store.h"
#include "src/types/calendar/calendar_tile.h"
#include "src/types/camera/renderer.h"
#include "src/types/climate/renderer.h"
#include "src/types/cover/renderer.h"
#include "src/types/datetime/renderer.h"
#include "src/types/device/device_tile.h"
#include "src/types/energy/energy_data.h"
#include "src/types/media/renderer.h"
#include "src/types/number/renderer.h"
#include "src/types/pixelanim/renderer.h"
#include "src/types/scene/renderer.h"
#include "src/types/select/renderer.h"
#include "src/types/switch/renderer.h"
#include "src/types/timer/renderer.h"
#include "src/types/vacuum/vacuum_tile.h"
#include "src/types/value/value_control.h"
#include "src/ui/screensaver/image_screensaver.h"
#include "src/ui/screensaver/screensaver_config.h"
#include "src/ui/shared/theme_schedule.h"
#include "src/ui/shared/ui_theme.h"
#include "src/video/camera_transport.h"
#include "src/ui/tabs/settings/settings_model.h"
#include "src/ui/tabs/settings/tab_settings.h"
#include "src/ui/tabs/tiles/home_bar.h"
#include "src/ui/tabs/tiles/tab_tiles_unified.h"
#include "src/ui/ui_manager.h"
#include "src/video/camera_stream.h"
#include "src/video/local_camera/local_camera.h"
#include "src/audio/audio_out.h"
#include "src/web/server/web_admin.h"

WiFiClass WiFi;

namespace {

hometiles_linux::WebAdminRuntimeHooks g_hooks{};

void sendNotSupportedOnLinux(WebServer& server, const char* feature) {
  String body = "{\"ok\":false,\"error\":\"Not supported on Linux: ";
  body += feature ? feature : "feature";
  body += "\"}";
  server.send(501, "application/json", body);
}

}  // namespace

namespace hometiles_linux {

void setWebAdminRuntimeHooks(WebAdminRuntimeHooks hooks) {
  g_hooks = std::move(hooks);
}

}  // namespace hometiles_linux

// ============================================================================
// Device ID, Network, Command Channel, Display & Tile Reload Bridges
// ============================================================================

// Linux embeds the full 7,447-icon MDI fonts directly in the binary, so no
// external LittleFS icon pack file is required.
namespace mdi_icon_store {
void begin() { std::printf("[Icons] Full 7447 MDI icons built-in (Linux)\n"); }
State state() { return State::Ready; }
const char* file_path() { return "/_mdi_icons_48.bin"; }
const char* release_file_name() { return "hometiles-icons-48.bin"; }
uint32_t file_bytes() { return 0; }
bool begin_write(uint32_t, String&) { return false; }
bool write(const uint8_t*, size_t) { return false; }
bool finish_write(String&) { return false; }
void release_file() {}
uint32_t icon_count() { return 7447; }
uint32_t builtin_count() { return 7447; }
String release_file_url() { return String(); }
void request_download() {}
bool take_download_request() { return false; }
bool upload_begin(String& error) { error = "Not needed on Linux"; return false; }
bool upload_write(const uint8_t*, size_t, String&) { return false; }
bool upload_finish(String&) { return false; }
void upload_discard() {}
bool upload_ready() { return false; }
bool install_upload(String&) { return false; }
bool download_due() { return false; }
void note_download_attempt() {}
void clear_download_attempts() {}
void note_failure(const String&) {}
String last_failure() { return String(); }
}  // namespace mdi_icon_store

void buildDeviceId(char* out, size_t size) {
  if (!out || size == 0) return;
  const std::string id = g_hooks.bridge ? g_hooks.bridge->deviceId()
                                        : hometiles_linux::BridgeWorker::computeLinuxDeviceId();
  std::snprintf(out, size, "%s", id.c_str());
}

NetworkTransportManager networkTransport;
bool NetworkTransportManager::isConnected() const { return true; }
const char* NetworkTransportManager::activeName() const { return "Linux"; }
bool NetworkTransportManager::deviceSupportsEthernet() { return true; }
IPAddress NetworkTransportManager::localIP() const { return IPAddress(127, 0, 0, 1); }

UsbEthernetBackend usbEthernetBackend;
UsbEthernetSnapshot UsbEthernetBackend::snapshot() const { return UsbEthernetSnapshot{}; }

HomeTilesNetworkManager networkManager;
void HomeTilesNetworkManager::requestMqttReconfigure() {
  if (g_hooks.on_mqtt_reconfigure) g_hooks.on_mqtt_reconfigure();
}
void HomeTilesNetworkManager::publishBridgeRequest(bool) {}

void mqttReloadDynamicSlots(bool) {}
void mqttRequestDynamicSlotsReload(uint32_t) {}

namespace command_channel {
bool shownAsPaired() { return g_hooks.pairing && g_hooks.pairing->hasKey(); }
bool linkWindowOpen() { return g_hooks.pairing && g_hooks.pairing->isWindowOpen(); }
bool replaceByLink() {
  if (g_hooks.pairing) g_hooks.pairing->clearPairing();
  return true;
}
void acceptLinkSetup(const char* /*host*/, uint16_t /*port*/) {
  if (g_hooks.on_mqtt_reconfigure) g_hooks.on_mqtt_reconfigure();
}
}  // namespace command_channel

DisplayManager displayManager;
void DisplayManager::setInputEnabled(bool) {}

void tiles_request_reload_all() {
  if (g_hooks.on_grid_reload) g_hooks.on_grid_reload();
}
void tiles_request_reload(GridType) {
  if (g_hooks.on_grid_reload) g_hooks.on_grid_reload();
}
void tiles_request_reload_if_loaded(GridType) {
  if (g_hooks.on_grid_reload) g_hooks.on_grid_reload();
}
bool tiles_show_active_layout_now() {
  if (g_hooks.on_grid_reload) g_hooks.on_grid_reload();
  return true;
}
void tiles_rebuild_heads(bool) {
  if (g_hooks.on_grid_reload) g_hooks.on_grid_reload();
}
void tiles_invalidate_folder(uint16_t) {}
void tiles_invalidate_folder_only(uint16_t) {}
void tiles_switch_to_folder(uint16_t folder_id) {
  if (g_hooks.on_folder_switch) g_hooks.on_folder_switch(folder_id);
}
bool tiles_get_cached_entity_payload(const char* entity_id, String& out) {
  std::string val;
  if (!hometiles_linux::getCachedEntityPayload(entity_id, val)) return false;
  out = String(val.c_str());
  return true;
}
bool tiles_get_cached_entity_payload_signature(const char* entity_id,
                                               uint32_t& hash_out,
                                               size_t& len_out) {
  std::string val;
  if (!hometiles_linux::getCachedEntityPayload(entity_id, val)) return false;
  uint32_t h = 2166136261u;
  for (unsigned char c : val) {
    h ^= c;
    h *= 16777619u;
  }
  hash_out = h;
  len_out = val.size();
  return true;
}
bool tile_renderer_media_cover_color(const String&, uint32_t&) { return false; }

void settings_refresh_language() {
  if (g_hooks.on_grid_reload) g_hooks.on_grid_reload();
}
void UIManager::refreshSettingsGestureZone() {}
void UIManager::scheduleNtpSync(uint32_t) {}

namespace theme_schedule {
uint8_t effective(uint8_t mode) { return mode == 1 ? 1 : 0; }
bool store(uint8_t mode) {
  ui_theme::set(effective(mode));
  if (g_hooks.on_grid_reload) g_hooks.on_grid_reload();
  return true;
}
void note_sun(const weather_icons::SunTimes&) {}
}  // namespace theme_schedule

namespace BoardHAL {
void prepareForRestart() {}
void restart() {
  if (g_hooks.on_restart) g_hooks.on_restart();
}
}  // namespace BoardHAL

namespace CrashLog {
bool hasCoreDump() { return false; }
String coreDumpSummaryLine() { return String(); }
}  // namespace CrashLog

namespace camera_transport {
Request request() { return Request{32768u, 2u, true}; }
void stream_started(bool) {}
void popup_closed() {}
void planned_restart() {}
void fall_back(const char*) {}
}  // namespace camera_transport

namespace settings_model {
bool bridge_route(char* out, size_t size) {
  if (!out || size == 0) return false;
  const std::string status = g_hooks.bridge ? g_hooks.bridge->statusText() : "Offline";
  std::snprintf(out, size, "%s", status.c_str());
  return true;
}
}  // namespace settings_model

namespace home_bar {
Geometry geometry() {
  return Geometry{};
}
void format_time(char* out, size_t size) {
  if (!out || size == 0) return;
  std::time_t now = std::time(nullptr);
  std::tm tm_now{};
  localtime_r(&now, &tm_now);
  std::snprintf(out, size, "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
}
const char* home_title(const char* fallback) { return fallback ? fallback : "Home"; }
const char* home_icon() { return "home"; }
DotSizes dot_sizes() { return DotSizes{}; }
uint32_t dot_color(bool active) { return active ? 0x2B7FFF : 0x6E6E73; }
NavPlaces nav_places() { return NavPlaces{}; }
}  // namespace home_bar

namespace entity_search {
bool available() { return false; }
uint32_t start(const String&, const String&, uint32_t) { return 0; }
bool result(uint32_t, String&) { return false; }
void scheduleTilesReport() {}
const String& sourceStatus() {
  static const String empty;
  return empty;
}
}  // namespace entity_search

namespace local_camera {
void beginStorageHold() {}
void endStorageHold() {}
void appendStatusJson(String&) {}
const char* stateName() { return "off"; }
uint8_t streamMode() { return 0; }
local_camera_stream::CustomMode customMode() { return local_camera_stream::CustomMode{}; }
uint16_t imageWidth() { return 0; }
uint16_t imageHeight() { return 0; }
local_camera_contract::ImageSettings imageSettings() { return local_camera_contract::ImageSettings{}; }
uint8_t rotation() { return 0; }
bool mirror() { return false; }
bool redBlueSwap() { return false; }
IndicatorStyle indicatorStyle() { return IndicatorStyle{}; }
}  // namespace local_camera

bool HardwareIoManager::localEntityInfo(uint8_t, String&, String&, HardwareIoType&) const {
  return false;
}

ScreensaverConfigStore::ScreensaverConfigStore() {}
ScreensaverConfigStore screensaverConfig;
TileGridConfig& ScreensaverConfigStore::gridStorage() const {
  static TileGridConfig empty{};
  return empty;
}
void ScreensaverConfigStore::previewTileGrid(const TileGridConfig&) {}
bool ScreensaverConfigStore::replaceTileGrid(const TileGridConfig&) { return true; }
ScreensaverConfigStore::ClockPlace ScreensaverConfigStore::clockPlace(grid_layout::Layout) const {
  return ClockPlace{};
}
bool ScreensaverConfigStore::setClockPlace(grid_layout::Layout, const ClockPlace&) { return true; }

void image_screensaver_config_changed(const String&) {}
bool image_screensaver_show_tiles_now() { return false; }
void image_screensaver_tiles_changed() {}

namespace voice_timers {
bool supported() { return false; }
}  // namespace voice_timers

void energy_append_cached_entity_ids(std::vector<String>&) {}
void energy_append_tile_entity_ids(std::vector<String>&) {}
String energy_find_cached_unit(const String&) { return String(); }
String energy_source_name(const String& id) { return haBridgeConfig.findSensorName(id); }

void webAdminServiceOta() {}

// Fallback renderer symbols referenced by types_registry.cpp for tile types not yet native on Linux.
lv_obj_t* render_pixelanim_tile(lv_obj_t*, int, int, const Tile&, uint8_t) { return nullptr; }
lv_obj_t* render_timer_tile(lv_obj_t*, int, int, const Tile&, uint8_t) { return nullptr; }

// ============================================================================
// ESP32-hardware-only WebAdminServer handlers stubbed cleanly for Linux
// ============================================================================

void WebAdminServer::handleGetScreensaver() {
  const auto& grid = grid_layout::shown();
  char buf[256];
  std::snprintf(buf, sizeof(buf),
                "{\"success\":true,\"enabled\":false,\"mode\":0,\"screen_width\":%u,"
                "\"screen_height\":%u,\"grid_cols\":%u,\"grid_rows\":%u,\"wallpapers\":[]}",
                static_cast<unsigned>(grid.screen_w), static_cast<unsigned>(grid.screen_h),
                static_cast<unsigned>(grid.cols), static_cast<unsigned>(grid.rows));
  server.send(200, "application/json", buf);
}
void WebAdminServer::handleSaveScreensaver() {
  server.send(200, "application/json", "{\"success\":true}");
}
void WebAdminServer::handleGetHardwareIo() {
  server.send(200, "application/json", "{\"supported\":false,\"channels\":[]}");
}
void WebAdminServer::handleSaveHardwareIo() {
  sendNotSupportedOnLinux(server, "hardware_io");
}
void WebAdminServer::handleLocalCamera() {
  server.send(200, "application/json", "{\"supported\":false,\"enabled\":false}");
}
void WebAdminServer::handleNotifications() {
  server.send(200, "application/json", "{\"rules\":[],\"active\":[]}");
}
void WebAdminServer::handleNotificationAction() {
  server.send(200, "application/json", "{\"ok\":true}");
}
void WebAdminServer::handleGetScreensaverWallpaper() {
  server.send(404, "text/plain", "No wallpaper");
}
void WebAdminServer::handleGetSdImages() {
  server.send(200, "application/json", "{\"images\":[]}");
}
namespace {

constexpr const char* kLinuxScreenshotPath = "/tmp/hometiles-screenshot.png";

uint32_t pngCrc32(const uint8_t* data, size_t len, uint32_t crc = 0xFFFFFFFFu) {
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
  }
  return crc;
}

void writeBe32(uint8_t* dst, uint32_t v) {
  dst[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
  dst[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
  dst[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
  dst[3] = static_cast<uint8_t>(v & 0xFFu);
}

bool writePngChunk(FILE* fp, const char type[4], const uint8_t* data, size_t len) {
  uint8_t hdr[8];
  writeBe32(hdr, static_cast<uint32_t>(len));
  std::memcpy(hdr + 4, type, 4);
  if (std::fwrite(hdr, 1, 8, fp) != 8) return false;
  if (len > 0 && std::fwrite(data, 1, len, fp) != len) return false;
  uint32_t crc = pngCrc32(reinterpret_cast<const uint8_t*>(type), 4, 0xFFFFFFFFu);
  if (len > 0) crc = pngCrc32(data, len, crc);
  crc ^= 0xFFFFFFFFu;
  uint8_t crc_be[4];
  writeBe32(crc_be, crc);
  return std::fwrite(crc_be, 1, 4, fp) == 4;
}

bool writeRgb565DrawBufAsPng(const lv_draw_buf_t* draw_buf, const char* path, std::string& error) {
  if (!draw_buf || !draw_buf->data) {
    error = "Screenshot buffer missing";
    return false;
  }
  if (draw_buf->header.cf != LV_COLOR_FORMAT_RGB565) {
    error = "Unsupported screenshot color format";
    return false;
  }
  const int32_t width = draw_buf->header.w;
  const int32_t height = draw_buf->header.h;
  const uint32_t stride = draw_buf->header.stride;
  if (width <= 0 || height <= 0 || stride < static_cast<uint32_t>(width) * 2u) {
    error = "Invalid screenshot dimensions";
    return false;
  }
  const size_t row_bytes = 1u + static_cast<size_t>(width) * 3u;
  if (row_bytes > 65535u) {
    error = "Screenshot width too large";
    return false;
  }

  FILE* fp = std::fopen(path, "wb");
  if (!fp) {
    error = "Failed to open screenshot file for writing";
    return false;
  }

  static const uint8_t kPngSig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  bool ok = (std::fwrite(kPngSig, 1, 8, fp) == 8);

  uint8_t ihdr[13] = {};
  writeBe32(ihdr + 0, static_cast<uint32_t>(width));
  writeBe32(ihdr + 4, static_cast<uint32_t>(height));
  ihdr[8] = 8;   // bit depth
  ihdr[9] = 2;   // truecolor RGB
  ihdr[10] = 0;  // deflate compression
  ihdr[11] = 0;  // adaptive filter
  ihdr[12] = 0;  // no interlace
  if (ok) ok = writePngChunk(fp, "IHDR", ihdr, sizeof(ihdr));

  // Zlib stream header (CMF=0x78, FLG=0x01 -> no preset dict, fastest)
  static const uint8_t kZlibHdr[2] = {0x78, 0x01};
  if (ok) ok = writePngChunk(fp, "IDAT", kZlibHdr, sizeof(kZlibHdr));

  std::vector<uint8_t> block(5u + row_bytes);
  uint32_t s1 = 1u;
  uint32_t s2 = 0u;
  const uint16_t len16 = static_cast<uint16_t>(row_bytes);
  const uint16_t nlen16 = static_cast<uint16_t>(~len16);

  for (int32_t y = 0; ok && y < height; ++y) {
    block[0] = (y == height - 1) ? 0x01u : 0x00u;  // BFINAL | BTYPE=00 (stored)
    block[1] = static_cast<uint8_t>(len16 & 0xFFu);
    block[2] = static_cast<uint8_t>((len16 >> 8) & 0xFFu);
    block[3] = static_cast<uint8_t>(nlen16 & 0xFFu);
    block[4] = static_cast<uint8_t>((nlen16 >> 8) & 0xFFu);

    uint8_t* dst = block.data() + 5;
    dst[0] = 0x00u;  // PNG filter type 0 (None)
    const uint16_t* src_px = reinterpret_cast<const uint16_t*>(
        draw_buf->data + static_cast<size_t>(y) * stride);
    uint8_t* p = dst + 1;
    for (int32_t x = 0; x < width; ++x) {
      const uint16_t px = src_px[x];
      p[0] = static_cast<uint8_t>(((px >> 11) & 0x1Fu) * 255u / 31u);
      p[1] = static_cast<uint8_t>(((px >> 5) & 0x3Fu) * 255u / 63u);
      p[2] = static_cast<uint8_t>((px & 0x1Fu) * 255u / 31u);
      p += 3;
    }

    for (size_t i = 0; i < row_bytes; ++i) {
      s1 += dst[i];
      if (s1 >= 65521u) s1 -= 65521u;
      s2 += s1;
      if (s2 >= 65521u) s2 -= 65521u;
    }

    ok = writePngChunk(fp, "IDAT", block.data(), block.size());
  }

  uint8_t adler_be[4];
  writeBe32(adler_be, (s2 << 16) | s1);
  if (ok) ok = writePngChunk(fp, "IDAT", adler_be, sizeof(adler_be));
  if (ok) ok = writePngChunk(fp, "IEND", nullptr, 0);

  std::fclose(fp);
  if (!ok) {
    error = "Failed to write PNG screenshot";
  }
  return ok;
}

}  // namespace

void WebAdminServer::handleCreateScreenshot() {
  lv_obj_t* screen = lv_screen_active();
  if (!screen) {
    server.send(500, "application/json", "{\"success\":false,\"error\":\"No active LVGL screen\"}");
    return;
  }
  lv_draw_buf_t* snap = lv_snapshot_take(screen, LV_COLOR_FORMAT_RGB565);
  if (!snap) {
    server.send(500, "application/json", "{\"success\":false,\"error\":\"lv_snapshot_take failed\"}");
    return;
  }

  // Composite lv_layer_top() when a popup overlay is active so screenshots show open popups.
  if (lv_obj_t* top = lv_layer_top()) {
    if (lv_obj_get_child_count(top) > 0) {
      lv_draw_buf_t* overlay = lv_snapshot_take(top, LV_COLOR_FORMAT_ARGB8888);
      if (overlay && overlay->data &&
          overlay->header.w == snap->header.w && overlay->header.h == snap->header.h) {
        const int32_t w = snap->header.w;
        const int32_t h = snap->header.h;
        for (int32_t y = 0; y < h; ++y) {
          uint16_t* dst = reinterpret_cast<uint16_t*>(snap->data + static_cast<size_t>(y) * snap->header.stride);
          const uint8_t* src = overlay->data + static_cast<size_t>(y) * overlay->header.stride;
          for (int32_t x = 0; x < w; ++x) {
            const uint8_t a = src[x * 4 + 3];
            if (a == 0) continue;
            const uint8_t sb = src[x * 4 + 0];
            const uint8_t sg = src[x * 4 + 1];
            const uint8_t sr = src[x * 4 + 2];
            uint8_t r = sr, g = sg, b = sb;
            if (a < 255) {
              const uint16_t bg = dst[x];
              const uint8_t br = static_cast<uint8_t>(((bg >> 11) & 0x1Fu) * 255u / 31u);
              const uint8_t bgc = static_cast<uint8_t>(((bg >> 5) & 0x3Fu) * 255u / 63u);
              const uint8_t bb = static_cast<uint8_t>((bg & 0x1Fu) * 255u / 31u);
              const uint16_t inv = 255u - a;
              r = static_cast<uint8_t>((sr * a + br * inv) / 255u);
              g = static_cast<uint8_t>((sg * a + bgc * inv) / 255u);
              b = static_cast<uint8_t>((sb * a + bb * inv) / 255u);
            }
            dst[x] = static_cast<uint16_t>(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
          }
        }
      }
      if (overlay) lv_draw_buf_destroy(overlay);
    }
  }

  std::string error;
  const bool ok = writeRgb565DrawBufAsPng(snap, kLinuxScreenshotPath, error);
  lv_draw_buf_destroy(snap);

  if (!ok) {
    String body = "{\"success\":false,\"error\":\"";
    body += error.c_str();
    body += "\"}";
    server.send(500, "application/json", body);
    return;
  }
  std::printf("[Screenshot] Saved %s\n", kLinuxScreenshotPath);
  server.send(200, "application/json", "{\"success\":true,\"path\":\"/ui_screenshot.png\"}");
}

void WebAdminServer::handleDownloadScreenshot() {
  FILE* fp = std::fopen(kLinuxScreenshotPath, "rb");
  if (!fp) {
    server.send(404, "text/plain", "No screenshot available");
    return;
  }
  std::fseek(fp, 0, SEEK_END);
  const long sz = std::ftell(fp);
  std::fseek(fp, 0, SEEK_SET);
  if (sz <= 0) {
    std::fclose(fp);
    server.send(500, "text/plain", "Empty screenshot file");
    return;
  }

  server.sendHeader("Content-Disposition", "attachment; filename=\"linux_rpz-ui-screenshot.png\"");
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(static_cast<size_t>(sz));
  server.send(200, "image/png", "");

  char buf[16384];
  size_t n = 0;
  while ((n = std::fread(buf, 1, sizeof(buf), fp)) > 0) {
    server.sendContent(buf, n);
  }
  std::fclose(fp);
}
void WebAdminServer::handlePrepareOtaUpload() {
  sendNotSupportedOnLinux(server, "ota");
}
void WebAdminServer::handleOtaUpdate() {
  sendNotSupportedOnLinux(server, "ota");
}
void WebAdminServer::handleOtaRawUpdate() {
  sendNotSupportedOnLinux(server, "ota");
}
void WebAdminServer::handleIconFileDownload() {
  server.send(404, "text/plain", "No icon file");
}
void WebAdminServer::handleIconFileUpload() {}
void WebAdminServer::handleIconFileUploadDone() {
  sendNotSupportedOnLinux(server, "icon_upload");
}
void WebAdminServer::handleOtaUploadDone() {
  sendNotSupportedOnLinux(server, "ota");
}
void WebAdminServer::handleStartOtaInstall() {
  sendNotSupportedOnLinux(server, "ota");
}
void WebAdminServer::handleGetOtaStatus() {
  server.send(200, "application/json", "{\"active\":false,\"state\":\"idle\"}");
}
void WebAdminServer::handleGithubUpdateCheck() {
  server.send(200, "application/json", "{\"available\":false}");
}
void WebAdminServer::handleGithubUpdateInstall() {
  sendNotSupportedOnLinux(server, "github_ota");
}
void WebAdminServer::handleGetGithubUpdateStatus() {
  server.send(200, "application/json", "{\"active\":false}");
}
void WebAdminServer::handleFileManagerList() {
  server.send(200, "application/json", "{\"files\":[]}");
}
void WebAdminServer::handleFileManagerDownload() {
  server.send(404, "text/plain", "Not found");
}
void WebAdminServer::handleFileManagerDelete() {
  sendNotSupportedOnLinux(server, "file_manager");
}
void WebAdminServer::handleFileManagerRename() {
  sendNotSupportedOnLinux(server, "file_manager");
}
void WebAdminServer::handleFileManagerMkdir() {
  sendNotSupportedOnLinux(server, "file_manager");
}
void WebAdminServer::handleFileManagerUpload() {}
void WebAdminServer::handleFileManagerUploadDone() {
  sendNotSupportedOnLinux(server, "file_manager");
}
void WebAdminServer::handleCoreDumpDownload() {
  server.send(404, "text/plain", "No coredump");
}
void WebAdminServer::handleCoreDumpErase() {
  server.send(200, "application/json", "{\"ok\":true}");
}
void WebAdminServer::handleCrashLogDownload() {
  server.send(404, "text/plain", "No crash log");
}
void WebAdminServer::handleSdDiagnosticsDownload() {
  server.send(404, "text/plain", "No SD diagnostics");
}
void WebAdminServer::handleAudio() {
  server.send(200, "application/json",
              "{\"success\":true,\"audio\":{\"panel_available\":false,\"panel\":false,\"speakers\":[]}}");
}
void WebAdminServer::handleAudioTest() {
  sendNotSupportedOnLinux(server, "audio");
}

namespace audio_out {
bool panelAvailable() { return false; }
bool anyOutput() { return false; }
String summary(const i18n::Strings& tr) {
  return String(tr.audio_none ? tr.audio_none : "Silent");
}
}  // namespace audio_out
