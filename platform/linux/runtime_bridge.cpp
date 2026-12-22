#include "runtime_bridge.h"
#include "weather_detail_tile.h"
#include "weather_anim.h"
#include "weather_icon_packs.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <libs/tjpgd/tjpgd.h>
#include <lvgl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "src/audio/speaker.h"
#include "src/core/config/config_manager.h"
#include "src/core/display/display_manager.h"
#include "src/core/i18n/i18n.h"
#include "src/core/power/battery_state.h"
#include "src/core/power/power_manager.h"
#include "src/io/hardware_io.h"
#include "src/network/bridge/bridge_images.h"
#include "src/network/bridge/ha_bridge_config.h"
#include "src/network/mqtt/mqtt_topics.h"
#include "src/network/network_manager.h"
#include "src/network/secure/command_channel.h"
#include "src/video/camera_stream.h"
#include "src/video/tcp_ack_wire.h"
#include "src/tiles/config/tile_config.h"
#include "src/tiles/config/tile_icon_colors.h"
#include "src/tiles/config/tile_tint.h"
#include "src/tiles/icons/mdi_icons.h"
#include "src/tiles/runtime/tile_icon_color_rules.h"
#include "src/tiles/runtime/tile_icon_disc.h"
#include "src/tiles/runtime/tile_icon_source.h"
#include "src/tiles/runtime/tile_renderer.h"
#include "src/tiles/runtime/tile_renderer_shared.h"
#include "src/tiles/runtime/tile_rule_icon.h"
#include "src/types/binary_sensor/renderer.h"
#include "src/types/buffer_tank/renderer.h"
#include "src/types/dual_graph/renderer.h"
#include "src/types/energy_chart/renderer.h"
#include "src/types/climate/renderer.h"
#include "src/types/climate/state.h"
#include "src/types/climate/visuals.h"
#include "src/types/cover/renderer.h"
#include "src/types/energy/energy_data.h"
#include "src/types/energy/renderer.h"
#include "src/types/media/content_layout.h"
#include "src/types/media/controls.h"
#include "src/types/media/media_position.h"
#include "src/types/media/renderer.h"
#include "src/types/media/state_icon.h"
#include "src/types/media/state_label.h"
#include "src/types/media/tile_extras.h"
#include "src/types/power_flow/flow_updates.h"
#include "src/types/power_flow/renderer.h"
#include "src/types/sensor/look_view.h"
#include "src/types/switch/renderer.h"
#include "src/types/switch/state.h"
#include "src/types/tile_type_policy.h"
#include "src/types/value/value_control.h"
#include "src/types/weather/tile_layout.h"
#include "src/types/weather/weather_icons.h"
#include "src/ui/navigation/view_navigation.h"
#include "src/ui/popups/climate/climate_popup.h"
#include "src/ui/popups/cover/cover_popup.h"
#include "src/ui/popups/energy/energy_popup.h"
#include "src/ui/popups/light/light_popup.h"
#include "src/ui/popups/media/media_popup.h"
#include "src/ui/popups/popup_shell.h"
#include "src/ui/popups/sensor/sensor_popup.h"
#include "src/ui/popups/weather/weather_popup.h"
#include "src/ui/screensaver/image_screensaver.h"
#include "src/ui/shared/tone_color.h"
#include "src/ui/shared/ui_theme.h"
#include "src/ui/shared/value_unit.h"
#include "src/ui/ui_manager.h"
#include "src/video/local_camera/local_camera.h"

LV_FONT_DECLARE(ui_font_20);

namespace {
std::function<void(uint16_t)> g_folder_switch_cb;
std::function<void()> g_settings_access_cb;
std::function<void(const std::string&, const std::string&)> g_bridge_publish_cb;
std::function<void(const std::string&)> g_bridge_subscribe_cb;
uint32_t g_last_media_cmd_ms = 0;

std::vector<SensorTileWidgets> g_linux_tab0_sensors(TILES_PER_GRID);
std::vector<WeatherTileWidgets> g_linux_tab0_weather(TILES_PER_GRID);
std::vector<lv_obj_t*> g_linux_weather_pack_imgs(TILES_PER_GRID, nullptr);
std::vector<lv_obj_t*> g_linux_weather_summary_labels(TILES_PER_GRID, nullptr);
std::vector<SwitchTileWidgets> g_linux_tab0_switches(TILES_PER_GRID);
std::vector<SwitchState> g_linux_tab0_switch_states(TILES_PER_GRID);
std::vector<ClimateTileWidgets> g_linux_tab0_climate(TILES_PER_GRID);
std::vector<ClimateState> g_linux_tab0_climate_states(TILES_PER_GRID);
std::vector<CoverTileWidgets> g_linux_tab0_covers(TILES_PER_GRID);
std::vector<CoverState> g_linux_tab0_cover_states(TILES_PER_GRID);
std::vector<MediaTileWidgets> g_linux_tab0_media(TILES_PER_GRID);
const TileGridConfig* g_active_grid = nullptr;
const TileGridConfig* g_build_grid = nullptr;
std::unordered_map<std::string, std::string> g_weather_payload_cache;
std::unordered_map<std::string, std::string> g_entity_payload_cache;
std::unordered_map<std::string, std::string> g_control_payload_cache;
std::unordered_map<std::string, std::vector<float>> g_history_cache;

bool parseDoubleStrict(const std::string& raw, double& out) {
  if (raw.empty()) return false;
  char* end = nullptr;
  const double v = std::strtod(raw.c_str(), &end);
  if (end == raw.c_str()) return false;
  while (end && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) ++end;
  if (end && *end != '\0') return false;
  if (!std::isfinite(v)) return false;
  out = v;
  return true;
}

bool isUnavailableSensorState(const std::string& raw) {
  String s(raw.c_str());
  s.trim();
  if (!s.length()) return true;
  return s.equalsIgnoreCase("unavailable") || s.equalsIgnoreCase("unknown") ||
         s.equalsIgnoreCase("none") || s.equalsIgnoreCase("null");
}

std::string formatSensorValue(const std::string& raw, uint8_t decimals) {
  if (isUnavailableSensorState(raw)) return "--";
  double num = 0.0;
  if (decimals != 0xFF && parseDoubleStrict(raw, num)) {
    const uint8_t d = std::min<uint8_t>(decimals, 4);
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.*f", static_cast<int>(d), num);
    return std::string(buf);
  }
  return raw;
}

String weatherIconFromCondition(const String& cond) {
  if (cond.equalsIgnoreCase("sunny") || cond.equalsIgnoreCase("clear-night")) {
    return cond.equalsIgnoreCase("clear-night") ? "weather-night" : "weather-sunny";
  }
  if (cond.equalsIgnoreCase("partlycloudy")) return "weather-partly-cloudy";
  if (cond.equalsIgnoreCase("cloudy")) return "weather-cloudy";
  if (cond.equalsIgnoreCase("rainy")) return "weather-rainy";
  if (cond.equalsIgnoreCase("pouring")) return "weather-pouring";
  if (cond.equalsIgnoreCase("lightning") || cond.equalsIgnoreCase("lightning-rainy")) {
    return "weather-lightning-rainy";
  }
  if (cond.equalsIgnoreCase("snowy") || cond.equalsIgnoreCase("snowy-rainy")) {
    return "weather-snowy";
  }
  if (cond.equalsIgnoreCase("fog")) return "weather-fog";
  if (cond.equalsIgnoreCase("windy") || cond.equalsIgnoreCase("windy-variant")) {
    return "weather-windy";
  }
  if (cond.equalsIgnoreCase("hail")) return "weather-hail";
  return "weather-cloudy";
}

void pushUniqueEntity(std::vector<std::string>& list, const std::string& ent) {
  if (ent.empty()) return;
  if (std::find(list.begin(), list.end(), ent) == list.end()) {
    list.push_back(ent);
  }
}

void applySensorToSlot(uint8_t index, const Tile& tile, const std::string& payload) {
  if (index >= TILES_PER_GRID) return;
  SensorTileWidgets& w = g_linux_tab0_sensors[index];
  if (!w.value_label && !w.gauge && !w.chart && !w.look) return;

  double num = 0.0;
  const bool has_num = parseDoubleStrict(payload, num);
  std::string effective_payload = payload;
  if (has_num && sensorInvertSign(tile)) {
    num = (num == 0.0) ? 0.0 : -num;
    char nbuf[48];
    std::snprintf(nbuf, sizeof(nbuf), "%.6g", num);
    effective_payload = nbuf;
  }

  const std::string formatted = formatSensorValue(effective_payload, tile.sensor_decimals);
  String unit;
  if (formatted != "--") {
    unit = tile.sensor_unit;
    if (!unit.length()) {
      unit = haBridgeConfig.findSensorUnit(tile.sensor_entity);
    }
    unit.trim();
  }
  if (w.value_label) {
    value_unit::show(w.value_label, w.unit_label, String(formatted.c_str()), unit);
  }
  if (has_num) {
    if (w.gauge && w.gauge_max > w.gauge_min) {
      const double ratio = (num - w.gauge_min) / (w.gauge_max - w.gauge_min);
      const double clamped = std::max(0.0, std::min(1.0, ratio));
      lv_arc_set_value(w.gauge, static_cast<int32_t>(std::lround(clamped * GAUGE_ARC_STEPS)));
    }
  }
  if (w.look) {
    sensor_look_view::set_value(w.look, has_num ? static_cast<float>(num) : NAN);
  }

  // Apply per-tile icon colors, rule colors, chart line tint, sensor look color,
  // and "From icon" card fill — mirroring tile_renderer.cpp:5521-5538.
  if (w.icon_label) {
    if (tile.icon_colors.length()) {
      tile_icon_color_rules::apply(w.icon_label, tile.icon_colors.c_str(),
                                   formatted != "--", effective_payload.c_str(), nullptr,
                                   lv_color_hex(ui_theme::text()));
    }
    if (lv_obj_t* card = tile_surface::card_of(w.icon_label)) {
      tile_icon_source::refresh_card(card, tile);
    }
    // When a sensor tile uses an explicitly dark/muted icon color (e.g. an
    // inactive fallback below highlight rules), dim the value text too so the
    // tile recedes visually until a highlight rule matches. Use the un-lifted
    // color from tile_icon_colors because tile_icon_disc brightens dark icons
    // for disc contrast.
    if (w.value_label) {
      lv_opa_t text_opa = LV_OPA_COVER;
      if (tile.icon_colors.length()) {
        const uint32_t rgb = tile_icon_colors::state_icon_color(
            tile.icon_colors.c_str(), formatted != "--", effective_payload.c_str(), nullptr,
            ui_theme::text());
        const uint8_t r = static_cast<uint8_t>((rgb >> 16) & 0xFFu);
        const uint8_t g = static_cast<uint8_t>((rgb >> 8) & 0xFFu);
        const uint8_t b = static_cast<uint8_t>(rgb & 0xFFu);
        if (r <= 0x55u && g <= 0x55u && b <= 0x55u) {
          text_opa = LV_OPA_30;
        }
      }
      lv_obj_set_style_text_opa(w.value_label, text_opa, LV_PART_MAIN);
      if (w.unit_label) {
        lv_obj_set_style_text_opa(w.unit_label, text_opa, LV_PART_MAIN);
      }
    }
    if (w.look) {
      sensor_look_view::sync_color(w.look);
    }
    if (w.chart && w.series &&
        !lv_color_eq(lv_chart_get_series_color(w.chart, w.series),
                     lv_obj_get_style_text_color(w.icon_label, LV_PART_MAIN))) {
      lv_obj_invalidate(w.chart);
    }
  }
}

void applyHistoryToSlot(uint8_t index, const std::vector<float>& raw_values) {
  if (index >= TILES_PER_GRID) return;
  SensorTileWidgets& w = g_linux_tab0_sensors[index];
  if (!w.chart || !w.series) return;

  if (raw_values.empty()) {
    lv_chart_set_point_count(w.chart, 1);
    lv_chart_set_value_by_id(w.chart, w.series, 0, LV_CHART_POINT_NONE);
    lv_chart_refresh(w.chart);
    return;
  }

  std::vector<float> values = raw_values;
  if (g_active_grid && sensorInvertSign(g_active_grid->tiles[index])) {
    for (float& v : values) {
      if (std::isfinite(v)) v = (v == 0.0f) ? 0.0f : -v;
    }
  }
  size_t first_valid = values.size();
  for (size_t j = 0; j < values.size(); ++j) {
    if (std::isfinite(values[j])) {
      first_valid = j;
      break;
    }
  }
  if (first_valid < values.size()) {
    float last = values[first_valid];
    for (size_t j = 0; j < first_valid; ++j) values[j] = last;
    for (size_t j = first_valid + 1; j < values.size(); ++j) {
      if (!std::isfinite(values[j])) values[j] = last;
      else last = values[j];
    }
  }

  const int32_t graph_w = lv_obj_get_content_width(w.chart);
  const size_t target = graph_w > 8 ? static_cast<size_t>(graph_w / 4) : 96;
  if (values.size() > target && target >= 2) {
    std::vector<float> reduced(target);
    for (size_t j = 0; j < target; ++j) {
      const size_t from = j * values.size() / target;
      const size_t to = std::max(from + 1, (j + 1) * values.size() / target);
      float sum = 0.0f;
      size_t valid = 0;
      for (size_t k = from; k < to; ++k) {
        if (!std::isfinite(values[k])) continue;
        sum += values[k];
        ++valid;
      }
      reduced[j] = valid ? (sum / static_cast<float>(valid)) : NAN;
    }
    values.swap(reduced);
  }

  float min_v = 0.0f, max_v = 0.0f;
  bool has_range = false;
  if (w.look && w.gauge_max > w.gauge_min) {
    // Combined bar + graph mode: lock graph Y-axis to the bar's exact min..max scale.
    min_v = w.gauge_min;
    max_v = w.gauge_max;
    has_range = true;
  } else {
    for (float v : values) {
      if (!std::isfinite(v)) continue;
      if (!has_range) {
        min_v = max_v = v;
        has_range = true;
      } else {
        if (v < min_v) min_v = v;
        if (v > max_v) max_v = v;
      }
    }
  }

  int scale = 1;
  if (has_range) {
    const float span = max_v - min_v;
    if (span <= 10.0f) scale = 100;
    else if (span <= 100.0f) scale = 10;
    const float max_abs = std::max(std::fabs(min_v), std::fabs(max_v));
    while (scale > 1 && (max_abs * scale) > 30000.0f) scale /= 10;
  }

  lv_chart_set_point_count(w.chart, static_cast<uint16_t>(values.size()));
  for (size_t j = 0; j < values.size(); ++j) {
    if (!std::isfinite(values[j])) {
      lv_chart_set_value_by_id(w.chart, w.series, static_cast<uint16_t>(j), LV_CHART_POINT_NONE);
    } else {
      lv_chart_set_value_by_id(w.chart, w.series, static_cast<uint16_t>(j),
                               static_cast<int32_t>(std::lround(values[j] * scale)));
    }
  }

  if (has_range) {
    if (min_v == max_v) {
      min_v -= 1.0f;
      max_v += 1.0f;
    }
    lv_chart_set_range(w.chart, LV_CHART_AXIS_PRIMARY_Y,
                       static_cast<int32_t>(std::floor(min_v * scale)),
                       static_cast<int32_t>(std::ceil(max_v * scale)));
  }
  lv_chart_refresh(w.chart);
}

const char* activeLanguageCode() {
  const DeviceConfig& cfg = configManager.getConfig();
  return cfg.language[0] != '\0' ? cfg.language : "de";
}

String weatherConditionDisplay(const String& cond) {
  return i18n::weather_condition_label(activeLanguageCode(), cond);
}

String weekdayLabelFromIso(const char* iso, uint8_t index) {
  const char* lang = activeLanguageCode();
  if (index == 0) return String(i18n::weather_today_label(lang));
  if (iso && iso[0] != '\0') {
    const String wd = i18n::weather_weekday_short(lang, String(iso));
    if (wd.length()) return wd;
  }
  return String("--");
}

void positionWeatherValueUnit(lv_obj_t* val_label, lv_obj_t* unit_label,
                              lv_coord_t center_x, lv_coord_t y, lv_coord_t wrap_w) {
  if (!val_label || !unit_label) return;
  lv_obj_update_layout(val_label);
  lv_obj_update_layout(unit_label);
  const lv_coord_t val_w = lv_obj_get_width(val_label);
  const lv_coord_t unit_w = lv_obj_get_width(unit_label);
  const lv_coord_t total_w = val_w + unit_w;
  lv_coord_t x = center_x - (total_w / 2);
  if (x < 0) x = 0;
  if (x + total_w > wrap_w) x = wrap_w - total_w;
  lv_obj_set_pos(val_label, x, y);
  lv_obj_set_pos(unit_label, x + val_w, y + weather_tile::kUnitYOffset);
}

void applyWeatherToSlot(uint8_t index, const Tile& tile, const std::string& payload) {
  if (index >= TILES_PER_GRID) return;
  if (hometiles_linux::hasWeatherDetailSlot(index)) {
    hometiles_linux::applyWeatherDetailPayload(index, tile, payload);
    return;
  }
  WeatherTileWidgets& w = g_linux_tab0_weather[index];
  if (!w.icon_label && !w.temp_label && !w.condition_label) return;

  JsonDocument doc;
  if (deserializeJson(doc, payload) != DeserializationError::Ok) return;

  String cond = doc["state"] | doc["condition"] | "";
  String icon_name = doc["icon"] | "";
  if (!icon_name.length() && cond.length()) {
    icon_name = weatherIconFromCondition(cond);
  }
  const bool colored = weatherColoredIcons(tile);

  if (w.icon_label) {
    if (icon_name.length() || cond.length()) {
      const lv_image_dsc_t* pack_dsc =
          icon_name.length() ? hometiles_linux::WeatherIconPacks::instance().findIcon(icon_name.c_str()) : nullptr;
      if (!pack_dsc && cond.length()) {
        pack_dsc = hometiles_linux::WeatherIconPacks::instance().findIcon(cond.c_str());
      }
      if (pack_dsc) {
        lv_obj_t*& img = g_linux_weather_pack_imgs[index];
        if (!img) {
          img = lv_image_create(lv_obj_get_parent(w.icon_label));
          lv_obj_set_size(img, 48, 48);
          lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
          lv_obj_add_flag(img, LV_OBJ_FLAG_EVENT_BUBBLE);
        }
        lv_label_set_text(w.icon_label, "");
        tile_icon_disc::set_icon_hidden(w.icon_label, false);
        lv_image_set_src(img, pack_dsc);
        lv_obj_t* anchor = tile_icon_disc::disc_of(w.icon_label);
        lv_obj_align_to(img, anchor ? anchor : w.icon_label, LV_ALIGN_CENTER, 0, 0);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_HIDDEN);
        hometiles_linux::weather_anim::attach(
            lv_obj_get_parent(w.icon_label), anchor ? anchor : w.icon_label, img,
            icon_name.c_str(), cond.c_str());
      } else {
        if (g_linux_weather_pack_imgs[index]) {
          lv_obj_add_flag(g_linux_weather_pack_imgs[index], LV_OBJ_FLAG_HIDDEN);
        }
        const String glyph = weather_icons::text(
            icon_name, colored ? weather_icons::Style::Colored : weather_icons::Style::Outline);
        if (glyph.length()) {
          lv_label_set_text(w.icon_label, glyph.c_str());
          const uint32_t tint = colored ? weather_icons::tint(icon_name) : ui_theme::icon();
          tile_icon_disc::set_icon_color(w.icon_label, lv_color_hex(tint ? tint : ui_theme::text()));
          tile_icon_disc::set_icon_hidden(w.icon_label, false);
        }
        lv_obj_t* anchor = tile_icon_disc::disc_of(w.icon_label);
        hometiles_linux::weather_anim::attach(
            lv_obj_get_parent(w.icon_label), anchor ? anchor : w.icon_label, nullptr,
            icon_name.c_str(), cond.c_str());
      }
    }
  }

