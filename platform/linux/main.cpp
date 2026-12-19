#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include <Arduino.h>
#include <execinfo.h>
#include <unistd.h>
#include <lvgl.h>

#include "bridge_worker.h"
#include "drivers/display_backend.h"
#include "drivers/input_evdev.h"
#include "link_pairing.h"
#include "runtime_bridge.h"
#include "runtime_config.h"
#include "weather_detail_tile.h"
#include "weather_icon_packs.h"
#include "web_server_linux.h"

#include "src/core/config/config_manager.h"
#include "src/core/firmware/firmware_version.h"
#include "src/core/i18n/i18n.h"
#include "src/devices/device.h"
#include "src/devices/linux_rpz/device_linux_rpz.h"
#include "src/fonts/ui_fonts.h"
#include "src/network/bridge/bridge_images.h"
#include "src/network/bridge/ha_bridge_config.h"
#include "src/network/mqtt/mqtt_handlers.h"
#include "src/network/mqtt/mqtt_topics.h"
#include "src/tiles/config/grid_layout.h"
#include "src/tiles/config/new_panel_tiles.h"
#include "src/tiles/config/tile_config.h"
#include "src/tiles/icons/mdi_icon_store.h"
#include "src/tiles/icons/mdi_icons.h"
#include "src/tiles/runtime/tile_icon_disc.h"
#include "src/tiles/runtime/tile_icon_source.h"
#include "src/tiles/runtime/tile_renderer_fonts.h"
#include "src/tiles/runtime/tile_renderer_shared.h"
#include "src/types/binary_sensor/renderer.h"
#include "src/types/calendar/calendar_store.h"
#include "src/types/calendar/calendar_tile.h"
#include "src/types/camera/picture.h"
#include "src/types/camera/renderer.h"
#include "src/types/climate/renderer.h"
#include "src/types/clock/renderer.h"
#include "src/types/cover/renderer.h"
#include "src/types/device/device_control.h"
#include "src/types/device/device_tile.h"
#include "src/types/empty/renderer.h"
#include "src/types/energy/renderer.h"
#include "src/types/media/renderer.h"
#include "src/types/navigate/renderer.h"
#include "src/types/power_flow/flow_updates.h"
#include "src/types/power_flow/renderer.h"
#include "src/types/buffer_tank/renderer.h"
#include "src/types/scene/renderer.h"
#include "src/types/sensor/renderer.h"
#include "src/types/switch/renderer.h"
#include "src/types/text/renderer.h"
#include "src/types/vacuum/vacuum_control.h"
#include "src/types/vacuum/vacuum_map.h"
#include "src/types/vacuum/vacuum_tile.h"
#include "src/types/value/value_control.h"
#include "src/types/weather/renderer.h"
#include "src/ui/popups/calendar/calendar_popup.h"
#include "src/ui/popups/camera/camera_popup.h"
#include "src/ui/popups/climate/climate_popup.h"
#include "src/ui/popups/cover/cover_popup.h"
#include "src/ui/popups/device/device_popup.h"
#include "src/ui/popups/energy/energy_popup.h"
#include "src/ui/popups/light/light_popup.h"
#include "src/ui/popups/media/media_browse.h"
#include "src/ui/popups/media/media_popup.h"
#include "src/ui/popups/pin/pin_popup.h"
#include "src/ui/popups/popup_open.h"
#include "src/ui/popups/sensor/sensor_popup.h"
#include "src/ui/popups/vacuum/vacuum_popup.h"
#include "src/ui/popups/weather/weather_popup.h"
#include "src/ui/shared/ui_theme.h"
#include "src/ui/startup/hometiles_logo.h"
#include "src/web/server/web_admin.h"

namespace {

using namespace hometiles_linux;

std::atomic<bool> g_running{true};

void handleSignal(int sig) {
  if (sig == SIGSEGV || sig == SIGABRT || sig == SIGBUS) {
    void* frames[32];
    const int n = ::backtrace(frames, 32);
    const char msg[] = "\n[Crash] Fatal signal received; backtrace:\n";
    (void)::write(STDERR_FILENO, msg, sizeof(msg) - 1);
    ::backtrace_symbols_fd(frames, n, STDERR_FILENO);
    ::_exit(128 + sig);
  }
  g_running.store(false);
}

uint32_t monotonicMs() {
  return millis();
}

struct AppState {
  RuntimeConfig* cfg = nullptr;
  const DisplayBackend* display = nullptr;
  const EvdevTouchInput* touch = nullptr;
  BridgeWorker* bridge = nullptr;
  uint16_t web_port = 0;

  uint16_t active_folder = 0;
  uint16_t pending_folder = 0;
  bool folder_switch_pending = false;
  std::atomic<bool> rebuild_pending{false};
  std::atomic<uint8_t> theme_mode{0};  // 0 = dark, 1 = light

  lv_obj_t* head_bar = nullptr;
  lv_obj_t* grid_container = nullptr;
  lv_obj_t* status_label = nullptr;

  TileGridConfig active_grid{};
  std::vector<int32_t> col_dsc;
  std::vector<int32_t> row_dsc;

