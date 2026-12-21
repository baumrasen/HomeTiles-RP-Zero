#include "src/types/dual_graph/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>

#include "src/core/config/config_manager.h"
#include "src/core/i18n/i18n.h"
#include "src/fonts/ui_fonts.h"
#include "src/network/bridge/ha_bridge_config.h"
#include "src/tiles/runtime/tile_renderer_fonts.h"
#include "src/tiles/runtime/tile_renderer_shared.h"
#include "src/ui/popups/sensor/sensor_popup.h"
#include "src/ui/shared/tone_color.h"
#include "src/ui/shared/ui_surface_style.h"
#include "src/ui/shared/ui_theme.h"

namespace {

constexpr uint32_t kColor1 = 0xFF8A3D;  // Warm orange (Sensor 1, e.g. Temperature)
constexpr uint32_t kColor2 = 0x38BDF8;  // Sky cyan (Sensor 2, e.g. Humidity)

struct DualGraphState {
  lv_obj_t* card = nullptr;
  lv_obj_t* val1_label = nullptr;
  lv_obj_t* val2_label = nullptr;
  lv_obj_t* plot = nullptr;
  lv_obj_t* min1_lbl = nullptr;
  lv_obj_t* max1_lbl = nullptr;
  lv_obj_t* min2_lbl = nullptr;
  lv_obj_t* max2_lbl = nullptr;

  std::string title;
  std::string entity1;
  std::string entity2;
  std::string unit1;
  std::string unit2;

