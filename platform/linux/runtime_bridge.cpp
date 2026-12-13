#include "runtime_bridge.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <lvgl.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <vector>

#include "src/audio/speaker.h"
#include "src/core/config/config_manager.h"
#include "src/core/i18n/i18n.h"
#include "src/core/power/battery_state.h"
#include "src/core/power/power_manager.h"
#include "src/io/hardware_io.h"
#include "src/network/bridge/ha_bridge_config.h"
#include "src/tiles/config/tile_config.h"
#include "src/tiles/config/tile_icon_colors.h"
#include "src/tiles/icons/mdi_icons.h"
#include "src/tiles/runtime/tile_icon_disc.h"
#include "src/tiles/runtime/tile_icon_source.h"
#include "src/tiles/runtime/tile_renderer.h"
#include "src/tiles/runtime/tile_renderer_shared.h"
#include "src/types/energy/energy_data.h"
#include "src/types/power_flow/flow_updates.h"
#include "src/types/value/value_control.h"
#include "src/types/weather/tile_layout.h"
#include "src/types/weather/weather_icons.h"
#include "src/ui/navigation/view_navigation.h"
#include "src/ui/popups/energy/energy_popup.h"
#include "src/ui/popups/popup_shell.h"
#include "src/ui/popups/sensor/sensor_popup.h"
#include "src/ui/popups/weather/weather_popup.h"
#include "src/ui/screensaver/image_screensaver.h"
#include "src/ui/shared/ui_theme.h"
#include "src/ui/shared/value_unit.h"
#include "src/ui/ui_manager.h"
#include "src/video/local_camera/local_camera.h"

