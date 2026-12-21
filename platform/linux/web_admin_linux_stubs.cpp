#include <Arduino.h>
#include <WebServer.h>
#include <WiFi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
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
#include "src/audio/speaker.h"
#include "src/core/power/power_manager.h"
#include "src/ui/assist/assist_card.h"
#include "src/ui/navigation/view_navigation.h"
#include "src/ui/status/status_menu.h"
#include "src/ui/timers/timer_ui.h"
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

void image_screensaver_config_changed(const String&) {}
bool image_screensaver_show_tiles_now() { return false; }
void image_screensaver_tiles_changed() {}

void energy_append_cached_entity_ids(std::vector<String>&) {}
void energy_append_tile_entity_ids(std::vector<String>&) {}
String energy_find_cached_unit(const String&) { return String(); }
String energy_source_name(const String& id) { return haBridgeConfig.findSensorName(id); }

void webAdminServiceOta() {}

// ============================================================================
// ESP32-hardware-only WebAdminServer handlers stubbed cleanly for Linux
// ============================================================================

void WebAdminServer::handleGetHardwareIo() {
  server.send(200, "application/json", "{\"supported\":false,\"channels\":[]}");
}
void WebAdminServer::handleSaveHardwareIo() {
  sendNotSupportedOnLinux(server, "hardware_io");
}
void WebAdminServer::handleLocalCamera() {
  server.send(200, "application/json", "{\"supported\":false,\"enabled\":false}");
}
namespace {

std::string linuxFsRoot() {
  const std::string& root = Device::storageFS().rootDir();
  return root.empty() ? std::string("/var/lib/hometiles/fs") : root;
}

bool normalizeLinuxRelPath(const String& raw, std::string& out_rel) {
  std::string s(raw.c_str());
  for (char& c : s) {
    if (c == '\\') c = '/';
  }
  while (!s.empty() && s.front() == '/') s.erase(s.begin());
  while (!s.empty() && s.back() == '/') s.pop_back();
  if (s.find("..") != std::string::npos || s.find('\0') != std::string::npos) {
    return false;
  }
  out_rel = s;
  return true;
}

std::string joinLinuxFsPath(const std::string& rel) {
  std::string root = linuxFsRoot();
  while (root.size() > 1 && root.back() == '/') root.pop_back();
  if (rel.empty()) return root;
  return root + "/" + rel;
}

void appendJsonEscaped(String& out, const char* s) {
  out += '"';
  for (const char* p = s ? s : ""; *p; ++p) {
    const unsigned char c = static_cast<unsigned char>(*p);
    if (c == '"') out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if (c >= 0x20) out += static_cast<char>(c);
  }
  out += '"';
}

const char* contentTypeForExt(const std::string& path) {
  auto ends = [&](const char* ext) {
    const size_t el = std::strlen(ext);
    if (path.size() < el) return false;
    for (size_t i = 0; i < el; ++i) {
      char a = path[path.size() - el + i];
      char b = ext[i];
      if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
      if (a != b) return false;
    }
    return true;
  };
  if (ends(".png")) return "image/png";
  if (ends(".jpg") || ends(".jpeg")) return "image/jpeg";
  if (ends(".bmp")) return "image/bmp";
  if (ends(".webp")) return "image/webp";
  if (ends(".json")) return "application/json";
  if (ends(".txt") || ends(".log")) return "text/plain; charset=utf-8";
  return "application/octet-stream";
}

bool isImageOrAnimExt(const std::string& name) {
  auto ends = [&](const char* ext) {
    const size_t el = std::strlen(ext);
    if (name.size() < el) return false;
    for (size_t i = 0; i < el; ++i) {
      char a = name[name.size() - el + i];
      char b = ext[i];
      if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
      if (a != b) return false;
    }
    return true;
  };
  return ends(".jpg") || ends(".jpeg") || ends(".png") || ends(".bmp") || ends(".panim");
}

FILE* g_fm_upload_fp = nullptr;
bool g_fm_upload_ok = false;
std::string g_fm_upload_error;

}  // namespace

