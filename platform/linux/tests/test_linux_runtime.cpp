#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string>

#include <Arduino.h>
#include <Network.h>

#include "bridge_worker.h"
#include "drivers/input_evdev.h"
#include "runtime_config.h"
#include "web_server_linux.h"

#include "src/core/config/config_manager.h"
#include "src/core/i18n/i18n.h"
#include "src/core/security/x25519.h"
#include "src/devices/device.h"
#include "src/devices/linux_rpz/device_linux_rpz.h"
#include "src/tiles/config/grid_layout.h"
#include "src/tiles/config/new_panel_tiles.h"
#include "src/tiles/config/tile_config.h"

using namespace hometiles_linux;

namespace {

void testSmartDefaultMode() {
  assert(resolveRenderMode(RenderMode::Auto, 1, "Raspberry Pi Zero W Rev 1.1") ==
         RenderMode::Scaled720p);
  assert(resolveRenderMode(RenderMode::Auto, 1, "Generic Linux") ==
         RenderMode::Scaled720p);
  assert(resolveRenderMode(RenderMode::Auto, 4, "Raspberry Pi Zero 2 W Rev 1.0") ==
         RenderMode::Native1080p);
  assert(resolveRenderMode(RenderMode::Auto, 4, "Generic Linux") ==
         RenderMode::Native1080p);
  assert(resolveRenderMode(RenderMode::Native1080p, 1, "Raspberry Pi Zero W Rev 1.1") ==
         RenderMode::Native1080p);
  assert(resolveRenderMode(RenderMode::Scaled720p, 4, "Raspberry Pi Zero 2 W Rev 1.0") ==
         RenderMode::Scaled720p);
}

void testConfigPersistence() {
  const auto tmp = std::filesystem::temp_directory_path() / "hometiles_linux_test.conf";
  std::filesystem::remove(tmp);

  RuntimeConfig out;
  out.requested_mode = RenderMode::Scaled720p;
  out.backend = DisplayBackendKind::Drm;
  out.drm_device = "/dev/dri/card1";
  out.touch_device = "/dev/input/event3";
  out.rotation_deg = 90;
  out.touch_swap_xy = true;
  out.touch_invert_x = true;

  assert(saveConfigFile(tmp.string(), out));

  RuntimeConfig loaded;
  assert(loadConfigFile(tmp.string(), loaded));
  assert(loaded.requested_mode == RenderMode::Scaled720p);
  assert(loaded.backend == DisplayBackendKind::Drm);
  assert(loaded.drm_device == "/dev/dri/card1");
  assert(loaded.touch_device == "/dev/input/event3");
  assert(loaded.rotation_deg == 90);
  assert(loaded.touch_swap_xy);
  assert(loaded.touch_invert_x);
  assert(!loaded.touch_invert_y);

  std::filesystem::remove(tmp);
}

void testTouchMapping() {
  TouchCalibration cal;
  cal.min_x = 0;
  cal.max_x = 4095;
  cal.min_y = 0;
  cal.max_y = 4095;

  const TouchPoint p1080 = mapTouchCoordinate(2048, 2048, true, cal, 1920, 1080);
  assert(p1080.pressed);
  assert(p1080.x >= 959 && p1080.x <= 961);
  assert(p1080.y >= 539 && p1080.y <= 541);

  const TouchPoint p720 = mapTouchCoordinate(4095, 4095, true, cal, 1280, 720);
  assert(p720.x == 1279);
  assert(p720.y == 719);

  cal.rotation_deg = 180;
  const TouchPoint rot180 = mapTouchCoordinate(0, 0, false, cal, 1280, 720);
  assert(!rot180.pressed);
  assert(rot180.x == 1279);
  assert(rot180.y == 719);

  // ILITEK-TP 0..9600 range mapped to 1920x1080
  TouchCalibration ilitek;
  ilitek.min_x = 0;
  ilitek.max_x = 9600;
  ilitek.min_y = 0;
  ilitek.max_y = 9600;
  const TouchPoint ilitek_mid = mapTouchCoordinate(4800, 4800, true, ilitek, 1920, 1080);
  assert(ilitek_mid.pressed);
  assert(ilitek_mid.x >= 959 && ilitek_mid.x <= 960);
  assert(ilitek_mid.y >= 539 && ilitek_mid.y <= 540);
}

void testCoreSubsystemsPersistenceAndLayout() {
  const auto tmp_dir = std::filesystem::temp_directory_path() / "hometiles_linux_phase2_test";
  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);

  DeviceLinuxRPZ::setStorageRoot(tmp_dir.string());
  assert(Device::init());
  assert(Device::initLittleFS());

  // Verify Option B (1920x1080) and Option A (1280x720) grid layout resolution.
  grid_layout::apply_for_screen(static_cast<uint8_t>(grid_layout::Layout::kBar), 1920, 1080);
  assert(grid_layout::shown().cols == 7);
  assert(grid_layout::shown().rows == 4);
  assert(grid_layout::screen_w() == 1920);
  assert(grid_layout::screen_h() == 1080);

