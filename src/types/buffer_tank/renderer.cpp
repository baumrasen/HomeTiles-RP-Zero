#include "src/types/buffer_tank/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "src/core/config/config_manager.h"
#include "src/core/i18n/i18n.h"
#include "src/fonts/ui_fonts.h"
#include "src/network/bridge/ha_bridge_config.h"
#include "src/tiles/runtime/tile_renderer_fonts.h"
#include "src/tiles/runtime/tile_renderer_shared.h"
#include "src/types/buffer_tank/buffer_tank_model.h"
#include "src/ui/popups/sensor/sensor_popup.h"
#include "src/ui/shared/tone_color.h"
#include "src/ui/shared/ui_surface_style.h"
#include "src/ui/shared/ui_theme.h"

namespace {

using buffer_tank::kMaxTempSensors;

struct BufferTankState {
  lv_obj_t* card = nullptr;
  lv_obj_t* title_label = nullptr;
  lv_obj_t* level_label = nullptr;
  lv_obj_t* tank_bg = nullptr;
  lv_obj_t* tank_fill = nullptr;
  lv_obj_t* bands[kMaxTempSensors - 1] = {};
  lv_obj_t* dots[kMaxTempSensors] = {};
  lv_obj_t* temp_labels[kMaxTempSensors] = {};

  String title;
  String level_entity;
  String temp_entities[kMaxTempSensors];
  uint8_t temp_count = 0;
  uint32_t bg_color = 0;

  bool level_known = false;
  float level_pct = 0.0f;
  bool temp_known[kMaxTempSensors] = {};
  float temp_values[kMaxTempSensors] = {};

  int32_t tank_inner_h = 0;
  int32_t tank_inner_w = 0;
};

std::vector<BufferTankState*> g_active_tanks;

bool parse_number(const char* raw, float& out) {
  if (!raw || !*raw) return false;
  if (strcmp(raw, "unknown") == 0 || strcmp(raw, "unavailable") == 0 || strcmp(raw, "none") == 0) {
    return false;
  }
  char* end = nullptr;
  const float val = strtof(raw, &end);
  if (end == raw || !std::isfinite(val)) return false;
  out = val;
  return true;
}

String format_whole(float val, const char* unit) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%ld", static_cast<long>(std::lround(val)));
  String s(buf);
  if (unit && *unit) {
    s += " ";
    s += unit;
  }
  return s;
}

