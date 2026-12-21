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
#include "linux_audio.h"
#include "runtime_bridge.h"
#include "runtime_config.h"
#include "weather_detail_tile.h"
#include "weather_icon_packs.h"
#include "web_server_linux.h"

#include "src/audio/audio_out.h"
#include "src/audio/speaker.h"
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
#include "src/network/network_manager.h"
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
#include "src/types/pixelanim/renderer.h"
#include "src/types/power_flow/flow_updates.h"
#include "src/types/power_flow/renderer.h"
#include "src/types/buffer_tank/renderer.h"
#include "src/types/dual_graph/renderer.h"
#include "src/types/energy_chart/renderer.h"
#include "src/types/scene/renderer.h"
#include "src/types/sensor/renderer.h"
#include "src/types/switch/renderer.h"
#include "src/types/text/renderer.h"
#include "src/types/timer/renderer.h"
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
#include "src/ui/popups/popup_shell.h"
#include "src/ui/popups/sensor/sensor_popup.h"
#include "src/ui/popups/vacuum/vacuum_popup.h"
#include "src/ui/popups/weather/weather_popup.h"
#include "src/ui/screensaver/screensaver_config.h"
#include "src/ui/shared/ui_theme.h"
#include "src/ui/startup/hometiles_logo.h"
#include "src/ui/status/message_banner.h"
#include "src/ui/status/message_settings.h"
#include "src/ui/status/panel_messages.h"
#include "src/ui/timers/voice_timers.h"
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

struct SwipeState {
  bool tracking = false;
  bool dragging = false;
  bool suppress_click = false;
  lv_indev_t* indev = nullptr;
  lv_obj_t* pressed_obj = nullptr;
  lv_point_t start_pt{0, 0};
  int32_t last_dx = 0;
  uint32_t start_ms = 0;
};

struct AppState {
  RuntimeConfig* cfg = nullptr;
  DisplayBackend* display = nullptr;
  const EvdevTouchInput* touch = nullptr;
  BridgeWorker* bridge = nullptr;
  uint16_t web_port = 0;

  uint16_t active_folder = 0;
  uint16_t pending_folder = 0;
  int pending_slide_dir = 0;
  bool folder_switch_pending = false;
  uint32_t restart_at_ms = 0;
  std::atomic<bool> rebuild_pending{false};
  std::atomic<uint8_t> theme_mode{0};  // 0 = dark, 1 = light