  std::vector<float> hist1;
  std::vector<float> hist2;
  float min1 = 0, max1 = 1;
  float min2 = 0, max2 = 1;
  bool has_hist1 = false;
  bool has_hist2 = false;
};

std::vector<DualGraphState*> g_widgets;
std::unordered_map<std::string, std::string> g_last_values;
std::unordered_map<std::string, std::vector<float>> g_last_histories;

std::string formatNumeric(const char* raw, const std::string& unit) {
  if (!raw || !*raw) return "--" + (unit.empty() ? "" : " " + unit);
  std::string s(raw);
  if (s == "unknown" || s == "unavailable") return "--" + (unit.empty() ? "" : " " + unit);
  for (char& c : s) {
    if (c == ',') c = '.';
  }
  char* end = nullptr;
  const float val = std::strtof(s.c_str(), &end);
  if (end != s.c_str() && std::isfinite(val)) {
    char buf[32];
    if (std::fabs(val) >= 100.0f) {
      std::snprintf(buf, sizeof(buf), "%.0f", static_cast<double>(val));
    } else {
      std::snprintf(buf, sizeof(buf), "%.1f", static_cast<double>(val));
    }
    std::string out(buf);
    for (char& c : out) {
      if (c == '.') c = ',';
    }
    if (!unit.empty()) out += " " + unit;
    return out;
  }
  return s + (unit.empty() ? "" : " " + unit);
}

std::string formatScale(float v) {
  char buf[24];
  if (std::fabs(v) >= 100.0f || std::fabs(v - std::round(v)) < 0.05f) {
    std::snprintf(buf, sizeof(buf), "%.0f", static_cast<double>(v));
  } else {
    std::snprintf(buf, sizeof(buf), "%.1f", static_cast<double>(v));
  }
  return std::string(buf);
}

void computeRange(const std::vector<float>& vals, float& min_v, float& max_v, bool& ok) {
  ok = false;
  for (float v : vals) {
    if (!std::isfinite(v)) continue;
    if (!ok) {
      min_v = max_v = v;
      ok = true;
    } else {
      if (v < min_v) min_v = v;
      if (v > max_v) max_v = v;
    }
  }
  if (ok && (max_v - min_v) < 0.1f) {
    min_v -= 0.5f;
    max_v += 0.5f;
  }
}

void updateScaleLabels(DualGraphState* st) {
  if (!st) return;
  if (st->max1_lbl) lv_label_set_text(st->max1_lbl, st->has_hist1 ? formatScale(st->max1).c_str() : "");
  if (st->min1_lbl) lv_label_set_text(st->min1_lbl, st->has_hist1 ? formatScale(st->min1).c_str() : "");
  if (st->max2_lbl) lv_label_set_text(st->max2_lbl, st->has_hist2 ? formatScale(st->max2).c_str() : "");
  if (st->min2_lbl) lv_label_set_text(st->min2_lbl, st->has_hist2 ? formatScale(st->min2).c_str() : "");
}

void drawSeries(lv_layer_t* layer, const lv_area_t& coords, const std::vector<float>& vals,
                float min_v, float max_v, uint32_t color_hex) {
  if (vals.size() < 2 || max_v <= min_v) return;
  const int32_t w = lv_area_get_width(&coords);
  const int32_t h = lv_area_get_height(&coords);
  if (w < 8 || h < 8) return;

  const int32_t pad_y = tile_layout::scale(8);
  const int32_t usable_h = std::max<int32_t>(4, h - 2 * pad_y);
  const float inv_span = 1.0f / (max_v - min_v);

  // Downsample to at most ~96 segments for crisp, fast rendering on Pi Zero.
  const size_t n = vals.size();
  const size_t step = std::max<size_t>(1, n / 96);

  lv_draw_line_dsc_t dsc;
  lv_draw_line_dsc_init(&dsc);
  dsc.color = lv_color_hex(color_hex);
  dsc.width = std::max<int32_t>(2, tile_layout::scale(3));
  dsc.opa = LV_OPA_COVER;
  dsc.round_start = 1;
  dsc.round_end = 1;

  bool have_prev = false;
  float prev_x = 0.0f, prev_y = 0.0f;

  for (size_t i = 0; i < n; i += step) {
    const size_t idx = (i + step >= n) ? (n - 1) : i;
    const float v = vals[idx];
    if (!std::isfinite(v)) {
      have_prev = false;
      continue;
    }
    const float fx = static_cast<float>(idx) / static_cast<float>(n - 1);
    const float fy = std::clamp((v - min_v) * inv_span, 0.0f, 1.0f);
    const float px = static_cast<float>(coords.x1) + fx * static_cast<float>(w - 1);
    const float py = static_cast<float>(coords.y2 - pad_y) - fy * static_cast<float>(usable_h);
    if (have_prev) {
      dsc.p1.x = prev_x;
      dsc.p1.y = prev_y;
      dsc.p2.x = px;
      dsc.p2.y = py;
      lv_draw_line(layer, &dsc);
    }
    prev_x = px;
    prev_y = py;
    have_prev = true;
  }
}

void plotDrawCb(lv_event_t* e) {
  auto* st = static_cast<DualGraphState*>(lv_event_get_user_data(e));
  lv_obj_t* obj = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
  lv_layer_t* layer = lv_event_get_layer(e);
  if (!st || !obj || !layer) return;

  lv_area_t coords;
  lv_obj_get_coords(obj, &coords);
  const int32_t h = lv_area_get_height(&coords);

  // Subtle horizontal guide lines
  lv_draw_line_dsc_t grid_dsc;
  lv_draw_line_dsc_init(&grid_dsc);
  grid_dsc.color = lv_color_hex(0xFFFFFF);
  grid_dsc.opa = 24;
  grid_dsc.width = 1;
  for (int i = 1; i <= 3; ++i) {
    const float gy = static_cast<float>(coords.y1 + (h * i) / 4);
    grid_dsc.p1.x = static_cast<float>(coords.x1);
    grid_dsc.p1.y = gy;
    grid_dsc.p2.x = static_cast<float>(coords.x2);
    grid_dsc.p2.y = gy;
    lv_draw_line(layer, &grid_dsc);
  }

  if (st->has_hist2) drawSeries(layer, coords, st->hist2, st->min2, st->max2, kColor2);
  if (st->has_hist1) drawSeries(layer, coords, st->hist1, st->min1, st->max1, kColor1);
}

void onDeleteCb(lv_event_t* e) {
  auto* st = static_cast<DualGraphState*>(lv_event_get_user_data(e));
  if (!st) return;
  auto it = std::find(g_widgets.begin(), g_widgets.end(), st);
  if (it != g_widgets.end()) g_widgets.erase(it);
  delete st;
}

void onClickCb(lv_event_t* e) {
  auto* st = static_cast<DualGraphState*>(lv_event_get_user_data(e));
  if (!st || st->entity1.empty()) return;
  SensorPopupInit init{};
  init.entity_id = st->entity1.c_str();
  init.title = st->title.c_str();
  init.unit = st->unit1.c_str();
  show_sensor_popup(init);
}

}  // namespace