void update_tank_visuals(BufferTankState* st) {
  if (!st) return;

  // Level percentage text
  if (st->level_label) {
    if (st->level_known) {
      lv_label_set_text(st->level_label, format_whole(st->level_pct, "%").c_str());
    } else {
      lv_label_set_text(st->level_label, "-- %");
    }
  }

  // Temperature rows (dots + values)
  uint32_t active_colors[kMaxTempSensors] = {};
  uint8_t color_count = 0;
  for (uint8_t i = 0; i < st->temp_count; ++i) {
    const uint32_t rgb = st->temp_known[i] ? buffer_tank::temp_to_rgb(st->temp_values[i]) : 0x6B7280u;
    if (st->dots[i]) {
      lv_obj_set_style_bg_color(st->dots[i], lv_color_hex(rgb), LV_PART_MAIN);
    }
    if (st->temp_labels[i]) {
      if (st->temp_known[i]) {
        lv_label_set_text(st->temp_labels[i], format_whole(st->temp_values[i], "°C").c_str());
      } else {
        lv_label_set_text(st->temp_labels[i], "-- °C");
      }
    }
    if (st->temp_known[i]) {
      active_colors[color_count++] = rgb;
    }
  }

  // Fallback thermal colors if no temperature readings have arrived yet
  if (color_count == 0) {
    active_colors[0] = 0xF97316u;
    active_colors[1] = 0x3B9EFFu;
    color_count = 2;
  } else if (color_count == 1) {
    active_colors[1] = active_colors[0];
    color_count = 2;
  }

  // Update tank liquid fill height and stacked gradient bands
  if (st->tank_fill && st->tank_inner_h > 0) {
    const float pct = st->level_known ? buffer_tank::clamp_percent(st->level_pct) : 0.0f;
    int32_t fill_h = static_cast<int32_t>(std::lround((pct / 100.0f) * static_cast<float>(st->tank_inner_h)));
    if (pct > 0.5f && fill_h < 6) fill_h = 6;
    if (fill_h <= 0) {
      lv_obj_add_flag(st->tank_fill, LV_OBJ_FLAG_HIDDEN);
      return;
    }
    lv_obj_remove_flag(st->tank_fill, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(st->tank_fill, st->tank_inner_w, fill_h);

    const uint8_t band_count = static_cast<uint8_t>(std::min<uint8_t>(color_count - 1, kMaxTempSensors - 1));
    int32_t y = 0;
    for (uint8_t b = 0; b < kMaxTempSensors - 1; ++b) {
      lv_obj_t* band = st->bands[b];
      if (!band) continue;
      if (b >= band_count) {
        lv_obj_add_flag(band, LV_OBJ_FLAG_HIDDEN);
        continue;
      }
      lv_obj_remove_flag(band, LV_OBJ_FLAG_HIDDEN);
      const int32_t next_y = (b + 1 == band_count)
                                 ? fill_h
                                 : static_cast<int32_t>(std::lround(
                                       static_cast<float>(fill_h) * static_cast<float>(b + 1) /
                                       static_cast<float>(band_count)));
      const int32_t bh = std::max<int32_t>(1, next_y - y);
      lv_obj_set_pos(band, 0, y);
      lv_obj_set_size(band, st->tank_inner_w, bh);
      lv_obj_set_style_bg_color(band, lv_color_hex(active_colors[b]), LV_PART_MAIN);
      lv_obj_set_style_bg_grad_color(band, lv_color_hex(active_colors[b + 1]), LV_PART_MAIN);
      lv_obj_set_style_bg_grad_dir(band, LV_GRAD_DIR_VER, LV_PART_MAIN);
      y = next_y;
    }
  }
}

void buffer_tank_click_cb(lv_event_t* e) {
  auto* st = static_cast<BufferTankState*>(lv_event_get_user_data(e));
  if (!st || !st->level_entity.length()) return;
  SensorPopupInit init{};
  init.entity_id = st->level_entity;
  init.title = st->title.length() ? st->title : st->level_entity;
  init.icon_name = "water-boiler";
  init.unit = "%";
  init.lock_unit = true;
  init.decimals = 1;
  init.bg_color = st->bg_color;
  init.value = haBridgeConfig.findSensorInitialValue(st->level_entity);
  finish_press_before_popup(e);
  show_sensor_popup(init);
}

void buffer_tank_delete_cb(lv_event_t* e) {
  auto* st = static_cast<BufferTankState*>(lv_event_get_user_data(e));
  if (!st) return;
  g_active_tanks.erase(std::remove(g_active_tanks.begin(), g_active_tanks.end(), st), g_active_tanks.end());
  delete st;
}

}  // namespace

bool buffer_tank_entity_changed(const char* entity_id, const char* payload) {
  if (!entity_id || !*entity_id) return false;
  bool any = false;
  for (BufferTankState* st : g_active_tanks) {
    if (!st) continue;
    bool hit = false;
    if (st->level_entity.length() && st->level_entity == entity_id) {
      float v = 0.0f;
      st->level_known = parse_number(payload, v);
      if (st->level_known) st->level_pct = v;
      hit = true;
    }
    for (uint8_t i = 0; i < st->temp_count; ++i) {
      if (st->temp_entities[i].length() && st->temp_entities[i] == entity_id) {
        float v = 0.0f;
        st->temp_known[i] = parse_number(payload, v);
        if (st->temp_known[i]) st->temp_values[i] = v;
        hit = true;
      }
    }
    if (hit) {
      update_tank_visuals(st);
      any = true;
    }
  }
  return any;
}