void WebAdminServer::handleGetSdImages() {
  std::vector<std::string> images;
  auto scanDir = [&](const std::string& subdir) {
    const std::string dir_path = joinLinuxFsPath(subdir);
    DIR* dir = ::opendir(dir_path.c_str());
    if (!dir) return;
    while (dirent* ent = ::readdir(dir)) {
      const std::string name(ent->d_name);
      if (name.empty() || name[0] == '.') continue;
      if (isImageOrAnimExt(name)) {
        images.push_back(subdir.empty() ? ("/" + name) : ("/" + subdir + "/" + name));
      }
    }
    ::closedir(dir);
  };
  scanDir("");
  scanDir("images");
  scanDir("wallpapers");
  scanDir("animations");
  std::sort(images.begin(), images.end());

  String json = "{\"images\":[";
  for (size_t i = 0; i < images.size(); ++i) {
    if (i > 0) json += ',';
    appendJsonEscaped(json, images[i].c_str());
  }
  json += "]}";
  server.send(200, "application/json", json);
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
  std::string rel;
  if (!normalizeLinuxRelPath(server.arg("path"), rel)) {
    server.send(400, "application/json", "{\"success\":false,\"error\":\"Invalid path\"}");
    return;
  }
  const std::string full_dir = joinLinuxFsPath(rel);
  DIR* dir = ::opendir(full_dir.c_str());
  if (!dir) {
    server.send(404, "application/json", "{\"success\":false,\"error\":\"Directory not found\"}");
    return;
  }
  struct Entry {
    std::string name;
    std::string path;
    bool is_dir = false;
    size_t size = 0;
  };
  std::vector<Entry> entries;
  while (dirent* ent = ::readdir(dir)) {
    const std::string name(ent->d_name);
    if (name == "." || name == "..") continue;
    const std::string child_rel = rel.empty() ? name : (rel + "/" + name);
    const std::string child_full = joinLinuxFsPath(child_rel);
    struct stat st{};
    if (::stat(child_full.c_str(), &st) != 0) continue;
    Entry e;
    e.name = name;
    e.path = "/" + child_rel;
    e.is_dir = S_ISDIR(st.st_mode);
    e.size = e.is_dir ? 0 : static_cast<size_t>(st.st_size);
    entries.push_back(std::move(e));
  }
  ::closedir(dir);
  std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
    if (a.is_dir != b.is_dir) return a.is_dir;
    return a.name < b.name;
  });

  const String fs_arg = server.arg("fs").length() ? server.arg("fs") : String("sd");
  String json = "{\"success\":true,\"fs\":";
  appendJsonEscaped(json, fs_arg.c_str());
  json += ",\"path\":";
  appendJsonEscaped(json, rel.empty() ? "/" : ("/" + rel).c_str());
  json += ",\"used\":0,\"total\":1073741824,\"entries\":[";
  for (size_t i = 0; i < entries.size(); ++i) {
    if (i > 0) json += ',';
    json += "{\"name\":";
    appendJsonEscaped(json, entries[i].name.c_str());
    json += ",\"path\":";
    appendJsonEscaped(json, entries[i].path.c_str());
    json += ",\"dir\":";
    json += entries[i].is_dir ? "true" : "false";
    json += ",\"size\":";
    json += String(static_cast<unsigned long>(entries[i].size));
    json += '}';
  }
  json += "]}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json);
}