  String unit = doc["units"]["temperature"] | doc["temperature_unit"] | "°C";
  if (w.temp_label && !doc["temperature"].isNull()) {
    const float temp = doc["temperature"].as<float>();
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f%s", static_cast<double>(temp), unit.c_str());
    lv_label_set_text(w.temp_label, buf);
    lv_obj_clear_flag(w.temp_label, LV_OBJ_FLAG_HIDDEN);
  }

  String cond_disp = weatherConditionDisplay(cond);
  if (!w.forecast[0].day_label) {
    const std::string summary = hometiles_linux::weatherDetailEnrichedSummary(tile.sensor_entity);
    if (!summary.empty()) {
      cond_disp = String(summary.c_str());
    }
  }
  if (w.condition_label && cond_disp.length()) {
    lv_label_set_text(w.condition_label, cond_disp.c_str());
    lv_obj_clear_flag(w.condition_label, LV_OBJ_FLAG_HIDDEN);
  }
  if (w.condition_sep_label && cond_disp.length()) {
    lv_label_set_text(w.condition_sep_label, "|");
    lv_obj_clear_flag(w.condition_sep_label, LV_OBJ_FLAG_HIDDEN);
  }
  if (w.location_label) {
    lv_obj_clear_flag(w.location_label, LV_OBJ_FLAG_HIDDEN);
  }
  if (g_linux_weather_summary_labels[index]) {
    lv_obj_add_flag(g_linux_weather_summary_labels[index], LV_OBJ_FLAG_HIDDEN);
  }

  JsonArrayConst fc = doc["forecast"].as<JsonArrayConst>();
  if (!fc.isNull()) {
    uint8_t fi = 0;
    for (JsonVariantConst item : fc) {
      if (fi >= WEATHER_FORECAST_MAX) break;
      WeatherForecastWidgets& fw = w.forecast[fi];
      if (!fw.day_label && !fw.temp_label && !fw.temp_high_label) {
        ++fi;
        continue;
      }
      if (fw.day_label) {
        const char* day_raw = item["day"] | "";
        const char* dt = item["datetime"] | item["date"] | "";
        const String day_txt =
            (day_raw[0] != '\0' && fi > 0) ? String(day_raw) : weekdayLabelFromIso(dt, fi);
        lv_label_set_text(fw.day_label, day_txt.c_str());
        lv_obj_set_style_text_color(fw.day_label, lv_color_hex(ui_theme::text()), 0);
        lv_obj_clear_flag(fw.day_label, LV_OBJ_FLAG_HIDDEN);
      }
      if (fw.sep_label) {
        lv_obj_add_flag(fw.sep_label, LV_OBJ_FLAG_HIDDEN);
      }
      if (fw.icon_label) {
        String ficon = item["icon"] | "";
        if (!ficon.length()) {
          String fcond = item["condition"] | "";
          if (fcond.length()) ficon = weatherIconFromCondition(fcond);
        }
        if (ficon.length()) {
          const String glyph = weather_icons::text(
              ficon, colored ? weather_icons::Style::Colored : weather_icons::Style::Outline);
          if (glyph.length()) {
            lv_label_set_text(fw.icon_label, glyph.c_str());
            lv_obj_set_style_text_color(fw.icon_label, lv_color_hex(ui_theme::text()), 0);
            lv_obj_clear_flag(fw.icon_label, LV_OBJ_FLAG_HIDDEN);
          }
        }
      }
      const bool has_hi = !item["temperature"].isNull();
      const JsonVariantConst lo_var = !item["templow"].isNull() ? item["templow"] : item["low"];
      const bool has_lo = !lo_var.isNull();
      const lv_coord_t kColContentW = WEATHER_FORECAST_COL_W - (2 * tile_layout::scale_480(20));
      const lv_coord_t kColCenterX = kColContentW / 2;
      if (fw.temp_high_label && has_hi) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%.0f", item["temperature"].as<double>());
        lv_label_set_text(fw.temp_high_label, buf);
        lv_obj_set_style_text_color(fw.temp_high_label, lv_color_hex(ui_theme::text()), 0);
        if (fw.temp_high_unit_label) {
          lv_label_set_text(fw.temp_high_unit_label, "°");
          lv_obj_set_style_text_color(fw.temp_high_unit_label, lv_color_hex(ui_theme::text()), 0);
          positionWeatherValueUnit(fw.temp_high_label, fw.temp_high_unit_label,
                                   kColCenterX, weather_tile::kForecastTempTop, kColContentW);
          lv_obj_clear_flag(fw.temp_high_unit_label, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_clear_flag(fw.temp_high_label, LV_OBJ_FLAG_HIDDEN);
      }
      if (fw.temp_low_label && has_lo) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%.0f", lo_var.as<double>());
        lv_label_set_text(fw.temp_low_label, buf);
        lv_obj_set_style_text_color(fw.temp_low_label, lv_color_hex(ui_theme::text_secondary()), 0);
        if (fw.temp_low_unit_label) {
          lv_label_set_text(fw.temp_low_unit_label, "°");
          lv_obj_set_style_text_color(fw.temp_low_unit_label,
                                      lv_color_hex(ui_theme::text_secondary()), 0);
          positionWeatherValueUnit(fw.temp_low_label, fw.temp_low_unit_label,
                                   kColCenterX, weather_tile::kForecastLowTop, kColContentW);
          lv_obj_clear_flag(fw.temp_low_unit_label, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_clear_flag(fw.temp_low_label, LV_OBJ_FLAG_HIDDEN);
      }
      if (fw.temp_label && has_hi) {
        char buf[24];
        if (has_lo) {
          std::snprintf(buf, sizeof(buf), "%.0f°\n%.0f°",
                        item["temperature"].as<double>(), lo_var.as<double>());
        } else {
          std::snprintf(buf, sizeof(buf), "%.0f°", item["temperature"].as<double>());
        }
        lv_label_set_text(fw.temp_label, buf);
        lv_obj_set_style_text_color(fw.temp_label, lv_color_hex(ui_theme::text()), 0);
        lv_obj_clear_flag(fw.temp_label, LV_OBJ_FLAG_HIDDEN);
      }
      ++fi;
    }
  }
}
}  // namespace

SensorTileWidgets* g_tab0_sensors = g_linux_tab0_sensors.data();
SensorTileWidgets* g_tab1_sensors = nullptr;
SensorTileWidgets* g_tab2_sensors = nullptr;
SensorTileWidgets* g_screensaver_sensors = nullptr;

WeatherTileWidgets* g_tab0_weather = g_linux_tab0_weather.data();
WeatherTileWidgets* g_tab1_weather = nullptr;
WeatherTileWidgets* g_tab2_weather = nullptr;

namespace hometiles_linux {

void setFolderSwitchCallback(std::function<void(uint16_t folder_id)> cb) {
  g_folder_switch_cb = std::move(cb);
}

void setSettingsAccessCallback(std::function<void()> cb) {
  g_settings_access_cb = std::move(cb);
}

void setBridgePublishCallback(std::function<void(const std::string& topic, const std::string& payload)> cb) {
  g_bridge_publish_cb = std::move(cb);
}

void setBridgeSubscribeCallback(std::function<void(const std::string& topic)> cb) {
  g_bridge_subscribe_cb = std::move(cb);
}

void resetTileWidgetSlots(const TileGridConfig* active_grid) {
  g_active_grid = active_grid;
  g_build_grid = active_grid;
  g_linux_tab0_sensors.assign(TILES_PER_GRID, SensorTileWidgets{});
  g_linux_tab0_weather.assign(TILES_PER_GRID, WeatherTileWidgets{});
  g_linux_weather_pack_imgs.assign(TILES_PER_GRID, nullptr);
  g_linux_weather_summary_labels.assign(TILES_PER_GRID, nullptr);
  g_linux_tab0_switches.assign(TILES_PER_GRID, SwitchTileWidgets{});
  g_linux_tab0_switch_states.assign(TILES_PER_GRID, SwitchState{});
  g_linux_tab0_climate.assign(TILES_PER_GRID, ClimateTileWidgets{});
  g_linux_tab0_climate_states.assign(TILES_PER_GRID, ClimateState{});
  g_linux_tab0_media.assign(TILES_PER_GRID, MediaTileWidgets{});
  binary_sensor_init_storage();
  reset_binary_sensor_widgets(GridType::TAB0);
  reset_cover_widgets(GridType::TAB0);
  resetWeatherDetailSlots();
  g_tab0_sensors = g_linux_tab0_sensors.data();
  g_tab0_weather = g_linux_tab0_weather.data();
}

static void updateClimateTileSlot(GridType grid_type, uint8_t grid_index, const char* payload);

void applySensorStateUpdate(const std::string& entity_id, const std::string& payload) {
  if (entity_id.empty()) return;
  g_entity_payload_cache[entity_id] = payload;
  haBridgeConfig.updateSensorValue(String(entity_id.c_str()), String(payload.c_str()));
  power_flow_entity_changed(entity_id.c_str());
  buffer_tank_entity_changed(entity_id.c_str(), payload.c_str());
  dual_graph_tile::on_state(entity_id.c_str(), payload.c_str());

  const String unit = haBridgeConfig.findSensorUnit(String(entity_id.c_str()));
  queue_sensor_popup_value(entity_id.c_str(), payload.c_str(), unit.c_str());
  queue_weather_popup_sensor_refresh(entity_id.c_str());

  if (!g_active_grid) return;
  for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& tile = g_active_grid->tiles[i];
    if (tile.sensor_entity.equalsIgnoreCase(entity_id.c_str())) {
      if (tile.type == TILE_SENSOR || tile.type == TILE_ENERGY) {
        applySensorToSlot(i, tile, payload);
      } else if (tile.type == TILE_BINARY_SENSOR) {
        queue_binary_sensor_tile_update(GridType::TAB0, i, payload.c_str());
      } else if (tile.type == TILE_SWITCH) {
        update_switch_tile_state(GridType::TAB0, i, payload.c_str());
      } else if (tile.type == TILE_CLIMATE) {
        updateClimateTileSlot(GridType::TAB0, i, payload.c_str());
      } else if (tile.type == TILE_COVER) {
        queue_cover_tile_update(GridType::TAB0, i, payload.c_str());
      } else if (tile.type == TILE_MEDIA) {
        update_media_tile_state(GridType::TAB0, i, payload.c_str());
      }
    }
    // Also refresh tiles whose icon-color rules observe this entity (src rules <other_entity>).
    const String rule_ent = tile_icon_source::rule_entity(tile);
    if (rule_ent.length() && rule_ent.equalsIgnoreCase(entity_id.c_str())) {
      lv_obj_t* icon = nullptr;
      if (tile.type == TILE_SENSOR || tile.type == TILE_ENERGY) {
        icon = g_linux_tab0_sensors[i].icon_label;
      } else if (tile.type == TILE_SWITCH) {
        icon = g_linux_tab0_switches[i].icon_label;
      } else if (tile.type == TILE_CLIMATE) {
        icon = g_linux_tab0_climate[i].icon_label;
      } else if (tile.type == TILE_COVER) {
        icon = g_linux_tab0_covers[i].icon_label;
      } else if (tile.type == TILE_MEDIA) {
        icon = g_linux_tab0_media[i].icon_label;
      } else if (tile.type == TILE_WEATHER) {
        icon = g_linux_tab0_weather[i].icon_label;
      }
      if (icon) {
        if (lv_obj_t* card = tile_surface::card_of(icon)) {
          tile_icon_source::refresh_card(card, tile);
        }
        if ((tile.type == TILE_SENSOR || tile.type == TILE_ENERGY) && g_linux_tab0_sensors[i].look) {
          sensor_look_view::sync_color(g_linux_tab0_sensors[i].look);
        }
        if (tile.type == TILE_SENSOR && g_linux_tab0_sensors[i].chart) {
          lv_obj_invalidate(g_linux_tab0_sensors[i].chart);
        }
      }
    }
  }
}

void applyEditableControlUpdate(const std::string& entity_id, const std::string& payload) {
  if (entity_id.empty() || payload.empty()) return;
  g_control_payload_cache[entity_id] = payload;
  queue_editable_value(String(entity_id.c_str()), payload.c_str());
}

void applyWeatherStateUpdate(const std::string& entity_id, const std::string& payload) {
  if (entity_id.empty() || payload.empty()) return;
  g_weather_payload_cache[entity_id] = payload;
  queue_weather_popup_payload(entity_id.c_str(), payload.c_str());

  if (!g_active_grid) return;
  for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& tile = g_active_grid->tiles[i];
    if (tile.type == TILE_WEATHER &&
        tile.sensor_entity.equalsIgnoreCase(entity_id.c_str())) {
      applyWeatherToSlot(i, tile, payload);
    }
  }
}

void refreshSimpleWeatherEnrichment() {
  if (!g_active_grid) return;
  for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& tile = g_active_grid->tiles[i];
    if (tile.type == TILE_WEATHER && !hometiles_linux::hasWeatherDetailSlot(i) &&
        tile.sensor_entity.length()) {
      auto it = g_weather_payload_cache.find(std::string(tile.sensor_entity.c_str()));
      if (it != g_weather_payload_cache.end()) {
        applyWeatherToSlot(i, tile, it->second);
      }
    }
  }
}

void applyHistoryResponse(const std::string& payload) {
  if (payload.empty()) return;
  JsonDocument doc;
  if (deserializeJson(doc, payload) != DeserializationError::Ok) return;
  const char* ent = doc["entity_id"] | "";
  if (!ent[0]) return;

  // Forward full history response to the Sensor popup (24h / 7d / 30d graph & stats).
  queue_sensor_popup_history(ent, payload.c_str(), payload.size());
  JsonArrayConst arr = doc["values"].is<JsonArrayConst>()
                           ? doc["values"].as<JsonArrayConst>()
                           : doc["points"].as<JsonArrayConst>();
  if (arr.isNull()) return;

  std::vector<float> values;
  values.reserve(arr.size());
  for (JsonVariantConst item : arr) {
    if (item.isNull()) {
      values.push_back(NAN);
    } else if (item.is<float>() || item.is<double>() || item.is<int>()) {
      const float v = item.as<float>();
      values.push_back(std::isfinite(v) ? v : NAN);
    } else if (item.is<const char*>()) {
      double d = 0.0;
      values.push_back(parseDoubleStrict(item.as<const char*>(), d) ? static_cast<float>(d) : NAN);
    } else {
      values.push_back(NAN);
    }
  }

  const std::string entity_id(ent);
  g_history_cache[entity_id] = values;
  size_t finite_cnt = 0;
  for (float v : values) {
    if (std::isfinite(v)) ++finite_cnt;
  }
  std::printf("[TileGraph] History received for %s (%zu points, %zu finite)\n",
              ent, values.size(), finite_cnt);

  dual_graph_tile::on_history(ent, values);
  energy_chart_tile::on_history(ent, values);
  power_flow_on_history(ent, values);

  if (!g_active_grid) return;
  for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& tile = g_active_grid->tiles[i];
    if (tile.type == TILE_SENSOR && tile.sensor_entity.equalsIgnoreCase(ent)) {
      applyHistoryToSlot(i, values);
    }
  }
}