  // Paced 24h tile graph refresh scheduler (avoids Bridge rate limits and keeps
  // graphs updating every 5 minutes without requiring a page switch).
  std::vector<std::string> graph_entities;
  size_t graph_next_idx = 0;
  uint32_t graph_last_req_ms = 0;
  uint32_t graph_next_cycle_ms = 0;
};

std::string haStatestreamPrefix() {
  const DeviceConfig cfg = configManager.getConfig();
  if (cfg.ha_prefix[0] != '\0') return std::string(cfg.ha_prefix);
  return "ha/statestream";
}

std::string buildStatestreamTopic(const std::string& entity_id, const char* suffix) {
  std::string topic = haStatestreamPrefix();
  topic += "/";
  for (char c : entity_id) {
    topic += (c == '.') ? '/' : c;
  }
  topic += "/";
  topic += (suffix && *suffix) ? suffix : "state";
  return topic;
}

bool parseStatestreamTopic(const std::string& topic, std::string& out_entity, std::string& out_suffix) {
  const std::string prefix = haStatestreamPrefix() + "/";
  if (topic.rfind(prefix, 0) != 0) return false;
  const std::string rest = topic.substr(prefix.size());
  const size_t first_slash = rest.find('/');
  if (first_slash == std::string::npos || first_slash == 0) return false;
  const size_t second_slash = rest.find('/', first_slash + 1);
  if (second_slash == std::string::npos || second_slash <= first_slash + 1) return false;
  out_entity = rest.substr(0, first_slash) + "." +
               rest.substr(first_slash + 1, second_slash - first_slash - 1);
  out_suffix = rest.substr(second_slash + 1);
  return !out_suffix.empty();
}

void subscribeGridEntityTopics(BridgeWorker& bridge, const TileGridConfig& grid) {
  std::vector<std::string> sensor_entities;
  std::vector<std::string> weather_entities;
  std::vector<std::string> control_entities;
  std::vector<std::string> media_entities;
  collectGridEntities(grid, sensor_entities, weather_entities, &control_entities, &media_entities);
  for (const auto& ent : sensor_entities) {
    bridge.enqueueSubscribe(buildStatestreamTopic(ent, "state"));
  }
  for (const auto& ent : weather_entities) {
    bridge.enqueueSubscribe(buildStatestreamTopic(ent, "weather"));
  }
  for (const auto& ent : control_entities) {
    bridge.enqueueSubscribe(buildStatestreamTopic(ent, "control"));
  }
  for (const auto& ent : media_entities) {
    bridge.enqueueSubscribe(buildStatestreamTopic(ent, "state_fast"));
    bridge.enqueueSubscribe(buildStatestreamTopic(ent, bridge_images::coverSuffix()));
  }
  for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& t = grid.tiles[i];
    if ((t.type == TILE_LOCK || t.type == TILE_ALARM || t.type == TILE_FAN || t.type == TILE_VACUUM) &&
        t.sensor_entity.length()) {
      bridge.enqueueSubscribe(buildStatestreamTopic(std::string(t.sensor_entity.c_str()), "detail"));
    }
  }
  // Subscribe to calendar events for both active Calendar tiles and all Bridge-offered calendars.
  std::vector<std::string> calendar_entities;
  auto pushUniqueCal = [&](const std::string& id) {
    if (id.empty()) return;
    if (std::find(calendar_entities.begin(), calendar_entities.end(), id) == calendar_entities.end()) {
      calendar_entities.push_back(id);
    }
  };
  for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& t = grid.tiles[i];
    if (t.type == TILE_CALENDAR && t.sensor_entity.length()) {
      String ids[4];
      const size_t n = calendar_store::split_entities(t.sensor_entity, ids, 4);
      for (size_t k = 0; k < n; ++k) pushUniqueCal(std::string(ids[k].c_str()));
    }
  }
  const String& offered_cals = haBridgeConfig.get().calendars_text;
  int pos = 0;
  while (pos < static_cast<int>(offered_cals.length())) {
    int nl = offered_cals.indexOf('\n', pos);
    if (nl < 0) nl = static_cast<int>(offered_cals.length());
    String line = offered_cals.substring(pos, nl);
    line.trim();
    if (line.startsWith("calendar.")) pushUniqueCal(std::string(line.c_str()));
    pos = nl + 1;
  }
  for (const auto& ent : calendar_entities) {
    bridge.enqueueSubscribe(buildStatestreamTopic(ent, "events"));
  }
}

constexpr uint32_t kGraphRequestGapMs = 1500;
constexpr uint32_t kGraphRefreshCycleMs = 5u * 60u * 1000u;

void scheduleGraphRefresh(AppState& app) {
  app.graph_entities.clear();
  collectGraphEntities(app.active_grid, app.graph_entities);
  app.graph_next_idx = 0;
  app.graph_next_cycle_ms = 0;
}

void serviceGraphRefresh(AppState& app) {
  if (!app.bridge || !app.bridge->isConnected() || app.bridge->isPairMode()) return;
  if (app.graph_entities.empty()) return;

  const uint32_t now = millis();
  if (app.graph_next_idx >= app.graph_entities.size()) {
    if (app.graph_next_cycle_ms == 0) {
      app.graph_next_cycle_ms = now + kGraphRefreshCycleMs;
      return;
    }
    if (static_cast<int32_t>(now - app.graph_next_cycle_ms) < 0) return;
    app.graph_next_idx = 0;
    app.graph_next_cycle_ms = 0;
  }

  if (app.graph_last_req_ms != 0 && (now - app.graph_last_req_ms) < kGraphRequestGapMs) {
    return;
  }

  const std::string& ent = app.graph_entities[app.graph_next_idx++];
  const std::string req_topic = "tab5_lvgl/config/" + app.bridge->deviceId() + "/history/request";
  const std::string payload =
      "{\"entity_id\":\"" + ent + "\",\"hours\":24,\"period_minutes\":5,\"points\":288,\"stat\":\"mean\"}";
  app.bridge->enqueuePublish(req_topic, payload, false);
  app.graph_last_req_ms = now ? now : 1;
  std::printf("[TileGraph] History requested for %s (%zu/%zu)\n",
              ent.c_str(), app.graph_next_idx, app.graph_entities.size());
  if (app.graph_next_idx >= app.graph_entities.size()) {
    app.graph_next_cycle_ms = now + kGraphRefreshCycleMs;
  }
}