void WebAdminServer::handleFileManagerDownload() {
  std::string rel;
  if (!normalizeLinuxRelPath(server.arg("path"), rel) || rel.empty()) {
    server.send(400, "text/plain", "Invalid path");
    return;
  }
  const std::string full = joinLinuxFsPath(rel);
  FILE* fp = std::fopen(full.c_str(), "rb");
  if (!fp) {
    server.send(404, "text/plain", "Not found");
    return;
  }
  std::fseek(fp, 0, SEEK_END);
  const long sz = std::ftell(fp);
  std::fseek(fp, 0, SEEK_SET);
  if (sz < 0) {
    std::fclose(fp);
    server.send(500, "text/plain", "Read error");
    return;
  }
  const size_t slash = rel.find_last_of('/');
  const std::string base = (slash == std::string::npos) ? rel : rel.substr(slash + 1);
  server.sendHeader("Content-Disposition", String("attachment; filename=\"") + base.c_str() + "\"");
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(static_cast<size_t>(sz));
  server.send(200, contentTypeForExt(full), "");
  char buf[16384];
  size_t n = 0;
  while ((n = std::fread(buf, 1, sizeof(buf), fp)) > 0) {
    server.sendContent(buf, n);
  }
  std::fclose(fp);
}

void WebAdminServer::handleFileManagerDelete() {
  std::string rel;
  if (!normalizeLinuxRelPath(server.arg("path"), rel) || rel.empty()) {
    server.send(400, "application/json", "{\"success\":false,\"error\":\"Invalid path\"}");
    return;
  }
  const std::string full = joinLinuxFsPath(rel);
  struct stat st{};
  if (::stat(full.c_str(), &st) != 0) {
    server.send(404, "application/json", "{\"success\":false,\"error\":\"Not found\"}");
    return;
  }
  const int rc = S_ISDIR(st.st_mode) ? ::rmdir(full.c_str()) : ::unlink(full.c_str());
  if (rc != 0) {
    server.send(409, "application/json", "{\"success\":false,\"error\":\"Delete failed\"}");
    return;
  }
  server.send(200, "application/json", "{\"success\":true}");
}

void WebAdminServer::handleFileManagerRename() {
  std::string rel;
  std::string new_name = server.arg("new_name").c_str();
  if (!normalizeLinuxRelPath(server.arg("path"), rel) || rel.empty() ||
      new_name.empty() || new_name.find('/') != std::string::npos ||
      new_name.find("..") != std::string::npos) {
    server.send(400, "application/json", "{\"success\":false,\"error\":\"Invalid name\"}");
    return;
  }
  const size_t slash = rel.find_last_of('/');
  const std::string parent_rel = (slash == std::string::npos) ? "" : rel.substr(0, slash);
  const std::string dst_rel = parent_rel.empty() ? new_name : (parent_rel + "/" + new_name);
  if (::rename(joinLinuxFsPath(rel).c_str(), joinLinuxFsPath(dst_rel).c_str()) != 0) {
    server.send(409, "application/json", "{\"success\":false,\"error\":\"Rename failed\"}");
    return;
  }
  server.send(200, "application/json", "{\"success\":true}");
}

void WebAdminServer::handleFileManagerMkdir() {
  std::string parent_rel;
  std::string name = server.arg("name").c_str();
  if (!normalizeLinuxRelPath(server.arg("path"), parent_rel) ||
      name.empty() || name.find('/') != std::string::npos ||
      name.find("..") != std::string::npos) {
    server.send(400, "application/json", "{\"success\":false,\"error\":\"Invalid directory name\"}");
    return;
  }
  const std::string rel = parent_rel.empty() ? name : (parent_rel + "/" + name);
  if (::mkdir(joinLinuxFsPath(rel).c_str(), 0755) != 0) {
    server.send(409, "application/json", "{\"success\":false,\"error\":\"Mkdir failed\"}");
    return;
  }
  server.send(200, "application/json", "{\"success\":true}");
}