void refreshActiveTilesFromCache() {
  if (!g_active_grid) return;
  for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& tile = g_active_grid->tiles[i];
    if ((tile.type == TILE_SENSOR || tile.type == TILE_ENERGY) && tile.sensor_entity.length()) {
      const String cached = haBridgeConfig.findSensorInitialValue(tile.sensor_entity);
      if (cached.length()) {
        applySensorToSlot(i, tile, std::string(cached.c_str()));
      }
      if (tile.type == TILE_SENSOR) {
        auto hit = g_history_cache.find(std::string(tile.sensor_entity.c_str()));
        if (hit != g_history_cache.end()) {
          applyHistoryToSlot(i, hit->second);
        }
      } else if (tile.type == TILE_ENERGY) {
        EnergyEntryData entry;
        if (energy_find_entry(tile.sensor_entity, "day", entry)) {
          char vbuf[32];
          std::snprintf(vbuf, sizeof(vbuf), entry.is_cost ? "%.2f" : "%.3f",
                        static_cast<double>(entry.total));
          applySensorToSlot(i, tile, std::string(vbuf));
          energy_tile_bars_update(entry);
        }
      }
    } else if (tile.type == TILE_WEATHER && tile.sensor_entity.length()) {
      auto it = g_weather_payload_cache.find(std::string(tile.sensor_entity.c_str()));
      if (it != g_weather_payload_cache.end()) {
        applyWeatherToSlot(i, tile, it->second);
      }
    } else if (tileTypeIsEditableValue(tile.type) && tile.sensor_entity.length()) {
      auto it = g_control_payload_cache.find(std::string(tile.sensor_entity.c_str()));
      if (it != g_control_payload_cache.end()) {
        queue_editable_value(tile.sensor_entity, it->second.c_str());
      } else {
        refresh_editable_tile(GridType::TAB0, i);
      }
    } else if (tile.sensor_entity.length()) {
      auto it = g_entity_payload_cache.find(std::string(tile.sensor_entity.c_str()));
      if (it != g_entity_payload_cache.end()) {
        if (tile.type == TILE_BINARY_SENSOR) {
          queue_binary_sensor_tile_update(GridType::TAB0, i, it->second.c_str());
        } else if (tile.type == TILE_SWITCH) {
          update_switch_tile_state(GridType::TAB0, i, it->second.c_str());
        } else if (tile.type == TILE_CLIMATE) {
          updateClimateTileSlot(GridType::TAB0, i, it->second.c_str());
        } else if (tile.type == TILE_COVER) {
          queue_cover_tile_update(GridType::TAB0, i, it->second.c_str());
        } else if (tile.type == TILE_MEDIA) {
          update_media_tile_state(GridType::TAB0, i, it->second.c_str());
        }
      }
    }
  }
}

void collectGraphEntities(const TileGridConfig& grid, std::vector<std::string>& out) {
  for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& tile = grid.tiles[i];
    if (tile.type == TILE_SENSOR &&
        (tile.sensor_display_mode == 2 || tile.sensor_display_mode == 15) &&
        tile.sensor_entity.length()) {
      pushUniqueEntity(out, std::string(tile.sensor_entity.c_str()));
    } else if (tile.type == TILE_DUAL_GRAPH) {
      if (tile.sensor_entity.length()) {
        pushUniqueEntity(out, std::string(tile.sensor_entity.c_str()));
      }
      const String s2 = flowEntityAt(tile.flow_entities, 0);
      if (s2.length()) {
        pushUniqueEntity(out, std::string(s2.c_str()));
      }
    } else if (tile.type == TILE_ENERGY_CHART) {
      for (size_t k = 0; k < 3; ++k) {
        const String ent = flowEntityAt(tile.flow_entities, k);
        if (ent.length()) {
          pushUniqueEntity(out, std::string(ent.c_str()));
        }
      }
    } else if (tile.type == TILE_POWER_FLOW && powerFlowOption(tile, kFlowExtendedBit)) {
      for (size_t k = 7; k <= 10; ++k) {
        const String ent = flowEntityAt(tile.flow_entities, k);
        if (ent.length()) {
          pushUniqueEntity(out, std::string(ent.c_str()));
        }
      }
    }
  }
}

void collectGridEntities(const TileGridConfig& grid,
                         std::vector<std::string>& sensor_entities,
                         std::vector<std::string>& weather_entities,
                         std::vector<std::string>* control_entities,
                         std::vector<std::string>* media_entities) {
  for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& tile = grid.tiles[i];
    if ((tile.type == TILE_SENSOR || tile.type == TILE_ENERGY ||
         tile.type == TILE_BINARY_SENSOR || tile.type == TILE_SWITCH ||
         tile.type == TILE_CLIMATE || tile.type == TILE_COVER) &&
        tile.sensor_entity.length()) {
      pushUniqueEntity(sensor_entities, std::string(tile.sensor_entity.c_str()));
      if (tile.type == TILE_SENSOR && tile.flow_entities.length()) {
        pushUniqueEntity(sensor_entities, std::string(tile.flow_entities.c_str()));
      }
    } else if (tile.type == TILE_MEDIA && tile.sensor_entity.length()) {
      pushUniqueEntity(sensor_entities, std::string(tile.sensor_entity.c_str()));
      if (tile.type == TILE_SENSOR && tile.flow_entities.length()) {
        pushUniqueEntity(sensor_entities, std::string(tile.flow_entities.c_str()));
      }
      if (media_entities) {
        pushUniqueEntity(*media_entities, std::string(tile.sensor_entity.c_str()));
      }
    } else if (tileTypeIsEditableValue(tile.type) && tile.sensor_entity.length()) {
      if (control_entities) {
        pushUniqueEntity(*control_entities, std::string(tile.sensor_entity.c_str()));
      }
    } else if (tile.type == TILE_WEATHER && tile.sensor_entity.length()) {
      pushUniqueEntity(weather_entities, std::string(tile.sensor_entity.c_str()));
      if (tile.weather_temperature_sensor.length()) {
        pushUniqueEntity(sensor_entities, std::string(tile.weather_temperature_sensor.c_str()));
      }
      if (tile.weather_humidity_sensor.length()) {
        pushUniqueEntity(sensor_entities, std::string(tile.weather_humidity_sensor.c_str()));
      }
    } else if ((tile.type == TILE_POWER_FLOW || tile.type == TILE_BUFFER_TANK ||
                tile.type == TILE_DUAL_GRAPH || tile.type == TILE_ENERGY_CHART) &&
               (tile.flow_entities.length() || tile.sensor_entity.length())) {
      if ((tile.type == TILE_BUFFER_TANK || tile.type == TILE_DUAL_GRAPH) && tile.sensor_entity.length()) {
        pushUniqueEntity(sensor_entities, std::string(tile.sensor_entity.c_str()));
      if (tile.type == TILE_SENSOR && tile.flow_entities.length()) {
        pushUniqueEntity(sensor_entities, std::string(tile.flow_entities.c_str()));
      }
      }
      const std::string raw(tile.flow_entities.c_str());
      size_t start = 0;
      while (start <= raw.size()) {
        const size_t nl = raw.find('\n', start);
        std::string line = (nl == std::string::npos) ? raw.substr(start) : raw.substr(start, nl - start);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        while (!line.empty() && line.front() == ' ') line.erase(line.begin());
        if (!line.empty() && line.find('.') != std::string::npos) {
          pushUniqueEntity(sensor_entities, line);
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
      }
    }
    const String rule_ent = tile_icon_source::rule_entity(tile);
    if (rule_ent.length()) {
      pushUniqueEntity(sensor_entities, std::string(rule_ent.c_str()));
    }
  }
}

bool getCachedEntityPayload(const char* entity_id, std::string& out) {
  if (!entity_id || !*entity_id) return false;
  auto it = g_weather_payload_cache.find(std::string(entity_id));
  if (it != g_weather_payload_cache.end()) {
    out = it->second;
    return true;
  }
  auto eit = g_entity_payload_cache.find(std::string(entity_id));
  if (eit != g_entity_payload_cache.end()) {
    out = eit->second;
    return true;
  }
  const String val = haBridgeConfig.findSensorInitialValue(entity_id);
  if (val.length()) {
    out = std::string(val.c_str());
    return true;
  }
  return false;
}

}  // namespace hometiles_linux

// ============================================================================
// Shared tile renderer helpers
// ============================================================================

SensorTileWidgets* tile_renderer_get_sensor_widgets(GridType grid_type) {
  return (grid_type == GridType::TAB0) ? g_tab0_sensors : nullptr;
}

WeatherTileWidgets* tile_renderer_get_weather_widgets(GridType grid_type) {
  return (grid_type == GridType::TAB0) ? g_tab0_weather : nullptr;
}

SwitchTileWidgets* tile_renderer_get_switch_widgets(GridType grid_type) {
  return (grid_type == GridType::TAB0) ? g_linux_tab0_switches.data() : nullptr;
}

SwitchState* tile_renderer_get_switch_states(GridType grid_type) {
  return (grid_type == GridType::TAB0) ? g_linux_tab0_switch_states.data() : nullptr;
}

ClimateTileWidgets* tile_renderer_get_climate_widgets(GridType grid_type) {
  return (grid_type == GridType::TAB0) ? g_linux_tab0_climate.data() : nullptr;
}

ClimateState* tile_renderer_get_climate_states(GridType grid_type) {
  return (grid_type == GridType::TAB0) ? g_linux_tab0_climate_states.data() : nullptr;
}

CoverTileWidgets* tile_renderer_get_cover_widgets(GridType grid_type) {
  return (grid_type == GridType::TAB0) ? g_linux_tab0_covers.data() : nullptr;
}

CoverState* tile_renderer_get_cover_states(GridType grid_type) {
  return (grid_type == GridType::TAB0) ? g_linux_tab0_cover_states.data() : nullptr;
}

void reset_cover_widgets(GridType grid_type) {
  if (grid_type != GridType::TAB0) return;
  g_linux_tab0_covers.assign(TILES_PER_GRID, CoverTileWidgets{});
  g_linux_tab0_cover_states.assign(TILES_PER_GRID, CoverState{});
}

MediaTileWidgets* tile_renderer_get_media_widgets(GridType grid_type) {
  return (grid_type == GridType::TAB0) ? g_linux_tab0_media.data() : nullptr;
}

void tile_renderer_forget_media_widgets(const MediaCoverRef* ref) {
  if (!ref) return;
  for (auto& w : g_linux_tab0_media) {
    if (w.cover_ref == ref) w.cover_ref = nullptr;
  }
}

String climate_tile_base_icon(const Tile& tile) {
  if (isMdiIconDisabled(tile.icon_name)) return "";
  String icon = normalizeMdiIconName(tile.icon_name);
  if (!icon.length() && tile.sensor_entity.length()) {
    icon = normalizeMdiIconName(haBridgeConfig.findEntityIcon(tile.sensor_entity));
  }
  if (!icon.length()) icon = "thermostat";
  return icon;
}

String climate_visual_icon(const ClimateState& state, const String& base_icon) {
  const char* action = state.hvac_action;
  if (std::strcmp(action, "heating") == 0 || std::strcmp(action, "preheating") == 0) return "fire";
  if (std::strcmp(action, "cooling") == 0) return "snowflake";
  if (std::strcmp(action, "drying") == 0) return "water-percent";
  if (std::strcmp(action, "fan") == 0) return "fan";
  if (std::strcmp(action, "defrosting") == 0) return "snowflake-melt";
  String fallback = base_icon.length() ? base_icon : String("thermostat");
  if (std::strcmp(action, "idle") == 0) {
    if (std::strcmp(state.hvac_mode, "heat") == 0) return "fire";
    if (std::strcmp(state.hvac_mode, "cool") == 0) return "snowflake";
    if (std::strcmp(state.hvac_mode, "dry") == 0) return "water-percent";
    if (std::strcmp(state.hvac_mode, "fan_only") == 0) return "fan";
    if (std::strcmp(state.hvac_mode, "heat_cool") == 0) return "sun-snowflake-variant";
    if (std::strcmp(state.hvac_mode, "auto") == 0) return "thermostat-auto";
  }
  if (std::strcmp(action, "off") == 0 || std::strcmp(state.hvac_mode, "off") == 0 || action[0]) {
    return fallback;
  }
  if (std::strcmp(state.hvac_mode, "heat") == 0) return "fire";
  if (std::strcmp(state.hvac_mode, "cool") == 0) return "snowflake";
  if (std::strcmp(state.hvac_mode, "dry") == 0) return "water-percent";
  if (std::strcmp(state.hvac_mode, "fan_only") == 0) return "fan";
  if (std::strcmp(state.hvac_mode, "heat_cool") == 0) return "sun-snowflake-variant";
  if (std::strcmp(state.hvac_mode, "auto") == 0) return "thermostat-auto";
  return fallback;
}

uint32_t climate_visual_color(const ClimateState& state) {
  if (!state.available) return ui_theme::light() ? ui_theme::icon_unavailable() : ui_theme::icon_inactive();
  return climate_visuals::state_foreground_color(state.hvac_mode, state.hvac_action);
}

bool is_light_entity_id(const String& entity_id) {
  return entity_id.length() >= 6 && entity_id.startsWith("light.");
}

uint32_t switch_state_icon_color(const SwitchState& state) {
  if (!state.available) return ui_theme::icon_unavailable();
  if (state.has_state && !state.is_on) return ui_theme::icon_off();
  uint32_t rgb = state.has_color ? state.color : 0xFFD54F;
  if (state.supports_temperature && !state.supports_color && state.has_color_temp) {
    rgb = lv_color_to_u32(light_color_from_temperature_kelvin(state.color_temp_kelvin)) & 0xFFFFFF;
  }
  return tone_color::ha_light_color(rgb);
}