void subscribeGridAndBridgeTopics(BridgeWorker& bridge, const TileGridConfig& grid,
                                  bool announce, const LinkPairingManager* pairing = nullptr) {
  const std::string did = bridge.deviceId();
  const std::string cfg_base = "tab5_lvgl/config/" + did;
  bridge.enqueueSubscribe(cfg_base + "/bridge/apply");
  bridge.enqueueSubscribe(cfg_base + "/bridge/icons");
  bridge.enqueueSubscribe(cfg_base + "/history/response");
  const std::string dev_base(mqttTopics.deviceBase().c_str());
  if (!dev_base.empty()) {
    bridge.enqueueSubscribe(dev_base + "/stat/value");
    bridge.enqueueSubscribe(dev_base + "/stat/media");
    bridge.enqueueSubscribe(dev_base + "/stat/media/catalog");
    bridge.enqueueSubscribe(dev_base + "/stat/lock");
    bridge.enqueueSubscribe(dev_base + "/stat/alarm");
    bridge.enqueueSubscribe(dev_base + "/stat/camera");
  }
  subscribeGridEntityTopics(bridge, grid);

  if (announce) {
    const DeviceConfig cfg = configManager.getConfig();
    const char* base = cfg.mqtt_base_topic[0] != '\0' ? cfg.mqtt_base_topic : "tab5_lvgl";
    const std::string ha_prefix = haStatestreamPrefix();
    const String payload = haBridgeConfig.buildJsonPayload(did.c_str(), base, ha_prefix.c_str());
    if (payload.length()) {
      const std::string announce_topic = cfg_base + "/bridge";
      std::string out_payload(payload.c_str());
      if (pairing && pairing->hasKey()) {
        out_payload = pairing->signAnnouncement(announce_topic, out_payload);
      }
      bridge.enqueuePublish(announce_topic, out_payload, true);
    }
  }
}

void buildScreen(AppState& app);

void onToggleModeClicked(lv_event_t* e) {
  auto* app = static_cast<AppState*>(lv_event_get_user_data(e));
  if (!app || !app->cfg) return;

  const RenderMode next = (app->cfg->effective_mode == RenderMode::Native1080p)
                              ? RenderMode::Scaled720p
                              : RenderMode::Native1080p;
  app->cfg->requested_mode = next;
  const bool saved = saveConfigFile(app->cfg->config_path, *app->cfg);
  if (app->status_label) {
    char buf[160];
    std::snprintf(buf, sizeof(buf),
                  saved ? "Saved next boot mode: %s (restart to apply)"
                        : "Failed to save config to %s",
                  saved ? renderModeName(next) : app->cfg->config_path.c_str());
    lv_label_set_text(app->status_label, buf);
  }
}

void onToggleThemeClicked(lv_event_t* e) {
  auto* app = static_cast<AppState*>(lv_event_get_user_data(e));
  if (!app) return;
  const uint8_t next = (app->theme_mode.load() == 0) ? 1 : 0;
  app->theme_mode.store(next);
  ui_theme::set(next);
  app->rebuild_pending.store(true);
}

void onHomeClicked(lv_event_t* e) {
  auto* app = static_cast<AppState*>(lv_event_get_user_data(e));
  if (!app || app->active_folder == 0) return;
  app->pending_folder = 0;
  app->folder_switch_pending = true;
}

std::vector<uint16_t> collectDashboardPages() {
  std::vector<uint16_t> pages;
  pages.push_back(0);
  TileGridConfig tmp{};
  for (const auto& f : tileConfig.getFolders()) {
    if (f.id == 0) continue;
    if (!tileConfig.loadFolderGrid(f.id, tmp)) continue;
    bool has_tile = false;
    for (size_t i = 0; i < TILES_PER_GRID; ++i) {
      if (tmp.tiles[i].type != TILE_EMPTY && !tmp.tiles[i].layout_hidden) {
        has_tile = true;
        break;
      }
    }
    if (has_tile) pages.push_back(f.id);
  }
  return pages;
}

void switchPageByDelta(AppState* app, int delta) {
  if (!app) return;
  const std::vector<uint16_t> pages = collectDashboardPages();
  if (pages.size() <= 1) return;
  size_t pos = 0;
  for (size_t i = 0; i < pages.size(); ++i) {
    if (pages[i] == app->active_folder) {
      pos = i;
      break;
    }
  }
  const size_t next = (pos + pages.size() + static_cast<size_t>(delta)) % pages.size();
  if (pages[next] != app->active_folder) {
    app->pending_folder = pages[next];
    app->folder_switch_pending = true;
    std::printf("[Swipe] Switching dashboard page %u -> %u\n",
                static_cast<unsigned>(app->active_folder),
                static_cast<unsigned>(app->pending_folder));
  }
}

