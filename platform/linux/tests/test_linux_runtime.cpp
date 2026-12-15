#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string>

#include <Arduino.h>
#include <Network.h>

#include "bridge_worker.h"
#include "drivers/display_backend.h"
#include "drivers/input_evdev.h"
#include "runtime_bridge.h"
#include "runtime_config.h"
#include "weather_detail_tile.h"
#include "web_server_linux.h"

#include <lvgl.h>
#include "src/network/bridge/ha_bridge_config.h"
#include "src/network/mqtt/mqtt_handlers.h"
#include "src/network/mqtt/mqtt_topics.h"
#include "src/types/binary_sensor/renderer.h"
#include "src/types/camera/renderer.h"
#include "src/types/climate/renderer.h"
#include "src/types/cover/renderer.h"
#include "src/types/device/device_control.h"
#include "src/types/device/device_tile.h"
#include "src/types/energy/renderer.h"
#include "src/types/media/renderer.h"
#include "src/types/power_flow/flow_updates.h"
#include "src/types/power_flow/renderer.h"
#include "src/types/scene/renderer.h"
#include "src/types/sensor/renderer.h"
#include "src/types/switch/renderer.h"
#include "src/types/vacuum/vacuum_tile.h"
#include "src/types/value/value_control.h"
#include "src/types/weather/renderer.h"
#include "src/ui/popups/climate/climate_popup.h"
#include "src/ui/popups/cover/cover_popup.h"
#include "src/ui/popups/energy/energy_popup.h"
#include "src/ui/popups/light/light_popup.h"
#include "src/ui/popups/media/media_popup.h"
#include "src/ui/popups/popup_shell.h"
#include "src/ui/popups/sensor/sensor_popup.h"
#include "src/ui/popups/weather/weather_popup.h"

#include "src/core/config/config_manager.h"
#include "src/core/i18n/i18n.h"
#include "src/core/security/x25519.h"
#include "src/devices/device.h"
#include "src/devices/linux_rpz/device_linux_rpz.h"
#include "src/tiles/config/grid_layout.h"
#include "src/tiles/config/new_panel_tiles.h"
#include "src/tiles/config/tile_config.h"
#include "src/tiles/runtime/tile_icon_source.h"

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