namespace {
uint32_t fnv1aHash(const char* text) {
  uint32_t h = 2166136261u;
  if (!text) return h;
  while (*text) {
    h ^= static_cast<unsigned char>(*text++);
    h *= 16777619u;
  }
  return h;
}

LightPopupInit buildSwitchPopupInit(GridType grid_type, uint8_t tile_index,
                                    const Tile& tile, const SwitchState& state) {
  LightPopupInit init;
  init.entity_id = tile.sensor_entity;
  init.title = tile.title;
  String icon_name = tile.icon_name;
  bool icon_disabled = isMdiIconDisabled(icon_name);
  icon_name = normalizeMdiIconName(icon_name);
  if (!icon_disabled && !icon_name.length() && tile.sensor_entity.length()) {
    icon_name = normalizeMdiIconName(haBridgeConfig.findEntityIcon(tile.sensor_entity));
  }
  init.icon_name = icon_name;
  init.is_light = is_light_entity_id(tile.sensor_entity);
  init.available = state.available;
  init.keep_icon_white = false;
  init.has_tile_ref = true;
  init.tile_grid = static_cast<uint8_t>(grid_type);
  init.tile_index = tile_index;
  init.has_state = state.has_state;
  init.has_color = state.has_color;
  init.has_brightness = state.has_brightness;
  init.has_color_temp = state.has_color_temp;
  init.has_hs = state.has_hs;
  init.hs_h = state.hs_h;
  init.hs_s = state.hs_s;
  init.color_temp_kelvin = state.color_temp_kelvin;
  init.min_color_temp_kelvin = state.min_color_temp_kelvin;
  init.max_color_temp_kelvin = state.max_color_temp_kelvin;
  if (state.has_state) {
    init.is_on = state.is_on;
  } else if (state.has_brightness) {
    init.is_on = state.brightness_pct > 0;
  } else {
    init.is_on = true;
  }
  if (init.is_light) {
    init.supports_color = state.supports_color;
    init.supports_brightness = state.supports_brightness || state.supports_color;
    init.supports_temperature = state.supports_temperature;
  }
  if (state.has_color) init.color = state.color;
  if (state.has_brightness) {
    init.brightness_pct = state.brightness_pct;
  } else if (state.has_state && !state.is_on) {
    init.brightness_pct = 0;
  } else {
    init.brightness_pct = 100;
  }
  return init;
}

ClimatePopupInit buildClimatePopupInit(GridType grid_type, uint8_t grid_index,
                                       const ClimateState& state) {
  ClimatePopupInit init;
  const Tile* tile = tile_renderer_get_tile_config(grid_type, grid_index);
  if (!tile) return init;
  init.entity_id = tile->sensor_entity;
  init.title = tile->title.length() ? tile->title : haBridgeConfig.findSensorName(tile->sensor_entity);
  if (!init.title.length()) init.title = tile->sensor_entity;
  String configured_icon = normalizeMdiIconName(tile->icon_name);
  init.icon_visible = !isMdiIconDisabled(tile->icon_name);
  init.dynamic_icon = init.icon_visible && !configured_icon.length();
  init.available = state.available;
  init.has_supported_features = state.has_supported_features;
  init.supported_features = state.supported_features;
  init.icon_name = climate_tile_base_icon(*tile);
  init.hvac_mode = state.hvac_mode;
  init.hvac_action = state.hvac_action;
  init.hvac_modes = climateHvacModesCsv(state.hvac_modes_mask);
  init.preset_mode = climatePresetName(state.preset_mode_id);
  init.preset_modes = climatePresetModesCsv(state.preset_modes_mask);
  init.fan_mode = state.fan_mode;
  init.fan_modes = state.fan_modes;
  init.swing_mode = state.swing_mode;
  init.swing_modes = state.swing_modes;
  init.swing_horizontal_mode = state.swing_horizontal_mode;
  init.swing_horizontal_modes = state.swing_horizontal_modes;
  init.temperature_unit = state.temperature_unit;
  init.current_temperature = state.current_temperature;
  init.current_humidity = state.current_humidity;
  init.target_temperature = state.target_temperature;
  init.target_humidity = state.target_humidity;
  init.target_temp_low = state.target_temp_low;
  init.target_temp_high = state.target_temp_high;
  init.min_temp = state.min_temp;
  init.max_temp = state.max_temp;
  init.min_humidity = state.min_humidity;
  init.max_humidity = state.max_humidity;
  init.target_temp_step = state.target_temp_step;
  init.target_humidity_step = state.target_humidity_step;
  init.has_current_temperature = state.has_current_temperature;
  init.has_current_humidity = state.has_current_humidity;
  init.has_target_temperature = state.has_target_temperature;
  init.has_target_humidity = state.has_target_humidity;
  init.has_target_range = state.has_target_range;
  return init;
}

String mediaFirstNonEmpty(const String& a, const String& b = String(),
                          const String& c = String(), const String& d = String()) {
  if (a.length()) return a;
  if (b.length()) return b;
  if (c.length()) return c;
  return d;
}

const char* mediaPlayPauseIcon(const String& state) {
  return state.equalsIgnoreCase("playing") ? "pause" : "play";
}

String mediaEmptyTitleLabel(const String& state) {
  const char* s = media_state_label::text(state);
  return (s && *s) ? String(s) : String("--");
}

bool parseOnOffString(const String& raw, bool& out_on) {
  String s = raw;
  s.trim();
  s.toLowerCase();
  if (s == "on" || s == "true" || s == "1" || s == "open") {
    out_on = true;
    return true;
  }
  if (s == "off" || s == "false" || s == "0" || s == "closed") {
    out_on = false;
    return true;
  }
  return false;
}

bool readJsonFloat(JsonVariantConst v, float& out) {
  if (v.is<float>() || v.is<double>() || v.is<int>()) {
    const float f = v.as<float>();
    if (std::isfinite(f)) {
      out = f;
      return true;
    }
  } else if (v.is<const char*>()) {
    double d = 0.0;
    if (parseDoubleStrict(v.as<const char*>(), d)) {
      out = static_cast<float>(d);
      return true;
    }
  }
  return false;
}

SwitchState parseSwitchPayload(const char* payload) {
  SwitchState out;
  if (!payload) return out;
  String text(payload);
  text.trim();
  if (!text.length()) return out;

  if (!text.startsWith("{")) {
    String low = text;
    low.toLowerCase();
    if (low == "unavailable") {
      out.available = false;
    } else if (low == "unknown") {
      out.unknown = true;
    } else {
      out.has_state = parseOnOffString(text, out.is_on);
    }
    return out;
  }

  JsonDocument doc;
  if (deserializeJson(doc, text) != DeserializationError::Ok) return out;
  JsonObjectConst root = doc.as<JsonObjectConst>();
  if (root["state"].is<const char*>()) {
    String st(root["state"].as<const char*>());
    st.trim();
    st.toLowerCase();
    if (st == "unavailable") {
      out.available = false;
    } else if (st == "unknown") {
      out.unknown = true;
    } else {
      out.has_state = parseOnOffString(st, out.is_on);
    }
  }
  if (root["available"].is<bool>() && !root["available"].as<bool>()) {
    out.available = false;
  }
  if (root["supported_color_modes"].is<JsonArrayConst>()) {
    out.supported_modes_known = true;
    bool has_brightness = false, has_color = false, has_temp = false, has_onoff = false;
    for (JsonVariantConst m : root["supported_color_modes"].as<JsonArrayConst>()) {
      if (!m.is<const char*>()) continue;
      String mode(m.as<const char*>());
      mode.toLowerCase();
      if (mode == "brightness") has_brightness = true;
      else if (mode == "hs" || mode == "rgb" || mode == "xy" || mode == "rgbw" || mode == "rgbww") has_color = true;
      else if (mode == "color_temp") has_temp = true;
      else if (mode == "onoff") has_onoff = true;
    }
    out.supports_brightness = has_brightness || has_color || has_temp;
    out.supports_color = has_color;
    out.supports_temperature = has_temp;
    out.supported_onoff_only = has_onoff && !has_brightness && !has_color && !has_temp;
  }
  float f = 0.0f;
  if (readJsonFloat(root["brightness_pct"], f)) {
    out.has_brightness = true;
    out.brightness_pct = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(f)), 0, 100));
    if (!out.supported_modes_known) out.supports_brightness = true;
  } else if (readJsonFloat(root["brightness"], f)) {
    out.has_brightness = true;
    out.brightness_pct = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround((f * 100.0f) / 255.0f)), 0, 100));
    if (!out.supported_modes_known) out.supports_brightness = true;
  }
  if (root["rgb_color"].is<JsonArrayConst>()) {
    JsonArrayConst arr = root["rgb_color"].as<JsonArrayConst>();
    if (arr.size() >= 3) {
      const uint32_t r = static_cast<uint32_t>(std::clamp<int>(arr[0].as<int>(), 0, 255));
      const uint32_t g = static_cast<uint32_t>(std::clamp<int>(arr[1].as<int>(), 0, 255));
      const uint32_t b = static_cast<uint32_t>(std::clamp<int>(arr[2].as<int>(), 0, 255));
      out.has_color = true;
      out.color = (r << 16) | (g << 8) | b;
      if (!out.supported_modes_known) {
        out.supports_color = true;
        out.supports_brightness = true;
      }
    }
  }
  if (root["hs_color"].is<JsonArrayConst>()) {
    JsonArrayConst arr = root["hs_color"].as<JsonArrayConst>();
    if (arr.size() >= 2) {
      out.has_hs = true;
      out.hs_h = arr[0].as<float>();
      out.hs_s = arr[1].as<float>();
    }
  }
  if (readJsonFloat(root["color_temp_kelvin"], f) || readJsonFloat(root["kelvin"], f)) {
    if (f > 0.0f) {
      out.has_color_temp = true;
      out.color_temp_kelvin = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(std::lround(f)), 1, 65535));
      if (!out.supported_modes_known) out.supports_temperature = true;
    }
  } else if (readJsonFloat(root["color_temp"], f) && f > 0.0f) {
    out.has_color_temp = true;
    out.color_temp_kelvin = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(std::floor(1000000.0f / f)), 1, 65535));
    if (!out.supported_modes_known) out.supports_temperature = true;
  }
  if (readJsonFloat(root["min_color_temp_kelvin"], f) && f > 0.0f) {
    out.min_color_temp_kelvin = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(std::lround(f)), 1, 65535));
  }
  if (readJsonFloat(root["max_color_temp_kelvin"], f) && f > 0.0f) {
    out.max_color_temp_kelvin = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(std::lround(f)), 1, 65535));
  }
  return out;
}

void copyClimateText(char* dst, size_t cap, const char* src) {
  if (!dst || cap == 0) return;
  if (!src) {
    dst[0] = '\0';
    return;
  }
  std::snprintf(dst, cap, "%s", src);
}

void copyClimateModeList(char* dst, size_t cap, JsonArrayConst arr) {
  if (!dst || cap == 0) return;
  String joined;
  for (JsonVariantConst item : arr) {
    if (!item.is<const char*>()) continue;
    String s(item.as<const char*>());
    s.trim();
    s.toLowerCase();
    if (!s.length()) continue;
    if (joined.length()) joined += ',';
    joined += s;
  }
  copyClimateText(dst, cap, joined.c_str());
}

uint8_t climatePresetIdFromName(const char* raw) {
  if (!raw) return 0xFF;
  String s(raw);
  s.trim();
  s.toLowerCase();
  for (uint8_t id = 0; id < 8; ++id) {
    if (s == climatePresetName(id)) return id;
  }
  return 0xFF;
}

uint8_t climateHvacModesMaskFromArray(JsonArrayConst arr) {
  uint8_t mask = 0;
  for (JsonVariantConst item : arr) {
    if (!item.is<const char*>()) continue;
    String s(item.as<const char*>());
    s.trim();
    s.toLowerCase();
    if (s == "off") mask |= CLIMATE_MODE_OFF;
    else if (s == "heat") mask |= CLIMATE_MODE_HEAT;
    else if (s == "cool") mask |= CLIMATE_MODE_COOL;
    else if (s == "heat_cool") mask |= CLIMATE_MODE_HEAT_COOL;
    else if (s == "auto") mask |= CLIMATE_MODE_AUTO;
    else if (s == "dry") mask |= CLIMATE_MODE_DRY;
    else if (s == "fan_only") mask |= CLIMATE_MODE_FAN_ONLY;
  }
  return mask;
}

uint8_t climatePresetModesMaskFromArray(JsonArrayConst arr) {
  uint8_t mask = 0;
  for (JsonVariantConst item : arr) {
    if (!item.is<const char*>()) continue;
    const uint8_t id = climatePresetIdFromName(item.as<const char*>());
    if (id < 8) mask |= static_cast<uint8_t>(1U << id);
  }
  return mask;
}

ClimateState parseClimatePayload(const char* payload) {
  ClimateState out;
  if (!payload) return out;
  JsonDocument doc;
  if (deserializeJson(doc, payload) != DeserializationError::Ok) return out;

  auto parseObj = [&](JsonObjectConst obj) {
    if (obj.isNull()) return;
    if (obj["hvac_mode"].is<const char*>()) {
      String s(obj["hvac_mode"].as<const char*>());
      s.trim(); s.toLowerCase();
      copyClimateText(out.hvac_mode, sizeof(out.hvac_mode), s.c_str());
    } else if (obj["state"].is<const char*>()) {
      String s(obj["state"].as<const char*>());
      s.trim(); s.toLowerCase();
      if (s == "unavailable") out.available = false;
      copyClimateText(out.hvac_mode, sizeof(out.hvac_mode), s.c_str());
    }
    if (obj["hvac_action"].is<const char*>()) {
      String s(obj["hvac_action"].as<const char*>());
      s.trim(); s.toLowerCase();
      copyClimateText(out.hvac_action, sizeof(out.hvac_action), s.c_str());
    }
    if (obj["preset_mode"].is<const char*>()) {
      out.preset_mode_id = climatePresetIdFromName(obj["preset_mode"].as<const char*>());
    }
    if (obj["fan_mode"].is<const char*>()) {
      String s(obj["fan_mode"].as<const char*>());
      s.trim(); s.toLowerCase();
      copyClimateText(out.fan_mode, sizeof(out.fan_mode), s.c_str());
    }
    if (obj["swing_mode"].is<const char*>()) {
      String s(obj["swing_mode"].as<const char*>());
      s.trim(); s.toLowerCase();
      copyClimateText(out.swing_mode, sizeof(out.swing_mode), s.c_str());
    }
    if (obj["swing_horizontal_mode"].is<const char*>()) {
      String s(obj["swing_horizontal_mode"].as<const char*>());
      s.trim(); s.toLowerCase();
      copyClimateText(out.swing_horizontal_mode, sizeof(out.swing_horizontal_mode), s.c_str());
    }
    if (obj["temperature_unit"].is<const char*>()) {
      copyClimateText(out.temperature_unit, sizeof(out.temperature_unit), obj["temperature_unit"].as<const char*>());
    } else if (obj["unit_of_measurement"].is<const char*>()) {
      copyClimateText(out.temperature_unit, sizeof(out.temperature_unit), obj["unit_of_measurement"].as<const char*>());
    }
    if (obj["available"].is<bool>() && !obj["available"].as<bool>()) {
      out.available = false;
    }
    if (obj["hvac_modes"].is<JsonArrayConst>()) {
      out.hvac_modes_mask = climateHvacModesMaskFromArray(obj["hvac_modes"].as<JsonArrayConst>());
    }
    if (obj["preset_modes"].is<JsonArrayConst>()) {
      out.preset_modes_mask = climatePresetModesMaskFromArray(obj["preset_modes"].as<JsonArrayConst>());
    }
    if (obj["fan_modes"].is<JsonArrayConst>()) {
      copyClimateModeList(out.fan_modes, sizeof(out.fan_modes), obj["fan_modes"].as<JsonArrayConst>());
    }
    if (obj["swing_modes"].is<JsonArrayConst>()) {
      copyClimateModeList(out.swing_modes, sizeof(out.swing_modes), obj["swing_modes"].as<JsonArrayConst>());
    }
    if (obj["swing_horizontal_modes"].is<JsonArrayConst>()) {
      copyClimateModeList(out.swing_horizontal_modes, sizeof(out.swing_horizontal_modes),
                          obj["swing_horizontal_modes"].as<JsonArrayConst>());
    }
    float f = 0.0f;
    if (readJsonFloat(obj["supported_features"], f) && f >= 0.0f) {
      out.has_supported_features = true;
      out.supported_features = static_cast<uint16_t>(f > 65535.0f ? 65535U : std::lround(f));
    }
    if (readJsonFloat(obj["current_temperature"], f)) {
      out.has_current_temperature = true;
      out.current_temperature = f;
    }
    if (readJsonFloat(obj["current_humidity"], f)) {
      out.has_current_humidity = true;
      out.current_humidity = f;
    }
    if (readJsonFloat(obj["target_humidity"], f) || readJsonFloat(obj["humidity"], f)) {
      out.has_target_humidity = true;
      out.target_humidity = f;
    }
    if (readJsonFloat(obj["temperature"], f)) {
      out.has_target_temperature = true;
      out.target_temperature = f;
    }
    if (readJsonFloat(obj["target_temp_low"], f)) {
      out.has_target_range = true;
      out.target_temp_low = f;
    }
    if (readJsonFloat(obj["target_temp_high"], f)) {
      out.has_target_range = true;
      out.target_temp_high = f;
    }
    if (readJsonFloat(obj["min_temp"], f)) out.min_temp = f;
    if (readJsonFloat(obj["max_temp"], f)) out.max_temp = f;
    if (readJsonFloat(obj["min_humidity"], f)) out.min_humidity = f;
    if (readJsonFloat(obj["max_humidity"], f)) out.max_humidity = f;
    if (readJsonFloat(obj["target_temp_step"], f) || readJsonFloat(obj["precision"], f)) {
      out.target_temp_step = f;
    }
    if (readJsonFloat(obj["target_humidity_step"], f)) out.target_humidity_step = f;
  };

  parseObj(doc.as<JsonObjectConst>());
  if (doc["attributes"].is<JsonObjectConst>()) {
    parseObj(doc["attributes"].as<JsonObjectConst>());
  }
  if (out.max_temp <= out.min_temp) {
    out.min_temp = 7.0f;
    out.max_temp = 35.0f;
  }
  if (out.target_temp_step <= 0.0f || out.target_temp_step > 10.0f) {
    out.target_temp_step = 0.5f;
  }
  out.valid = (out.hvac_mode[0] != '\0') || out.has_current_temperature ||
              out.has_target_temperature || out.has_target_range || !out.available;
  return out;
}
}  // namespace

void update_switch_tile_state(GridType grid_type, uint8_t grid_index, const char* payload) {
  if (grid_index >= TILES_PER_GRID || !payload) return;
  SwitchTileWidgets* target = tile_renderer_get_switch_widgets(grid_type);
  SwitchState* states = tile_renderer_get_switch_states(grid_type);
  if (!target || !states) return;

  SwitchState state = parseSwitchPayload(payload);
  if (!state.has_state && !state.has_brightness && !state.has_color &&
      !state.has_color_temp && state.available) {
    return;
  }

  SwitchState prev = states[grid_index];
  if (!state.supported_modes_known && prev.supported_modes_known) {
    state.supported_modes_known = true;
    state.supported_onoff_only = prev.supported_onoff_only;
    state.supports_color = prev.supports_color;
    state.supports_brightness = prev.supports_brightness;
    state.supports_temperature = prev.supports_temperature;
  }
  if (!state.supported_modes_known) {
    if (!state.supports_color && prev.supports_color) state.supports_color = true;
    if (!state.supports_brightness && prev.supports_brightness) state.supports_brightness = true;
    if (!state.supports_temperature && prev.supports_temperature) state.supports_temperature = true;
  }
  if (state.supports_color) state.supports_brightness = true;
  if (!state.has_color && prev.has_color && !state.supported_onoff_only) {
    state.has_color = true;
    state.color = prev.color;
  }

  const Tile* tile_ptr = tile_renderer_get_tile_config(grid_type, grid_index);
  if (!tile_ptr) return;
  const Tile& tile = *tile_ptr;
  if (is_light_entity_id(tile.sensor_entity) && state.supported_modes_known && state.supported_onoff_only) {
    state.supports_color = false;
    state.supports_brightness = false;
    state.supports_temperature = false;
  }

  SwitchTileWidgets& widgets = target[grid_index];
  const ui_theme::SurfaceScope surface =
      tile_surface::scope(widgets.icon_label ? widgets.icon_label : widgets.title_label);
  states[grid_index] = state;

  if (tile.sensor_entity.length()) {
    LightPopupInit init = buildSwitchPopupInit(grid_type, grid_index, tile, state);
    update_light_popup(init);
  }
  if (!widgets.icon_label && !widgets.title_label && !widgets.view) return;

  SwitchState shown = state;
  bool held_on = false;
  if (state.available && switch_tile_held_on(widgets, held_on)) {
    shown.has_state = true;
    shown.is_on = held_on;
  }
  switch_tile_show_state(widgets, tile, state, switch_state_icon_color(shown));
}