void onScreenGesture(lv_event_t* e) {
  auto* app = static_cast<AppState*>(lv_event_get_user_data(e));
  lv_indev_t* indev = lv_indev_active();
  if (!app || !indev) return;
  const lv_dir_t dir = lv_indev_get_gesture_dir(indev);
  if (dir == LV_DIR_LEFT) {
    lv_indev_wait_release(indev);
    switchPageByDelta(app, +1);
  } else if (dir == LV_DIR_RIGHT) {
    lv_indev_wait_release(indev);
    switchPageByDelta(app, -1);
  }
}

void onPagePillClicked(lv_event_t* e) {
  auto* app = static_cast<AppState*>(lv_event_get_user_data(e));
  auto* btn = static_cast<lv_obj_t*>(lv_event_get_target(e));
  if (!app || !btn) return;
  const uint16_t target_id =
      static_cast<uint16_t>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(btn)));
  if (target_id != app->active_folder) {
    app->pending_folder = target_id;
    app->folder_switch_pending = true;
  }
}

lv_obj_t* renderTile(lv_obj_t* parent, const Tile& tile, uint8_t index) {
  const int col = static_cast<int>(tile.col);
  const int row = static_cast<int>(tile.row);
  lv_obj_t* obj = nullptr;

  switch (tile.type) {
    case TILE_CLOCK:
      obj = render_clock_tile(parent, col, row, tile, index);
      break;
    case TILE_TEXT:
      obj = render_text_tile(parent, col, row, tile, index);
      break;
    case TILE_SENSOR:
      obj = render_sensor_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_BINARY_SENSOR:
      obj = render_binary_sensor_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_SWITCH:
      obj = render_switch_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_SCENE:
      obj = render_scene_tile(parent, col, row, tile, index, mqttPublishScene);
      break;
    case TILE_CLIMATE:
      obj = render_climate_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_COVER:
      obj = render_cover_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_NUMBER:
    case TILE_SELECT:
    case TILE_DATETIME:
      obj = render_sensor_tile(parent, col, row, editable_display_tile(tile), index, GridType::TAB0);
      break;
    case TILE_MEDIA:
      obj = render_media_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_LOCK:
    case TILE_ALARM:
    case TILE_FAN:
      obj = render_device_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_VACUUM:
      obj = render_vacuum_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_CAMERA:
      obj = render_camera_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_WEATHER:
      if (hometiles_linux::shouldUseWeatherDetailLayout(tile)) {
        obj = hometiles_linux::renderWeatherDetailTile(parent, col, row, tile, index);
      } else {
        obj = render_weather_tile(parent, col, row, tile, index, GridType::TAB0);
      }
      break;
    case TILE_POWER_FLOW:
      obj = render_power_flow_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_BUFFER_TANK:
      obj = render_buffer_tank_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_ENERGY:
      obj = render_energy_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_CALENDAR:
      obj = render_calendar_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_FOLDER:
    case TILE_SETTINGS:
    case TILE_BACK:
      obj = render_navigate_tile(parent, col, row, tile, index);
      break;
    case TILE_EMPTY:
      return render_empty_tile(parent, col, row);
    default: {
      lv_obj_t* card = lv_button_create(parent);
      lv_obj_set_style_bg_color(card, lv_color_hex(ui_theme::card()), 0);
      lv_obj_set_style_radius(card, 22, 0);
      lv_obj_set_style_border_width(card, 0, 0);
      lv_obj_set_style_pad_all(card, 16, 0);
      lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_OFF);
      place_tile_card(card, col, row, tile);

      lv_obj_t* lbl = lv_label_create(card);
      lv_label_set_text(lbl, tile.title.length() ? tile.title.c_str() : "Tile");
      lv_obj_set_style_text_color(lbl, lv_color_hex(ui_theme::text()), 0);
      lv_obj_set_style_text_font(lbl, &ui_font_24, 0);
      lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 0, 0);
      obj = card;
      break;
    }
  }

  if (obj) {
    tile_surface::set(obj, tile_surface::kNone);
    apply_fractional_tile_geometry(obj, tile);
    if (tile.bg_color != 0 && !tileTransparent(tile)) {
      const uint32_t rgb = tile.bg_color & 0x00FFFFFFu;
      lv_obj_set_style_bg_color(obj, lv_color_hex(rgb), LV_PART_MAIN | LV_STATE_DEFAULT);
      lv_obj_set_style_bg_color(obj, lv_color_hex(brighten_rgb_color(rgb, 18)),
                                LV_PART_MAIN | LV_STATE_PRESSED);
    }
    tile_icon_disc::apply_tile_options(obj, 0, true);
    tile_icon_source::refresh_card(obj, tile);
    disable_pressed_recolor(obj);
    tile_press::apply(obj);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_GESTURE_BUBBLE);
  }
  return obj;
}

