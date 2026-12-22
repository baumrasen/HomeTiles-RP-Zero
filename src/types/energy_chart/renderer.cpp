#include "src/types/energy_chart/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <unordered_map>
#include <vector>

#include "src/core/config/config_manager.h"
#include "src/core/i18n/i18n.h"
#include "src/fonts/ui_fonts.h"
#include "src/tiles/runtime/tile_renderer_fonts.h"
#include "src/tiles/runtime/tile_renderer_shared.h"
#include "src/ui/shared/tone_color.h"
#include "src/ui/shared/ui_surface_style.h"
#include "src/ui/shared/ui_theme.h"

namespace {

// Colors matching Home Assistant's Energy Usage chart
constexpr uint32_t kGridInFill = 0x2B5C8F;
constexpr uint32_t kGridInBorder = 0x5B9BD5;
constexpr uint32_t kPvFill = 0xA86200;
constexpr uint32_t kPvBorder = 0xF59E0B;
constexpr uint32_t kGridOutFill = 0x5B3F8C;
constexpr uint32_t kGridOutBorder = 0xA78BFA;

struct EnergyChartState {
  lv_obj_t* card = nullptr;
  lv_obj_t* total_label = nullptr;
  lv_obj_t* plot = nullptr;

  std::string title;
  std::string grid_in_entity;
  std::string grid_out_entity;
  std::string pv_entity;

  float grid_in_h[24] = {};
  float pv_self_h[24] = {};
  float grid_out_h[24] = {};
  bool hour_valid[24] = {};
  float total_consumption = 0.0f;
};

std::vector<EnergyChartState*> g_widgets;
std::unordered_map<std::string, std::vector<float>> g_histories;

// Computes today's per-hour kWh deltas from a 24h 5-minute cumulative kWh history.
void computeHourlyDeltas(const std::vector<float>& values, float out_delta[24], bool out_valid[24]) {
  for (int h = 0; h < 24; ++h) {
    out_delta[h] = 0.0f;
    out_valid[h] = false;
  }
  if (values.size() < 2) return;

  const std::time_t now = std::time(nullptr);
  std::tm now_tm{};
  localtime_r(&now, &now_tm);

  // Midnight of today in local time
  std::tm mid_tm = now_tm;
  mid_tm.tm_hour = 0;
  mid_tm.tm_min = 0;
  mid_tm.tm_sec = 0;
  const std::time_t midnight = std::mktime(&mid_tm);

  float first_val[24] = {};
  float last_val[24] = {};
  bool has_pt[24] = {};
  float before_midnight_val = NAN;

  const size_t n = values.size();
  const double step_s = 86400.0 / static_cast<double>(n);

  for (size_t i = 0; i < n; ++i) {
    const float v = values[i];
    if (!std::isfinite(v)) continue;
    const std::time_t t = now - static_cast<std::time_t>(std::llround((n - 1 - i) * step_s));
    if (t < midnight) {
      before_midnight_val = v;
      continue;
    }
    const int hour = static_cast<int>((t - midnight) / 3600);
    if (hour < 0 || hour >= 24) continue;
    if (!has_pt[hour]) {
      first_val[hour] = v;
      has_pt[hour] = true;
    }
    last_val[hour] = v;
  }

  float prev_end = before_midnight_val;
  for (int h = 0; h <= now_tm.tm_hour && h < 24; ++h) {
    if (!has_pt[h]) continue;
    const float start_v = std::isfinite(prev_end) ? prev_end : first_val[h];
    float delta = last_val[h] - start_v;
    if (delta < 0.0f) {
      // Handle daily counter reset at midnight gracefully
      delta = (last_val[h] >= 0.0f && last_val[h] < 50.0f) ? last_val[h] : 0.0f;
    }
    out_delta[h] = delta;
    out_valid[h] = true;
    prev_end = last_val[h];
  }
}

void recomputeChart(EnergyChartState* st) {
  if (!st) return;
  float raw_in[24] = {}, raw_out[24] = {}, raw_pv[24] = {};
  bool val_in[24] = {}, val_out[24] = {}, val_pv[24] = {};

  if (!st->grid_in_entity.empty()) {
    if (auto it = g_histories.find(st->grid_in_entity); it != g_histories.end()) {
      computeHourlyDeltas(it->second, raw_in, val_in);
    }
  }
  if (!st->grid_out_entity.empty()) {
    if (auto it = g_histories.find(st->grid_out_entity); it != g_histories.end()) {
      computeHourlyDeltas(it->second, raw_out, val_out);
    }
  }
  if (!st->pv_entity.empty()) {
    if (auto it = g_histories.find(st->pv_entity); it != g_histories.end()) {
      computeHourlyDeltas(it->second, raw_pv, val_pv);
    }
  }

  float total = 0.0f;
  for (int h = 0; h < 24; ++h) {
    st->hour_valid[h] = val_in[h] || val_out[h] || val_pv[h];
    st->grid_in_h[h] = std::max(0.0f, raw_in[h]);
    st->grid_out_h[h] = std::max(0.0f, raw_out[h]);
    // Solar self-consumption = max(0, PV production - grid export)
    st->pv_self_h[h] = std::max(0.0f, raw_pv[h] - st->grid_out_h[h]);
    if (st->hour_valid[h]) {
      total += st->grid_in_h[h] + st->pv_self_h[h];
    }
  }
  st->total_consumption = total;

  if (st->total_label) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f kWh", static_cast<double>(total));
    std::string txt(buf);
    for (char& c : txt) {
      if (c == '.') c = ',';
    }
    lv_label_set_text(st->total_label, txt.c_str());
  }
  if (st->plot) {
    lv_obj_invalidate(st->plot);
  }
}