namespace {
std::function<void(uint16_t)> g_folder_switch_cb;
std::function<void()> g_settings_access_cb;

std::vector<SensorTileWidgets> g_linux_tab0_sensors(TILES_PER_GRID);
std::vector<WeatherTileWidgets> g_linux_tab0_weather(TILES_PER_GRID);
const TileGridConfig* g_active_grid = nullptr;
const TileGridConfig* g_build_grid = nullptr;
std::unordered_map<std::string, std::string> g_weather_payload_cache;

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

std::string formatSensorValue(const std::string& raw, uint8_t decimals) {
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
  if (!w.value_label && !w.gauge && !w.chart) return;

  const std::string formatted = formatSensorValue(payload, tile.sensor_decimals);
  String unit = tile.sensor_unit;
  if (!unit.length()) {
    unit = haBridgeConfig.findSensorUnit(tile.sensor_entity);
  }
  if (w.value_label) {
    value_unit::show(w.value_label, w.unit_label, String(formatted.c_str()), unit);
  }
  double num = 0.0;
  if (parseDoubleStrict(payload, num)) {
    if (w.gauge && w.gauge_max > w.gauge_min) {
      const double ratio = (num - w.gauge_min) / (w.gauge_max - w.gauge_min);
      const double clamped = std::max(0.0, std::min(1.0, ratio));
      lv_arc_set_value(w.gauge, static_cast<int32_t>(std::lround(clamped * GAUGE_ARC_STEPS)));
    }
    if (w.chart && w.series) {
      lv_chart_set_next_value(w.chart, w.series, static_cast<int32_t>(std::lround(num * 10.0)));
      lv_chart_refresh(w.chart);
    }
  }
}

const char* activeLanguageCode() {
  const DeviceConfig cfg = configManager.getConfig();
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
    if (icon_name.length()) {
      const String glyph = weather_icons::text(
          icon_name, colored ? weather_icons::Style::Colored : weather_icons::Style::Outline);
      if (glyph.length()) {
        lv_label_set_text(w.icon_label, glyph.c_str());
        const uint32_t tint = colored ? weather_icons::tint(icon_name) : ui_theme::icon();
        tile_icon_disc::set_icon_color(w.icon_label, lv_color_hex(tint ? tint : ui_theme::text()));
        tile_icon_disc::set_icon_hidden(w.icon_label, false);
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

  const String cond_disp = weatherConditionDisplay(cond);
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

void resetTileWidgetSlots(const TileGridConfig* active_grid) {
  g_active_grid = active_grid;
  g_build_grid = active_grid;
  g_linux_tab0_sensors.assign(TILES_PER_GRID, SensorTileWidgets{});
  g_linux_tab0_weather.assign(TILES_PER_GRID, WeatherTileWidgets{});
  g_tab0_sensors = g_linux_tab0_sensors.data();
  g_tab0_weather = g_linux_tab0_weather.data();
}

void applySensorStateUpdate(const std::string& entity_id, const std::string& payload) {
  if (entity_id.empty()) return;
  haBridgeConfig.updateSensorValue(String(entity_id.c_str()), String(payload.c_str()));
  power_flow_entity_changed(entity_id.c_str());

  if (!g_active_grid) return;
  for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& tile = g_active_grid->tiles[i];
    if ((tile.type == TILE_SENSOR || tile.type == TILE_ENERGY) &&
        tile.sensor_entity.equalsIgnoreCase(entity_id.c_str())) {
      applySensorToSlot(i, tile, payload);
    }
  }
}

void applyWeatherStateUpdate(const std::string& entity_id, const std::string& payload) {
  if (entity_id.empty() || payload.empty()) return;
  g_weather_payload_cache[entity_id] = payload;

  if (!g_active_grid) return;
  for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& tile = g_active_grid->tiles[i];
    if (tile.type == TILE_WEATHER &&
        tile.sensor_entity.equalsIgnoreCase(entity_id.c_str())) {
      applyWeatherToSlot(i, tile, payload);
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
    } else if (tile.type == TILE_WEATHER && tile.sensor_entity.length()) {
      auto it = g_weather_payload_cache.find(std::string(tile.sensor_entity.c_str()));
      if (it != g_weather_payload_cache.end()) {
        applyWeatherToSlot(i, tile, it->second);
      }
    }
  }
}

void collectGridEntities(const TileGridConfig& grid,
                         std::vector<std::string>& sensor_entities,
                         std::vector<std::string>& weather_entities) {
  for (uint8_t i = 0; i < TILES_PER_GRID; ++i) {
    const Tile& tile = grid.tiles[i];
    if ((tile.type == TILE_SENSOR || tile.type == TILE_ENERGY) && tile.sensor_entity.length()) {
      pushUniqueEntity(sensor_entities, std::string(tile.sensor_entity.c_str()));
    } else if (tile.type == TILE_WEATHER && tile.sensor_entity.length()) {
      pushUniqueEntity(weather_entities, std::string(tile.sensor_entity.c_str()));
      if (tile.weather_temperature_sensor.length()) {
        pushUniqueEntity(sensor_entities, std::string(tile.weather_temperature_sensor.c_str()));
      }
      if (tile.weather_humidity_sensor.length()) {
        pushUniqueEntity(sensor_entities, std::string(tile.weather_humidity_sensor.c_str()));
      }
    } else if (tile.type == TILE_POWER_FLOW && tile.flow_entities.length()) {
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
  }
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

// ============================================================================
// Popup, capability, power, energy & editable runtime bridges for Linux
// ============================================================================

bool popup_shell_active() { return false; }
bool image_screensaver_covers_ui() { return false; }
bool batteryStateSupportsMeasurement() { return false; }
void tile_graph_request_soon() {}

PowerManager powerManager;
HardwareIoManager hardwareIo;
HardwareIoManager::HardwareIoManager() {}
void HardwareIoManager::appendBridgeJson(String&) const {}

bool sensor_popup_should_use_state_history(const String&, const String&) {
  return false;
}
void sensor_popup_prefetch_history(const String&) {}

void show_sensor_popup(const SensorPopupInit& init) {
  std::printf("[Popup] Sensor tap: %s (%s)\n",
              init.entity_id.c_str(), init.title.c_str());
}

void show_weather_popup(const WeatherPopupInit& init) {
  std::printf("[Popup] Weather tap: %s (%s)\n",
              init.entity_id.c_str(), init.title.c_str());
}

void show_energy_popup(const EnergyPopupInit& init) {
  std::printf("[Popup] Energy tap: %s (%s)\n",
              init.entity_id.c_str(), init.title.c_str());
}

EditableValue parse_editable_value(const String&) { return EditableValue{}; }
void editable_configuration_changed() {}

bool energy_request_period(const char*, bool) { return false; }
bool energy_find_entry(const String&, const char*, EnergyEntryData&) {
  return false;
}
String energy_source_icon(const String& id) {
  return haBridgeConfig.findEntityIcon(id);
}

namespace local_camera {
bool supported() { return false; }
bool enabled() { return false; }
bool bridgeCapability() { return false; }
bool bridgeStreamCapability() { return false; }
}  // namespace local_camera

namespace speaker {
bool supported() { return false; }
bool ready() { return false; }
bool bridgeCapability() { return false; }
bool micCapability() { return false; }
}  // namespace speaker

// ============================================================================
// Minimal tile_icon_source implementation
// ============================================================================

namespace tile_icon_source {

bool cached_payload(const String&, String&) { return false; }
bool rule_color(const Tile&, uint32_t&, tile_icon_colors::RowFill*, tile_icon_colors::Icon*) {
  return false;
}
String rule_entity(const Tile&) { return String(); }

void apply_initial(lv_obj_t* icon, const Tile& tile) {
  if (!icon) return;
  uint32_t fixed = ui_theme::icon();
  if (tile.icon_colors.length()) {
    tile_icon_colors::resolve(tile.icon_colors.c_str(), "", nullptr, fixed);
  }
  tile_icon_disc::set_icon_color(icon, lv_color_hex(fixed & 0xFFFFFFu));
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