namespace hometiles_linux {
static void updateClimateTileSlot(GridType grid_type, uint8_t grid_index, const char* payload) {
  if (grid_index >= TILES_PER_GRID || !payload) return;
  ClimateTileWidgets* widgets = tile_renderer_get_climate_widgets(grid_type);
  ClimateState* states = tile_renderer_get_climate_states(grid_type);
  if (!widgets || !states) return;
  ClimateTileWidgets& widget = widgets[grid_index];
  const ui_theme::SurfaceScope surface =
      tile_surface::scope(widget.icon_label ? widget.icon_label : widget.value_label);

  const uint32_t payload_hash = fnv1aHash(payload);
  if (widget.last_payload_hash == payload_hash) {
    refresh_climate_tile_content(grid_type, grid_index, states[grid_index]);
    return;
  }

  ClimateState state = parseClimatePayload(payload);
  if (!state.valid) return;
  const bool kept_optimistic = reconcile_climate_mini_target_state(grid_type, grid_index, state);
  states[grid_index] = state;
  widget.last_payload_hash = kept_optimistic ? 0 : payload_hash;

  if (widget.value_label) {
    const String value = state.has_current_temperature
                             ? i18n::format_number(configManager.getConfig().language,
                                                   state.current_temperature, 1)
                             : String("--");
    value_unit::show(widget.value_label, value,
                     state.has_current_temperature
                         ? String(state.temperature_unit[0] ? state.temperature_unit : "\xC2\xB0" "C")
                         : String());
  }
  refresh_climate_tile_content(grid_type, grid_index, state);
  if (widget.icon_label) {
    if (widget.dynamic_icon) {
      const Tile* tile = tile_renderer_get_tile_config(grid_type, grid_index);
      const String base_icon = tile ? climate_tile_base_icon(*tile) : String("thermostat");
      String icon = getMdiChar(climate_visual_icon(state, base_icon));
      if (!icon.length()) icon = getMdiChar("thermostat");
      tile_rule_icon::set_glyph(widget.icon_label, icon.c_str());
    }
    tile_icon_disc::set_icon_color(widget.icon_label, lv_color_hex(climate_visual_color(state)));
  }

  ClimatePopupInit init = buildClimatePopupInit(grid_type, grid_index, state);
  update_climate_popup(init);
}
}  // namespace hometiles_linux