void drawBarRect(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                 uint32_t fill_hex, uint32_t border_hex, int32_t radius) {
  if (x2 <= x1 || y2 <= y1) return;
  lv_draw_rect_dsc_t dsc;
  lv_draw_rect_dsc_init(&dsc);
  dsc.bg_color = lv_color_hex(fill_hex);
  dsc.bg_opa = 185;
  dsc.border_color = lv_color_hex(border_hex);
  dsc.border_width = 2;
  dsc.border_opa = 235;
  dsc.radius = std::min(radius, std::min((x2 - x1) / 2, (y2 - y1) / 2));
  lv_area_t area = {x1, y1, x2, y2};
  lv_draw_rect(layer, &dsc, &area);
}

void plotDrawCb(lv_event_t* e) {
  auto* st = static_cast<EnergyChartState*>(lv_event_get_user_data(e));
  lv_obj_t* obj = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
  lv_layer_t* layer = lv_event_get_layer(e);
  if (!st || !obj || !layer) return;

  lv_area_t coords;
  lv_obj_get_coords(obj, &coords);
  const int32_t w = lv_area_get_width(&coords);
  const int32_t h = lv_area_get_height(&coords);
  if (w < 60 || h < 40) return;

  const int32_t left_m = tile_layout::scale(42);
  const int32_t right_m = tile_layout::scale(12);
  const int32_t top_m = tile_layout::scale(24);
  const int32_t bot_m = tile_layout::scale(22);

  const int32_t px1 = coords.x1 + left_m;
  const int32_t px2 = coords.x2 - right_m;
  const int32_t py1 = coords.y1 + top_m;
  const int32_t py2 = coords.y2 - bot_m;
  const int32_t pw = px2 - px1;
  const int32_t ph = py2 - py1;
  if (pw < 24 || ph < 20) return;

  float max_pos = 1.0f;
  float max_neg = 0.0f;
  for (int hr = 0; hr < 24; ++hr) {
    const float pos = st->grid_in_h[hr] + st->pv_self_h[hr];
    if (pos > max_pos) max_pos = pos;
    if (st->grid_out_h[hr] > max_neg) max_neg = st->grid_out_h[hr];
  }
  const float step = (max_pos > 4.0f) ? 1.0f : 0.5f;
  max_pos = std::ceil(max_pos / step) * step;
  if (max_neg > 0.01f) {
    max_neg = std::ceil(max_neg / step) * step;
  }
  const float total_span = max_pos + max_neg;
  const float zero_y = static_cast<float>(py1) + (max_pos / total_span) * static_cast<float>(ph);

  // Y-axis gridlines & numeric labels
  lv_draw_line_dsc_t grid_dsc;
  lv_draw_line_dsc_init(&grid_dsc);
  grid_dsc.color = lv_color_hex(0xFFFFFF);
  grid_dsc.width = 1;

  lv_draw_label_dsc_t lbl_dsc;
  lv_draw_label_dsc_init(&lbl_dsc);
  lbl_dsc.font = &ui_font_16;
  lbl_dsc.color = lv_color_hex(ui_theme::text_secondary());
  lbl_dsc.align = LV_TEXT_ALIGN_RIGHT;
  lbl_dsc.text_local = 1;

  // "kWh" header above Y-axis
  {
    lv_draw_label_dsc_t u_dsc = lbl_dsc;
    u_dsc.align = LV_TEXT_ALIGN_LEFT;
    u_dsc.text = "kWh";
    lv_area_t ua = {px1, coords.y1, px1 + 52, py1 - 4};
    lv_draw_label(layer, &u_dsc, &ua);
  }

  for (float v = -max_neg; v <= max_pos + 0.001f; v += step) {
    const float fy = (max_pos - v) / total_span;
    const int32_t y = py1 + static_cast<int32_t>(std::lround(fy * ph));
    const bool is_zero = std::fabs(v) < 0.01f;
    grid_dsc.opa = is_zero ? 75 : 22;
    grid_dsc.p1.x = static_cast<float>(px1);
    grid_dsc.p1.y = static_cast<float>(y);
    grid_dsc.p2.x = static_cast<float>(px2);
    grid_dsc.p2.y = static_cast<float>(y);
    lv_draw_line(layer, &grid_dsc);

    char num[16];
    if (is_zero) {
      std::snprintf(num, sizeof(num), "0");
    } else {
      std::snprintf(num, sizeof(num), "%.1f", static_cast<double>(v));
      for (char* p = num; *p; ++p) {
        if (*p == '.') *p = ',';
      }
    }
    lbl_dsc.text = num;
    lv_area_t la = {coords.x1, y - 9, px1 - 6, y + 9};
    lv_draw_label(layer, &lbl_dsc, &la);
  }

  // Vertical gridlines & X-axis hour labels (4:00, 8:00, 12:00, 16:00, 20:00)
  lbl_dsc.align = LV_TEXT_ALIGN_CENTER;
  grid_dsc.opa = 18;
  for (int hr : {4, 8, 12, 16, 20}) {
    const int32_t x = px1 + (pw * hr) / 24;
    grid_dsc.p1.x = static_cast<float>(x);
    grid_dsc.p1.y = static_cast<float>(py1);
    grid_dsc.p2.x = static_cast<float>(x);
    grid_dsc.p2.y = static_cast<float>(py2);
    lv_draw_line(layer, &grid_dsc);

    char hbuf[12];
    std::snprintf(hbuf, sizeof(hbuf), "%d:00", hr);
    lbl_dsc.text = hbuf;
    lv_area_t ha = {x - 24, py2 + 4, x + 24, coords.y2};
    lv_draw_label(layer, &lbl_dsc, &ha);
  }

  // 24 hourly stacked bars
  const float slot_w = static_cast<float>(pw) / 24.0f;
  const int32_t bar_w = std::max<int32_t>(3, static_cast<int32_t>(slot_w * 0.68f));
  const int32_t bar_rad = tile_layout::scale(4);

  for (int hr = 0; hr < 24; ++hr) {
    if (!st->hour_valid[hr]) continue;
    const int32_t cx = px1 + static_cast<int32_t>(std::lround((hr + 0.5f) * slot_w));
    const int32_t bx1 = cx - bar_w / 2;
    const int32_t bx2 = bx1 + bar_w;

    const float pv_v = st->pv_self_h[hr];
    const float in_v = st->grid_in_h[hr];
    const float out_v = st->grid_out_h[hr];

    int32_t cur_top = static_cast<int32_t>(std::lround(zero_y));
    if (pv_v > 0.005f) {
      const int32_t pv_h = std::max<int32_t>(2, static_cast<int32_t>(std::lround((pv_v / total_span) * ph)));
      drawBarRect(layer, bx1, cur_top - pv_h, bx2, cur_top, kPvFill, kPvBorder, in_v > 0.005f ? 2 : bar_rad);
      cur_top -= pv_h;
    }
    if (in_v > 0.005f) {
      const int32_t in_h = std::max<int32_t>(2, static_cast<int32_t>(std::lround((in_v / total_span) * ph)));
      drawBarRect(layer, bx1, cur_top - in_h, bx2, cur_top, kGridInFill, kGridInBorder, bar_rad);
    }
    if (out_v > 0.005f) {
      const int32_t out_h = std::max<int32_t>(2, static_cast<int32_t>(std::lround((out_v / total_span) * ph)));
      const int32_t zy = static_cast<int32_t>(std::lround(zero_y));
      drawBarRect(layer, bx1, zy, bx2, zy + out_h, kGridOutFill, kGridOutBorder, bar_rad);
    }
  }
}

