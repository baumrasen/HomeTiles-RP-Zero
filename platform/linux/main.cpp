#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include <Arduino.h>
#include <lvgl.h>

#include "bridge_worker.h"
#include "drivers/display_backend.h"
#include "drivers/input_evdev.h"
#include "runtime_bridge.h"
#include "runtime_config.h"
#include "web_server_linux.h"

#include "src/core/config/config_manager.h"
#include "src/core/firmware/firmware_version.h"
#include "src/core/i18n/i18n.h"
#include "src/devices/device.h"
#include "src/devices/linux_rpz/device_linux_rpz.h"
#include "src/fonts/ui_fonts.h"
#include "src/tiles/config/grid_layout.h"
#include "src/tiles/config/new_panel_tiles.h"
#include "src/tiles/config/tile_config.h"
#include "src/tiles/icons/mdi_icon_store.h"
#include "src/tiles/icons/mdi_icons.h"
#include "src/tiles/runtime/tile_renderer_shared.h"
#include "src/types/clock/renderer.h"
#include "src/types/empty/renderer.h"
#include "src/types/navigate/renderer.h"
#include "src/types/text/renderer.h"
#include "src/ui/shared/ui_theme.h"
#include "src/ui/startup/hometiles_logo.h"

namespace {

using namespace hometiles_linux;

std::atomic<bool> g_running{true};

void handleSignal(int) {
  g_running.store(false);
}

uint32_t monotonicMs() {
  return millis();
}

struct AppState {
  RuntimeConfig* cfg = nullptr;
  const DisplayBackend* display = nullptr;
  const EvdevTouchInput* touch = nullptr;
  const BridgeWorker* bridge = nullptr;
  uint16_t web_port = 0;

  uint16_t active_folder = 0;
  uint16_t pending_folder = 0;
  bool folder_switch_pending = false;
  std::atomic<bool> rebuild_pending{false};
  std::atomic<uint8_t> theme_mode{0};  // 0 = dark, 1 = light

  lv_obj_t* head_bar = nullptr;
  lv_obj_t* grid_container = nullptr;
  lv_obj_t* status_label = nullptr;