void update_media_tile_state(GridType grid_type, uint8_t grid_index, const char* payload) {
  if (grid_index >= TILES_PER_GRID || !payload) return;
  MediaTileWidgets* target = tile_renderer_get_media_widgets(grid_type);
  if (!target) return;
  MediaTileWidgets& widgets = target[grid_index];
  if (!widgets.icon_label && !widgets.media_title_label &&
      !widgets.media_subtitle_label && !widgets.state_label) {
    return;
  }
  const ui_theme::SurfaceScope surface =
      tile_surface::scope(widgets.icon_label ? widgets.icon_label : widgets.media_title_label);

  const char* payload_start = payload;
  while (*payload_start == ' ' || *payload_start == '\t' ||
         *payload_start == '\r' || *payload_start == '\n') {
    ++payload_start;
  }
  if (!*payload_start) return;

  const uint32_t payload_hash = fnv1aHash(payload_start);
  if (widgets.last_payload_hash == payload_hash) return;
  widgets.last_payload_hash = payload_hash;

  const Tile* tile_ptr = tile_renderer_get_tile_config(grid_type, grid_index);
  if (*payload_start == '{' && tile_ptr && tile_ptr->sensor_entity.length()) {
    media_popup_note_state(tile_ptr->sensor_entity, payload_start);
  }

  String state;
  String title;
  String artist;
  String album;
  String app;
  String source;
  String channel;
  String position_updated_at;
  String repeat_mode;
  float volume_level = 0.0f;
  bool has_volume = false;
  float media_position = 0.0f;
  float media_duration = 0.0f;
  bool has_position = false;
  bool has_duration = false;
  bool is_muted = false;
  bool has_muted = false;
  bool has_features = false;
  uint32_t features = 0;
  bool has_shuffle = false;
  bool shuffle = false;

  const bool is_json = (*payload_start == '{');
  if (is_json) {
    JsonDocument doc;
    if (deserializeJson(doc, payload_start) == DeserializationError::Ok) {
      if (doc["state"].is<const char*>()) state = doc["state"].as<const char*>();
      if (doc["media_title"].is<const char*>()) title = doc["media_title"].as<const char*>();
      if (doc["media_artist"].is<const char*>()) artist = doc["media_artist"].as<const char*>();
      if (doc["media_album_name"].is<const char*>()) album = doc["media_album_name"].as<const char*>();
      if (doc["app_name"].is<const char*>()) app = doc["app_name"].as<const char*>();
      if (doc["source"].is<const char*>()) source = doc["source"].as<const char*>();
      if (doc["media_channel"].is<const char*>()) channel = doc["media_channel"].as<const char*>();
      if (doc["media_position_updated_at"].is<const char*>()) {
        position_updated_at = doc["media_position_updated_at"].as<const char*>();
      }
      if (doc["repeat"].is<const char*>()) repeat_mode = doc["repeat"].as<const char*>();
      if (doc["volume_level"].is<float>() || doc["volume_level"].is<double>() || doc["volume_level"].is<int>()) {
        volume_level = doc["volume_level"].as<float>();
        has_volume = true;
      } else if (doc["volume"].is<float>() || doc["volume"].is<double>() || doc["volume"].is<int>()) {
        volume_level = doc["volume"].as<float>();
        has_volume = true;
      }
      if (doc["media_position"].is<float>() || doc["media_position"].is<double>() || doc["media_position"].is<int>()) {
        media_position = doc["media_position"].as<float>();
        has_position = true;
      }
      if (doc["media_duration"].is<float>() || doc["media_duration"].is<double>() || doc["media_duration"].is<int>()) {
        media_duration = doc["media_duration"].as<float>();
        has_duration = true;
      }
      if (doc["is_volume_muted"].is<bool>()) {
        is_muted = doc["is_volume_muted"].as<bool>();
        has_muted = true;
      } else if (doc["muted"].is<bool>()) {
        is_muted = doc["muted"].as<bool>();
        has_muted = true;
      }
      if (doc["supported_features"].is<uint32_t>() || doc["supported_features"].is<int>() || doc["supported_features"].is<float>()) {
        const float f = doc["supported_features"].as<float>();
        if (std::isfinite(f) && f >= 0.0f) {
          features = static_cast<uint32_t>(std::lround(f));
          has_features = true;
        }
      }
      if (doc["shuffle"].is<bool>()) {
        shuffle = doc["shuffle"].as<bool>();
        has_shuffle = true;
      }
    }
  } else {
    state = payload_start;
    state.trim();
  }

  if (has_volume) {
    if (volume_level > 1.0f && volume_level <= 100.0f) volume_level /= 100.0f;
    if (volume_level < 0.0f) volume_level = 0.0f;
    if (volume_level > 1.0f) volume_level = 1.0f;
  }
  widgets.has_media_volume = has_volume;
  widgets.media_volume_level = has_volume ? volume_level : 0.0f;
  if (has_muted) widgets.media_is_muted = is_muted;

  const bool playing = state.equalsIgnoreCase("playing");
  widgets.has_media_position = has_position && has_duration && media_duration > 0.0f;
  widgets.media_duration = widgets.has_media_position ? media_duration : 0.0f;
  double pos_updated = -1.0;
  if (!media_progress::parse_utc(position_updated_at.c_str(), pos_updated)) pos_updated = -1.0;
  if (!widgets.has_media_position) {
    widgets.media_position = 0.0f;
    widgets.media_position_received_ms = 0;
  } else {
    struct timeval now {};
    gettimeofday(&now, nullptr);
    widgets.media_position =
        media_progress::now_position(media_position, media_duration, playing,
                                     now.tv_sec + now.tv_usec / 1e6,
                                     pos_updated >= 0.0, pos_updated);
    widgets.media_position_received_ms = millis();
  }
  widgets.media_position_playing = playing;

  widgets.available = !state.equalsIgnoreCase("unavailable");
  for (lv_obj_t* label : {widgets.previous_label, widgets.play_pause_label, widgets.next_label}) {
    lv_obj_t* btn = label ? lv_obj_get_parent(label) : nullptr;
    if (!btn) continue;
    if (widgets.available) lv_obj_remove_state(btn, LV_STATE_DISABLED);
    else lv_obj_add_state(btn, LV_STATE_DISABLED);
  }
  const media_controls::Shown shown =
      media_controls::shown(state.c_str(), has_features, features);
  const bool shown_flags[] = {shown.previous, shown.play_pause, shown.next};
  lv_obj_t* const controls[] = {widgets.previous_label, widgets.play_pause_label, widgets.next_label};
  for (size_t i = 0; i < 3; ++i) {
    lv_obj_t* btn = controls[i] ? lv_obj_get_parent(controls[i]) : nullptr;
    if (!btn) continue;
    if (shown_flags[i]) lv_obj_remove_flag(btn, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(btn, LV_OBJ_FLAG_HIDDEN);
  }
  if (widgets.volume_button || widgets.more_button) {
    media_tile_extras::Report extras;
    extras.state = state.c_str();
    extras.has_features = has_features;
    extras.features = features;
    extras.has_volume = widgets.has_media_volume;
    extras.volume = widgets.media_volume_level;
    extras.muted = widgets.media_is_muted;
    extras.has_shuffle = has_shuffle;
    extras.shuffle = shuffle;
    extras.repeat = repeat_mode.c_str();
    media_tile_extras::apply(widgets, extras);
  }
  if (widgets.play_pause_label) {
    const String icon = getMdiChar(mediaPlayPauseIcon(state));
    if (icon.length()) {
      lv_label_set_text(widgets.play_pause_label, icon.c_str());
      lv_obj_clear_flag(widgets.play_pause_label, LV_OBJ_FLAG_HIDDEN);
    }
  }
  const media_state_icon::Form icon_form = media_state_icon::form_of(state);
  widgets.icon_form = static_cast<uint8_t>(icon_form);
  if (widgets.icon_label && !lv_obj_has_flag(widgets.icon_label, LV_OBJ_FLAG_HIDDEN) &&
      tile_ptr && tile_ptr->type == TILE_MEDIA) {
    const String icon = getMdiChar(media_state_icon::name(media_tile_icon_name(*tile_ptr), icon_form));
    if (icon.length()) tile_rule_icon::set_glyph(widgets.icon_label, icon.c_str());
  }
  if (widgets.bars) {
    const bool bars_shown = playing || state.equalsIgnoreCase("paused");
    if (bars_shown) lv_obj_remove_flag(widgets.bars, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(widgets.bars, LV_OBJ_FLAG_HIDDEN);
    if (playing) lv_obj_add_state(widgets.bars, LV_STATE_CHECKED);
    else lv_obj_remove_state(widgets.bars, LV_STATE_CHECKED);
    lv_obj_invalidate(widgets.bars);
  }

  String main_text = mediaFirstNonEmpty(title, channel);
  const bool has_real_title = main_text.length() > 0;
  if (!main_text.length()) main_text = mediaEmptyTitleLabel(state);
  String subtitle = mediaFirstNonEmpty(artist, album, app, source);
  if (subtitle.equalsIgnoreCase(main_text)) subtitle = "";

  if (widgets.media_title_label) {
    lv_label_set_long_mode(widgets.media_title_label,
                           has_real_title ? LV_LABEL_LONG_SCROLL : LV_LABEL_LONG_DOT);
    lv_label_set_text(widgets.media_title_label, main_text.c_str());
  }
  if (widgets.media_subtitle_label) {
    if (subtitle.length()) {
      lv_label_set_long_mode(widgets.media_subtitle_label, LV_LABEL_LONG_SCROLL);
      lv_label_set_text(widgets.media_subtitle_label, subtitle.c_str());
      lv_obj_clear_flag(widgets.media_subtitle_label, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_label_set_text(widgets.media_subtitle_label, "");
      lv_obj_add_flag(widgets.media_subtitle_label, LV_OBJ_FLAG_HIDDEN);
    }
  }
  if (widgets.state_label) {
    lv_label_set_text(widgets.state_label, media_state_label::text(state));
  }
  const bool cover_visible = widgets.cover_clip && !lv_obj_has_flag(widgets.cover_clip, LV_OBJ_FLAG_HIDDEN);
  set_media_cover_text_layout(widgets, cover_visible);

  if (tile_ptr && tile_ptr->type == TILE_MEDIA && tile_ptr->sensor_entity.length() &&
      media_popup_showing(tile_ptr->sensor_entity) && media_popup_opened_from(grid_type, grid_index)) {
    MediaPopupInit init;
    init.entity_id = tile_ptr->sensor_entity;
    init.title = tile_ptr->title.length() ? tile_ptr->title : haBridgeConfig.findSensorName(tile_ptr->sensor_entity);
    if (!init.title.length()) init.title = tile_ptr->sensor_entity;
    init.icon_name = media_tile_icon_name(*tile_ptr);
    if (widgets.icon_label) {
      const char* t = lv_label_get_text(widgets.icon_label);
      if (t) init.icon_char = t;
      init.icon_color = lv_color_to_u32(lv_obj_get_style_text_color(widgets.icon_label, LV_PART_MAIN)) & 0xFFFFFFu;
    }
    init.bg_color = tile_icon_source::popup_background(
        widgets.icon_label, tileBgColorOrDefault(*tile_ptr, tileDefaultBgColor()));
    init.media_title = main_text;
    init.media_subtitle = subtitle;
    init.is_playing = playing;
    init.has_media_position = widgets.has_media_position;
    init.media_position = widgets.media_position;
    init.media_duration = widgets.media_duration;
    init.media_position_received_ms = widgets.media_position_received_ms;
    init.has_volume = widgets.has_media_volume;
    init.volume_level = widgets.media_volume_level;
    init.is_muted = widgets.media_is_muted;
    init.available = widgets.available;
    init.cover_centered = mediaPopupCoverCentered(*tile_ptr);
    update_media_popup(init);
  }
}

namespace {
struct LinuxMediaCoverEntry {
  uint32_t hash = 0;
  uint16_t* pixels = nullptr;
  lv_image_dsc_t dsc{};
};
std::unordered_map<std::string, LinuxMediaCoverEntry> g_linux_media_covers;
}  // namespace

const lv_image_dsc_t* tile_renderer_find_media_cover(const String& entity_id, uint32_t& hash) {
  auto it = g_linux_media_covers.find(std::string(entity_id.c_str()));
  if (it != g_linux_media_covers.end() && it->second.pixels) {
    hash = it->second.hash;
    return &it->second.dsc;
  }
  hash = 0;
  return nullptr;
}

void tiles_request_rule_refresh(GridType, uint8_t) {}

const Tile* tile_renderer_get_tile_config(GridType, uint8_t index) {
  const TileGridConfig* grid = g_build_grid ? g_build_grid : g_active_grid;
  if (!grid || index >= TILES_PER_GRID) return nullptr;
  return &grid->tiles[index];
}

void tile_renderer_set_build_grid(const TileGridConfig* grid) {
  g_build_grid = grid;
}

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

bool is_image_screensaver_visible() { return false; }
void show_image_screensaver() {}
void viewNavigationSource(lv_obj_t*) {}
void viewNavigationPopupShown(lv_obj_t*, const char*) {}

// ============================================================================
// Popup, capability, power, energy & editable runtime bridges for Linux
// ============================================================================

bool image_screensaver_covers_ui() { return false; }
bool batteryStateSupportsMeasurement() { return false; }
void tile_graph_request_soon() {}

PowerManager powerManager;
HardwareIoManager hardwareIo;
HardwareIoManager::HardwareIoManager() {}
void HardwareIoManager::appendBridgeJson(String&) const {}
bool HardwareIoManager::isLocalEntityId(const char*) const { return false; }

// All popups are now compiled into hometiles_linux_core.

extern void buildDeviceId(char* out, size_t size);

// Bridge MQTT publish hooks used by Sensor and Weather popups.
namespace {
std::string linuxConfigTopicPrefix() {
  char id[32] = {};
  buildDeviceId(id, sizeof(id));
  return std::string("tab5_lvgl/config/") + id;
}
}  // namespace

void mqttPublishHistoryRequest(const char* entity_id,
                               uint16_t hours,
                               uint16_t period_minutes,
                               uint16_t points) {
  if (!entity_id || !*entity_id || !g_bridge_publish_cb) return;
  char body[256];
  std::snprintf(body, sizeof(body),
                "{\"entity_id\":\"%s\",\"hours\":%u,\"period_minutes\":%u,\"points\":%u,\"stat\":\"mean\"}",
                entity_id, static_cast<unsigned>(hours),
                static_cast<unsigned>(period_minutes), static_cast<unsigned>(points));
  g_bridge_publish_cb(linuxConfigTopicPrefix() + "/history/request", body);
}

void mqttPrefetchHistoryRequest(const char* entity_id,
                                uint16_t hours,
                                uint16_t period_minutes,
                                uint16_t points) {
  mqttPublishHistoryRequest(entity_id, hours, period_minutes, points);
}

void mqttPublishBinaryHistoryRequest(const char* entity_id,
                                     uint16_t hours,
                                     uint16_t max_transitions) {
  if (!entity_id || !*entity_id || !g_bridge_publish_cb) return;
  char body[256];
  std::snprintf(body, sizeof(body),
                "{\"version\":1,\"kind\":\"binary\",\"entity_id\":\"%s\",\"hours\":%u,\"max_transitions\":%u}",
                entity_id, static_cast<unsigned>(hours), static_cast<unsigned>(max_transitions));
  g_bridge_publish_cb(linuxConfigTopicPrefix() + "/history/request", body);
}

void mqttPublishStateHistoryRequest(const char* entity_id,
                                    uint16_t hours,
                                    uint16_t max_transitions) {
  if (!entity_id || !*entity_id || !g_bridge_publish_cb) return;
  char body[256];
  std::snprintf(body, sizeof(body),
                "{\"version\":1,\"kind\":\"state\",\"entity_id\":\"%s\",\"hours\":%u,\"max_transitions\":%u}",
                entity_id, static_cast<unsigned>(hours), static_cast<unsigned>(max_transitions));
  g_bridge_publish_cb(linuxConfigTopicPrefix() + "/history/request", body);
}

void mqttPublishWeatherRequest(const char* entity_id) {
  if (!entity_id || !*entity_id || !g_bridge_publish_cb) return;
  char body[192];
  std::snprintf(body, sizeof(body), "{\"entity_id\":\"%s\"}", entity_id);
  g_bridge_publish_cb(linuxConfigTopicPrefix() + "/weather/request", body);
}

const char* HomeTilesNetworkManager::getHistoryRequestTopic() const {
  static std::string s_topic;
  s_topic = linuxConfigTopicPrefix() + "/history/request";
  return s_topic.c_str();
}

bool HomeTilesNetworkManager::mqttEnqueuePublish(const char* topic, const char* payload, bool) {
  if (!topic || !*topic || !g_bridge_publish_cb) return false;
  g_bridge_publish_cb(topic, payload ? payload : "");
  return true;
}

namespace {
void appendJsonStringEscaped(String& out, const char* value) {
  out += '"';
  for (const char* p = value ? value : ""; *p; ++p) {
    const unsigned char c = static_cast<unsigned char>(*p);
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char esc[8];
          std::snprintf(esc, sizeof(esc), "\\u%04x", c);
          out += esc;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  out += '"';
}

bool publishTopicJson(TopicKey key, const char* payload) {
  if (!g_bridge_publish_cb || !payload) return false;
  const char* topic = mqttTopics.topic(key);
  if (!topic || !*topic) return false;
  g_bridge_publish_cb(topic, payload);
  return true;
}

bool publishMediaJson(const char* entity_id, const char* command, const String& fields) {
  if (!entity_id || !*entity_id || !command || !*command || !g_bridge_publish_cb) return false;
  String payload = "{\"entity_id\":";
  appendJsonStringEscaped(payload, entity_id);
  payload += ",\"command\":";
  appendJsonStringEscaped(payload, command);
  payload += fields;
  payload += '}';
  return publishTopicJson(TopicKey::MEDIA_CMND, payload.c_str());
}

void publishClimateOption(const char* entity_id, const char* command,
                          const char* field, const char* value) {
  if (!entity_id || !*entity_id || !command || !*command || !field || !*field || !value || !*value) return;
  char payload[304];
  std::snprintf(payload, sizeof(payload),
                "{\"entity_id\":\"%s\",\"command\":\"%s\",\"%s\":\"%s\"}",
                entity_id, command, field, value);
  publishTopicJson(TopicKey::CLIMATE_CMND, payload);
}
}  // namespace

void mqttPublishScene(const char* scene_name) {
  if (!scene_name || !*scene_name || !g_bridge_publish_cb) return;
  const char* topic = mqttTopics.topic(TopicKey::SCENE_CMND);
  if (!topic || !*topic) return;
  g_bridge_publish_cb(topic, scene_name);
}

void mqttPublishSwitchCommand(const char* entity_id, const char* state) {
  if (!entity_id || !*entity_id) return;
  const char* action = (state && *state) ? state : "toggle";
  const TopicKey key = (std::strncmp(entity_id, "light.", 6) == 0)
                           ? TopicKey::LIGHT_CMND
                           : TopicKey::SWITCH_CMND;
  char payload[256];
  std::snprintf(payload, sizeof(payload), "{\"entity_id\":\"%s\",\"state\":\"%s\"}", entity_id, action);
  publishTopicJson(key, payload);
}

void mqttPublishLightCommand(const char* entity_id, const char* state,
                             int brightness_pct, bool has_color,
                             uint32_t color, int color_temp_kelvin) {
  if (!entity_id || !*entity_id) return;
  String payload = "{\"entity_id\":\"";
  payload += entity_id;
  payload += "\"";
  if (state && *state) {
    payload += ",\"state\":\"";
    payload += state;
    payload += "\"";
  }
  if (brightness_pct >= 0) {
    if (brightness_pct > 100) brightness_pct = 100;
    payload += ",\"brightness_pct\":";
    payload += brightness_pct;
  }
  if (has_color) {
    payload += ",\"rgb_color\":[";
    payload += static_cast<int>((color >> 16) & 0xFFu);
    payload += ",";
    payload += static_cast<int>((color >> 8) & 0xFFu);
    payload += ",";
    payload += static_cast<int>(color & 0xFFu);
    payload += "]";
  }
  if (color_temp_kelvin > 0) {
    payload += ",\"color_temp_kelvin\":";
    payload += color_temp_kelvin;
  }
  payload += "}";
  publishTopicJson(TopicKey::LIGHT_CMND, payload.c_str());
}

void mqttPublishClimateTemperature(const char* entity_id, float temperature,
                                   bool use_range, float target_low, float target_high) {
  if (!entity_id || !*entity_id) return;
  char payload[320];
  if (use_range) {
    std::snprintf(payload, sizeof(payload),
                  "{\"entity_id\":\"%s\",\"command\":\"set_temperature\","
                  "\"target_temp_low\":%.2f,\"target_temp_high\":%.2f}",
                  entity_id, target_low, target_high);
  } else {
    std::snprintf(payload, sizeof(payload),
                  "{\"entity_id\":\"%s\",\"command\":\"set_temperature\","
                  "\"temperature\":%.2f}",
                  entity_id, temperature);
  }
  publishTopicJson(TopicKey::CLIMATE_CMND, payload);
}

void mqttPublishClimateHumidity(const char* entity_id, float humidity) {
  if (!entity_id || !*entity_id) return;
  char payload[256];
  std::snprintf(payload, sizeof(payload),
                "{\"entity_id\":\"%s\",\"command\":\"set_humidity\",\"humidity\":%.1f}",
                entity_id, humidity);
  publishTopicJson(TopicKey::CLIMATE_CMND, payload);
}

void mqttPublishClimateHvacMode(const char* entity_id, const char* hvac_mode) {
  publishClimateOption(entity_id, "set_hvac_mode", "hvac_mode", hvac_mode);
}

void mqttPublishClimatePresetMode(const char* entity_id, const char* preset_mode) {
  publishClimateOption(entity_id, "set_preset_mode", "preset_mode", preset_mode);
}

void mqttPublishClimateFanMode(const char* entity_id, const char* fan_mode) {
  publishClimateOption(entity_id, "set_fan_mode", "fan_mode", fan_mode);
}

void mqttPublishClimateSwingMode(const char* entity_id, const char* swing_mode) {
  publishClimateOption(entity_id, "set_swing_mode", "swing_mode", swing_mode);
}

void mqttPublishClimateHorizontalSwingMode(const char* entity_id, const char* swing_mode) {
  publishClimateOption(entity_id, "set_swing_horizontal_mode", "swing_horizontal_mode", swing_mode);
}

void mqttPublishCoverCommand(const char* entity_id, const char* command, int position) {
  if (!entity_id || !*entity_id || !command || !*command) return;
  if (position < 0) position = 0;
  if (position > 100) position = 100;
  char payload[384];
  if (std::strcmp(command, "set_cover_position") == 0) {
    std::snprintf(payload, sizeof(payload),
                  "{\"entity_id\":\"%s\",\"command\":\"%s\",\"position\":%d}",
                  entity_id, command, position);
  } else if (std::strcmp(command, "set_cover_tilt_position") == 0) {
    std::snprintf(payload, sizeof(payload),
                  "{\"entity_id\":\"%s\",\"command\":\"%s\",\"tilt_position\":%d}",
                  entity_id, command, position);
  } else {
    std::snprintf(payload, sizeof(payload),
                  "{\"entity_id\":\"%s\",\"command\":\"%s\"}",
                  entity_id, command);
  }
  publishTopicJson(TopicKey::COVER_CMND, payload);
}

void mqttPublishMediaCommand(const char* entity_id, const char* command) {
  if (!entity_id || !*entity_id) return;
  const char* action = (command && *command) ? command : "play_pause";
  char payload[256];
  std::snprintf(payload, sizeof(payload),
                "{\"entity_id\":\"%s\",\"command\":\"%s\"}", entity_id, action);
  if (publishTopicJson(TopicKey::MEDIA_CMND, payload)) {
    g_last_media_cmd_ms = millis() | 1U;
  }
}

uint32_t mqttLastMediaCommandMs() { return g_last_media_cmd_ms; }

void mqttPublishMediaVolume(const char* entity_id, float volume_level) {
  if (!entity_id || !*entity_id) return;
  if (volume_level < 0.0f) volume_level = 0.0f;
  if (volume_level > 1.0f) volume_level = 1.0f;
  char payload[288];
  std::snprintf(payload, sizeof(payload),
                "{\"entity_id\":\"%s\",\"command\":\"volume_set\",\"volume_level\":%.3f}",
                entity_id, volume_level);
  publishTopicJson(TopicKey::MEDIA_CMND, payload);
}

void mqttPublishMediaMute(const char* entity_id, bool muted) {
  if (!entity_id || !*entity_id) return;
  char payload[288];
  std::snprintf(payload, sizeof(payload),
                "{\"entity_id\":\"%s\",\"command\":\"volume_mute\",\"is_volume_muted\":%s}",
                entity_id, muted ? "true" : "false");
  publishTopicJson(TopicKey::MEDIA_CMND, payload);
}

void mqttPublishMediaSeek(const char* entity_id, float position_seconds) {
  if (!entity_id || !*entity_id) return;
  if (position_seconds < 0.0f) position_seconds = 0.0f;
  char payload[288];
  std::snprintf(payload, sizeof(payload),
                "{\"entity_id\":\"%s\",\"command\":\"media_seek\",\"seek_position\":%.1f}",
                entity_id, position_seconds);
  publishTopicJson(TopicKey::MEDIA_CMND, payload);
}

bool mqttPublishMediaShuffle(const char* entity_id, bool shuffle) {
  return publishMediaJson(entity_id, "shuffle_set",
                          shuffle ? ",\"shuffle\":true" : ",\"shuffle\":false");
}

bool mqttPublishMediaRepeat(const char* entity_id, const char* mode) {
  String fields = ",\"repeat\":";
  appendJsonStringEscaped(fields, mode);
  return publishMediaJson(entity_id, "repeat_set", fields);
}

bool mqttPublishMediaSelect(const char* entity_id, bool sound_mode, const char* value) {
  String fields = sound_mode ? ",\"sound_mode\":" : ",\"source\":";
  appendJsonStringEscaped(fields, value);
  return publishMediaJson(entity_id, sound_mode ? "select_sound_mode" : "select_source", fields);
}

bool mqttPublishMediaGroup(const char* entity_id, bool join, const char* member) {
  String fields;
  if (join) {
    fields = ",\"group_members\":[";
    appendJsonStringEscaped(fields, member);
    fields += ']';
  } else {
    fields = ",\"member\":";
    appendJsonStringEscaped(fields, member);
  }
  return publishMediaJson(entity_id, join ? "join" : "unjoin", fields);
}

bool mqttPublishMediaBrowse(const char* entity_id, const char* session, uint32_t request_id,
                            const char* media_content_id, const char* media_content_type) {
  String fields = ",\"session\":";
  appendJsonStringEscaped(fields, session);
  fields += ",\"request_id\":";
  fields += String(request_id);
  fields += ",\"media_content_id\":";
  appendJsonStringEscaped(fields, media_content_id);
  fields += ",\"media_content_type\":";
  appendJsonStringEscaped(fields, media_content_type);
  return publishMediaJson(entity_id, "browse_media", fields);
}

bool mqttPublishMediaPlay(const char* entity_id, const char* media_content_id,
                          const char* media_content_type) {
  if (!media_content_id || !*media_content_id || !media_content_type || !*media_content_type) return false;
  String fields = ",\"media_content_id\":";
  appendJsonStringEscaped(fields, media_content_id);
  fields += ",\"media_content_type\":";
  appendJsonStringEscaped(fields, media_content_type);
  return publishMediaJson(entity_id, "play_media", fields);
}

namespace {
std::unordered_set<std::string> g_subscribed_tile_pictures;
}  // namespace

void mqttSetTilePictures(const String* entities, const String* suffixes, size_t count) {
  if (!g_bridge_subscribe_cb) return;
  if (!entities || !suffixes || count == 0) {
    g_subscribed_tile_pictures.clear();
    return;
  }
  const String prefix = mqttTopics.haPrefix().length() ? mqttTopics.haPrefix() : String("ha/statestream");
  std::unordered_set<std::string> next_topics;
  next_topics.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    if (!entities[i].length() || !suffixes[i].length()) continue;
    std::string topic(prefix.c_str());
    topic += "/";
    for (size_t k = 0; k < entities[i].length(); ++k) {
      const char c = entities[i][k];
      topic += (c == '.') ? '/' : c;
    }
    topic += "/";
    topic += suffixes[i].c_str();
    next_topics.insert(topic);
    if (g_subscribed_tile_pictures.find(topic) == g_subscribed_tile_pictures.end()) {
      g_bridge_subscribe_cb(topic);
    }
  }
  g_subscribed_tile_pictures = std::move(next_topics);
}

void mqttPublishCameraCommand(const char* entity_id, const char* command, uint8_t fps) {
  if (!entity_id || !*entity_id || !command || !*command) return;
  char payload[256];
  if (fps > 0) {
    std::snprintf(payload, sizeof(payload),
                  "{\"entity_id\":\"%s\",\"command\":\"%s\",\"fps\":%u}",
                  entity_id, command, static_cast<unsigned>(fps));
  } else {
    std::snprintf(payload, sizeof(payload),
                  "{\"entity_id\":\"%s\",\"command\":\"%s\"}", entity_id, command);
  }
  publishTopicJson(TopicKey::CAMERA_CMND, payload);
}

void mqttPublishCameraFrame(const char* entity_id, uint32_t time) {
  if (!entity_id || !*entity_id) return;
  char payload[256];
  std::snprintf(payload, sizeof(payload),
                "{\"entity_id\":\"%s\",\"command\":\"frame\",\"time\":%u}",
                entity_id, static_cast<unsigned>(time));
  publishTopicJson(TopicKey::CAMERA_CMND, payload);
}

void mqttPublishCameraFullScreenOpen(const char* entity_id, uint8_t fps,
                                     uint16_t width, uint16_t height, uint16_t rotation) {
  if (!entity_id || !*entity_id) return;
  char payload[320];
  std::snprintf(payload, sizeof(payload),
                "{\"entity_id\":\"%s\",\"command\":\"open\",\"fps\":%u,"
                "\"width\":%u,\"height\":%u,\"rotation\":%u,\"full_screen\":true}",
                entity_id, static_cast<unsigned>(fps),
                static_cast<unsigned>(width), static_cast<unsigned>(height),
                static_cast<unsigned>(rotation));
  publishTopicJson(TopicKey::CAMERA_CMND, payload);
}

// ============================================================================
// Bridge JPEG picture decoding (used by Camera/Image tiles, Vacuum maps, Media covers)
// ============================================================================

namespace {
struct JpegMemCtx {
  const uint8_t* data = nullptr;
  size_t len = 0;
  size_t pos = 0;
  uint16_t* dst = nullptr;
  uint16_t w = 0;
  uint16_t h = 0;
};

size_t jpegMemInput(JDEC* jd, uint8_t* buff, size_t ndata) {
  auto* ctx = static_cast<JpegMemCtx*>(jd->device);
  if (!ctx || !ctx->data) return 0;
  const size_t avail = ctx->pos < ctx->len ? (ctx->len - ctx->pos) : 0;
  const size_t take = ndata < avail ? ndata : avail;
  if (buff && take) std::memcpy(buff, ctx->data + ctx->pos, take);
  ctx->pos += take;
  return take;
}

int jpegMemOutputRgb565(JDEC* jd, void* bitmap, JRECT* rect) {
  auto* ctx = static_cast<JpegMemCtx*>(jd->device);
  if (!ctx || !ctx->dst || !bitmap) return 0;
  const auto* src = static_cast<const uint8_t*>(bitmap);
  const uint16_t rw = static_cast<uint16_t>(rect->right - rect->left + 1);
  for (uint16_t y = rect->top; y <= rect->bottom && y < ctx->h; ++y) {
    for (uint16_t x = rect->left; x <= rect->right && x < ctx->w; ++x) {
      const size_t si = (static_cast<size_t>(y - rect->top) * rw + (x - rect->left)) * 3;
      const uint8_t r = src[si + 2];
      const uint8_t g = src[si + 1];
      const uint8_t b = src[si + 0];
      ctx->dst[static_cast<size_t>(y) * ctx->w + x] =
          static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    }
  }
  return 1;
}
}  // namespace

uint16_t* image_screensaver_decode_picture(const uint8_t* data, size_t len, uint16_t,
                                           uint16_t, uint16_t& out_w, uint16_t& out_h) {
  out_w = 0;
  out_h = 0;
  if (!data || len < 4) return nullptr;
  void* work = std::malloc(8192);
  if (!work) return nullptr;

  JpegMemCtx ctx{};
  ctx.data = data;
  ctx.len = len;
  JDEC jd{};
  if (jd_prepare(&jd, jpegMemInput, work, 8192, &ctx) != JDR_OK ||
      jd.width == 0 || jd.height == 0 || jd.width > 2048 || jd.height > 2048) {
    std::free(work);
    return nullptr;
  }
  ctx.w = jd.width;
  ctx.h = jd.height;
  const size_t bytes = static_cast<size_t>(ctx.w) * ctx.h * sizeof(uint16_t);
  ctx.dst = static_cast<uint16_t*>(std::malloc(bytes));
  if (!ctx.dst) {
    std::free(work);
    return nullptr;
  }
  const JRESULT rc = jd_decomp(&jd, jpegMemOutputRgb565, 0);
  std::free(work);
  if (rc != JDR_OK) {
    std::free(ctx.dst);
    return nullptr;
  }
  out_w = ctx.w;
  out_h = ctx.h;
  return ctx.dst;
}

void image_screensaver_picture_arrived(const char*) {}

void tile_renderer_media_picture_arrived(const char* entity_id) {
  if (!entity_id || !*entity_id) return;
  const bridge_images::Picture* pic = bridge_images::find(entity_id);
  const std::string key(entity_id);
  if (!pic || !pic->jpeg || !pic->length) {
    auto it = g_linux_media_covers.find(key);
    if (it != g_linux_media_covers.end()) {
      std::free(it->second.pixels);
      g_linux_media_covers.erase(it);
    }
    update_media_popup_cover(entity_id, nullptr, 0);
    return;
  }
  uint16_t w = 0, h = 0;
  uint16_t* pixels = image_screensaver_decode_picture(pic->jpeg, pic->length, pic->width, pic->height, w, h);
  if (!pixels) return;

  auto& entry = g_linux_media_covers[key];
  if (entry.pixels) std::free(entry.pixels);
  entry.pixels = pixels;
  entry.hash = fnv1aHash(pic->key[0] ? pic->key : entity_id);
  entry.dsc = {};
  entry.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  entry.dsc.header.cf = LV_COLOR_FORMAT_RGB565;
  entry.dsc.header.w = w;
  entry.dsc.header.h = h;
  entry.dsc.header.stride = static_cast<uint32_t>(w) * 2u;
  entry.dsc.data_size = static_cast<uint32_t>(w) * h * 2u;
  entry.dsc.data = reinterpret_cast<const uint8_t*>(entry.pixels);

  if (g_active_grid) {
    for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
      const Tile& t = g_active_grid->tiles[i];
      if (t.type == TILE_MEDIA && t.sensor_entity.equalsIgnoreCase(entity_id)) {
        auto& mw = g_linux_tab0_media[i];
        if (mw.cover_image) {
          lv_image_set_src(mw.cover_image, &entry.dsc);
          if (mw.cover_clip) lv_obj_remove_flag(mw.cover_clip, LV_OBJ_FLAG_HIDDEN);
          set_media_cover_text_layout(mw, true);
        }
      }
    }
  }
  update_media_popup_cover(entity_id, &entry.dsc, entry.hash);
}

namespace command_channel {
PairingState state() { return PairingState::Active; }
bool sessionReady() { return true; }
}  // namespace command_channel

// Linux DisplayManager buffer & activity shims (DRM/SDL manage framebuffers natively).
void DisplayManager::resetActivityTimer() {}
size_t DisplayManager::getBufferLines() const { return 60; }
size_t DisplayManager::getRequestedBufferLines() const { return 60; }
bool DisplayManager::isUsingFastInternalBuffer() const { return true; }
bool DisplayManager::setBufferLines(size_t) { return true; }
bool DisplayManager::setSinglePsramBufferLines(size_t) { return true; }
bool DisplayManager::restoreDrawBufferAfterSinglePsram() { return true; }
bool DisplayManager::restoreBufferLinesAfterOta(size_t) { return true; }

// Linux HTCAM/1 TCP camera stream client (decodes frames via tjpgd for LVGL).
namespace {

struct LinuxCameraStream {
  std::mutex mu;
  std::thread worker;
  std::atomic<bool> stop_req{false};
  std::atomic<bool> active{false};
  std::atomic<bool> keep_jpeg{false};
  std::atomic<bool> transport_failed{false};
  std::atomic<uint32_t> first_frame_ms{0};

  uint16_t* pending_pixels = nullptr;
  uint16_t pending_w = 0;
  uint16_t pending_h = 0;
  bool pending_ready = false;

  uint16_t* shown_pixels = nullptr;
  lv_image_dsc_t shown_dsc{};

  uint8_t* kept_jpeg = nullptr;
  size_t kept_len = 0;
  uint32_t kept_at_ms = 0;

  std::string status_text;
  bool status_error = false;
  bool status_dirty = false;
};

LinuxCameraStream g_cam_stream;

bool parseCamTcpUrl(const char* url, std::string& host, uint16_t& port, std::string& token) {
  if (!url) return false;
  static constexpr const char kScheme[] = "tcp://";
  const size_t slen = sizeof(kScheme) - 1;
  if (std::strncmp(url, kScheme, slen) != 0) return false;
  const char* p = url + slen;
  const char* slash = std::strchr(p, '/');
  if (!slash || slash == p || slash[1] == '\0') return false;
  const std::string hostport(p, static_cast<size_t>(slash - p));
  token.assign(slash + 1);
  if (hostport.empty()) return false;
  size_t colon = std::string::npos;
  if (hostport.front() == '[') {
    const size_t rb = hostport.find(']');
    if (rb == std::string::npos || rb + 2 > hostport.size() || hostport[rb + 1] != ':') return false;
    host = hostport.substr(1, rb - 1);
    colon = rb + 1;
  } else {
    colon = hostport.rfind(':');
    if (colon == std::string::npos || colon == 0) return false;
    host = hostport.substr(0, colon);
  }
  const unsigned long pv = std::strtoul(hostport.c_str() + colon + 1, nullptr, 10);
  if (pv == 0 || pv > 65535) return false;
  port = static_cast<uint16_t>(pv);
  return !host.empty() && !token.empty();
}

int connectCamTcp(const std::string& host, uint16_t port, int timeout_ms, std::atomic<bool>& stop_req) {
  struct addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  char port_str[16];
  std::snprintf(port_str, sizeof(port_str), "%u", static_cast<unsigned>(port));
  struct addrinfo* res = nullptr;
  if (getaddrinfo(host.c_str(), port_str, &hints, &res) != 0 || !res) return -1;

  int fd = -1;
  for (struct addrinfo* ai = res; ai && !stop_req.load(); ai = ai->ai_next) {
    fd = socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK, ai->ai_protocol);
    if (fd < 0) continue;
    int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
    if (rc < 0 && errno == EINPROGRESS) {
      int waited = 0;
      bool connected = false;
      while (waited < timeout_ms && !stop_req.load()) {
        struct pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        const int pr = poll(&pfd, 1, 150);
        if (pr > 0) {
          int err = 0;
          socklen_t elen = sizeof(err);
          if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) == 0 && err == 0) {
            connected = true;
          }
          break;
        }
        if (pr < 0 && errno != EINTR) break;
        waited += 150;
      }
      if (!connected) {
        close(fd);
        fd = -1;
        continue;
      }
    } else if (rc < 0) {
      close(fd);
      fd = -1;
      continue;
    }
    break;
  }
  freeaddrinfo(res);
  return fd;
}