lv_obj_t* render_dual_graph_tile(lv_obj_t* parent,
                                 int col,
                                 int row,
                                 const Tile& tile,
                                 uint8_t,
                                 GridType) {
  if (!parent) return nullptr;

  lv_obj_t* card = lv_button_create(parent);
  if (!card) return nullptr;

  const uint32_t card_color = tileBgColorOrDefault(tile, tileDefaultBgColor());
  lv_obj_set_style_bg_color(card, lv_color_hex(card_color), LV_PART_MAIN | LV_STATE_DEFAULT);
  lv_obj_set_style_bg_grad_dir(card, LV_GRAD_DIR_NONE, LV_PART_MAIN | LV_STATE_DEFAULT);
  lv_obj_set_style_bg_color(card, lv_color_hex(tone_color::pressed_card(card_color)), LV_PART_MAIN | LV_STATE_PRESSED);
  lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
  ui_surface_style::apply_radius(card, tile_layout::scale_480(22), 0);
  lv_obj_set_style_border_width(card, 0, 0);
  lv_obj_set_style_shadow_width(card, 0, 0);
  const int32_t pad_x = tile_layout::scale_480(16);
  const int32_t pad_y = tile_layout::scale_480(14);
  lv_obj_set_style_pad_hor(card, pad_x, 0);
  lv_obj_set_style_pad_ver(card, pad_y, 0);
  lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
  disable_pressed_button_animation(card);

  place_tile_card(card, col, row, tile);

  auto* st = new DualGraphState();
  st->card = card;
  st->title = tile.title.length()
                  ? std::string(tile.title.c_str())
                  : std::string(i18n::dual_graph_label(configManager.getConfig().language,
                                                       i18n::DualGraphLabel::Type));
  st->entity1 = tile.sensor_entity.c_str();
  st->entity2 = flowEntityAt(tile.flow_entities, 0).c_str();
  st->unit1 = tile.sensor_unit.length()
                  ? std::string(tile.sensor_unit.c_str())
                  : std::string(haBridgeConfig.findSensorUnit(tile.sensor_entity).c_str());
  st->unit2 = tile.scene_alias.length()
                  ? std::string(tile.scene_alias.c_str())
                  : std::string(haBridgeConfig.findSensorUnit(st->entity2.c_str()).c_str());

  lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(card, tile_layout::scale(4), 0);

  // Title
  lv_obj_t* title_lbl = lv_label_create(card);
  lv_label_set_text(title_lbl, st->title.c_str());
  lv_obj_set_style_text_font(title_lbl, tile_layout::content_font_20(), 0);
  lv_obj_set_style_text_color(title_lbl, lv_color_hex(ui_theme::text_secondary()), 0);
  lv_label_set_long_mode(title_lbl, LV_LABEL_LONG_DOT);
  lv_obj_set_width(title_lbl, LV_PCT(100));

  // Values row (Sensor 1 orange + Sensor 2 cyan)
  lv_obj_t* vals_row = lv_obj_create(card);
  lv_obj_set_width(vals_row, LV_PCT(100));
  lv_obj_set_height(vals_row, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_opa(vals_row, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(vals_row, 0, 0);
  lv_obj_set_style_pad_all(vals_row, 0, 0);
  lv_obj_remove_flag(vals_row, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(vals_row, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_flex_flow(vals_row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(vals_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(vals_row, tile_layout::scale(14), 0);

  const lv_font_t* val_font =
      tile_layout::value_font_for_choice(tile.sensor_value_font, tile_layout::content_font_24());

  auto makeBadge = [&](uint32_t col_hex) -> lv_obj_t* {
    lv_obj_t* grp = lv_obj_create(vals_row);
    lv_obj_set_size(grp, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(grp, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(grp, 0, 0);
    lv_obj_set_style_pad_all(grp, 0, 0);
    lv_obj_remove_flag(grp, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(grp, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(grp, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(grp, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(grp, tile_layout::scale(6), 0);

    lv_obj_t* dot = lv_obj_create(grp);
    const int32_t d = tile_layout::scale(10);
    lv_obj_set_size(dot, d, d);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(col_hex), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* lbl = lv_label_create(grp);
    lv_obj_set_style_text_font(lbl, val_font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(col_hex), 0);
    lv_label_set_text(lbl, "--");
    return lbl;
  };

  st->val1_label = makeBadge(kColor1);
  if (!st->entity2.empty()) {
    st->val2_label = makeBadge(kColor2);
  }

  // Plot container
  lv_obj_t* plot = lv_obj_create(card);
  lv_obj_set_width(plot, LV_PCT(100));
  lv_obj_set_flex_grow(plot, 1);
  lv_obj_set_style_bg_color(plot, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(plot, 12, 0);
  lv_obj_set_style_radius(plot, tile_layout::scale(12), 0);
  lv_obj_set_style_border_width(plot, 0, 0);
  lv_obj_set_style_pad_all(plot, 0, 0);
  lv_obj_remove_flag(plot, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(plot, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_event_cb(plot, plotDrawCb, LV_EVENT_DRAW_MAIN, st);
  st->plot = plot;

  // Scale labels (left: Sensor 1 orange, right: Sensor 2 cyan)
  auto makeScaleLbl = [&](lv_align_t align, int32_t ox, int32_t oy, uint32_t col_hex) -> lv_obj_t* {
    lv_obj_t* l = lv_label_create(plot);
    lv_obj_set_style_text_font(l, &ui_font_16, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col_hex), 0);
    lv_obj_set_style_text_opa(l, 185, 0);
    lv_label_set_text(l, "");
    lv_obj_align(l, align, ox, oy);
    return l;
  };
  st->max1_lbl = makeScaleLbl(LV_ALIGN_TOP_LEFT, 6, 3, kColor1);
  st->min1_lbl = makeScaleLbl(LV_ALIGN_BOTTOM_LEFT, 6, -3, kColor1);
  if (!st->entity2.empty()) {
    st->max2_lbl = makeScaleLbl(LV_ALIGN_TOP_RIGHT, -6, 3, kColor2);
    st->min2_lbl = makeScaleLbl(LV_ALIGN_BOTTOM_RIGHT, -6, -3, kColor2);
  }

  // Hydrate from cached states & histories immediately
  if (auto it = g_last_values.find(st->entity1); it != g_last_values.end() && st->val1_label) {
    lv_label_set_text(st->val1_label, formatNumeric(it->second.c_str(), st->unit1).c_str());
  }
  if (auto it = g_last_values.find(st->entity2); it != g_last_values.end() && st->val2_label) {
    lv_label_set_text(st->val2_label, formatNumeric(it->second.c_str(), st->unit2).c_str());
  }
  if (auto it = g_last_histories.find(st->entity1); it != g_last_histories.end()) {
    st->hist1 = it->second;
    computeRange(st->hist1, st->min1, st->max1, st->has_hist1);
  }
  if (auto it = g_last_histories.find(st->entity2); it != g_last_histories.end()) {
    st->hist2 = it->second;
    computeRange(st->hist2, st->min2, st->max2, st->has_hist2);
  }
  updateScaleLabels(st);

  g_widgets.push_back(st);
  lv_obj_add_event_cb(card, onClickCb, LV_EVENT_CLICKED, st);
  lv_obj_add_event_cb(card, onDeleteCb, LV_EVENT_DELETE, st);
  return card;
}

namespace dual_graph_tile {

void on_state(const char* entity_id, const char* raw_value) {
  if (!entity_id || !*entity_id) return;
  const std::string eid(entity_id);
  const std::string val(raw_value ? raw_value : "");
  g_last_values[eid] = val;
  for (DualGraphState* st : g_widgets) {
    if (!st) continue;
    if (st->entity1 == eid && st->val1_label) {
      lv_label_set_text(st->val1_label, formatNumeric(val.c_str(), st->unit1).c_str());
    }
    if (st->entity2 == eid && st->val2_label) {
      lv_label_set_text(st->val2_label, formatNumeric(val.c_str(), st->unit2).c_str());
    }
  }
}

void on_history(const char* entity_id, const std::vector<float>& values) {
  if (!entity_id || !*entity_id) return;
  const std::string eid(entity_id);
  g_last_histories[eid] = values;
  for (DualGraphState* st : g_widgets) {
    if (!st) continue;
    bool changed = false;
    if (st->entity1 == eid) {
      st->hist1 = values;
      computeRange(st->hist1, st->min1, st->max1, st->has_hist1);
      changed = true;
    }
    if (st->entity2 == eid) {
      st->hist2 = values;
      computeRange(st->hist2, st->min2, st->max2, st->has_hist2);
      changed = true;
    }
    if (changed) {
      updateScaleLabels(st);
      if (st->plot) lv_obj_invalidate(st->plot);
    }
  }
}

void clear_widgets() { g_widgets.clear(); }

}  // namespace dual_graph_tile