void testDashboardRenderersAndStateUpdates() {
  lv_init();
  RuntimeConfig cfg;
  cfg.requested_mode = RenderMode::Native1080p;
  cfg.effective_mode = RenderMode::Native1080p;
  cfg.backend = DisplayBackendKind::Headless;
  DisplayBackend display;
  assert(display.init(cfg));
  grid_layout::apply_for_screen(static_cast<uint8_t>(grid_layout::Layout::kBar), 1920, 1080);

  TileGridConfig grid{};
  // 0: Sensor tile
  grid.tiles[0].type = TILE_SENSOR;
  grid.tiles[0].col = 0;
  grid.tiles[0].row = 0;
  grid.tiles[0].span_w = 2;
  grid.tiles[0].span_h = 1;
  grid.tiles[0].title = "Warmwasser";
  grid.tiles[0].sensor_entity = "sensor.eta_heizung_puffer_2_warmwasser";
  grid.tiles[0].sensor_unit = "°C";
  grid.tiles[0].sensor_decimals = 1;

  // 1: Weather tile
  grid.tiles[1].type = TILE_WEATHER;
  grid.tiles[1].col = 2;
  grid.tiles[1].row = 0;
  grid.tiles[1].span_w = 3;
  grid.tiles[1].span_h = 2;
  grid.tiles[1].title = "Geisa";
  grid.tiles[1].sensor_entity = "weather.wetter_geisa";

  // 2: Power Flow tile
  grid.tiles[2].type = TILE_POWER_FLOW;
  grid.tiles[2].col = 0;
  grid.tiles[2].row = 1;
  grid.tiles[2].span_w = 2;
  grid.tiles[2].span_h = 2;
  grid.tiles[2].title = "Energiefluss";
  grid.tiles[2].flow_entities =
      "sensor.verbrauch_leistung\nsensor.3em_63_18_leistung\nsensor.3em_63_19_leistung";

  // 3: Energy tile
  grid.tiles[3].type = TILE_ENERGY;
  grid.tiles[3].col = 5;
  grid.tiles[3].row = 0;
  grid.tiles[3].span_w = 2;
  grid.tiles[3].span_h = 1;
  grid.tiles[3].title = "Tagesverbrauch";
  grid.tiles[3].sensor_entity = "sensor.verbrauch_tag";

  std::vector<std::string> sensors;
  std::vector<std::string> weathers;
  collectGridEntities(grid, sensors, weathers);
  assert(sensors.size() == 5);
  assert(weathers.size() == 1);
  assert(weathers[0] == "weather.wetter_geisa");

  lv_obj_t* scr = lv_screen_active();
  resetTileWidgetSlots(&grid);
  assert(render_sensor_tile(scr, 0, 0, grid.tiles[0], 0, GridType::TAB0) != nullptr);
  assert(render_weather_tile(scr, 2, 0, grid.tiles[1], 1, GridType::TAB0) != nullptr);
  assert(render_power_flow_tile(scr, 0, 1, grid.tiles[2], 2, GridType::TAB0) != nullptr);
  assert(render_energy_tile(scr, 5, 0, grid.tiles[3], 3, GridType::TAB0) != nullptr);

  // Tall weather tile (span_h >= 3) uses the vertical 5-day detail renderer.
  grid.tiles[4].type = TILE_WEATHER;
  grid.tiles[4].col = 5;
  grid.tiles[4].row = 1;
  grid.tiles[4].span_w = 2;
  grid.tiles[4].span_h = 3;
  grid.tiles[4].title = "Geisa Detail";
  grid.tiles[4].sensor_entity = "weather.wetter_geisa";
  assert(renderWeatherDetailTile(scr, 5, 1, grid.tiles[4], 4) != nullptr);
  assert(hasWeatherDetailSlot(4));

  applySensorStateUpdate("sensor.eta_heizung_puffer_2_warmwasser", "67.94");
  applySensorStateUpdate("sensor.verbrauch_leistung", "751");
  applyWeatherStateUpdate(
      "weather.wetter_geisa",
      "{\"state\":\"rainy\",\"temperature\":3.8,\"wind_speed\":12.3,\"wind_bearing\":\"S\","
      "\"units\":{\"temperature\":\"°C\"},"
      "\"forecast\":["
      "{\"datetime\":\"2026-12-14T00:00:00Z\",\"condition\":\"rainy\",\"temperature\":7,\"templow\":6,"
      "\"precipitation\":6.1,\"precipitation_probability\":null,\"wind_speed\":14.8,\"wind_bearing\":\"SW\"},"
      "{\"datetime\":\"2026-12-15T00:00:00Z\",\"condition\":\"rainy\",\"temperature\":9,\"templow\":7,"
      "\"precipitation\":0.7,\"wind_speed\":38.0,\"wind_bearing\":\"S\"}"
      "],"
      "\"hourly\":["
      "{\"d\":\"2026-12-14\",\"h\":6,\"c\":\"rainy\",\"p\":1.2},"
      "{\"d\":\"2026-12-14\",\"h\":12,\"c\":\"cloudy\",\"p\":0.0},"
      "{\"d\":\"2026-12-14\",\"h\":18,\"c\":\"partlycloudy\",\"p\":0.0},"
      "{\"d\":\"2026-12-14\",\"h\":22,\"c\":\"partlycloudy\",\"p\":0.0}"
      "]}");
  process_power_flow_updates();
  lv_timer_handler();

  assert(std::string(haBridgeConfig.findSensorInitialValue("sensor.eta_heizung_puffer_2_warmwasser").c_str()) ==
         "67.94");

  // Exercise Sensor & Weather popup open/render/close lifecycle.
  SensorPopupInit sinit;
  sinit.entity_id = "sensor.eta_heizung_puffer_2_warmwasser";
  sinit.title = "Warmwasser";
  sinit.icon_name = "thermometer";
  sinit.value = "67.9";
  sinit.unit = "°C";
  show_sensor_popup(sinit);
  process_sensor_popup_queue();
  lv_timer_handler();
  assert(popup_shell_active());
  hide_sensor_popup();
  lv_timer_handler();
  assert(!popup_shell_active());

  WeatherPopupInit winit;
  winit.entity_id = "weather.wetter_geisa";
  winit.title = "Geisa";
  show_weather_popup(winit);
  process_weather_popup_queue();
  lv_timer_handler();
  assert(popup_shell_active());
  hide_weather_popup();
  lv_timer_handler();
  assert(!popup_shell_active());

  // Exercise newly enabled interactive & media tile types + command publishing.
  TopicSettings ts;
  ts.device_base = "tab5_lvgl";
  ts.ha_prefix = "ha/statestream";
  mqttTopics.begin(ts);

  std::vector<std::pair<std::string, std::string>> published;
  setBridgePublishCallback([&](const std::string& topic, const std::string& payload) {
    published.emplace_back(topic, payload);
  });

  grid.tiles[5].type = TILE_BINARY_SENSOR;
  grid.tiles[5].col = 0; grid.tiles[5].row = 3; grid.tiles[5].span_w = 1; grid.tiles[5].span_h = 1;
  grid.tiles[5].title = "Haustür";
  grid.tiles[5].sensor_entity = "binary_sensor.haustuer";

  grid.tiles[6].type = TILE_SWITCH;
  grid.tiles[6].col = 1; grid.tiles[6].row = 3; grid.tiles[6].span_w = 1; grid.tiles[6].span_h = 1;
  grid.tiles[6].title = "Wohnzimmer";
  grid.tiles[6].sensor_entity = "light.wohnzimmer";

  grid.tiles[7].type = TILE_SCENE;
  grid.tiles[7].col = 2; grid.tiles[7].row = 3; grid.tiles[7].span_w = 1; grid.tiles[7].span_h = 1;
  grid.tiles[7].title = "Abend";
  grid.tiles[7].scene_alias = "scene.abend";

  grid.tiles[8].type = TILE_CLIMATE;
  grid.tiles[8].col = 3; grid.tiles[8].row = 3; grid.tiles[8].span_w = 1; grid.tiles[8].span_h = 1;
  grid.tiles[8].title = "Heizung";
  grid.tiles[8].sensor_entity = "climate.wohnzimmer";

  grid.tiles[9].type = TILE_COVER;
  grid.tiles[9].col = 4; grid.tiles[9].row = 3; grid.tiles[9].span_w = 1; grid.tiles[9].span_h = 1;
  grid.tiles[9].title = "Rollladen";
  grid.tiles[9].sensor_entity = "cover.wohnzimmer";

  grid.tiles[10].type = TILE_NUMBER;
  grid.tiles[10].col = 5; grid.tiles[10].row = 3; grid.tiles[10].span_w = 1; grid.tiles[10].span_h = 1;
  grid.tiles[10].title = "Soll";
  grid.tiles[10].sensor_entity = "number.sollwert";

  grid.tiles[11].type = TILE_MEDIA;
  grid.tiles[11].col = 6; grid.tiles[11].row = 3; grid.tiles[11].span_w = 1; grid.tiles[11].span_h = 1;
  grid.tiles[11].title = "Sonos";
  grid.tiles[11].sensor_entity = "media_player.wohnzimmer";

  assert(render_binary_sensor_tile(scr, 0, 3, grid.tiles[5], 5, GridType::TAB0) != nullptr);
  assert(render_switch_tile(scr, 1, 3, grid.tiles[6], 6, GridType::TAB0) != nullptr);
  assert(render_scene_tile(scr, 2, 3, grid.tiles[7], 7, mqttPublishScene) != nullptr);
  assert(render_climate_tile(scr, 3, 3, grid.tiles[8], 8, GridType::TAB0) != nullptr);
  assert(render_cover_tile(scr, 4, 3, grid.tiles[9], 9, GridType::TAB0) != nullptr);
  assert(render_sensor_tile(scr, 5, 3, editable_display_tile(grid.tiles[10]), 10, GridType::TAB0) != nullptr);
  assert(render_media_tile(scr, 6, 3, grid.tiles[11], 11, GridType::TAB0) != nullptr);

  applySensorStateUpdate("binary_sensor.haustuer", "{\"state\":\"on\",\"device_class\":\"door\"}");
  applySensorStateUpdate("light.wohnzimmer", "{\"state\":\"on\",\"brightness_pct\":75,\"supported_color_modes\":[\"brightness\"]}");
  applySensorStateUpdate("climate.wohnzimmer", "{\"state\":\"heat\",\"current_temperature\":21.4,\"temperature\":22.0,\"hvac_modes\":[\"off\",\"heat\"]}");
  applySensorStateUpdate("cover.wohnzimmer", "{\"state\":\"open\",\"current_position\":60,\"supported_features\":15}");
  applyEditableControlUpdate("number.sollwert", "{\"kind\":\"number\",\"state\":\"42\",\"unit\":\"%\",\"min\":0,\"max\":100,\"step\":1,\"available\":true,\"writable\":true}");
  applySensorStateUpdate("media_player.wohnzimmer", "{\"state\":\"playing\",\"media_title\":\"Test Track\",\"media_artist\":\"Artist\",\"volume_level\":0.4,\"supported_features\":152463}");
  process_binary_sensor_update_queue(4);
  process_cover_update_queue(4);
  process_editable_updates(4);
  lv_timer_handler();

  mqttPublishLightCommand("light.wohnzimmer", "on", 80, false, 0, 0);
  mqttPublishClimateTemperature("climate.wohnzimmer", 22.5f, false, 0.0f, 0.0f);
  mqttPublishCoverCommand("cover.wohnzimmer", "set_cover_position", 50);
  mqttPublishMediaCommand("media_player.wohnzimmer", "media_play_pause");
  mqttPublishScene("scene.abend");
  assert(published.size() == 5);
  assert(published[0].first == "tab5_lvgl/cmnd/light");
  assert(published[1].first == "tab5_lvgl/cmnd/climate");
  assert(published[2].first == "tab5_lvgl/cmnd/cover");
  assert(published[3].first == "tab5_lvgl/cmnd/media");
  assert(published[4].first == "tab5_lvgl/cmnd/scene");
  setBridgePublishCallback(nullptr);

  // Regression test: v2 "src rules <other_entity>" rule color resolution & subscription.
  Tile rule_tile{};
  rule_tile.type = TILE_SENSOR;
  rule_tile.sensor_entity = "sensor.eta_heizung_puffer_ladezustand";
  rule_tile.icon_colors =
      "v2\nFF6B6B\nfill 20\nsrc rules sensor.eta_heizung_puffer_fuhler_1\n"
      "bar steps 0 100 404:3B82F6 503:F59E0B 799:EF4444";
  assert(tile_icon_source::rule_entity(rule_tile) == "sensor.eta_heizung_puffer_fuhler_1");
  applySensorStateUpdate("sensor.eta_heizung_puffer_fuhler_1", "56.0");
  uint32_t rule_rgb = 0;
  assert(tile_icon_source::rule_color(rule_tile, rule_rgb));
  assert(rule_rgb == 0xF59E0Bu);
  applySensorStateUpdate("sensor.eta_heizung_puffer_fuhler_1", "82.0");
  assert(tile_icon_source::rule_color(rule_tile, rule_rgb));
  assert(rule_rgb == 0xEF4444u);

  // Exercise Lock, Fan, Vacuum, and Camera tile renderers + detail queue.
  grid.tiles[12].type = TILE_LOCK;
  grid.tiles[12].col = 0; grid.tiles[12].row = 2; grid.tiles[12].span_w = 1; grid.tiles[12].span_h = 1;
  grid.tiles[12].title = "Haustür";
  grid.tiles[12].sensor_entity = "lock.haustuer";

  grid.tiles[13].type = TILE_FAN;
  grid.tiles[13].col = 1; grid.tiles[13].row = 2; grid.tiles[13].span_w = 1; grid.tiles[13].span_h = 1;
  grid.tiles[13].title = "Lüfter";
  grid.tiles[13].sensor_entity = "fan.bad";

  grid.tiles[14].type = TILE_VACUUM;
  grid.tiles[14].col = 2; grid.tiles[14].row = 2; grid.tiles[14].span_w = 1; grid.tiles[14].span_h = 1;
  grid.tiles[14].title = "Sauger";
  grid.tiles[14].sensor_entity = "vacuum.roborock";

  grid.tiles[15].type = TILE_CAMERA;
  grid.tiles[15].col = 3; grid.tiles[15].row = 2; grid.tiles[15].span_w = 1; grid.tiles[15].span_h = 1;
  grid.tiles[15].title = "Hof";
  grid.tiles[15].sensor_entity = "camera.hof";

  assert(render_device_tile(scr, 0, 2, grid.tiles[12], 12, GridType::TAB0) != nullptr);
  assert(render_device_tile(scr, 1, 2, grid.tiles[13], 13, GridType::TAB0) != nullptr);
  assert(render_vacuum_tile(scr, 2, 2, grid.tiles[14], 14, GridType::TAB0) != nullptr);
  assert(render_camera_tile(scr, 3, 2, grid.tiles[15], 15, GridType::TAB0) != nullptr);

  const char* lock_detail = "{\"state\":\"locked\",\"available\":true,\"supported_features\":1}";
  device_control::queue_detail("lock.haustuer", lock_detail, std::strlen(lock_detail));
  const char* vac_detail = "{\"state\":\"docked\",\"available\":true,\"battery_level\":92,\"supported_features\":14204}";
  device_control::queue_detail("vacuum.roborock", vac_detail, std::strlen(vac_detail));
  device_control::process(4);
  lv_timer_handler();

  display.shutdown();
  lv_deinit();
}

}  // namespace

int main() {
  testSmartDefaultMode();
  testConfigPersistence();
  testTouchMapping();
  testCoreSubsystemsPersistenceAndLayout();
  testCryptoAndWebAdmin();
  testDashboardRenderersAndStateUpdates();
  std::printf("[Test] All Linux runtime, core, crypto, Web Admin & dashboard renderer tests passed\n");
  return 0;
}