void onDeleteCb(lv_event_t* e) {
  auto* st = static_cast<EnergyChartState*>(lv_event_get_user_data(e));
  if (!st) return;
  auto it = std::find(g_widgets.begin(), g_widgets.end(), st);
  if (it != g_widgets.end()) g_widgets.erase(it);
  delete st;
}

}  // namespace

lv_obj_t* render_energy_chart_tile(lv_obj_t* parent,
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
  lv_obj_set_style_pad_hor(card, tile_layout::scale_480(16), 0);
  lv_obj_set_style_pad_ver(card, tile_layout::scale_480(14), 0);
  lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
  disable_pressed_button_animation(card);

  place_tile_card(card, col, row, tile);

  const char* lang = configManager.getConfig().language;
  auto* st = new EnergyChartState();
  st->card = card;
  st->title = tile.title.length()
                  ? std::string(tile.title.c_str())
                  : std::string(i18n::energy_chart_label(lang, i18n::EnergyChartLabel::Type));
  st->grid_in_entity = flowEntityAt(tile.flow_entities, 0).c_str();
  st->grid_out_entity = flowEntityAt(tile.flow_entities, 1).c_str();
  st->pv_entity = flowEntityAt(tile.flow_entities, 2).c_str();

  lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(card, tile_layout::scale(4), 0);

  // Header row: Title (left) + today's total kWh pill (right)
  lv_obj_t* hdr = lv_obj_create(card);
  lv_obj_set_width(hdr, LV_PCT(100));
  lv_obj_set_height(hdr, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_opa(hdr, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(hdr, 0, 0);
  lv_obj_set_style_pad_all(hdr, 0, 0);
  lv_obj_remove_flag(hdr, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(hdr, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  lv_obj_t* title_lbl = lv_label_create(hdr);
  lv_label_set_text(title_lbl, st->title.c_str());
  lv_obj_set_style_text_font(title_lbl, tile_layout::content_font_24(), 0);
  lv_obj_set_style_text_color(title_lbl, lv_color_hex(ui_theme::text()), 0);

  st->total_label = lv_label_create(hdr);
  lv_label_set_text(st->total_label, "-- kWh");
  lv_obj_set_style_text_font(st->total_label, tile_layout::content_font_20(), 0);
  lv_obj_set_style_text_color(st->total_label, lv_color_hex(ui_theme::text_secondary()), 0);

  // Chart canvas
  lv_obj_t* plot = lv_obj_create(card);
  lv_obj_set_width(plot, LV_PCT(100));
  lv_obj_set_flex_grow(plot, 1);
  lv_obj_set_style_bg_opa(plot, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(plot, 0, 0);
  lv_obj_set_style_pad_all(plot, 0, 0);
  lv_obj_remove_flag(plot, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(plot, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_event_cb(plot, plotDrawCb, LV_EVENT_DRAW_MAIN, st);
  st->plot = plot;

  // Legend row at bottom
  lv_obj_t* leg = lv_obj_create(card);
  lv_obj_set_width(leg, LV_PCT(100));
  lv_obj_set_height(leg, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_opa(leg, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(leg, 0, 0);
  lv_obj_set_style_pad_all(leg, 0, 0);
  lv_obj_remove_flag(leg, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(leg, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_flex_flow(leg, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(leg, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(leg, tile_layout::scale(16), 0);

  auto addLegend = [&](uint32_t col_hex, const char* label) {
    lv_obj_t* item = lv_obj_create(leg);
    lv_obj_set_size(item, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(item, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(item, 0, 0);
    lv_obj_set_style_pad_all(item, 0, 0);
    lv_obj_remove_flag(item, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(item, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(item, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(item, tile_layout::scale(6), 0);

    lv_obj_t* dot = lv_obj_create(item);
    const int32_t d = tile_layout::scale(10);
    lv_obj_set_size(dot, d, d);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(col_hex), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* l = lv_label_create(item);
    lv_label_set_text(l, label);
    lv_obj_set_style_text_font(l, &ui_font_16, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(ui_theme::text_secondary()), 0);
  };

  addLegend(kGridInBorder, i18n::energy_chart_label(lang, i18n::EnergyChartLabel::LegendGridIn));
  addLegend(kPvBorder, i18n::energy_chart_label(lang, i18n::EnergyChartLabel::LegendPv));
  addLegend(kGridOutBorder, i18n::energy_chart_label(lang, i18n::EnergyChartLabel::LegendGridOut));

  recomputeChart(st);
  g_widgets.push_back(st);
  lv_obj_add_event_cb(card, onDeleteCb, LV_EVENT_DELETE, st);
  return card;
}

namespace energy_chart_tile {

void on_history(const char* entity_id, const std::vector<float>& values) {
  if (!entity_id || !*entity_id) return;
  const std::string eid(entity_id);
  g_histories[eid] = values;
  for (EnergyChartState* st : g_widgets) {
    if (!st) continue;
    if (st->grid_in_entity == eid || st->grid_out_entity == eid || st->pv_entity == eid) {
      recomputeChart(st);
    }
  }
}

void clear_widgets() { g_widgets.clear(); }

}  // namespace energy_chart_tile