bool camSendAll(int fd, const void* data, size_t len, std::atomic<bool>& stop_req) {
  const auto* p = static_cast<const uint8_t*>(data);
  size_t sent = 0;
  while (sent < len && !stop_req.load()) {
    struct pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLOUT;
    const int pr = poll(&pfd, 1, 200);
    if (pr == 0) continue;
    if (pr < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    const ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
    if (n <= 0) {
      if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
      return false;
    }
    sent += static_cast<size_t>(n);
  }
  return sent == len;
}

bool camRecvExact(int fd, uint8_t* dst, size_t len, std::atomic<bool>& stop_req, int timeout_ms = 15000) {
  size_t got = 0;
  int idle_ms = 0;
  while (got < len && !stop_req.load()) {
    struct pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLIN;
    const int pr = poll(&pfd, 1, 200);
    if (pr == 0) {
      idle_ms += 200;
      if (timeout_ms > 0 && idle_ms >= timeout_ms) return false;
      continue;
    }
    if (pr < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    const ssize_t n = recv(fd, dst + got, len - got, 0);
    if (n == 0) return false;
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
      return false;
    }
    got += static_cast<size_t>(n);
    idle_ms = 0;
  }
  return got == len;
}

void camStreamWorker(std::string host, uint16_t port, std::string token) {
  const int fd = connectCamTcp(host, port, 4000, g_cam_stream.stop_req);
  if (fd < 0) {
    if (!g_cam_stream.stop_req.load()) {
      std::fprintf(stderr, "[CameraStream] TCP connect to %s:%u failed\n", host.c_str(), port);
      g_cam_stream.transport_failed.store(true);
      camera_stream_set_external_status(i18n::strings(configManager.getConfig().language).camera_url_open_failed, true);
    }
    g_cam_stream.active.store(false);
    return;
  }

  const std::string req = "HTCAM/1 " + token + "\n";
  if (!camSendAll(fd, req.data(), req.size(), g_cam_stream.stop_req)) {
    close(fd);
    if (!g_cam_stream.stop_req.load()) g_cam_stream.transport_failed.store(true);
    g_cam_stream.active.store(false);
    return;
  }

  uint8_t hello[tcp_ack::kHelloBytes] = {};
  uint16_t status = 0, chunk_sz = 0;
  if (!camRecvExact(fd, hello, sizeof(hello), g_cam_stream.stop_req, 5000) ||
      !tcp_ack::decodeHello(hello, &status, &chunk_sz) ||
      status != tcp_ack::kHelloAccepted) {
    std::fprintf(stderr, "[CameraStream] Hello failed (status=%u)\n", static_cast<unsigned>(status));
    close(fd);
    if (!g_cam_stream.stop_req.load()) g_cam_stream.transport_failed.store(true);
    g_cam_stream.active.store(false);
    return;
  }
  if (chunk_sz < 1024) chunk_sz = static_cast<uint16_t>(tcp_ack::kChunkBytes);
  if (chunk_sz > 32768) chunk_sz = 32768;

  std::vector<uint8_t> jpeg;
  while (!g_cam_stream.stop_req.load()) {
    uint8_t hdr[tcp_ack::kFrameHeaderBytes] = {};
    if (!camRecvExact(fd, hdr, sizeof(hdr), g_cam_stream.stop_req, 30000)) {
      if (!g_cam_stream.stop_req.load()) g_cam_stream.transport_failed.store(true);
      break;
    }
    if (std::memcmp(hdr, tcp_ack::kFrameMagic, sizeof(tcp_ack::kFrameMagic)) != 0) {
      g_cam_stream.transport_failed.store(true);
      break;
    }
    const uint8_t type = hdr[4];
    const uint32_t seq = tcp_ack::readBe32(hdr + 8);
    const uint32_t len = tcp_ack::readBe32(hdr + 12);
    if (type == tcp_ack::kMessageEnd) break;
    if (type == tcp_ack::kMessageFlush) continue;
    if (type != tcp_ack::kMessageFrame || len == 0 || len > 512U * 1024U) {
      g_cam_stream.transport_failed.store(true);
      break;
    }

    jpeg.resize(len);
    uint32_t received = 0;
    bool ok = true;
    while (received < len && !g_cam_stream.stop_req.load()) {
      const uint32_t remain = len - received;
      const uint32_t take = remain < chunk_sz ? remain : chunk_sz;
      if (!camRecvExact(fd, jpeg.data() + received, take, g_cam_stream.stop_req, 10000)) {
        ok = false;
        break;
      }
      received += take;
      uint8_t ack[tcp_ack::kAckBytes] = {};
      tcp_ack::encodeAck(ack, seq, received);
      if (!camSendAll(fd, ack, sizeof(ack), g_cam_stream.stop_req)) {
        ok = false;
        break;
      }
    }
    if (!ok) {
      if (!g_cam_stream.stop_req.load()) g_cam_stream.transport_failed.store(true);
      break;
    }

    uint16_t w = 0, h = 0;
    uint16_t* pixels = image_screensaver_decode_picture(jpeg.data(), jpeg.size(), 0, 0, w, h);
    if (pixels && w > 0 && h > 0) {
      std::lock_guard<std::mutex> lock(g_cam_stream.mu);
      if (g_cam_stream.pending_pixels) std::free(g_cam_stream.pending_pixels);
      g_cam_stream.pending_pixels = pixels;
      g_cam_stream.pending_w = w;
      g_cam_stream.pending_h = h;
      g_cam_stream.pending_ready = true;
      g_cam_stream.status_error = false;
      if (g_cam_stream.keep_jpeg.load()) {
        const uint32_t now = millis();
        if (!g_cam_stream.kept_jpeg || now - g_cam_stream.kept_at_ms >= 3000) {
          uint8_t* copy = static_cast<uint8_t*>(std::malloc(jpeg.size()));
          if (copy) {
            std::memcpy(copy, jpeg.data(), jpeg.size());
            std::free(g_cam_stream.kept_jpeg);
            g_cam_stream.kept_jpeg = copy;
            g_cam_stream.kept_len = jpeg.size();
            g_cam_stream.kept_at_ms = now;
          }
        }
      }
    } else if (pixels) {
      std::free(pixels);
    }
  }

  close(fd);
  g_cam_stream.active.store(false);
}

}  // namespace

bool camera_stream_start(const char* url, uint32_t, bool, uint16_t, uint16_t) {
  camera_stream_stop();
  std::string host, token;
  uint16_t port = 0;
  if (!parseCamTcpUrl(url, host, port, token)) {
    std::fprintf(stderr, "[CameraStream] Unsupported camera URL: %s\n", url ? url : "(null)");
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(g_cam_stream.mu);
    if (g_cam_stream.pending_pixels) {
      std::free(g_cam_stream.pending_pixels);
      g_cam_stream.pending_pixels = nullptr;
    }
    g_cam_stream.pending_ready = false;
    g_cam_stream.status_error = false;
  }
  g_cam_stream.stop_req.store(false);
  g_cam_stream.transport_failed.store(false);
  g_cam_stream.first_frame_ms.store(0);
  g_cam_stream.active.store(true);
  g_cam_stream.worker = std::thread(camStreamWorker, std::move(host), port, std::move(token));
  return true;
}

void camera_stream_keep_jpeg(bool keep) {
  g_cam_stream.keep_jpeg.store(keep);
  if (!keep) {
    std::lock_guard<std::mutex> lock(g_cam_stream.mu);
    std::free(g_cam_stream.kept_jpeg);
    g_cam_stream.kept_jpeg = nullptr;
    g_cam_stream.kept_len = 0;
  }
}

bool camera_stream_take_kept_jpeg(uint8_t*& jpeg, size_t& bytes) {
  std::lock_guard<std::mutex> lock(g_cam_stream.mu);
  if (!g_cam_stream.kept_jpeg || g_cam_stream.kept_len == 0) {
    jpeg = nullptr;
    bytes = 0;
    return false;
  }
  jpeg = g_cam_stream.kept_jpeg;
  bytes = g_cam_stream.kept_len;
  g_cam_stream.kept_jpeg = nullptr;
  g_cam_stream.kept_len = 0;
  return true;
}

void camera_stream_stop() {
  g_cam_stream.stop_req.store(true);
  if (g_cam_stream.worker.joinable()) {
    g_cam_stream.worker.join();
  }
  g_cam_stream.active.store(false);
  std::lock_guard<std::mutex> lock(g_cam_stream.mu);
  if (g_cam_stream.pending_pixels) {
    std::free(g_cam_stream.pending_pixels);
    g_cam_stream.pending_pixels = nullptr;
  }
  g_cam_stream.pending_ready = false;
}

