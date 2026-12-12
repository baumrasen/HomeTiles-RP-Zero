#include "runtime_bridge.h"

#include <Arduino.h>
#include <lvgl.h>

#include "src/core/config/config_manager.h"
#include "src/tiles/config/tile_config.h"
#include "src/tiles/icons/mdi_icons.h"
#include "src/tiles/runtime/tile_icon_source.h"
#include "src/tiles/runtime/tile_renderer.h"
#include "src/tiles/runtime/tile_renderer_shared.h"
#include "src/ui/navigation/view_navigation.h"
#include "src/ui/screensaver/image_screensaver.h"
#include "src/ui/shared/ui_theme.h"
#include "src/ui/ui_manager.h"

namespace {
std::function<void(uint16_t)> g_folder_switch_cb;
std::function<void()> g_settings_access_cb;
}  // namespace

namespace hometiles_linux {

void setFolderSwitchCallback(std::function<void(uint16_t folder_id)> cb) {
  g_folder_switch_cb = std::move(cb);
}

void setSettingsAccessCallback(std::function<void()> cb) {
  g_settings_access_cb = std::move(cb);
}

}  // namespace hometiles_linux

// ============================================================================
// Shared tile renderer helpers (normally defined in tile_renderer.cpp)
// ============================================================================

void set_label_style(lv_obj_t* lbl, lv_color_t c, const lv_font_t* f) {
  if (!lbl) return;
  lv_obj_set_style_text_color(lbl, c, 0);
  if (f) lv_obj_set_style_text_font(lbl, f, 0);
}

void set_tile_grid_cell(lv_obj_t* obj, uint8_t col, uint8_t row, uint8_t span_w, uint8_t span_h) {
  if (!obj) return;
  if (span_w < 1) span_w = 1;
  if (span_h < 1) span_h = 1;
  lv_obj_set_grid_cell(obj, LV_GRID_ALIGN_STRETCH, col, span_w,
                       LV_GRID_ALIGN_STRETCH, row, span_h);
}

bool is_image_screensaver_visible() {
  return false;
}

void show_image_screensaver() {}

void viewNavigationSource(lv_obj_t*) {}

// ============================================================================
// Minimal tile_icon_source implementation for Phase 3 (live rules join in Phase 4)
// ============================================================================

namespace tile_icon_source {

bool cached_payload(const String&, String&) { return false; }

bool rule_color(const Tile&, uint32_t&, tile_icon_colors::RowFill*, tile_icon_colors::Icon*) {
  return false;
}

String rule_entity(const Tile&) { return String(); }

void apply_initial(lv_obj_t* icon, const Tile& tile) {
  if (!icon) return;
  const uint32_t rgb = ui_theme::icon();
  (void)tile;
  lv_obj_set_style_text_color(icon, lv_color_hex(rgb), 0);
}

lv_obj_t* card_icon(lv_obj_t*) { return nullptr; }
void refresh_card(lv_obj_t*, const Tile&) {}
void set_card_base(lv_obj_t*, uint32_t) {}
void change_surface(lv_obj_t*, uint8_t, const Tile*) {}
void recolor_surface(lv_obj_t*, int8_t, int8_t) {}
void set_cover_color(lv_obj_t*, bool, uint32_t) {}
bool card_cover_color(lv_obj_t*, uint32_t&) { return false; }
void refresh_controls(lv_obj_t*) {}

tone_color::Fill control_fill(lv_obj_t*, bool pressed) {
  return {pressed ? ui_theme::popup_card() : ui_theme::card(), LV_OPA_COVER};
}

uint32_t popup_background(lv_obj_t*, uint32_t fallback) { return fallback; }
void preview_popup_tile_icon(uint32_t) {}
void forget_popup_source(lv_obj_t*) {}
void open_popup_without_tile() {}
void settle_filled(lv_obj_t*) {}
bool popup_tile_circle(uint32_t, uint32_t&, uint8_t&, uint32_t&) { return false; }

}  // namespace tile_icon_source

// ============================================================================
// Minimal UIManager navigation bridge for navigate/renderer.cpp
// ============================================================================

UIManager uiManager;

void UIManager::switchToTab(uint8_t) {}

void UIManager::switchToFolder(uint16_t folder_id) {
  if (g_folder_switch_cb) {
    g_folder_switch_cb(folder_id);
  }
}

void UIManager::requestSettingsAccess() {
  if (g_settings_access_cb) {
    g_settings_access_cb();
  }
}

void UIManager::requestFolderAccess(uint16_t folder_id, const String&, const String&,
                                    uint32_t, uint32_t) {
  switchToFolder(folder_id);
}