  std::vector<int32_t> col_dsc;
  std::vector<int32_t> row_dsc;
};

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

lv_obj_t* renderTile(lv_obj_t* parent, const Tile& tile, uint8_t index) {
  const int col = static_cast<int>(tile.col);
  const int row = static_cast<int>(tile.row);

  switch (tile.type) {
    case TILE_CLOCK:
      return render_clock_tile(parent, col, row, tile, index);
    case TILE_TEXT:
      return render_text_tile(parent, col, row, tile, index);
    case TILE_FOLDER:
    case TILE_SETTINGS:
    case TILE_BACK:
      return render_navigate_tile(parent, col, row, tile, index);
    case TILE_EMPTY:
      return render_empty_tile(parent, col, row);
    default: {
      // Fallback card for HA-backed tile types (full interactive renderers join in Phase 4).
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
      return card;
    }
  }
}

void buildScreen(AppState& app) {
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

  char head_title[160];
  std::snprintf(head_title, sizeof(head_title), "%s  |  HomeTiles %s  (%ux%u, %ux%u grid)",
                folder_name.c_str(), FW_VERSION,
                static_cast<unsigned>(app.display->logicalWidth()),
                static_cast<unsigned>(app.display->logicalHeight()),
                static_cast<unsigned>(grid.cols), static_cast<unsigned>(grid.rows));
  lv_obj_t* title_lbl = lv_label_create(app.head_bar);
  lv_label_set_text(title_lbl, head_title);
  lv_obj_set_style_text_color(title_lbl, lv_color_hex(ui_theme::text()), 0);
  lv_obj_set_style_text_font(title_lbl, &ui_font_24, 0);
  lv_obj_align(title_lbl, LV_ALIGN_LEFT_MID, 64, -10);

  char sub_buf[256];
  std::snprintf(sub_buf, sizeof(sub_buf),
                "%s (%u cores)  |  %s  |  backend=%s  |  web=:%u  |  %s",
                app.cfg->board_model.c_str(), app.cfg->cpu_cores,
                app.cfg->effective_mode == RenderMode::Native1080p ? "Option B 1080p" : "Option A 720p",
                backendName(app.display->activeBackend()),
                static_cast<unsigned>(app.web_port),
                app.bridge ? app.bridge->statusText().c_str() : "Offline");
  app.status_label = lv_label_create(app.head_bar);
  lv_label_set_text(app.status_label, sub_buf);
  lv_obj_set_style_text_color(app.status_label, lv_color_hex(ui_theme::text_secondary()), 0);
  lv_obj_set_style_text_font(app.status_label, &ui_font_16, 0);
  lv_obj_align(app.status_label, LV_ALIGN_LEFT_MID, 64, 16);

  // Right-side quick controls in head bar (Home button if in subfolder, Theme toggle, 1080p/720p toggle).
  lv_obj_t* controls = lv_obj_create(app.head_bar);
  lv_obj_set_size(controls, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_opa(controls, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(controls, 0, 0);
  lv_obj_set_style_pad_all(controls, 0, 0);
  lv_obj_set_flex_flow(controls, LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(controls, 12, 0);
  lv_obj_align(controls, LV_ALIGN_RIGHT_MID, 0, 0);

  if (app.active_folder != 0) {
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
  lv_obj_set_style_pad_hor(theme_btn, 16, 0);
  lv_obj_set_style_pad_ver(theme_btn, 10, 0);
  lv_obj_add_event_cb(theme_btn, onToggleThemeClicked, LV_EVENT_CLICKED, &app);
  lv_obj_t* theme_lbl = lv_label_create(theme_btn);
  lv_label_set_text(theme_lbl, app.theme_mode.load() == 0 ? "Light" : "Dark");
  lv_obj_set_style_text_font(theme_lbl, &ui_font_20, 0);
  lv_obj_set_style_text_color(theme_lbl, lv_color_hex(0xFFFFFF), 0);

  lv_obj_t* mode_btn = lv_button_create(controls);
  lv_obj_set_style_bg_color(mode_btn, lv_color_hex(0x2B7FFF), 0);
  lv_obj_set_style_radius(mode_btn, 14, 0);
  lv_obj_set_style_pad_hor(mode_btn, 16, 0);
  lv_obj_set_style_pad_ver(mode_btn, 10, 0);
  lv_obj_add_event_cb(mode_btn, onToggleModeClicked, LV_EVENT_CLICKED, &app);
  lv_obj_t* mode_lbl = lv_label_create(mode_btn);
  lv_label_set_text(mode_lbl,
                    app.cfg->effective_mode == RenderMode::Native1080p ? "720p" : "1080p");
  lv_obj_set_style_text_font(mode_lbl, &ui_font_20, 0);
  lv_obj_set_style_text_color(mode_lbl, lv_color_hex(0xFFFFFF), 0);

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

  TileGridConfig folder_grid{};
  tileConfig.loadFolderGrid(app.active_folder, folder_grid);

  for (size_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& t = folder_grid.tiles[i];
    if (t.type == TILE_EMPTY || t.layout_hidden) continue;
    if (!grid_layout::inside(t.col, t.row, t.span_w, t.span_h)) continue;
    renderTile(app.grid_container, t, static_cast<uint8_t>(i));
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::signal(SIGINT, handleSignal);
  std::signal(SIGTERM, handleSignal);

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

  const bool has_config = configManager.load();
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

  BridgeWorker bridge;
  if (!cfg.smoke_test) {
    bridge.start();
  }

  AppState app;
  app.cfg = &cfg;
  app.display = &display;
  app.touch = &touch;
  app.bridge = &bridge;
  app.theme_mode.store(has_config ? configManager.getConfig().theme : 0);

  LinuxWebAdminServer web_admin;
  if (!cfg.smoke_test && cfg.http_port > 0) {
    WebAdminCallbacks cbs;
    cbs.on_theme_change = [&app](uint8_t mode) {
      app.theme_mode.store(mode);
      app.rebuild_pending.store(true);
    };
    cbs.on_mqtt_reconfigure = [&bridge]() { bridge.requestReconnect(); };
    cbs.on_restart_requested = []() { g_running.store(false); };
    if (web_admin.start(cfg.http_port, &cfg, &display, &touch, &bridge, std::move(cbs))) {
      app.web_port = web_admin.port();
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

  buildScreen(app);

  int frames = 0;
  while (g_running.load()) {
    if (app.folder_switch_pending) {
      app.folder_switch_pending = false;
      app.active_folder = app.pending_folder;
      buildScreen(app);
    } else if (app.rebuild_pending.exchange(false)) {
      ui_theme::set(app.theme_mode.load());
      buildScreen(app);
    }

    bridge.drainInbound([](const InboundBridgeMessage& msg) {
      std::printf("[Bridge/In] %s (%zu bytes)\n", msg.topic.c_str(), msg.payload.size());
    });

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

  web_admin.stop();
  bridge.stop();
  touch.shutdown();
  display.shutdown();
  lv_deinit();
  return 0;
}