  lv_obj_t* head_bar = nullptr;
  lv_obj_t* grid_container = nullptr;
  lv_obj_t* status_label = nullptr;
  lv_obj_t* notify_btn = nullptr;
  lv_obj_t* notify_label = nullptr;
  lv_obj_t* header_notify_pill = nullptr;
  lv_obj_t* header_notify_icon = nullptr;
  lv_obj_t* header_notify_text = nullptr;
  int32_t header_notify_left_x = 0;
  int32_t header_notify_max_w = 0;
  int16_t last_card_s = -99;
  lv_obj_t* notify_overlay = nullptr;
  lv_obj_t* timer_overlay = nullptr;
  lv_obj_t* timer_list_cont = nullptr;
  lv_timer_t* timer_overlay_tick = nullptr;
  uint32_t last_msg_gen = UINT32_MAX;
  lv_obj_t* screensaver_overlay = nullptr;
  lv_obj_t* screensaver_time_lbl = nullptr;
  lv_obj_t* screensaver_date_lbl = nullptr;
  uint32_t last_activity_ms = 0;
  uint32_t last_screensaver_tick_ms = 0;
  uint32_t last_auto_cycle_ms = 0;
  bool dpms_asleep = false;
  lv_obj_t* swipe_hint_pill = nullptr;
  lv_obj_t* swipe_hint_label = nullptr;
  int32_t grid_base_x = 0;
  std::vector<uint16_t> dashboard_pages;
  SwipeState swipe{};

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

void subscribeAllFolderEntityTopics(BridgeWorker& bridge, const TileGridConfig& active_grid) {
  std::vector<std::string> sensor_entities;
  std::vector<std::string> weather_entities;
  std::vector<std::string> control_entities;
  std::vector<std::string> media_entities;
  auto collectOne = [&](const TileGridConfig& g) {
    collectGridEntities(g, sensor_entities, weather_entities, &control_entities, &media_entities);
  };
  collectOne(active_grid);
  for (const FolderEntry& folder : tileConfig.getFolders()) {
    TileGridConfig fg;
    if (tileConfig.loadFolderGrid(folder.id, fg)) {
      collectOne(fg);
    }
  }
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
}

void subscribeGridAndBridgeTopics(BridgeWorker& bridge, const TileGridConfig& grid,
                                  bool announce, const LinkPairingManager* pairing = nullptr) {
  const std::string did = bridge.deviceId();
  const std::string cfg_base = "tab5_lvgl/config/" + did;
  bridge.enqueueSubscribe(cfg_base + "/bridge/apply");
  bridge.enqueueSubscribe(cfg_base + "/bridge/icons");
  bridge.enqueueSubscribe(cfg_base + "/history/response");
  bridge.enqueueSubscribe(cfg_base + "/energy/response");
  const std::string dev_base(mqttTopics.deviceBase().c_str());
  if (!dev_base.empty()) {
    bridge.enqueueSubscribe(dev_base + "/stat/value");
    bridge.enqueueSubscribe(dev_base + "/stat/media");
    bridge.enqueueSubscribe(dev_base + "/stat/media/catalog");
    bridge.enqueueSubscribe(dev_base + "/stat/lock");
    bridge.enqueueSubscribe(dev_base + "/stat/alarm");
    bridge.enqueueSubscribe(dev_base + "/stat/camera");
    if (const char* msg_topic = panel_messages::commandTopic()) {
      bridge.enqueueSubscribe(msg_topic);
    }
    if (const char* audio_topic = speaker::commandTopic(); audio_topic && audio_topic[0]) {
      bridge.enqueueSubscribe(audio_topic);
    }
  }
  subscribeGridEntityTopics(bridge, grid);
  subscribeAllFolderEntityTopics(bridge, grid);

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
void hideLinuxScreensaver(AppState& app);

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

std::string folderDisplayName(uint16_t folder_id) {
  if (folder_id == 0) return "Home";
  const FolderEntry* fe = tileConfig.getFolder(folder_id);
  if (fe && fe->name[0] != '\0') return std::string(fe->name);
  return "Folder " + std::to_string(folder_id);
}

uint16_t neighborDashboardPage(const AppState& app, int delta) {
  const auto& pages = app.dashboard_pages;
  if (pages.size() <= 1) return app.active_folder;
  size_t pos = 0;
  for (size_t i = 0; i < pages.size(); ++i) {
    if (pages[i] == app.active_folder) {
      pos = i;
      break;
    }
  }
  const size_t next = (pos + pages.size() + static_cast<size_t>(delta)) % pages.size();
  return pages[next];
}

void gridAnimExecX(void* obj, int32_t v) {
  lv_obj_set_x(static_cast<lv_obj_t*>(obj), v);
}

void animateGridX(lv_obj_t* grid, int32_t from_x, int32_t to_x, uint32_t duration_ms) {
  if (!grid) return;
  lv_anim_delete(grid, gridAnimExecX);
  lv_obj_set_x(grid, from_x);
  if (from_x == to_x || duration_ms == 0) return;
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, grid);
  lv_anim_set_values(&a, from_x, to_x);
  lv_anim_set_duration(&a, duration_ms);
  lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
  lv_anim_set_exec_cb(&a, gridAnimExecX);
  lv_anim_start(&a);
}

void switchPageByDelta(AppState* app, int delta) {
  if (!app) return;
  if (app->dashboard_pages.empty()) app->dashboard_pages = collectDashboardPages();
  if (app->dashboard_pages.size() <= 1) return;
  const uint16_t target = neighborDashboardPage(*app, delta);
  if (target != app->active_folder) {
    app->pending_folder = target;
    app->pending_slide_dir = (delta >= 0) ? +1 : -1;
    app->folder_switch_pending = true;
    std::printf("[Swipe] Switching dashboard page %u -> %u\n",
                static_cast<unsigned>(app->active_folder),
                static_cast<unsigned>(app->pending_folder));
  }
}

bool isSwipeBlockedObject(lv_obj_t* obj, lv_obj_t* head_bar) {
  for (lv_obj_t* cur = obj; cur; cur = lv_obj_get_parent(cur)) {
    if (cur == head_bar) return true;
    if (lv_obj_check_type(cur, &lv_slider_class) ||
        lv_obj_check_type(cur, &lv_arc_class)) {
      return true;
    }
  }
  return false;
}

void updateSwipeHint(AppState& app, int32_t dx, int32_t commit_px) {
  if (!app.swipe_hint_pill || !app.swipe_hint_label || !app.display) return;
  if (dx == 0) {
    lv_obj_set_hidden(app.swipe_hint_pill, true);
    return;
  }
  const int delta = (dx < 0) ? +1 : -1;
  const uint16_t target_id = neighborDashboardPage(app, delta);
  const std::string name = folderDisplayName(target_id);
  const std::string label = (delta > 0) ? (name + "  >") : ("<  " + name);
  lv_label_set_text(app.swipe_hint_label, label.c_str());

  const int32_t abs_dx = dx < 0 ? -dx : dx;
  const bool ready = abs_dx >= commit_px;
  lv_obj_set_style_bg_color(app.swipe_hint_pill,
                            lv_color_hex(ready ? 0x2B7FFF : 0x2C2C2E), 0);
  const int32_t opa = std::min<int32_t>(240, 110 + (abs_dx * 130) / std::max<int32_t>(1, commit_px));
  lv_obj_set_style_bg_opa(app.swipe_hint_pill, static_cast<lv_opa_t>(opa), 0);
  lv_obj_align(app.swipe_hint_pill,
               (delta > 0) ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID,
               (delta > 0) ? -24 : 24, 32);
  lv_obj_set_hidden(app.swipe_hint_pill, false);
  lv_obj_move_foreground(app.swipe_hint_pill);
}

void serviceSwipeDrag(AppState& app) {
  SwipeState& s = app.swipe;
  if (!s.tracking || !s.indev || !app.grid_container || !app.display) return;
  if (lv_indev_get_state(s.indev) != LV_INDEV_STATE_PRESSED) return;

  lv_point_t pt{};
  lv_indev_get_point(s.indev, &pt);
  const int32_t dx = pt.x - s.start_pt.x;
  const int32_t dy = pt.y - s.start_pt.y;
  const int32_t abs_dx = dx < 0 ? -dx : dx;
  const int32_t abs_dy = dy < 0 ? -dy : dy;

  if (!s.dragging) {
    if (abs_dy >= 24 && abs_dy > abs_dx) {
      s.tracking = false;
      return;
    }
    if (abs_dx < 20 || abs_dx <= abs_dy) return;
    s.dragging = true;
    s.suppress_click = true;
    lv_anim_delete(app.grid_container, gridAnimExecX);
    if (s.pressed_obj) {
      lv_obj_remove_state(s.pressed_obj, LV_STATE_PRESSED);
    }
  }

  if (dx != s.last_dx) {
    s.last_dx = dx;
    lv_obj_set_x(app.grid_container, app.grid_base_x + dx);
    const int32_t commit_px = std::max<int32_t>(120, app.display->logicalWidth() / 7);
    updateSwipeHint(app, dx, commit_px);
  }
}

void onPointerEvent(lv_event_t* e) {
  auto* app = static_cast<AppState*>(lv_event_get_user_data(e));
  lv_indev_t* indev = static_cast<lv_indev_t*>(lv_event_get_target(e));
  if (!app || !indev) return;

  const lv_event_code_t code = lv_event_get_code(e);
  SwipeState& s = app->swipe;

  if (code == LV_EVENT_PRESSED) {
    app->last_activity_ms = millis();
    if (app->dpms_asleep && app->display) {
      app->display->setDpmsPower(true);
      app->dpms_asleep = false;
      lv_indev_stop_processing(indev);
      s.suppress_click = true;
      return;
    }
    if (app->screensaver_overlay) {
      hideLinuxScreensaver(*app);
      lv_indev_stop_processing(indev);
      s.suppress_click = true;
      return;
    }
    s.tracking = false;
    s.dragging = false;
    s.suppress_click = false;
    s.pressed_obj = nullptr;
    s.last_dx = 0;
    if (popup_shell_active() || !app->grid_container || app->dashboard_pages.size() <= 1) {
      return;
    }
    auto* obj = static_cast<lv_obj_t*>(lv_event_get_param(e));
    if (isSwipeBlockedObject(obj, app->head_bar)) return;
    lv_indev_get_point(indev, &s.start_pt);
    s.indev = indev;
    s.pressed_obj = obj;
    s.start_ms = millis();
    s.tracking = true;
    return;
  }

  if (code == LV_EVENT_RELEASED) {
    if (!s.tracking) return;
    s.tracking = false;
    s.pressed_obj = nullptr;
    if (!s.dragging) return;

    s.dragging = false;
    if (app->swipe_hint_pill) lv_obj_set_hidden(app->swipe_hint_pill, true);
    lv_indev_stop_processing(indev);

    const int32_t screen_w = app->display ? app->display->logicalWidth() : 1920;
    const int32_t commit_px = std::max<int32_t>(120, screen_w / 7);
    const int32_t abs_dx = s.last_dx < 0 ? -s.last_dx : s.last_dx;
    const uint32_t elapsed = millis() - s.start_ms;
    const bool fast_flick = (elapsed <= 280) && (abs_dx >= 70);

    if (abs_dx >= commit_px || fast_flick) {
      switchPageByDelta(app, (s.last_dx < 0) ? +1 : -1);
    } else if (app->grid_container) {
      animateGridX(app->grid_container, app->grid_base_x + s.last_dx, app->grid_base_x, 160);
    }
    return;
  }

  if (s.suppress_click &&
      (code == LV_EVENT_CLICKED || code == LV_EVENT_SHORT_CLICKED ||
       code == LV_EVENT_LONG_PRESSED || code == LV_EVENT_LONG_PRESSED_REPEAT)) {
    lv_indev_stop_processing(indev);
    if (code == LV_EVENT_CLICKED) s.suppress_click = false;
  }
}

void closeNotificationList(AppState& app) {
  if (app.notify_overlay) {
    lv_obj_delete(app.notify_overlay);
    app.notify_overlay = nullptr;
  }
}

void hideLinuxScreensaver(AppState& app) {
  if (app.screensaver_overlay) {
    lv_obj_delete(app.screensaver_overlay);
    app.screensaver_overlay = nullptr;
    app.screensaver_time_lbl = nullptr;
    app.screensaver_date_lbl = nullptr;
  }
}

void updateLinuxScreensaverClock(AppState& app) {
  if (!app.screensaver_time_lbl || !app.screensaver_date_lbl) return;
  const std::time_t now_t = std::time(nullptr);
  std::tm lt{};
  localtime_r(&now_t, &lt);
  char tbuf[16];
  std::snprintf(tbuf, sizeof(tbuf), "%02d:%02d", lt.tm_hour, lt.tm_min);
  lv_label_set_text(app.screensaver_time_lbl, tbuf);
  char dbuf[32];
  std::snprintf(dbuf, sizeof(dbuf), "%02d.%02d.%04d",
                lt.tm_mday, lt.tm_mon + 1, lt.tm_year + 1900);
  lv_label_set_text(app.screensaver_date_lbl, dbuf);
}

void showLinuxScreensaver(AppState& app) {
  if (app.screensaver_overlay || !app.display) return;
  lv_obj_t* ov = lv_obj_create(lv_layer_top());
  lv_obj_set_size(ov, app.display->logicalWidth(), app.display->logicalHeight());
  lv_obj_set_pos(ov, 0, 0);
  lv_obj_set_style_bg_color(ov, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(ov, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(ov, 0, 0);
  lv_obj_set_style_radius(ov, 0, 0);
  lv_obj_set_scrollbar_mode(ov, LV_SCROLLBAR_MODE_OFF);
  lv_obj_add_event_cb(
      ov,
      [](lv_event_t* e) {
        auto* a = static_cast<AppState*>(lv_event_get_user_data(e));
        if (!a) return;
        a->last_activity_ms = millis();
        hideLinuxScreensaver(*a);
      },
      LV_EVENT_CLICKED, &app);

  app.screensaver_time_lbl = lv_label_create(ov);
  lv_obj_set_style_text_font(app.screensaver_time_lbl, &ui_font_96, 0);
  lv_obj_set_style_text_color(app.screensaver_time_lbl, lv_color_hex(0xE0E0E0), 0);
  lv_obj_align(app.screensaver_time_lbl, LV_ALIGN_CENTER, 0, -28);

  app.screensaver_date_lbl = lv_label_create(ov);
  lv_obj_set_style_text_font(app.screensaver_date_lbl, &ui_font_28, 0);
  lv_obj_set_style_text_color(app.screensaver_date_lbl, lv_color_hex(0x8E8E93), 0);
  lv_obj_align(app.screensaver_date_lbl, LV_ALIGN_CENTER, 0, 44);

  app.screensaver_overlay = ov;
  app.last_screensaver_tick_ms = 0;
  updateLinuxScreensaverClock(app);
}

void serviceScreensaverAndSleep(AppState& app) {
  if (!app.display) return;
  const uint32_t now = millis();
  if (app.last_activity_ms == 0) app.last_activity_ms = now;
  const DeviceConfig& dcfg = configManager.getConfig();
  const uint32_t idle_s = static_cast<uint32_t>(now - app.last_activity_ms) / 1000u;

  if (dcfg.auto_sleep_enabled && dcfg.auto_sleep_seconds >= 5 &&
      !app.dpms_asleep && idle_s >= dcfg.auto_sleep_seconds) {
    hideLinuxScreensaver(app);
    if (app.display->setDpmsPower(false)) {
      app.dpms_asleep = true;
    }
    return;
  }

  if (!app.dpms_asleep && dcfg.auto_screensaver_enabled && dcfg.auto_screensaver_seconds >= 5) {
    if (!app.screensaver_overlay && idle_s >= dcfg.auto_screensaver_seconds) {
      showLinuxScreensaver(app);
    }
  }

  if (app.screensaver_overlay &&
      (app.last_screensaver_tick_ms == 0 ||
       static_cast<uint32_t>(now - app.last_screensaver_tick_ms) >= 1000u)) {
    app.last_screensaver_tick_ms = now;
    updateLinuxScreensaverClock(app);
  }
}

bool hasVisibleTopOverlay(const AppState& app) {
  lv_obj_t* top = lv_layer_top();
  if (!top) return false;
  const uint32_t count = lv_obj_get_child_count(top);
  for (uint32_t i = 0; i < count; ++i) {
    lv_obj_t* child = lv_obj_get_child(top, static_cast<int32_t>(i));
    if (!child || child == app.swipe_hint_pill) continue;
    if (!lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) {
      return true;
    }
  }
  return false;
}

std::string sanitizeAutoCyclePagesCsv(const std::string& raw) {
  std::vector<uint16_t> seen;
  std::string out;
  size_t pos = 0;
  while (pos < raw.size()) {
    size_t comma = raw.find(',', pos);
    if (comma == std::string::npos) comma = raw.size();
    std::string tok = raw.substr(pos, comma - pos);
    pos = comma + 1;
    // Trim whitespace
    size_t s = 0;
    while (s < tok.size() && std::isspace(static_cast<unsigned char>(tok[s]))) ++s;
    size_t e = tok.size();
    while (e > s && std::isspace(static_cast<unsigned char>(tok[e - 1]))) --e;
    tok = tok.substr(s, e - s);
    if (tok.empty()) continue;
    bool all_digits = true;
    for (char c : tok) {
      if (!std::isdigit(static_cast<unsigned char>(c))) {
        all_digits = false;
        break;
      }
    }
    if (!all_digits) continue;
    const unsigned long id = std::strtoul(tok.c_str(), nullptr, 10);
    if (id > 0xFFFEu) continue;
    const uint16_t fid = static_cast<uint16_t>(id);
    if (std::find(seen.begin(), seen.end(), fid) == seen.end()) {
      seen.push_back(fid);
      if (!out.empty()) out += ',';
      out += std::to_string(fid);
    }
  }
  return out;
}

void serviceDashboardAutoCycle(AppState& app, const RuntimeConfig& cfg) {
  if (cfg.auto_cycle_sec < 5) return;
  if (app.dpms_asleep || app.screensaver_overlay || app.notify_overlay ||
      app.swipe.dragging || app.folder_switch_pending || app.rebuild_pending.load()) {
    return;
  }
  if (hasVisibleTopOverlay(app)) return;

  const uint32_t now = millis();
  if (cfg.auto_cycle_pause_sec > 0 && app.last_activity_ms != 0) {
    const uint32_t since_touch_ms = static_cast<uint32_t>(now - app.last_activity_ms);
    if (since_touch_ms < static_cast<uint32_t>(cfg.auto_cycle_pause_sec) * 1000u) {
      return;
    }
  }

  std::vector<uint16_t> cycle_pages;
  if (cfg.auto_cycle_pages.empty()) {
    cycle_pages = app.dashboard_pages;
  } else {
    std::vector<uint16_t> allowed;
    size_t pos = 0;
    while (pos < cfg.auto_cycle_pages.size()) {
      size_t comma = cfg.auto_cycle_pages.find(',', pos);
      if (comma == std::string::npos) comma = cfg.auto_cycle_pages.size();
      const std::string tok = cfg.auto_cycle_pages.substr(pos, comma - pos);
      pos = comma + 1;
      if (!tok.empty()) {
        allowed.push_back(static_cast<uint16_t>(std::strtoul(tok.c_str(), nullptr, 10)));
      }
    }
    for (uint16_t fid : app.dashboard_pages) {
      if (std::find(allowed.begin(), allowed.end(), fid) != allowed.end()) {
        cycle_pages.push_back(fid);
      }
    }
  }
  if (cycle_pages.size() < 2) return;

  if (app.last_auto_cycle_ms == 0) {
    app.last_auto_cycle_ms = now;
    return;
  }
  if (static_cast<uint32_t>(now - app.last_auto_cycle_ms) <
      static_cast<uint32_t>(cfg.auto_cycle_sec) * 1000u) {
    return;
  }

  uint16_t next_folder = cycle_pages.front();
  for (size_t i = 0; i < cycle_pages.size(); ++i) {
    if (cycle_pages[i] == app.active_folder) {
      next_folder = cycle_pages[(i + 1) % cycle_pages.size()];
      break;
    }
  }
  app.last_auto_cycle_ms = now;
  if (next_folder != app.active_folder) {
    app.pending_folder = next_folder;
    app.pending_slide_dir = +1;
    app.folder_switch_pending = true;
  }
}

void closeTimerOverlay(AppState& app) {
  if (app.timer_overlay_tick) {
    lv_timer_delete(app.timer_overlay_tick);
    app.timer_overlay_tick = nullptr;
  }
  if (app.timer_overlay && lv_obj_is_valid(app.timer_overlay)) {
    lv_obj_delete(app.timer_overlay);
  }
  app.timer_overlay = nullptr;
  app.timer_list_cont = nullptr;
}

void refreshTimerOverlayList(AppState& app) {
  if (!app.timer_list_cont || !lv_obj_is_valid(app.timer_list_cont)) return;
  lv_obj_clean(app.timer_list_cont);

  const uint8_t count = voice_timers::count();
  if (count == 0) {
    lv_obj_t* empty = lv_label_create(app.timer_list_cont);
    lv_label_set_text(empty, "Keine aktiven Timer");
    lv_obj_set_style_text_font(empty, &ui_font_24, 0);
    lv_obj_set_style_text_color(empty, lv_color_hex(ui_theme::text_secondary()), 0);
    lv_obj_set_style_pad_top(empty, 24, 0);
    return;
  }

  for (uint8_t i = 0; i < count; ++i) {
    voice_timer::Timer t{};
    uint32_t left_s = 0;
    if (!voice_timers::timerAt(i, &t, &left_s)) continue;

    lv_obj_t* row = lv_obj_create(app.timer_list_cont);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(row, lv_color_hex(ui_theme::card()), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, 14, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 14, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 10, 0);

    lv_obj_t* info = lv_obj_create(row);
    lv_obj_set_flex_grow(info, 1);
    lv_obj_set_height(info, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(info, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(info, 0, 0);
    lv_obj_set_style_pad_all(info, 0, 0);
    lv_obj_set_flex_flow(info, LV_FLEX_FLOW_COLUMN);

    lv_obj_t* name_lbl = lv_label_create(info);
    lv_label_set_text(name_lbl, t.name[0] ? t.name : "Timer");
    lv_obj_set_style_text_font(name_lbl, &ui_font_20, 0);
    lv_obj_set_style_text_color(name_lbl, lv_color_hex(ui_theme::text_secondary()), 0);

    char clock_buf[24];
    voice_timer::formatClock(left_s, clock_buf, sizeof(clock_buf));
    lv_obj_t* time_lbl = lv_label_create(info);
    lv_label_set_text(time_lbl, clock_buf);
    lv_obj_set_style_text_font(time_lbl, &ui_font_32, 0);
    lv_obj_set_style_text_color(time_lbl,
                                lv_color_hex(t.active ? ui_theme::text() : ui_theme::text_secondary()), 0);

    struct TimerBtnCtx {
      AppState* app;
      std::string id;
      std::string op;
    };
    auto addActionBtn = [&](const char* label, const char* op, uint32_t bg_hex) {
      lv_obj_t* b = lv_button_create(row);
      lv_obj_set_height(b, 44);
      lv_obj_set_style_min_width(b, 56, 0);
      lv_obj_set_style_radius(b, 12, 0);
      lv_obj_set_style_bg_color(b, lv_color_hex(bg_hex), 0);
      lv_obj_set_style_border_width(b, 0, 0);
      lv_obj_set_style_shadow_width(b, 0, 0);
      lv_obj_set_style_pad_hor(b, 12, 0);
      lv_obj_t* bl = lv_label_create(b);
      lv_label_set_text(bl, label);
      lv_obj_set_style_text_font(bl, &ui_font_20, 0);
      lv_obj_set_style_text_color(bl, lv_color_hex(0xFFFFFF), 0);
      lv_obj_center(bl);
      auto* ctx = new TimerBtnCtx{&app, t.id, op};
      lv_obj_add_event_cb(
          b,
          [](lv_event_t* e) {
            auto* c = static_cast<TimerBtnCtx*>(lv_event_get_user_data(e));
            if (!c || !c->app) return;
            if (c->op == "add60") {
              voice_timers::requestAdd(c->id.c_str(), 60);
            } else {
              voice_timers::requestAction(c->op.c_str(), c->id.c_str());
            }
            refreshTimerOverlayList(*c->app);
          },
          LV_EVENT_CLICKED, ctx);
      lv_obj_add_event_cb(
          b, [](lv_event_t* e) { delete static_cast<TimerBtnCtx*>(lv_event_get_user_data(e)); },
          LV_EVENT_DELETE, ctx);
    };

    addActionBtn(t.active ? "Pause" : "Start", t.active ? "pause" : "resume",
                 t.active ? 0x455A64 : 0x2E7D32);
    addActionBtn("+1m", "add60", 0x1565C0);
    addActionBtn("X", "cancel", 0xB71C1C);
  }
}

void openTimerOverlay(AppState& app) {
  closeNotificationList(app);
  closeTimerOverlay(app);
  if (!app.display) return;

  lv_obj_t* ov = lv_obj_create(lv_layer_top());
  lv_obj_set_size(ov, app.display->logicalWidth(), app.display->logicalHeight());
  lv_obj_set_pos(ov, 0, 0);
  lv_obj_set_style_bg_color(ov, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(ov, LV_OPA_60, 0);
  lv_obj_set_style_border_width(ov, 0, 0);
  lv_obj_set_style_radius(ov, 0, 0);
  lv_obj_set_scrollbar_mode(ov, LV_SCROLLBAR_MODE_OFF);
  lv_obj_add_event_cb(
      ov,
      [](lv_event_t* e) {
        if (lv_event_get_target(e) != lv_event_get_current_target(e)) return;
        auto* a = static_cast<AppState*>(lv_event_get_user_data(e));
        if (a) closeTimerOverlay(*a);
      },
      LV_EVENT_CLICKED, &app);

  const int32_t cw = std::min<int32_t>(680, app.display->logicalWidth() - 48);
  const int32_t ch = std::min<int32_t>(560, app.display->logicalHeight() - 64);
  lv_obj_t* card = lv_obj_create(ov);
  lv_obj_set_size(card, cw, ch);
  lv_obj_center(card);
  lv_obj_set_style_bg_color(card, lv_color_hex(ui_theme::popup_card()), 0);
  lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(card, 24, 0);
  lv_obj_set_style_border_width(card, 1, 0);
  lv_obj_set_style_border_color(card, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_border_opa(card, 40, 0);
  lv_obj_set_style_pad_all(card, 20, 0);
  lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(card, 14, 0);

  // Header
  lv_obj_t* hdr = lv_obj_create(card);
  lv_obj_set_width(hdr, LV_PCT(100));
  lv_obj_set_height(hdr, 48);
  lv_obj_set_style_bg_opa(hdr, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(hdr, 0, 0);
  lv_obj_set_style_pad_all(hdr, 0, 0);
  lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  lv_obj_t* title = lv_label_create(hdr);
  lv_label_set_text(title, "Timer");
  lv_obj_set_style_text_font(title, &ui_font_28, 0);
  lv_obj_set_style_text_color(title, lv_color_hex(ui_theme::text()), 0);

  lv_obj_t* close_btn = lv_button_create(hdr);
  lv_obj_set_size(close_btn, 44, 44);
  lv_obj_set_style_radius(close_btn, 22, 0);
  lv_obj_set_style_bg_color(close_btn, lv_color_hex(ui_theme::card()), 0);
  lv_obj_set_style_border_width(close_btn, 0, 0);
  lv_obj_set_style_shadow_width(close_btn, 0, 0);
  lv_obj_t* xl = lv_label_create(close_btn);
  lv_label_set_text(xl, "X");
  lv_obj_set_style_text_font(xl, &ui_font_20, 0);
  lv_obj_set_style_text_color(xl, lv_color_hex(ui_theme::text()), 0);
  lv_obj_center(xl);
  lv_obj_add_event_cb(
      close_btn,
      [](lv_event_t* e) {
        auto* a = static_cast<AppState*>(lv_event_get_user_data(e));
        if (a) closeTimerOverlay(*a);
      },
      LV_EVENT_CLICKED, &app);

  // Quick-start preset buttons
  lv_obj_t* presets = lv_obj_create(card);
  lv_obj_set_width(presets, LV_PCT(100));
  lv_obj_set_height(presets, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_opa(presets, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(presets, 0, 0);
  lv_obj_set_style_pad_all(presets, 0, 0);
  lv_obj_set_flex_flow(presets, LV_FLEX_FLOW_ROW_WRAP);
  lv_obj_set_style_pad_column(presets, 10, 0);
  lv_obj_set_style_pad_row(presets, 8, 0);

  const struct { uint32_t sec; const char* label; } kPresets[] = {
      {60, "+1 Min"}, {180, "+3 Min"}, {300, "+5 Min"},
      {600, "+10 Min"}, {900, "+15 Min"}, {1800, "+30 Min"},
  };
  struct PresetCtx {
    AppState* app;
    uint32_t sec;
    const char* label;
  };
  for (const auto& p : kPresets) {
    lv_obj_t* b = lv_button_create(presets);
    lv_obj_set_height(b, 44);
    lv_obj_set_style_radius(b, 14, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x1E88E5), 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, 16, 0);
    lv_obj_t* bl = lv_label_create(b);
    lv_label_set_text(bl, p.label);
    lv_obj_set_style_text_font(bl, &ui_font_20, 0);
    lv_obj_set_style_text_color(bl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(bl);
    auto* ctx = new PresetCtx{&app, p.sec, p.label + 1};
    lv_obj_add_event_cb(
        b,
        [](lv_event_t* e) {
          auto* c = static_cast<PresetCtx*>(lv_event_get_user_data(e));
          if (!c || !c->app) return;
          voice_timers::requestStart(c->sec, c->label);
          refreshTimerOverlayList(*c->app);
        },
        LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(
        b, [](lv_event_t* e) { delete static_cast<PresetCtx*>(lv_event_get_user_data(e)); },
        LV_EVENT_DELETE, ctx);
  }

  // Scrollable active timers list
  lv_obj_t* list = lv_obj_create(card);
  lv_obj_set_width(list, LV_PCT(100));
  lv_obj_set_flex_grow(list, 1);
  lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(list, 0, 0);
  lv_obj_set_style_pad_all(list, 0, 0);
  lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(list, 10, 0);

  app.timer_overlay = ov;
  app.timer_list_cont = list;
  refreshTimerOverlayList(app);
  app.timer_overlay_tick = lv_timer_create(
      [](lv_timer_t* t) {
        auto* a = static_cast<AppState*>(lv_timer_get_user_data(t));
        if (a) refreshTimerOverlayList(*a);
      },
      1000, &app);
}

void openNotificationList(AppState& app) {
  closeTimerOverlay(app);
  closeNotificationList(app);
  if (!app.display) return;
  panel_messages::markAllSeen();

  lv_obj_t* ov = lv_obj_create(lv_layer_top());
  lv_obj_set_size(ov, app.display->logicalWidth(), app.display->logicalHeight());
  lv_obj_set_pos(ov, 0, 0);
  lv_obj_set_style_bg_color(ov, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(ov, LV_OPA_60, 0);
  lv_obj_set_style_border_width(ov, 0, 0);
  lv_obj_set_style_radius(ov, 0, 0);
  lv_obj_set_scrollbar_mode(ov, LV_SCROLLBAR_MODE_OFF);
  lv_obj_add_event_cb(
      ov,
      [](lv_event_t* e) {
        if (lv_event_get_target(e) != lv_event_get_current_target(e)) return;
        auto* a = static_cast<AppState*>(lv_event_get_user_data(e));
        if (a) closeNotificationList(*a);
      },
      LV_EVENT_CLICKED, &app);

  const int32_t cw = std::min<int32_t>(680, app.display->logicalWidth() - 48);
  const int32_t ch = std::min<int32_t>(560, app.display->logicalHeight() - 64);
  lv_obj_t* card = lv_obj_create(ov);
  lv_obj_set_size(card, cw, ch);
  lv_obj_center(card);
  lv_obj_set_style_bg_color(card, lv_color_hex(ui_theme::popup_card()), 0);
  lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(card, 24, 0);
  lv_obj_set_style_border_width(card, 1, 0);
  lv_obj_set_style_border_color(card, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_border_opa(card, 40, 0);
  lv_obj_set_style_pad_all(card, 20, 0);
  lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(card, 12, 0);
  lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_OFF);

  lv_obj_t* hdr = lv_obj_create(card);
  lv_obj_set_size(hdr, LV_PCT(100), LV_SIZE_CONTENT);
  lv_obj_set_style_bg_opa(hdr, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(hdr, 0, 0);
  lv_obj_set_style_pad_all(hdr, 0, 0);
  lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  const auto& tr = i18n::strings(configManager.getConfig().language);
  lv_obj_t* title = lv_label_create(hdr);
  lv_label_set_text(title, tr.notify_title);
  lv_obj_set_style_text_font(title, &ui_font_28, 0);
  lv_obj_set_style_text_color(title, lv_color_hex(ui_theme::text()), 0);

  lv_obj_t* btns = lv_obj_create(hdr);
  lv_obj_set_size(btns, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_opa(btns, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(btns, 0, 0);
  lv_obj_set_style_pad_all(btns, 0, 0);
  lv_obj_set_flex_flow(btns, LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(btns, 10, 0);

  if (panel_messages::count() > 0) {
    lv_obj_t* clear_btn = lv_button_create(btns);
    lv_obj_set_style_bg_color(clear_btn, lv_color_hex(0x3A3A3C), 0);
    lv_obj_set_style_radius(clear_btn, 14, 0);
    lv_obj_set_style_pad_hor(clear_btn, 16, 0);
    lv_obj_set_style_pad_ver(clear_btn, 10, 0);
    lv_obj_add_event_cb(
        clear_btn,
        [](lv_event_t* e) {
          panel_messages::clearAll();
          auto* a = static_cast<AppState*>(lv_event_get_user_data(e));
          if (a) closeNotificationList(*a);
        },
        LV_EVENT_CLICKED, &app);
    lv_obj_t* cl = lv_label_create(clear_btn);
    lv_label_set_text(cl, tr.notify_clear);
    lv_obj_set_style_text_font(cl, &ui_font_20, 0);
    lv_obj_set_style_text_color(cl, lv_color_hex(0xFFFFFF), 0);
  }

  lv_obj_t* close_btn = lv_button_create(btns);
  lv_obj_set_style_bg_color(close_btn, lv_color_hex(0x3A3A3C), 0);
  lv_obj_set_style_radius(close_btn, 14, 0);
  lv_obj_set_style_pad_hor(close_btn, 16, 0);
  lv_obj_set_style_pad_ver(close_btn, 10, 0);
  lv_obj_add_event_cb(
      close_btn,
      [](lv_event_t* e) {
        auto* a = static_cast<AppState*>(lv_event_get_user_data(e));
        if (a) closeNotificationList(*a);
      },
      LV_EVENT_CLICKED, &app);
  lv_obj_t* xl = lv_label_create(close_btn);
  lv_label_set_text(xl, "X");
  lv_obj_set_style_text_font(xl, &ui_font_20, 0);
  lv_obj_set_style_text_color(xl, lv_color_hex(0xFFFFFF), 0);

  lv_obj_t* list = lv_obj_create(card);
  lv_obj_set_size(list, LV_PCT(100), LV_PCT(100));
  lv_obj_set_flex_grow(list, 1);
  lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(list, 0, 0);
  lv_obj_set_style_pad_all(list, 0, 0);
  lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(list, 10, 0);

  const uint8_t cnt = panel_messages::count();
  for (uint8_t i = 0; i < cnt; ++i) {
    panel_message::Message msg{};
    if (!panel_messages::at(i, &msg)) continue;
    lv_obj_t* row = lv_obj_create(list);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    const uint32_t row_bg = (msg.has_color && msg.fill) ? msg.color : ui_theme::card();
    lv_obj_set_style_bg_color(row, lv_color_hex(row_bg), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, 16, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_hor(row, 16, 0);
    lv_obj_set_style_pad_ver(row, 14, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 12, 0);

    lv_obj_t* txt = lv_label_create(row);
    lv_label_set_text(txt, msg.text);
    lv_obj_set_style_text_font(txt, &ui_font_24, 0);
    lv_obj_set_style_text_color(txt, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_long_mode(txt, LV_LABEL_LONG_WRAP);
    lv_obj_set_flex_grow(txt, 1);

    lv_obj_t* dbtn = lv_button_create(row);
    lv_obj_set_style_bg_color(dbtn, lv_color_hex(0x2C2C2E), 0);
    lv_obj_set_style_bg_opa(dbtn, LV_OPA_80, 0);
    lv_obj_set_style_radius(dbtn, 12, 0);
    lv_obj_set_style_pad_hor(dbtn, 12, 0);
    lv_obj_set_style_pad_ver(dbtn, 8, 0);
    auto* ctx = new std::pair<AppState*, std::string>(&app, std::string(msg.id));
    lv_obj_add_event_cb(
        dbtn,
        [](lv_event_t* e) {
          auto* c = static_cast<std::pair<AppState*, std::string>*>(lv_event_get_user_data(e));
          if (!c) return;
          panel_messages::dismiss(c->second.c_str());
          if (panel_messages::count() == 0) {
            closeNotificationList(*c->first);
          } else {
            openNotificationList(*c->first);
          }
        },
        LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(
        dbtn,
        [](lv_event_t* e) {
          delete static_cast<std::pair<AppState*, std::string>*>(lv_event_get_user_data(e));
        },
        LV_EVENT_DELETE, ctx);
    lv_obj_t* dl = lv_label_create(dbtn);
    lv_label_set_text(dl, "X");
    lv_obj_set_style_text_font(dl, &ui_font_16, 0);
    lv_obj_set_style_text_color(dl, lv_color_hex(0xFFFFFF), 0);
  }
  app.notify_overlay = ov;
}

void onNotifyBellClicked(lv_event_t* e) {
  auto* app = static_cast<AppState*>(lv_event_get_user_data(e));
  if (!app) return;
  if (app->notify_overlay) {
    closeNotificationList(*app);
  } else if (panel_messages::count() > 0) {
    openNotificationList(*app);
  }
}

void refreshNotifyBell(AppState& app) {
  const uint32_t gen = panel_messages::generation();
  const int16_t card_s = message_settings::get().card_s;
  if (gen == app.last_msg_gen && card_s == app.last_card_s) return;
  app.last_msg_gen = gen;
  app.last_card_s = card_s;
  const uint8_t cnt = panel_messages::count();
  const bool header_mode = (card_s == message_settings::kCardHeaderBar);

  if (cnt == 0) {
    if (app.notify_btn) lv_obj_set_hidden(app.notify_btn, true);
    if (app.header_notify_pill) lv_obj_set_hidden(app.header_notify_pill, true);
    return;
  }

  panel_message::Message latest{};
  const bool has_latest = panel_messages::at(0, &latest);
  uint32_t accent = (has_latest && latest.has_color) ? latest.color : 0xFF9800;

  if (header_mode && app.header_notify_pill && app.header_notify_text && app.header_notify_max_w >= 140) {
    if (app.notify_btn) lv_obj_set_hidden(app.notify_btn, true);
    // Blend 22% accent over dark card surface for a clean, legible pill.
    const uint32_t base = ui_theme::card();
    const uint8_t br = (base >> 16) & 0xFF, bgc = (base >> 8) & 0xFF, bb = base & 0xFF;
    const uint8_t ar = (accent >> 16) & 0xFF, ag = (accent >> 8) & 0xFF, ab = accent & 0xFF;
    const uint32_t pill_bg =
        (static_cast<uint32_t>((br * 78 + ar * 22) / 100) << 16) |
        (static_cast<uint32_t>((bgc * 78 + ag * 22) / 100) << 8) |
        static_cast<uint32_t>((bb * 78 + ab * 22) / 100);
    lv_obj_set_style_bg_color(app.header_notify_pill, lv_color_hex(pill_bg), 0);
    lv_obj_set_style_border_color(app.header_notify_pill, lv_color_hex(accent), 0);

    if (app.header_notify_icon) {
      String icon_name = (has_latest && latest.icon[0]) ? normalizeMdiIconName(latest.icon) : String("bell-ring-outline");
      String glyph = getMdiChar(icon_name);
      if (!glyph.length()) glyph = getMdiChar("bell-ring-outline");
      if (glyph.length()) {
        lv_label_set_text(app.header_notify_icon, glyph.c_str());
        lv_obj_set_style_text_color(app.header_notify_icon, lv_color_hex(accent), 0);
        lv_obj_set_hidden(app.header_notify_icon, false);
      } else {
        lv_obj_set_hidden(app.header_notify_icon, true);
      }
    }

    std::string text = (has_latest && latest.text[0]) ? std::string(latest.text) : std::string("Benachrichtigung");
    if (cnt > 1) {
      text += " (+" + std::to_string(cnt - 1) + ")";
    }
    const int32_t text_max_w = std::max<int32_t>(60, app.header_notify_max_w - 92);
    lv_obj_set_style_max_width(app.header_notify_text, text_max_w, 0);
    lv_label_set_text(app.header_notify_text, text.c_str());
    lv_obj_set_hidden(app.header_notify_pill, false);
    lv_obj_update_layout(app.header_notify_pill);
    const int32_t pill_w = lv_obj_get_width(app.header_notify_pill);
    const int32_t pill_h = lv_obj_get_height(app.header_notify_pill);
    const int32_t bar_h = lv_obj_get_content_height(app.head_bar);
    const int32_t cx = app.header_notify_left_x + std::max<int32_t>(0, (app.header_notify_max_w - pill_w) / 2);
    const int32_t cy = std::max<int32_t>(0, (bar_h - pill_h) / 2);
    lv_obj_set_pos(app.header_notify_pill, cx, cy);
    return;
  }

  if (app.header_notify_pill) lv_obj_set_hidden(app.header_notify_pill, true);
  if (!app.notify_btn || !app.notify_label) return;
  lv_obj_set_style_bg_color(app.notify_btn, lv_color_hex(accent), 0);
  char buf[24];
  std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(cnt));
  lv_label_set_text(app.notify_label, buf);
  lv_obj_set_hidden(app.notify_btn, false);
}

void onPagePillClicked(lv_event_t* e) {
  auto* app = static_cast<AppState*>(lv_event_get_user_data(e));
  auto* btn = static_cast<lv_obj_t*>(lv_event_get_target(e));
  if (!app || !btn) return;
  const uint16_t target_id =
      static_cast<uint16_t>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(btn)));
  if (target_id != app->active_folder) {
    size_t cur_idx = 0;
    size_t tgt_idx = 0;
    for (size_t i = 0; i < app->dashboard_pages.size(); ++i) {
      if (app->dashboard_pages[i] == app->active_folder) cur_idx = i;
      if (app->dashboard_pages[i] == target_id) tgt_idx = i;
    }
    app->pending_slide_dir = (tgt_idx >= cur_idx) ? +1 : -1;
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
    case TILE_DUAL_GRAPH:
      obj = render_dual_graph_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_ENERGY_CHART:
      obj = render_energy_chart_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_ENERGY:
      obj = render_energy_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_CALENDAR:
      obj = render_calendar_tile(parent, col, row, tile, index, GridType::TAB0);
      break;
    case TILE_PIXELANIM:
      obj = render_pixelanim_tile(parent, col, row, tile, index);
      break;
    case TILE_TIMER:
      obj = render_timer_tile(parent, col, row, tile, index);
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
  app.head_bar = nullptr;
  app.status_label = nullptr;
  app.notify_btn = nullptr;
  app.notify_label = nullptr;
  app.header_notify_pill = nullptr;
  app.header_notify_icon = nullptr;
  app.header_notify_text = nullptr;
  app.grid_container = nullptr;
  app.swipe_hint_pill = nullptr;
  app.swipe_hint_label = nullptr;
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

  if (app.dashboard_pages.empty()) {
    app.dashboard_pages = collectDashboardPages();
  }
  const std::vector<uint16_t>& pages = app.dashboard_pages;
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

  app.notify_btn = lv_button_create(controls);
  lv_obj_set_style_bg_color(app.notify_btn, lv_color_hex(0xFF9800), 0);
  lv_obj_set_style_radius(app.notify_btn, 14, 0);
  lv_obj_set_style_pad_hor(app.notify_btn, 14, 0);
  lv_obj_set_style_pad_ver(app.notify_btn, 10, 0);
  lv_obj_add_event_cb(app.notify_btn, onNotifyBellClicked, LV_EVENT_CLICKED, &app);
  app.notify_label = lv_label_create(app.notify_btn);
  lv_label_set_text(app.notify_label, "0");
  lv_obj_set_style_text_font(app.notify_label, &ui_font_20, 0);
  lv_obj_set_style_text_color(app.notify_label, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_hidden(app.notify_btn, true);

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

  // Measure the free middle span of the top bar (between title and right controls)
  // for inline header notifications (message_settings::kCardHeaderBar).
  lv_obj_update_layout(app.head_bar);
  const int32_t title_right = lv_obj_get_x2(title_lbl);
  const int32_t controls_left = lv_obj_get_x(controls);
  app.header_notify_left_x = title_right + 28;
  app.header_notify_max_w = std::max<int32_t>(0, controls_left - 24 - app.header_notify_left_x);

  app.header_notify_pill = lv_button_create(app.head_bar);
  lv_obj_set_size(app.header_notify_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_style_max_width(app.header_notify_pill, std::max<int32_t>(120, app.header_notify_max_w), 0);
  lv_obj_set_style_bg_color(app.header_notify_pill, lv_color_hex(0x3A2810), 0);
  lv_obj_set_style_bg_opa(app.header_notify_pill, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(app.header_notify_pill, lv_color_hex(0xFF9800), 0);
  lv_obj_set_style_border_width(app.header_notify_pill, 2, 0);
  lv_obj_set_style_radius(app.header_notify_pill, 18, 0);
  lv_obj_set_style_pad_hor(app.header_notify_pill, 18, 0);
  lv_obj_set_style_pad_ver(app.header_notify_pill, 8, 0);
  lv_obj_set_style_shadow_width(app.header_notify_pill, 0, 0);
  lv_obj_set_flex_flow(app.header_notify_pill, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(app.header_notify_pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(app.header_notify_pill, 12, 0);
  lv_obj_add_event_cb(app.header_notify_pill, onNotifyBellClicked, LV_EVENT_CLICKED, &app);

  app.header_notify_icon = lv_label_create(app.header_notify_pill);
  lv_label_set_text(app.header_notify_icon, "");
  lv_obj_set_style_text_font(app.header_notify_icon, FONT_MDI_ICONS, 0);
  lv_obj_set_style_text_color(app.header_notify_icon, lv_color_hex(0xFF9800), 0);

  app.header_notify_text = lv_label_create(app.header_notify_pill);
  lv_label_set_text(app.header_notify_text, "");
  lv_label_set_long_mode(app.header_notify_text, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_font(app.header_notify_text, &ui_font_20, 0);
  lv_obj_set_style_text_color(app.header_notify_text, lv_color_hex(ui_theme::text()), 0);
  lv_obj_set_hidden(app.header_notify_pill, true);
  app.last_msg_gen = UINT32_MAX;
  app.last_card_s = -99;
  refreshNotifyBell(app);

  // LVGL Grid container matching HomeTiles grid_layout geometry.
  app.col_dsc.assign(grid.cols + 1, LV_GRID_TEMPLATE_LAST);
  for (uint8_t c = 0; c < grid.cols; ++c) app.col_dsc[c] = grid.cell_w;
  app.row_dsc.assign(grid.rows + 1, LV_GRID_TEMPLATE_LAST);
  for (uint8_t r = 0; r < grid.rows; ++r) app.row_dsc[r] = grid.cell_h;

  app.grid_base_x = grid.pad_left;
  app.grid_container = lv_obj_create(scr);
  lv_obj_set_pos(app.grid_container, app.grid_base_x, grid.pad_top);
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

  // Incoming-page edge badge shown while dragging between dashboards.
  app.swipe_hint_pill = lv_obj_create(scr);
  lv_obj_set_size(app.swipe_hint_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_color(app.swipe_hint_pill, lv_color_hex(0x2C2C2E), 0);
  lv_obj_set_style_bg_opa(app.swipe_hint_pill, LV_OPA_80, 0);
  lv_obj_set_style_border_width(app.swipe_hint_pill, 0, 0);
  lv_obj_set_style_radius(app.swipe_hint_pill, 20, 0);
  lv_obj_set_style_pad_hor(app.swipe_hint_pill, 22, 0);
  lv_obj_set_style_pad_ver(app.swipe_hint_pill, 12, 0);
  lv_obj_set_scrollbar_mode(app.swipe_hint_pill, LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_clickable(app.swipe_hint_pill, false);
  lv_obj_set_hidden(app.swipe_hint_pill, true);
  app.swipe_hint_label = lv_label_create(app.swipe_hint_pill);
  lv_label_set_text(app.swipe_hint_label, "");
  lv_obj_set_style_text_font(app.swipe_hint_label, &ui_font_24, 0);
  lv_obj_set_style_text_color(app.swipe_hint_label, lv_color_hex(0xFFFFFF), 0);

  app.swipe.tracking = false;
  app.swipe.dragging = false;
  app.swipe.pressed_obj = nullptr;
  lv_obj_move_foreground(app.head_bar);

  if (app.pending_slide_dir != 0) {
    const int dir = app.pending_slide_dir;
    app.pending_slide_dir = 0;
    const int32_t offset = dir * (app.display->logicalWidth() / 3);
    animateGridX(app.grid_container, app.grid_base_x + offset, app.grid_base_x, 180);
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
  std::signal(SIGPIPE, SIG_IGN);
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
  message_settings::begin();
  speaker::begin();
  audio_out::begin();
  screensaverConfig.load();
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
  setActiveRuntimeConfig(&cfg);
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
    hooks.on_status_menu_open = [&app](uint8_t tab) {
      if (tab == 1) {
        openTimerOverlay(app);
      } else {
        openNotificationList(app);
      }
    };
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
      webAdminServer.server.on("/api/display/resolution", HTTP_GET, [&]() {
        String out = "{\"requested\":\"";
        out += renderModeName(cfg.requested_mode);
        out += "\",\"effective\":\"";
        out += renderModeName(cfg.effective_mode);
        out += "\",\"width\":";
        out += String(display.logicalWidth());
        out += ",\"height\":";
        out += String(display.logicalHeight());
        out += ",\"hardware_scaled\":";
        out += display.isHardwareScaled() ? "true" : "false";
        out += "}";
        webAdminServer.server.send(200, "application/json", out);
      });
      webAdminServer.server.on("/api/display/resolution", HTTP_POST, [&]() {
        const String val = webAdminServer.server.arg("resolution");
        RenderMode mode = RenderMode::Auto;
        if (!parseRenderMode(val.c_str(), mode)) {
          webAdminServer.server.send(
              400, "application/json",
              "{\"ok\":false,\"error\":\"expected resolution=auto|1080p|720p\"}");
          return;
        }
        cfg.requested_mode = mode;
        const RenderMode next_eff = resolveRenderMode(mode, cfg.cpu_cores, cfg.board_model);
        const bool saved = saveConfigFile(cfg.config_path, cfg);
        std::printf("[Display] Resolution set via Web Admin: requested=%s effective=%s saved=%d\n",
                    renderModeName(mode), renderModeName(next_eff), saved ? 1 : 0);
        if (!saved) {
          webAdminServer.server.send(500, "application/json",
                                     "{\"ok\":false,\"error\":\"failed to save config\"}");
          return;
        }
        const uint32_t now = millis();
        app.restart_at_ms = (now + 300) ? (now + 300) : 1;
        String out = "{\"ok\":true,\"requested\":\"";
        out += renderModeName(mode);
        out += "\",\"effective\":\"";
        out += renderModeName(next_eff);
        out += "\",\"restarting\":true}";
        webAdminServer.server.send(200, "application/json", out);
      });
      webAdminServer.server.on("/api/display/autocycle", HTTP_GET, [&]() {
        String out = "{\"ok\":true,\"interval_sec\":";
        out += String(cfg.auto_cycle_sec);
        out += ",\"pause_sec\":";
        out += String(cfg.auto_cycle_pause_sec);
        out += ",\"pages\":\"";
        out += cfg.auto_cycle_pages.c_str();
        out += "\"}";
        webAdminServer.server.send(200, "application/json", out);
      });
      webAdminServer.server.on("/api/display/autocycle", HTTP_POST, [&]() {
        if (webAdminServer.server.hasArg("interval_sec")) {
          const int sec = webAdminServer.server.arg("interval_sec").toInt();
          cfg.auto_cycle_sec =
              (sec <= 0) ? 0 : static_cast<uint16_t>(std::clamp(sec, 5, 3600));
        }
        if (webAdminServer.server.hasArg("pause_sec")) {
          const int psec = webAdminServer.server.arg("pause_sec").toInt();
          cfg.auto_cycle_pause_sec =
              static_cast<uint16_t>(std::clamp(psec, 0, 3600));
        }
        if (webAdminServer.server.hasArg("pages")) {
          cfg.auto_cycle_pages =
              sanitizeAutoCyclePagesCsv(webAdminServer.server.arg("pages").c_str());
        }
        app.last_auto_cycle_ms = millis();
        const bool saved = saveConfigFile(cfg.config_path, cfg);
        std::printf("[Display] Auto-cycle updated via Web Admin: interval=%us pause=%us pages='%s' saved=%d\n",
                    static_cast<unsigned>(cfg.auto_cycle_sec),
                    static_cast<unsigned>(cfg.auto_cycle_pause_sec),
                    cfg.auto_cycle_pages.c_str(), saved ? 1 : 0);
        if (!saved) {
          webAdminServer.server.send(500, "application/json",
                                     "{\"ok\":false,\"error\":\"failed to save config\"}");
          return;
        }
        String out = "{\"ok\":true,\"interval_sec\":";
        out += String(cfg.auto_cycle_sec);
        out += ",\"pause_sec\":";
        out += String(cfg.auto_cycle_pause_sec);
        out += ",\"pages\":\"";
        out += cfg.auto_cycle_pages.c_str();
        out += "\"}";
        webAdminServer.server.send(200, "application/json", out);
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
  setAudioPublishCallback([&](const std::string& topic, const std::string& payload, bool retain) {
    if (!cfg.smoke_test) {
      bridge.enqueuePublish(topic, payload, retain);
    }
  });

  for (lv_indev_t* indev = lv_indev_get_next(nullptr); indev; indev = lv_indev_get_next(indev)) {
    if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
      lv_indev_add_event_cb(indev, onPointerEvent, LV_EVENT_ALL, &app);
    }
  }
  buildScreen(app);

  uint32_t last_connect_gen = 0;
  std::string last_status_shown;
  int frames = 0;
  while (g_running.load()) {
    if (app.restart_at_ms != 0 && static_cast<int32_t>(millis() - app.restart_at_ms) >= 0) {
      std::printf("[Display] Restarting to apply new resolution...\n");
      g_running.store(false);
      break;
    }
    serviceSwipeDrag(app);
    if (app.folder_switch_pending) {
      app.folder_switch_pending = false;
      app.active_folder = app.pending_folder;
      app.last_auto_cycle_ms = millis();
      buildScreen(app);
      last_status_shown.clear();
    } else if (app.rebuild_pending.exchange(false)) {
      app.dashboard_pages.clear();
      ui_theme::set(app.theme_mode.load());
      buildScreen(app);
      last_status_shown.clear();
    }

    networkManager.setMqttConnectedForLinux(bridge.isConnected() && !bridge.isPairMode());
    const uint32_t connect_gen = bridge.connectGeneration();
    if (connect_gen != last_connect_gen && bridge.isConnected()) {
      last_connect_gen = connect_gen;
      if (bridge.isPairMode()) {
        pairing.onLinkConnected(true, bridge);
      } else {
        pairing.onLinkConnected(false, bridge);
        if (const char* conn_topic = mqttTopics.topic(TopicKey::STAT_CONN);
            conn_topic && conn_topic[0]) {
          bridge.enqueuePublish(conn_topic, "1", true);
        }
        subscribeGridAndBridgeTopics(bridge, app.active_grid, true, &pairing);
        speaker::onMqttConnected();
        scheduleGraphRefresh(app);
      }
    }

    const std::string apply_topic = "tab5_lvgl/config/" + bridge.deviceId() + "/bridge/apply";
    const std::string icons_topic = "tab5_lvgl/config/" + bridge.deviceId() + "/bridge/icons";
    const std::string hist_resp_topic = "tab5_lvgl/config/" + bridge.deviceId() + "/history/response";
    const std::string energy_resp_topic = "tab5_lvgl/config/" + bridge.deviceId() + "/energy/response";
    bridge.drainInbound([&](const InboundBridgeMessage& msg) {
      if (pairing.handleInboundMessage(msg.topic, msg.payload, bridge)) {
        return;
      }
      if (panel_messages::handleMqttMessage(
              msg.topic.c_str(),
              reinterpret_cast<const uint8_t*>(msg.payload.data()),
              msg.payload.size())) {
        return;
      }
      if (speaker::handleMqttMessage(
              msg.topic.c_str(),
              reinterpret_cast<const uint8_t*>(msg.payload.data()),
              msg.payload.size())) {
        return;
      }
      if (msg.topic == hist_resp_topic) {
        applyHistoryResponse(msg.payload);
        return;
      }
      if (msg.topic == energy_resp_topic) {
        applyEnergyResponse(msg.payload);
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
    camera_picture::service();
    calendar_store::process(4);
    speaker::service();
    audio_out::service();
    voice_timers::checkExpired();
    {
      voice_timer::Timer done_timer{};
      while (voice_timers::takeFinished(&done_timer)) {
        std::string msg = done_timer.name[0]
                              ? (std::string(done_timer.name) + " abgelaufen!")
                              : std::string("Timer abgelaufen!");
        panel_messages::showTest(msg.c_str(), "timer-outline", true, 0xFF9800, true, false);
      }
    }
    timer_tile::refresh();
    message_settings::service();
    message_banner::service();
    if (hometiles_linux::serviceWeatherDetailEnrichment()) {
      refreshSimpleWeatherEnrichment();
    }
    serviceLinuxEnergyPeriodic();
    refreshNotifyBell(app);
    serviceScreensaverAndSleep(app);
    serviceDashboardAutoCycle(app, cfg);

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