  grid_layout::apply_for_screen(static_cast<uint8_t>(grid_layout::Layout::kBar), 1280, 720);
  assert(grid_layout::shown().cols == 5);
  assert(grid_layout::shown().rows == 3);
  assert(grid_layout::screen_w() == 1280);
  assert(grid_layout::screen_h() == 720);

  // Verify real ConfigManager NVS save/load via Linux Preferences shim.
  assert(!configManager.load());
  DeviceConfig dcfg = configManager.getConfig();
  std::snprintf(dcfg.language, sizeof(dcfg.language), "de");
  dcfg.layout = static_cast<uint8_t>(grid_layout::Layout::kBar);
  dcfg.configured = true;
  assert(configManager.save(dcfg));
  assert(configManager.load());
  assert(std::string(configManager.getConfig().language) == "de");
  assert(configManager.getConfig().layout == static_cast<uint8_t>(grid_layout::Layout::kBar));

  // Verify central i18n lookup.
  assert(std::string(i18n::strings("de").tile_type_weather) == "Wetter");
  assert(std::string(i18n::strings("en").tile_type_weather) == "Weather");
  assert(std::string(i18n::strings("de").tile_type_settings).size() > 0);

  // Verify real TileConfig + new_panel_tiles seeding + PackedTileV7 reload.
  grid_layout::apply_for_screen(static_cast<uint8_t>(grid_layout::Layout::kBar), 1920, 1080);
  tileConfig.load();
  new_panel_tiles::seed();

  TileGridConfig loaded_grid{};
  tileConfig.loadFolderGrid(0, loaded_grid);
  size_t non_empty = 0;
  for (size_t i = 0; i < TILES_PER_GRID; ++i) {
    if (loaded_grid.tiles[i].type != TILE_EMPTY) ++non_empty;
  }
  assert(non_empty >= 3);

  std::filesystem::remove_all(tmp_dir, ec);
}

void testCryptoAndWebAdmin() {
  // Verify RFC 7748 X25519 self-test used for HomeTiles Bridge pairing.
  assert(x25519::selfTest());

  const auto tmp_dir = std::filesystem::temp_directory_path() / "hometiles_linux_phase5_test";
  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
  DeviceLinuxRPZ::setStorageRoot(tmp_dir.string());
  assert(Device::init());
  assert(Device::initLittleFS());
  tileConfig.load();

  RuntimeConfig cfg;
  cfg.requested_mode = RenderMode::Native1080p;
  cfg.effective_mode = RenderMode::Native1080p;
  cfg.board_model = "Test Linux";
  cfg.cpu_cores = 4;
  cfg.config_path = (tmp_dir / "linux.conf").string();

  LinuxWebAdminServer server;
  assert(server.start(18891, &cfg, nullptr, nullptr, nullptr, {}));

  auto httpExchange = [](const std::string& raw_req) -> std::string {
    NetworkClient client;
    assert(client.connect("127.0.0.1", 18891, 2000) == 1);
    assert(client.write(reinterpret_cast<const uint8_t*>(raw_req.data()), raw_req.size()) ==
           raw_req.size());
    std::string resp;
    const uint32_t deadline = millis() + 2000;
    while (millis() < deadline) {
      uint8_t buf[512];
      const int n = client.read(buf, sizeof(buf));
      if (n > 0) {
        resp.append(reinterpret_cast<const char*>(buf), static_cast<size_t>(n));
      } else if (!client.connected()) {
        break;
      } else {
        delay(5);
      }
    }
    client.stop();
    return resp;
  };

  const std::string link_resp =
      httpExchange("GET /api/link HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
  assert(link_resp.find("HTTP/1.1 200 OK") != std::string::npos);
  assert(link_resp.find("\"device\":\"linux_rpz\"") != std::string::npos);

  const std::string res_body = "resolution=720p";
  const std::string res_resp = httpExchange(
      "POST /api/display/resolution HTTP/1.1\r\nHost: localhost\r\nContent-Length: " +
      std::to_string(res_body.size()) + "\r\nConnection: close\r\n\r\n" + res_body);
  assert(res_resp.find("HTTP/1.1 200 OK") != std::string::npos);
  assert(res_resp.find("\"resolution\":\"720p\"") != std::string::npos);

  const std::string tiles_resp =
      httpExchange("GET /api/tiles?folder=0 HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
  assert(tiles_resp.find("HTTP/1.1 200 OK") != std::string::npos);
  assert(tiles_resp.find("\"tiles\":[") != std::string::npos);

  server.stop();
  std::filesystem::remove_all(tmp_dir, ec);
}

}  // namespace

int main() {
  testSmartDefaultMode();
  testConfigPersistence();
  testTouchMapping();
  testCoreSubsystemsPersistenceAndLayout();
  testCryptoAndWebAdmin();
  std::printf("[Test] All Phase 4 Linux runtime, core, crypto & Web Admin tests passed\n");
  return 0;
}