void camera_stream_process_ui(lv_obj_t* image, lv_obj_t* status_label) {
  uint16_t* new_pixels = nullptr;
  uint16_t new_w = 0, new_h = 0;
  std::string status_text;
  bool status_error = false;
  bool status_dirty = false;
  {
    std::lock_guard<std::mutex> lock(g_cam_stream.mu);
    if (g_cam_stream.pending_ready) {
      new_pixels = g_cam_stream.pending_pixels;
      new_w = g_cam_stream.pending_w;
      new_h = g_cam_stream.pending_h;
      g_cam_stream.pending_pixels = nullptr;
      g_cam_stream.pending_ready = false;
    }
    if (g_cam_stream.status_dirty) {
      status_text = g_cam_stream.status_text;
      status_error = g_cam_stream.status_error;
      status_dirty = true;
      g_cam_stream.status_dirty = false;
    } else {
      status_error = g_cam_stream.status_error;
    }
  }

  if (new_pixels) {
    if (image) {
      lv_image_cache_drop(&g_cam_stream.shown_dsc);
      std::free(g_cam_stream.shown_pixels);
      g_cam_stream.shown_pixels = new_pixels;
      std::memset(&g_cam_stream.shown_dsc, 0, sizeof(g_cam_stream.shown_dsc));
      g_cam_stream.shown_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
      g_cam_stream.shown_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
      g_cam_stream.shown_dsc.header.w = new_w;
      g_cam_stream.shown_dsc.header.h = new_h;
      g_cam_stream.shown_dsc.header.stride = static_cast<uint32_t>(new_w) * 2u;
      g_cam_stream.shown_dsc.data_size = static_cast<uint32_t>(new_w) * new_h * 2u;
      g_cam_stream.shown_dsc.data = reinterpret_cast<const uint8_t*>(g_cam_stream.shown_pixels);
      lv_image_set_src(image, &g_cam_stream.shown_dsc);
      lv_obj_remove_flag(image, LV_OBJ_FLAG_HIDDEN);
      lv_obj_invalidate(image);
      if (g_cam_stream.first_frame_ms.load() == 0) {
        g_cam_stream.first_frame_ms.store(millis());
      }
      if (status_label && !status_error) {
        lv_obj_add_flag(status_label, LV_OBJ_FLAG_HIDDEN);
      }
    } else {
      std::free(new_pixels);
    }
  }

  if (status_dirty && status_label) {
    if (!status_text.empty()) {
      lv_label_set_text(status_label, status_text.c_str());
      lv_obj_remove_flag(status_label, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_add_flag(status_label, LV_OBJ_FLAG_HIDDEN);
    }
  }
}

void camera_stream_set_external_status(const char* text, bool error) {
  std::lock_guard<std::mutex> lock(g_cam_stream.mu);
  g_cam_stream.status_text = text ? text : "";
  g_cam_stream.status_error = error;
  g_cam_stream.status_dirty = true;
}

bool camera_stream_status_is_error() {
  std::lock_guard<std::mutex> lock(g_cam_stream.mu);
  return g_cam_stream.status_error;
}

bool camera_stream_is_active() { return g_cam_stream.active.load(); }
uint32_t camera_stream_first_frame_ms() { return g_cam_stream.first_frame_ms.load(); }
bool camera_stream_take_transport_failure() { return g_cam_stream.transport_failed.exchange(false); }
bool camera_stream_debug_pause(uint32_t) { return false; }

namespace {

struct LinuxEnergyPeriodState {
  std::vector<EnergyEntryData> entries;
  uint32_t last_attempt_ms = 0;
  uint32_t last_response_ms = 0;
  bool awaiting = false;
};

LinuxEnergyPeriodState g_energy_day;
LinuxEnergyPeriodState g_energy_week;
LinuxEnergyPeriodState g_energy_month;
LinuxEnergyPeriodState g_energy_year;

const char* linuxNormalizeEnergyPeriod(const char* period) {
  if (!period || !*period) return "day";
  if (std::strcmp(period, "week") == 0) return "week";
  if (std::strcmp(period, "month") == 0) return "month";
  if (std::strcmp(period, "year") == 0) return "year";
  return "day";
}

LinuxEnergyPeriodState& linuxEnergyState(const char* period) {
  const char* p = linuxNormalizeEnergyPeriod(period);
  if (std::strcmp(p, "week") == 0) return g_energy_week;
  if (std::strcmp(p, "month") == 0) return g_energy_month;
  if (std::strcmp(p, "year") == 0) return g_energy_year;
  return g_energy_day;
}

}  // namespace

bool energy_request_period(const char* period, bool force) {
  if (!g_bridge_publish_cb) return false;
  const char* p = linuxNormalizeEnergyPeriod(period);
  LinuxEnergyPeriodState& st = linuxEnergyState(p);
  const uint32_t now = millis();
  if (st.awaiting && (now - st.last_attempt_ms) < 15000U) return true;
  if (!force && st.last_response_ms != 0 && (now - st.last_response_ms) < 60000U) return true;
  if (!force && st.last_attempt_ms != 0 && (now - st.last_attempt_ms) < 10000U) return true;
  st.last_attempt_ms = now;
  st.awaiting = true;
  std::string body = std::string("{\"period\":\"") + p + "\"}";
  g_bridge_publish_cb(linuxConfigTopicPrefix() + "/energy/request", body);
  return true;
}

bool energy_period_fresh(const char* period) {
  const LinuxEnergyPeriodState& st = linuxEnergyState(period);
  return st.last_response_ms != 0 && (millis() - st.last_response_ms) < 60000U;
}

bool energy_request_waiting() {
  const uint32_t now = millis();
  auto active = [now](const LinuxEnergyPeriodState& st) {
    return st.awaiting && (now - st.last_attempt_ms) < 15000U;
  };
  return active(g_energy_day) || active(g_energy_week) ||
         active(g_energy_month) || active(g_energy_year);
}

bool energy_find_entry(const String& id, const char* period, EnergyEntryData& out) {
  if (!id.length()) return false;
  const LinuxEnergyPeriodState& st = linuxEnergyState(period);
  for (const auto& e : st.entries) {
    if (e.id.equalsIgnoreCase(id)) {
      out = e;
      return true;
    }
  }
  return false;
}

String energy_source_icon(const String& id) {
  String icon = haBridgeConfig.findEntityIcon(id);
  if (icon.length()) return icon;
  const LinuxEnergyPeriodState* states[] = {&g_energy_day, &g_energy_week, &g_energy_month, &g_energy_year};
  for (const auto* st : states) {
    for (const auto& e : st->entries) {
      if (e.id.equalsIgnoreCase(id)) {
        return String(energySourceIcon(e.category, e.id, e.unit));
      }
    }
  }
  return String();
}

namespace hometiles_linux {

void applyEnergyResponse(const std::string& payload) {
  if (payload.empty()) return;
  JsonDocument doc;
  if (deserializeJson(doc, payload) != DeserializationError::Ok) return;
  const char* p = linuxNormalizeEnergyPeriod(doc["period"] | "day");
  LinuxEnergyPeriodState& st = linuxEnergyState(p);
  st.awaiting = false;
  st.last_response_ms = millis();

  JsonArrayConst entries = doc["entries"].as<JsonArrayConst>();
  if (entries.isNull()) return;

  String start = doc["start"] | "";
  std::vector<EnergyEntryData> parsed;
  parsed.reserve(entries.size());

  for (JsonObjectConst obj : entries) {
    const char* id_c = obj["id"] | "";
    if (!id_c || !*id_c) continue;
    EnergyEntryData e;
    e.id = id_c;
    e.period = p;
    e.start = start;
    e.category = obj["category"] | "";
    e.name = obj["name"] | "";
    e.unit = obj["unit"] | "";
    e.is_cost = obj["is_cost"] | false;
    e.is_total = obj["is_total"] | false;
    const int raw_sign = obj["sign"] | 1;
    e.sign = raw_sign < 0 ? -1 : 1;
    if (!e.name.length()) e.name = haBridgeConfig.findSensorName(e.id);
    if (!e.unit.length()) e.unit = haBridgeConfig.findSensorUnit(e.id);

    auto applySign = [](float v, int8_t s) { return (s < 0 && v > 0.0f) ? -v : v; };
    e.total = obj["total"].isNull() ? 0.0f : applySign(obj["total"].as<float>(), e.sign);
    if (!obj["cost"].isNull()) {
      e.cost = obj["cost"].as<float>();
      e.has_cost = true;
    }
    JsonArrayConst vals = obj["values"].as<JsonArrayConst>();
    if (!vals.isNull()) {
      for (JsonVariantConst v : vals) {
        if (e.value_count >= ENERGY_VALUES_MAX) break;
        const uint8_t idx = e.value_count++;
        if (v.isNull()) {
          e.value_valid[idx] = false;
          e.values[idx] = 0.0f;
        } else {
          const float f = applySign(v.as<float>(), e.sign);
          e.value_valid[idx] = std::isfinite(f);
          e.values[idx] = e.value_valid[idx] ? f : 0.0f;
        }
      }
    }

    if (std::strcmp(p, "day") == 0) {
      char vbuf[32];
      std::snprintf(vbuf, sizeof(vbuf), e.is_cost ? "%.2f" : "%.3f", static_cast<double>(e.total));
      haBridgeConfig.updateSensorValue(e.id, String(vbuf));
      if (g_active_grid) {
        for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
          const Tile& tile = g_active_grid->tiles[i];
          if (tile.type == TILE_ENERGY && tile.sensor_entity.equalsIgnoreCase(e.id)) {
            applySensorToSlot(i, tile, std::string(vbuf));
          }
        }
      }
      energy_tile_bars_update(e);
    }
    parsed.push_back(std::move(e));
  }

  st.entries = std::move(parsed);
  queue_energy_popup_refresh(p);
}

void serviceLinuxEnergyPeriodic() {
  if (!g_bridge_publish_cb) return;
  if (!haBridgeConfig.hasEnergyEntries() && !energy_tiles_alive()) return;
  const uint32_t now = millis();
  if (g_energy_day.last_response_ms == 0) {
    if (g_energy_day.last_attempt_ms == 0 || (now - g_energy_day.last_attempt_ms) >= 15000U) {
      energy_request_period("day", true);
    }
  } else if ((now - g_energy_day.last_response_ms) >= 300000U) {
    energy_request_period("day", false);
  }
}

}  // namespace hometiles_linux

namespace local_camera {
bool supported() { return false; }
bool enabled() { return false; }
bool bridgeCapability() { return false; }
bool bridgeStreamCapability() { return false; }
}  // namespace local_camera

// ============================================================================
// Minimal tile_icon_source implementation
// ============================================================================

namespace tile_icon_source {

namespace {
String rulePayloadState(const char* payload) {
  String state;
  if (!payload) return state;
  while (*payload == ' ' || *payload == '\t' || *payload == '\r' || *payload == '\n') ++payload;
  if (*payload != '{') {
    state = payload;
    state.trim();
    return state;
  }
  JsonDocument doc;
  if (deserializeJson(doc, payload) == DeserializationError::Ok && doc["state"].is<const char*>()) {
    state = doc["state"].as<const char*>();
    state.trim();
  }
  return state;
}

bool ruleStateKnown(const String& state) {
  String low = state;
  low.toLowerCase();
  return low.length() && low != "unavailable" && low != "unknown" && low != "none" && low != "null";
}

bool ruleSwitchDomain(const String& domain) {
  return domain == "light" || domain == "switch" || domain == "input_boolean" ||
         domain == "automation" || domain == "fan" || domain == "humidifier" ||
         domain == "remote" || domain == "siren";
}
}  // namespace

bool cached_payload(const String& entity, String& out) {
  if (!entity.length()) return false;
  std::string val;
  if (!hometiles_linux::getCachedEntityPayload(entity.c_str(), val)) return false;
  out = String(val.c_str());
  return true;
}

String rule_entity(const Tile& tile) {
  if (!tileTypeHasIconColors(tile.type) || !tile.icon_colors.length()) return String();
  const tile_icon_colors::Source layer = tile_icon_colors::source_of(tile.icon_colors.c_str());
  if (layer.mode == tile_icon_colors::SourceMode::None || !layer.enabled) return String();
  if (layer.self) return tile.sensor_entity;
  if (!layer.entity || !layer.entity_len) return String();
  return String(std::string(layer.entity, layer.entity_len).c_str());
}

bool rule_color(const Tile& tile, uint32_t& rgb, tile_icon_colors::RowFill* fill, tile_icon_colors::Icon* icon) {
  if (fill) *fill = tile_icon_colors::RowFill::Inherit;
  if (icon) *icon = tile_icon_colors::Icon{};
  if (!tileTypeHasIconColors(tile.type) || !tile.icon_colors.length()) return false;
  const tile_icon_colors::Source layer = tile_icon_colors::source_of(tile.icon_colors.c_str());
  const String entity = rule_entity(tile);
  if (!entity.length()) return false;
  String payload;
  if (!cached_payload(entity, payload)) return false;
  String domain;
  const int dot = entity.indexOf('.');
  if (dot > 0) domain = entity.substring(0, dot);
  if (layer.mode == tile_icon_colors::SourceMode::Auto) {
    if (ruleSwitchDomain(domain)) {
      const SwitchState st = parseSwitchPayload(payload.c_str());
      if (!st.available || !st.has_state) return false;
      rgb = switch_state_icon_color(st);
      return true;
    }
    if (domain == "climate") {
      const ClimateState st = parseClimatePayload(payload.c_str());
      if (!st.valid || !st.available) return false;
      rgb = climate_visual_color(st);
      return true;
    }
    if (domain == "cover") {
      return cover_payload_icon_color(payload.c_str(), rgb, nullptr);
    }
    if (domain == "binary_sensor") {
      const BinarySensorState st = parse_binary_sensor_payload(payload.c_str());
      if (!st.valid || !st.available ||
          (st.value != BinarySensorValue::On && st.value != BinarySensorValue::Off)) {
        return false;
      }
      rgb = binary_sensor_visual_color(st);
      return true;
    }
    return false;
  }
  const String state = rulePayloadState(payload.c_str());
  if (!ruleStateKnown(state)) return false;
  const char* display = nullptr;
  if (domain == "binary_sensor") {
    const BinarySensorState parsed = parse_binary_sensor_payload(payload.c_str());
    if (parsed.value == BinarySensorValue::On || parsed.value == BinarySensorValue::Off) {
      display = i18n::binary_sensor_state_label(configManager.getConfig().language,
                                                binary_sensor_state_name(parsed.value),
                                                String(parsed.device_class));
    }
  }
  return tile_icon_colors::resolve(tile.icon_colors.c_str(), state.c_str(), display, rgb, false, fill, icon);
}

void apply_initial(lv_obj_t* icon, const Tile& tile) {
  if (!icon) return;
  uint32_t fixed = ui_theme::icon();
  if (tile.icon_colors.length()) {
    tile_icon_colors::resolve(tile.icon_colors.c_str(), "", nullptr, fixed);
  }
  tile_icon_disc::set_icon_color(icon, lv_color_hex(fixed & 0xFFFFFFu));
}

lv_obj_t* card_icon(lv_obj_t* card) {
  if (!card) return nullptr;
  const uint32_t count = lv_obj_get_child_count(card);
  for (uint32_t i = 0; i < count; ++i) {
    lv_obj_t* child = lv_obj_get_child(card, static_cast<int32_t>(i));
    if (tile_icon_disc::is_disc(child)) return tile_icon_disc::icon_of(child);
  }
  return nullptr;
}

void refresh_card(lv_obj_t* card, const Tile& tile) {
  if (!card) return;
  lv_obj_t* icon = card_icon(card);
  const tile_icon_colors::Source layer = tile_icon_colors::source_of(tile.icon_colors.c_str());
  uint32_t rule_rgb = 0;
  tile_icon_colors::RowFill row_fill = tile_icon_colors::RowFill::Inherit;
  tile_icon_colors::Icon rule_glyph;
  const bool colored = layer.mode != tile_icon_colors::SourceMode::None && layer.enabled &&
                       rule_color(tile, rule_rgb, &row_fill, &rule_glyph);
  const bool rule_icon = colored && tile_icon_colors::rule_colors_icon(layer);

  if (icon) {
    if (rule_icon) {
      tile_icon_disc::force_icon_color(icon, lv_color_hex(rule_rgb & 0xFFFFFFu));
    } else {
      tile_icon_disc::release_icon_color(icon);
      if (tile.icon_colors.length()) {
        uint32_t fixed = 0;
        if (tile_icon_colors::resolve(tile.icon_colors.c_str(), "", nullptr, fixed)) {
          const uint32_t cur = tile_icon_disc::icon_color(icon);
          if (cur == (ui_theme::text() & 0xFFFFFFu) || cur == 0xFFFFFFu) {
            tile_icon_disc::set_icon_color(icon, lv_color_hex(fixed & 0xFFFFFFu));
          }
        }
      }
    }
    if (layer.mode != tile_icon_colors::SourceMode::None && tile.type != TILE_WEATHER) {
      tile_rule_icon::show(icon, rule_icon ? rule_glyph : tile_icon_colors::Icon{});
    }
  }
  if (layer.mode != tile_icon_colors::SourceMode::None) {
    tile_icon_disc::set_rule_fill(
        card, tile_icon_color_rules::rule_fill_of(colored ? row_fill : tile_icon_colors::RowFill::Inherit));
  }
  const bool effective_fill =
      (row_fill == tile_icon_colors::RowFill::On) ||
      (row_fill != tile_icon_colors::RowFill::Off && tileFills(tile));
  if (icon && !tileTransparent(tile)) {
    const uint32_t base =
        tile.bg_color != 0 ? (tile.bg_color & 0xFFFFFFu) : (ui_theme::card() & 0xFFFFFFu);
    uint32_t bg = base;
    if (effective_fill) {
      const uint32_t icon_rgb = tile_icon_disc::icon_color(icon);
      const tile_tint::Choice choice =
          tile_tint::choose(false, 0, 0, tile_icon_colors::kTintDefault, icon_rgb);
      if (choice.percent > 0) {
        bg = tile_tint::background(base, choice.color, choice.percent);
      }
    }
    lv_obj_set_style_bg_color(card, lv_color_hex(bg), LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_bg_color(card, lv_color_hex(brighten_rgb_color(bg, 18)),
                              LV_PART_MAIN | LV_STATE_PRESSED);
  }
  // Refresh discs so glow color picks up the updated icon color & card background.
  const uint32_t count = lv_obj_get_child_count(card);
  for (uint32_t i = 0; i < count; ++i) {
    lv_obj_t* child = lv_obj_get_child(card, static_cast<int32_t>(i));
    if (tile_icon_disc::is_disc(child)) {
      tile_icon_disc::refresh_fills(child);
    }
  }
}
void set_card_base(lv_obj_t*, uint32_t) {}
void change_surface(lv_obj_t*, uint8_t, const Tile*) {}
void recolor_surface(lv_obj_t*, int8_t, int8_t) {}
void set_cover_color(lv_obj_t*, bool, uint32_t) {}
bool card_cover_color(lv_obj_t*, uint32_t&) { return false; }
void refresh_controls(lv_obj_t*) {}

tone_color::Fill control_fill(lv_obj_t* card, bool pressed) {
  lv_obj_t* icon = card_icon(card);
  lv_obj_t* disc = icon ? tile_icon_disc::disc_of(icon) : nullptr;
  const uint32_t rgb = icon ? tile_icon_disc::icon_color(icon) : 0;
  const bool tinted = disc && tile_icon_disc::glow_of(disc) && tile_icon_disc::icon_color_tints(rgb);
  return tile_icon_disc::tile_fill(card, tile_icon_disc::card_state_color(card, pressed), rgb,
                                   tinted, pressed, tile_icon_disc::see_through(card),
                                   ui_surface_style::icon_glow_percent());
}

uint32_t popup_background(lv_obj_t*, uint32_t fallback) { return fallback; }
void preview_popup_tile_icon(uint32_t) {}
void forget_popup_source(lv_obj_t*) {}
void open_popup_without_tile() {}
void settle_filled(lv_obj_t*) {}
bool popup_tile_circle(uint32_t, uint32_t&, uint8_t&, uint32_t&) { return false; }

}  // namespace tile_icon_source

// ============================================================================
// Minimal UIManager navigation bridge
// ============================================================================

UIManager uiManager;

void UIManager::switchToTab(uint8_t) {}
void UIManager::switchToFolder(uint16_t folder_id) {
  if (g_folder_switch_cb) g_folder_switch_cb(folder_id);
}
void UIManager::requestSettingsAccess() {
  if (g_settings_access_cb) g_settings_access_cb();
}
void UIManager::requestFolderAccess(uint16_t folder_id, const String&, const String&,
                                    uint32_t, uint32_t) {
  switchToFolder(folder_id);
}