void buildScreen(AppState& app) {
  hide_sensor_popup();
  hide_weather_popup();
  hide_energy_popup();
  hide_calendar_popup();
  hide_light_popup();
  hide_climate_popup();
  hide_cover_popup();
  hide_media_popup();
  hide_device_popup();
  hide_vacuum_popup();
  hide_camera_popup();
  hide_pin_popup();

  lv_obj_t* scr = lv_screen_active();
  lv_obj_clean(scr);
  lv_obj_set_style_bg_color(scr, lv_color_hex(ui_theme::screen()), 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
  lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);

  const grid_layout::Shown& grid = grid_layout::shown();

  // Head bar
  app.head_bar = lv_obj_create(scr);
  lv_obj_set_pos(app.head_bar, grid.pad_left, grid_layout::kHeadMargin + Device::kGridGap);
  lv_obj_set_size(app.head_bar,
                  app.display->logicalWidth() - grid.pad_left - grid.pad_right,
                  grid_layout::kHeadClose);
  lv_obj_set_style_bg_color(app.head_bar, lv_color_hex(ui_theme::card()), 0);
  lv_obj_set_style_border_color(app.head_bar, lv_color_hex(ui_theme::popup_card()), 0);
  lv_obj_set_style_border_width(app.head_bar, 1, 0);
  lv_obj_set_style_radius(app.head_bar, 24, 0);
  lv_obj_set_style_pad_hor(app.head_bar, 24, 0);
  lv_obj_set_scrollbar_mode(app.head_bar, LV_SCROLLBAR_MODE_OFF);

  lv_obj_t* logo = lv_image_create(app.head_bar);
  lv_image_set_src(logo, &hometiles_logo_dsc);
  const uint32_t zoom = static_cast<uint32_t>((48LL * 256LL) / hometiles_logo_dsc.header.w);
  lv_image_set_scale(logo, zoom);
  lv_obj_set_size(logo, 48, 48);
  lv_obj_align(logo, LV_ALIGN_LEFT_MID, 0, 0);

  const FolderEntry* folder_entry =
      (app.active_folder == 0) ? nullptr : tileConfig.getFolder(app.active_folder);
  String folder_name = (app.active_folder == 0)
                           ? String("Home")
                           : (folder_entry && folder_entry->name[0] != '\0'
                                  ? String(folder_entry->name)
                                  : String("Folder ") + String(app.active_folder));

  lv_obj_t* title_lbl = lv_label_create(app.head_bar);
  lv_label_set_text(title_lbl, folder_name.c_str());
  lv_obj_set_style_text_color(title_lbl, lv_color_hex(ui_theme::text()), 0);
  lv_obj_set_style_text_font(title_lbl, &ui_font_28, 0);
  lv_obj_align(title_lbl, LV_ALIGN_LEFT_MID, 64, 0);

  app.status_label = lv_label_create(app.head_bar);
  lv_label_set_text(app.status_label, "");
  lv_obj_set_style_text_color(app.status_label, lv_color_hex(ui_theme::text_secondary()), 0);
  lv_obj_set_style_text_font(app.status_label, &ui_font_16, 0);
  lv_obj_align(app.status_label, LV_ALIGN_LEFT_MID, 64, 22);
  lv_obj_add_flag(app.status_label, LV_OBJ_FLAG_HIDDEN);

  // Right-side page navigation pills and theme toggle.
  lv_obj_t* controls = lv_obj_create(app.head_bar);
  lv_obj_set_size(controls, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_opa(controls, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(controls, 0, 0);
  lv_obj_set_style_pad_all(controls, 0, 0);
  lv_obj_set_flex_flow(controls, LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(controls, 12, 0);
  lv_obj_align(controls, LV_ALIGN_RIGHT_MID, 0, 0);

  const std::vector<uint16_t> pages = collectDashboardPages();
  if (pages.size() > 1) {
    for (uint16_t pid : pages) {
      lv_obj_t* pill = lv_button_create(controls);
      const bool active = (pid == app.active_folder);
      lv_obj_set_style_bg_color(pill, lv_color_hex(active ? 0x2B7FFF : 0x3A3A3C), 0);
      lv_obj_set_style_radius(pill, 14, 0);
      lv_obj_set_style_pad_hor(pill, 16, 0);
      lv_obj_set_style_pad_ver(pill, 10, 0);
      lv_obj_set_user_data(pill, reinterpret_cast<void*>(static_cast<uintptr_t>(pid)));
      lv_obj_add_event_cb(pill, onPagePillClicked, LV_EVENT_CLICKED, &app);
      lv_obj_t* plbl = lv_label_create(pill);
      if (pid == 0) {
        lv_label_set_text(plbl, "Home");
      } else {
        const FolderEntry* fe = tileConfig.getFolder(pid);
        lv_label_set_text(plbl, (fe && fe->name[0]) ? fe->name : "Seite");
      }
      lv_obj_set_style_text_font(plbl, &ui_font_20, 0);
      lv_obj_set_style_text_color(plbl, lv_color_hex(0xFFFFFF), 0);
    }
  } else if (app.active_folder != 0) {
    lv_obj_t* home_btn = lv_button_create(controls);
    lv_obj_set_style_bg_color(home_btn, lv_color_hex(0x3A3A3C), 0);
    lv_obj_set_style_radius(home_btn, 14, 0);
    lv_obj_set_style_pad_hor(home_btn, 16, 0);
    lv_obj_set_style_pad_ver(home_btn, 10, 0);
    lv_obj_add_event_cb(home_btn, onHomeClicked, LV_EVENT_CLICKED, &app);
    lv_obj_t* lbl = lv_label_create(home_btn);
    lv_label_set_text(lbl, "Home");
    lv_obj_set_style_text_font(lbl, &ui_font_20, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFFFFF), 0);
  }

  lv_obj_t* theme_btn = lv_button_create(controls);
  lv_obj_set_style_bg_color(theme_btn, lv_color_hex(0x3A3A3C), 0);
  lv_obj_set_style_radius(theme_btn, 14, 0);
  lv_obj_set_style_pad_hor(theme_btn, 14, 0);
  lv_obj_set_style_pad_ver(theme_btn, 10, 0);
  lv_obj_add_event_cb(theme_btn, onToggleThemeClicked, LV_EVENT_CLICKED, &app);
  lv_obj_t* theme_lbl = lv_label_create(theme_btn);
  const String theme_icon = getMdiChar(app.theme_mode.load() == 0 ? "weather-sunny" : "weather-night");
  if (theme_icon.length()) {
    lv_label_set_text(theme_lbl, theme_icon.c_str());
    lv_obj_set_style_text_font(theme_lbl, FONT_MDI_ICONS, 0);
  } else {
    lv_label_set_text(theme_lbl, app.theme_mode.load() == 0 ? "Light" : "Dark");
    lv_obj_set_style_text_font(theme_lbl, &ui_font_20, 0);
  }
  lv_obj_set_style_text_color(theme_lbl, lv_color_hex(0xFFFFFF), 0);

  // LVGL Grid container matching HomeTiles grid_layout geometry.
  app.col_dsc.assign(grid.cols + 1, LV_GRID_TEMPLATE_LAST);
  for (uint8_t c = 0; c < grid.cols; ++c) app.col_dsc[c] = grid.cell_w;
  app.row_dsc.assign(grid.rows + 1, LV_GRID_TEMPLATE_LAST);
  for (uint8_t r = 0; r < grid.rows; ++r) app.row_dsc[r] = grid.cell_h;

  app.grid_container = lv_obj_create(scr);
  lv_obj_set_pos(app.grid_container, grid.pad_left, grid.pad_top);
  lv_obj_set_size(app.grid_container,
                  app.display->logicalWidth() - grid.pad_left - grid.pad_right,
                  app.display->logicalHeight() - grid.pad_top - grid.pad_bottom);
  lv_obj_set_style_bg_opa(app.grid_container, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(app.grid_container, 0, 0);
  lv_obj_set_style_pad_all(app.grid_container, 0, 0);
  lv_obj_set_style_pad_column(app.grid_container, Device::kGridGap, 0);
  lv_obj_set_style_pad_row(app.grid_container, Device::kGridGap, 0);
  lv_obj_set_layout(app.grid_container, LV_LAYOUT_GRID);
  lv_obj_set_grid_dsc_array(app.grid_container, app.col_dsc.data(), app.row_dsc.data());
  lv_obj_set_scrollbar_mode(app.grid_container, LV_SCROLLBAR_MODE_OFF);
  lv_obj_add_flag(app.grid_container, LV_OBJ_FLAG_GESTURE_BUBBLE);

  tileConfig.loadFolderGrid(app.active_folder, app.active_grid);
  resetTileWidgetSlots(&app.active_grid);

  for (size_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& t = app.active_grid.tiles[i];
    if (t.type == TILE_EMPTY || t.layout_hidden) continue;
    if (!grid_layout::inside(t.col, t.row, t.span_w, t.span_h)) continue;
    renderTile(app.grid_container, t, static_cast<uint8_t>(i));
  }

  refreshActiveTilesFromCache();
  power_flow_shown(app.grid_container);
  if (app.bridge && app.bridge->isConnected() && !app.bridge->isPairMode()) {
    subscribeGridEntityTopics(*app.bridge, app.active_grid);
  }
  scheduleGraphRefresh(app);
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  std::signal(SIGINT, handleSignal);
  std::signal(SIGTERM, handleSignal);
  std::signal(SIGSEGV, handleSignal);
  std::signal(SIGABRT, handleSignal);
  std::signal(SIGBUS, handleSignal);

  RuntimeConfig cfg;
  std::string cli_error;
  if (!parseCliArgs(argc, argv, cfg, cli_error)) {
    std::fprintf(stderr, "[Init] %s\n", cli_error.c_str());
    printUsage(argv[0]);
    return 1;
  }
  if (cfg.show_help) {
    printUsage(argv[0]);
    return 0;
  }

  std::printf("[Init] HomeTiles %s Linux | board='%s' cores=%u mode=%s (requested=%s)\n",
              FW_VERSION, cfg.board_model.c_str(), cfg.cpu_cores,
              renderModeName(cfg.effective_mode), renderModeName(cfg.requested_mode));

  if (!cfg.data_dir.empty()) {
    DeviceLinuxRPZ::setStorageRoot(cfg.data_dir);
  }
  Device::init();
  Device::initLittleFS();
  mdi_icon_store::begin();
  hometiles_linux::WeatherIconPacks::instance().init();

  const bool has_config = configManager.load();
  haBridgeConfig.load();
  {
    TopicSettings ts;
    const DeviceConfig& dcfg = configManager.getConfig();
    ts.device_base = (has_config && dcfg.mqtt_base_topic[0]) ? dcfg.mqtt_base_topic : "tab5_lvgl";
    ts.ha_prefix = (has_config && dcfg.ha_prefix[0]) ? dcfg.ha_prefix : "ha/statestream";
    mqttTopics.begin(ts);
  }
  ui_theme::set(has_config ? configManager.getConfig().theme : 0);

  lv_init();
  lv_tick_set_cb(monotonicMs);

  DisplayBackend display;
  if (!display.init(cfg)) {
    std::fprintf(stderr, "[Init] Display backend initialization failed\n");
    return 2;
  }

  const uint8_t stored_layout = has_config ? configManager.getConfig().layout
                                           : static_cast<uint8_t>(grid_layout::Layout::kBar);
  grid_layout::apply_for_screen(stored_layout, display.logicalWidth(), display.logicalHeight());
  tileConfig.load();
  if (!has_config) {
    new_panel_tiles::seed();
  }

  EvdevTouchInput touch;
  if (display.activeBackend() != DisplayBackendKind::Sdl &&
      display.activeBackend() != DisplayBackendKind::Headless) {
    touch.init(display.display(), cfg, display.logicalWidth(), display.logicalHeight());
  }

  LinkPairingManager pairing;
  pairing.begin();

  BridgeWorker bridge;
  if (!cfg.smoke_test) {
    bridge.start(&pairing);
  }

  AppState app;
  app.cfg = &cfg;
  app.display = &display;
  app.touch = &touch;
  app.bridge = &bridge;
  app.theme_mode.store(has_config ? configManager.getConfig().theme : 0);

  if (!cfg.smoke_test && cfg.http_port > 0) {
    WebAdminRuntimeHooks hooks;
    hooks.on_grid_reload = [&app]() { app.rebuild_pending.store(true); };
    hooks.on_folder_switch = [&app](uint16_t fid) {
      app.pending_folder = fid;
      app.folder_switch_pending = true;
    };
    hooks.on_mqtt_reconfigure = [&bridge]() { bridge.requestReconnect(); };
    hooks.on_restart = []() { g_running.store(false); };
    hooks.bridge = &bridge;
    hooks.pairing = &pairing;
    setWebAdminRuntimeHooks(std::move(hooks));

    webAdminServer.server.setPort(cfg.http_port);
    if (webAdminServer.start()) {
      app.web_port = cfg.http_port;
      webAdminServer.server.on("/api/pair/status", HTTP_GET, [&]() {
        String out = "{\"paired\":";
        out += pairing.hasKey() ? "true" : "false";
        out += ",\"session_ready\":";
        out += pairing.isSessionReady() ? "true" : "false";
        out += ",\"window_open\":";
        out += pairing.isWindowOpen() ? "true" : "false";
        out += ",\"phase\":\"";
        out += pairing.phaseName();
        out += "\",\"number\":\"";
        out += pairing.pairingNumber().c_str();
        out += "\",\"connected\":";
        out += bridge.isConnected() ? "true" : "false";
        out += ",\"link_mode\":";
        out += bridge.isLinkMode() ? "true" : "false";
        out += "}";
        webAdminServer.server.send(200, "application/json", out);
      });
      webAdminServer.server.on("/api/pair/start", HTTP_POST, [&]() {
        pairing.openWindow();
        webAdminServer.server.send(200, "application/json", "{\"ok\":true,\"phase\":\"discoverable\"}");
      });
      webAdminServer.server.on("/api/pair/confirm", HTTP_POST, [&]() {
        const bool ok = pairing.confirm(bridge);
        webAdminServer.server.send(ok ? 200 : 409, "application/json",
                                   ok ? "{\"ok\":true}" : "{\"ok\":false}");
      });
      webAdminServer.server.on("/api/display/language", HTTP_POST, [&]() {
        const String lang = webAdminServer.server.arg("language");
        if (lang.length() == 0 || lang.length() >= CONFIG_LANG_MAX) {
          webAdminServer.server.send(400, "application/json", "{\"ok\":false}");
          return;
        }
        DeviceConfig dcfg = configManager.getConfig();
        std::snprintf(dcfg.language, sizeof(dcfg.language), "%s", lang.c_str());
        dcfg.configured = true;
        configManager.save(dcfg);
        app.rebuild_pending.store(true);
        webAdminServer.server.send(200, "application/json",
                                   String("{\"ok\":true,\"language\":\"") + lang + "\"}");
      });
    }
  }

  setFolderSwitchCallback([&app](uint16_t folder_id) {
    app.pending_folder = folder_id;
    app.folder_switch_pending = true;
  });
  setSettingsAccessCallback([&app]() {
    if (app.status_label) {
      char buf[128];
      std::snprintf(buf, sizeof(buf), "Open Web Admin at http://localhost:%u/",
                    static_cast<unsigned>(app.web_port));
      lv_label_set_text(app.status_label, buf);
    }
  });
  setBridgePublishCallback([&](const std::string& topic, const std::string& payload) {
    if (!cfg.smoke_test) {
      pairing.publishCommand(topic, payload, bridge);
    }
  });
  setBridgeSubscribeCallback([&](const std::string& topic) {
    if (!cfg.smoke_test) {
      bridge.enqueueSubscribe(topic);
    }
  });

  lv_obj_add_event_cb(lv_screen_active(), onScreenGesture, LV_EVENT_GESTURE, &app);
  buildScreen(app);

  uint32_t last_connect_gen = 0;
  std::string last_status_shown;
  int frames = 0;
  while (g_running.load()) {
    if (app.folder_switch_pending) {
      app.folder_switch_pending = false;
      app.active_folder = app.pending_folder;
      buildScreen(app);
      last_status_shown.clear();
    } else if (app.rebuild_pending.exchange(false)) {
      ui_theme::set(app.theme_mode.load());
      buildScreen(app);
      last_status_shown.clear();
    }

    const uint32_t connect_gen = bridge.connectGeneration();
    if (connect_gen != last_connect_gen && bridge.isConnected()) {
      last_connect_gen = connect_gen;
      if (bridge.isPairMode()) {
        pairing.onLinkConnected(true, bridge);
      } else {
        pairing.onLinkConnected(false, bridge);
        subscribeGridAndBridgeTopics(bridge, app.active_grid, true, &pairing);
        scheduleGraphRefresh(app);
      }
    }

    const std::string apply_topic = "tab5_lvgl/config/" + bridge.deviceId() + "/bridge/apply";
    const std::string icons_topic = "tab5_lvgl/config/" + bridge.deviceId() + "/bridge/icons";
    const std::string hist_resp_topic = "tab5_lvgl/config/" + bridge.deviceId() + "/history/response";
    bridge.drainInbound([&](const InboundBridgeMessage& msg) {
      if (pairing.handleInboundMessage(msg.topic, msg.payload, bridge)) {
        return;
      }
      if (msg.topic == hist_resp_topic) {
        applyHistoryResponse(msg.payload);
        return;
      }
      if (msg.topic == apply_topic) {
        bool reload = false;
        bool icons_changed = false;
        if (haBridgeConfig.applyJson(msg.payload.c_str(), &reload, &icons_changed)) {
          std::printf("[Bridge] Applied HA Bridge config (%zu bytes, reload=%d, icons_changed=%d)\n",
                      msg.payload.size(), reload ? 1 : 0, icons_changed ? 1 : 0);
          if (reload) {
            subscribeGridEntityTopics(bridge, app.active_grid);
          }
          if (icons_changed) {
            app.rebuild_pending.store(true);
          }
          refreshActiveTilesFromCache();
        }
        return;
      }
      if (msg.topic == icons_topic) {
        if (haBridgeConfig.applyIconUpdate(msg.payload.c_str())) {
          app.rebuild_pending.store(true);
        }
        return;
      }
      if (editable_handle_ack(msg.topic.c_str(), msg.payload.c_str(), msg.payload.size())) {
        return;
      }
      if (bridge_images::handleMqttMessage(
              msg.topic.c_str(),
              reinterpret_cast<const uint8_t*>(msg.payload.data()),
              msg.payload.size())) {
        return;
      }
      const std::string dev_base(mqttTopics.deviceBase().c_str());
      if (!dev_base.empty()) {
        if (msg.topic == dev_base + "/stat/media/catalog") {
          media_browse_handle_catalog_message(msg.topic.c_str(), msg.payload.c_str(), msg.payload.size());
          return;
        }
        if (msg.topic == dev_base + "/stat/media") {
          media_browse_handle_status_message(msg.payload.c_str(), msg.payload.size());
          return;
        }
        if (msg.topic == dev_base + "/stat/lock") {
          device_control::queue_result(TILE_LOCK, msg.payload.c_str(), msg.payload.size());
          return;
        }
        if (msg.topic == dev_base + "/stat/alarm") {
          device_control::queue_result(TILE_ALARM, msg.payload.c_str(), msg.payload.size());
          return;
        }
        if (msg.topic == dev_base + "/stat/camera") {
          camera_popup_handle_mqtt_status(msg.payload.c_str());
          return;
        }
      }
      std::string entity_id;
      std::string suffix;
      if (parseStatestreamTopic(msg.topic, entity_id, suffix)) {
        if (suffix == "weather") {
          applyWeatherStateUpdate(entity_id, msg.payload);
        } else if (suffix == "state" || suffix == "state_fast") {
          applySensorStateUpdate(entity_id, msg.payload);
        } else if (suffix == "control") {
          applyEditableControlUpdate(entity_id, msg.payload);
        } else if (suffix == "detail") {
          device_control::queue_detail(String(entity_id.c_str()), msg.payload.c_str(), msg.payload.size());
        } else if (suffix == "events") {
          calendar_store::queue(String(entity_id.c_str()), msg.payload.c_str(), msg.payload.size());
        }
        return;
      }
      std::printf("[Bridge/In] %s (%zu bytes)\n", msg.topic.c_str(), msg.payload.size());
    });

    if (webAdminServer.isRunning()) {
      webAdminServer.handle();
    }
    pairing.service(bridge);
    serviceGraphRefresh(app);
    process_power_flow_updates();
    process_popup_open();
    process_sensor_popup_queue();
    process_weather_popup_queue();
    process_energy_popup_queue();
    process_binary_sensor_update_queue(4);
    process_cover_update_queue(4);
    process_editable_updates(4);
    device_control::process(4);
    process_camera_popup();
    calendar_store::process(4);

    if (app.status_label) {
      std::string banner;
      const std::string code = pairing.pairingNumber();
      if (!code.empty()) {
        banner = "PAIR CODE: " + code;
      } else if (pairing.isWindowOpen()) {
        banner = "PAIRING OPEN (120s)";
      } else if (!bridge.isConnected()) {
        banner = bridge.statusText();
      }
      if (banner != last_status_shown) {
        last_status_shown = banner;
        lv_label_set_text(app.status_label, banner.c_str());
        if (banner.empty()) {
          lv_obj_add_flag(app.status_label, LV_OBJ_FLAG_HIDDEN);
        } else {
          lv_obj_clear_flag(app.status_label, LV_OBJ_FLAG_HIDDEN);
        }
      }
    }

    const uint32_t delay_ms = lv_timer_handler();
    ++frames;
    if (cfg.smoke_test && frames >= 5) {
      std::printf("[Smoke] Rendered %d frames cleanly at %ux%u (grid %ux%u)\n",
                  frames, static_cast<unsigned>(display.logicalWidth()),
                  static_cast<unsigned>(display.logicalHeight()),
                  static_cast<unsigned>(grid_layout::shown().cols),
                  static_cast<unsigned>(grid_layout::shown().rows));
      break;
    }
    const uint32_t sleep_ms = (delay_ms > 0 && delay_ms < 16) ? delay_ms : 5;
    std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));
  }

  webAdminServer.stop();
  bridge.stop();
  touch.shutdown();
  display.shutdown();
  lv_deinit();
  return 0;
}