void WebAdminServer::handleFileManagerUpload() {
  HTTPUpload& upload = server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    if (g_fm_upload_fp) {
      std::fclose(g_fm_upload_fp);
      g_fm_upload_fp = nullptr;
    }
    g_fm_upload_ok = false;
    g_fm_upload_error.clear();
    std::string dir_rel;
    std::string fname(upload.filename.c_str());
    const size_t slash = fname.find_last_of("/\\");
    if (slash != std::string::npos) fname = fname.substr(slash + 1);
    if (!normalizeLinuxRelPath(server.arg("path"), dir_rel) ||
        fname.empty() || fname.find("..") != std::string::npos) {
      g_fm_upload_error = "Invalid upload path";
      return;
    }
    const std::string rel = dir_rel.empty() ? fname : (dir_rel + "/" + fname);
    const std::string full = joinLinuxFsPath(rel);
    g_fm_upload_fp = std::fopen(full.c_str(), "wb");
    if (!g_fm_upload_fp) {
      g_fm_upload_error = "Could not open target file";
      return;
    }
    g_fm_upload_ok = true;
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (g_fm_upload_fp && upload.currentSize > 0) {
      if (std::fwrite(upload.buf, 1, upload.currentSize, g_fm_upload_fp) != upload.currentSize) {
        g_fm_upload_ok = false;
        g_fm_upload_error = "Write failed";
      }
    }
  } else if (upload.status == UPLOAD_FILE_END || upload.status == UPLOAD_FILE_ABORTED) {
    if (g_fm_upload_fp) {
      std::fclose(g_fm_upload_fp);
      g_fm_upload_fp = nullptr;
    }
    if (upload.status == UPLOAD_FILE_ABORTED) {
      g_fm_upload_ok = false;
      g_fm_upload_error = "Upload aborted";
    }
  }
}

void WebAdminServer::handleFileManagerUploadDone() {
  if (!g_fm_upload_ok) {
    String err = "{\"success\":false,\"error\":";
    appendJsonEscaped(err, g_fm_upload_error.empty() ? "Upload failed" : g_fm_upload_error.c_str());
    err += '}';
    server.send(400, "application/json", err);
    return;
  }
  server.send(200, "application/json", "{\"success\":true}");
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

namespace speaker {
bool chimePlaying() { return false; }
void stopChime() {}
float volume() { return 0.0f; }
void setVolume(float) {}
uint8_t volumeLimitPercent() { return 100; }
uint8_t defaultVolumeLimitPercent() { return 100; }
void setVolumeLimitPercent(uint8_t) {}
bool playChime(uint8_t, uint8_t, float) { return false; }
void setWakeChime(uint8_t, float) {}
uint32_t wakeWordsHeard() { return 0; }
}  // namespace speaker

namespace timer_ui {
bool alert_showing() { return false; }
void open_tab(bool) {}
}  // namespace timer_ui

namespace assist_card {
bool showing() { return false; }
}  // namespace assist_card

namespace status_menu {
void open(Tab tab) {
  if (g_hooks.on_status_menu_open) {
    g_hooks.on_status_menu_open(static_cast<uint8_t>(tab));
  }
}
}  // namespace status_menu

bool viewNavigationOpenTarget(const char* target, uint16_t) {
  if (!target || !*target || !g_hooks.on_folder_switch) return false;
  if (std::strcmp(target, "home") == 0) {
    g_hooks.on_folder_switch(0);
    return true;
  }
  if (std::strncmp(target, "folder:", 7) == 0) {
    const unsigned long id = std::strtoul(target + 7, nullptr, 10);
    if (id > 0 && id <= 65535) {
      g_hooks.on_folder_switch(static_cast<uint16_t>(id));
      return true;
    }
  }
  return false;
}

bool viewNavigationTargetsReady() { return true; }

void viewNavigationForEachTarget(void (*cb)(const char*, const char*, bool, void*), void* user_data) {
  if (!cb) return;
  cb("home", "Home", false, user_data);
  const auto& folders = tileConfig.getFolders();
  for (const auto& f : folders) {
    if (f.id == 0) continue;
    char id_buf[24];
    std::snprintf(id_buf, sizeof(id_buf), "folder:%u", static_cast<unsigned>(f.id));
    const char* name = f.name[0] ? f.name : id_buf;
    cb(id_buf, name, false, user_data);
  }
}

void PowerManager::wakeFromDisplaySleep(const char*) {}