lv_obj_t* render_buffer_tank_tile(lv_obj_t* parent, int col, int row, const Tile& tile,
                                  uint8_t /*index*/, GridType /*grid_type*/) {
  if (!parent) return nullptr;

  lv_obj_t* card = lv_button_create(parent);
  if (!card) return nullptr;

  const uint32_t card_color = tileBgColorOrDefault(tile, tileDefaultBgColor());
  lv_obj_set_style_bg_color(card, lv_color_hex(card_color), LV_PART_MAIN | LV_STATE_DEFAULT);
  lv_obj_set_style_bg_grad_color(card, lv_color_hex(card_color), LV_PART_MAIN | LV_STATE_DEFAULT);
  lv_obj_set_style_bg_grad_dir(card, LV_GRAD_DIR_NONE, LV_PART_MAIN | LV_STATE_DEFAULT);

  const uint32_t pressed_color = tone_color::pressed_card(card_color);
  lv_obj_set_style_bg_color(card, lv_color_hex(pressed_color), LV_PART_MAIN | LV_STATE_PRESSED);
  lv_obj_set_style_bg_grad_color(card, lv_color_hex(pressed_color), LV_PART_MAIN | LV_STATE_PRESSED);
  lv_obj_set_style_bg_grad_dir(card, LV_GRAD_DIR_NONE, LV_PART_MAIN | LV_STATE_PRESSED);

  lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
  ui_surface_style::apply_radius(card, tile_layout::scale_480(22), 0);
  lv_obj_set_style_border_width(card, 0, 0);
  lv_obj_set_style_shadow_width(card, 0, 0);

  const int32_t pad_x = tile_layout::scale_480(18);
  const int32_t pad_y = tile_layout::scale_480(16);
  lv_obj_set_style_pad_hor(card, pad_x, 0);
  lv_obj_set_style_pad_ver(card, pad_y, 0);
  lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
  disable_pressed_button_animation(card);

  place_tile_card(card, col, row, tile);

  auto* st = new BufferTankState();
  st->card = card;
  st->bg_color = card_color;
  st->level_entity = tile.sensor_entity;
  st->title = tile.title;
  if (!st->title.length()) {
    st->title = i18n::buffer_tank_label(configManager.getConfig().language, i18n::BufferTankLabel::Type);
  }

  for (size_t i = 0; i < kMaxTempSensors; ++i) {
    const String ent = flowEntityAt(tile.flow_entities, i);
    if (ent.length()) {
      st->temp_entities[st->temp_count++] = ent;
    }
  }
  if (st->temp_count == 0) {
    // Show 3 placeholder rows when unconfigured so the tile preview looks balanced.
    st->temp_count = 3;
  }

  // Compute card inner geometry from span
  const int32_t card_w = tile_geometry::extent(tile.col, tile.span_w, GRID_CELL_W, GRID_GAP);
  const int32_t card_h = tile_geometry::extent(tile.row, tile.span_h, GRID_CELL_H, GRID_GAP);
  const int32_t inner_w = std::max<int32_t>(80, card_w - 2 * pad_x);
  const int32_t inner_h = std::max<int32_t>(80, card_h - 2 * pad_y);

  const lv_font_t* title_font = &ui_font_28;
  const lv_font_t* level_font = &ui_font_48;
  const lv_font_t* default_temp_font = (inner_w < 230) ? &ui_font_28 : &ui_font_32;
  const lv_font_t* temp_font =
      tile_layout::value_font_for_choice(tile.sensor_value_font, default_temp_font);

  // Title (top-left)
  st->title_label = lv_label_create(card);
  lv_obj_set_style_text_font(st->title_label, title_font, 0);
  lv_obj_set_style_text_color(st->title_label, lv_color_hex(ui_theme::text_secondary()), 0);
  lv_label_set_long_mode(st->title_label, LV_LABEL_LONG_DOT);
  lv_obj_set_width(st->title_label, inner_w);
  lv_label_set_text(st->title_label, st->title.c_str());
  lv_obj_set_pos(st->title_label, 0, 0);

  const int32_t title_h = lv_font_get_line_height(title_font);
  const int32_t level_y = title_h + 2;

  // Level percentage (below title)
  st->level_label = lv_label_create(card);
  lv_obj_set_style_text_font(st->level_label, level_font, 0);
  lv_obj_set_style_text_color(st->level_label, lv_color_hex(ui_theme::text()), 0);
  lv_label_set_text(st->level_label, "-- %");
  lv_obj_set_pos(st->level_label, 0, level_y);

  const int32_t level_h = lv_font_get_line_height(level_font);
  const int32_t body_y = level_y + level_h + tile_layout::scale_480(12);
  const int32_t body_h = std::max<int32_t>(60, inner_h - body_y);

  // Left: Rounded vertical tank bar
  const int32_t gap_x = tile_layout::scale_480(12);
  const int32_t tank_w = std::max<int32_t>(44, (inner_w * 34) / 100);
  const int32_t border_w = 2;
  const int32_t tank_radius = tile_layout::scale_480(18);

  st->tank_bg = lv_obj_create(card);
  lv_obj_set_pos(st->tank_bg, 0, body_y);
  lv_obj_set_size(st->tank_bg, tank_w, body_h);
  lv_obj_set_style_bg_color(st->tank_bg, lv_color_hex(0x34373Du), 0);
  lv_obj_set_style_bg_opa(st->tank_bg, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(st->tank_bg, border_w, 0);
  lv_obj_set_style_border_color(st->tank_bg, lv_color_hex(0x5C6068u), 0);
  lv_obj_set_style_radius(st->tank_bg, tank_radius, 0);
  lv_obj_set_style_pad_all(st->tank_bg, 0, 0);
  lv_obj_set_style_clip_corner(st->tank_bg, true, 0);
  lv_obj_remove_flag(st->tank_bg, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(st->tank_bg, LV_OBJ_FLAG_CLICKABLE);

  st->tank_inner_w = std::max<int32_t>(10, tank_w - 2 * border_w);
  st->tank_inner_h = std::max<int32_t>(10, body_h - 2 * border_w);

  st->tank_fill = lv_obj_create(st->tank_bg);
  lv_obj_align(st->tank_fill, LV_ALIGN_BOTTOM_MID, 0, 0);
  lv_obj_set_size(st->tank_fill, st->tank_inner_w, 0);
  lv_obj_set_style_bg_opa(st->tank_fill, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(st->tank_fill, 0, 0);
  lv_obj_set_style_radius(st->tank_fill, std::max<int32_t>(4, tank_radius - border_w), 0);
  lv_obj_set_style_pad_all(st->tank_fill, 0, 0);
  lv_obj_set_style_clip_corner(st->tank_fill, true, 0);
  lv_obj_remove_flag(st->tank_fill, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(st->tank_fill, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(st->tank_fill, LV_OBJ_FLAG_HIDDEN);

  for (uint8_t b = 0; b < kMaxTempSensors - 1; ++b) {
    lv_obj_t* band = lv_obj_create(st->tank_fill);
    lv_obj_set_style_bg_opa(band, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(band, 0, 0);
    lv_obj_set_style_radius(band, 0, 0);
    lv_obj_set_style_pad_all(band, 0, 0);
    lv_obj_remove_flag(band, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(band, LV_OBJ_FLAG_CLICKABLE);
    st->bands[b] = band;
  }

  // Right: 3 or 4 temperature rows evenly distributed along body_h
  const int32_t right_x = tank_w + gap_x;
  const int32_t right_w = std::max<int32_t>(40, inner_w - right_x);
  const int32_t dot_d = tile_layout::scale_480(16);
  const int32_t dot_gap = tile_layout::scale_480(10);
  const int32_t temp_line_h = lv_font_get_line_height(temp_font);
  const int32_t row_step = body_h / static_cast<int32_t>(st->temp_count);

  for (uint8_t i = 0; i < st->temp_count; ++i) {
    const int32_t row_cy = body_y + row_step * static_cast<int32_t>(i) + row_step / 2;

    lv_obj_t* dot = lv_obj_create(card);
    lv_obj_set_size(dot, dot_d, dot_d);
    lv_obj_set_pos(dot, right_x, row_cy - dot_d / 2);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(0x6B7280u), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_set_style_pad_all(dot, 0, 0);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    st->dots[i] = dot;

    lv_obj_t* lbl = lv_label_create(card);
    lv_obj_set_style_text_font(lbl, temp_font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(ui_theme::text()), 0);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(lbl, std::max<int32_t>(20, right_w - dot_d - dot_gap));
    lv_label_set_text(lbl, "-- °C");
    lv_obj_set_pos(lbl, right_x + dot_d + dot_gap, row_cy - temp_line_h / 2);
    st->temp_labels[i] = lbl;
  }

  g_active_tanks.push_back(st);
  lv_obj_add_event_cb(card, buffer_tank_click_cb, LV_EVENT_CLICKED, st);
  lv_obj_add_event_cb(card, buffer_tank_delete_cb, LV_EVENT_DELETE, st);

  // Seed from initial values if already present in Bridge cache
  if (st->level_entity.length()) {
    const String init_val = haBridgeConfig.findSensorInitialValue(st->level_entity);
    float v = 0.0f;
    if (init_val.length() && parse_number(init_val.c_str(), v)) {
      st->level_known = true;
      st->level_pct = v;
    }
  }
  for (uint8_t i = 0; i < st->temp_count; ++i) {
    if (!st->temp_entities[i].length()) continue;
    const String init_val = haBridgeConfig.findSensorInitialValue(st->temp_entities[i]);
    float v = 0.0f;
    if (init_val.length() && parse_number(init_val.c_str(), v)) {
      st->temp_known[i] = true;
      st->temp_values[i] = v;
    }
  }
  update_tank_visuals(st);

  return card;
}
