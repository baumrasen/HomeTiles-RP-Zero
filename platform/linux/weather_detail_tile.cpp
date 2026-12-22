#include "weather_detail_tile.h"
#include "weather_icon_packs.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "src/core/config/config_manager.h"
#include "src/fonts/ui_fonts.h"
#include "src/core/i18n/i18n.h"
#include "src/tiles/runtime/tile_renderer_shared.h"
#include "src/types/weather/weather_icons.h"
#include "src/ui/popups/weather/weather_popup.h"
#include "src/ui/shared/ui_theme.h"

LV_FONT_DECLARE(ui_font_16);
LV_FONT_DECLARE(ui_font_20);
LV_FONT_DECLARE(ui_font_24);

namespace hometiles_linux {
namespace {

constexpr uint8_t kMaxDetailDays = 6;
constexpr uint8_t kQuarterSlots = 4;  // 06:00, 12:00, 18:00, 23:00

uint8_t resolveDetailDayCount(const Tile& tile) {
  if (tile.span_h < 2) return 0;
  if (tile.sensor_decimals >= 3 && tile.sensor_decimals <= kMaxDetailDays) {
    return tile.sensor_decimals;
  }
  if (tile.sensor_decimals == 0) return 0;
  return tile.span_h >= 3 ? 5 : 0;
}

struct DetailDayRow {
  lv_obj_t* divider = nullptr;
  lv_obj_t* container = nullptr;
  lv_obj_t* day_label = nullptr;
  lv_obj_t* temp_label = nullptr;
  lv_obj_t* icons[kQuarterSlots] = {};
  lv_obj_t* icon_imgs[kQuarterSlots] = {};
  lv_obj_t* rain_label = nullptr;
  lv_obj_t* wind_badge = nullptr;
  lv_obj_t* wind_label = nullptr;
};

struct WeatherDetailSlot {
  lv_obj_t* card = nullptr;
  lv_obj_t* header_title = nullptr;
  lv_obj_t* header_now = nullptr;
  lv_obj_t* report_label = nullptr;
  uint8_t max_days = 5;
  DetailDayRow rows[kMaxDetailDays];
  bool has_last = false;
  String entity_id;
  Tile last_tile{};
  std::string last_payload;
};

std::vector<WeatherDetailSlot> g_slots(TILES_PER_GRID);

struct EnrichedDay {
  double prob = -1.0;
  double wind = -1.0;
  double gust = -1.0;
  std::string bearing;
};

std::mutex g_enrich_mu;
std::map<std::string, EnrichedDay> g_enriched_by_date;
int g_enriched_weather_code = -1;
std::atomic<bool> g_enrich_dirty{false};
std::atomic<bool> g_enrich_running{false};
std::atomic<uint64_t> g_enrich_last_s{0};

std::string wmoCodeDescription(int code) {
  const bool de = (std::strncmp(configManager.getConfig().language, "de", 2) == 0);
  switch (code) {
    case 0: return de ? "Wolkenlos" : "Clear sky";
    case 1: return de ? "Bewölkung abnehmend" : "Mainly clear";
    case 2: return de ? "Bewölkung unverändert" : "Partly cloudy";
    case 3: return de ? "Bewölkung zunehmend" : "Overcast";
    case 45: return de ? "Nebel" : "Fog";
    case 48: return de ? "Nebel mit Reifbildung" : "Depositing rime fog";
    case 51: return de ? "Leichter Sprühregen" : "Light drizzle";
    case 53: return de ? "Mäßiger Sprühregen" : "Moderate drizzle";
    case 55: return de ? "Starker Sprühregen" : "Dense drizzle";
    case 56: return de ? "Leichter gefrierender Sprühregen" : "Light freezing drizzle";
    case 57: return de ? "Starker gefrierender Sprühregen" : "Dense freezing drizzle";
    case 61: return de ? "Leichter Regen" : "Slight rain";
    case 63: return de ? "Mäßiger Regen" : "Moderate rain";
    case 65: return de ? "Starker Regen" : "Heavy rain";
    case 66: return de ? "Leichter gefrierender Regen" : "Light freezing rain";
    case 67: return de ? "Starker gefrierender Regen" : "Heavy freezing rain";
    case 71: return de ? "Leichter Schneefall" : "Slight snow fall";
    case 73: return de ? "Mäßiger Schneefall" : "Moderate snow fall";
    case 75: return de ? "Starker Schneefall" : "Heavy snow fall";
    case 77: return de ? "Schneegriesel" : "Snow grains";
    case 80: return de ? "Leichter Regenschauer" : "Slight rain showers";
    case 81: return de ? "Mäßiger Regenschauer" : "Moderate rain showers";
    case 82: return de ? "Starker Regenschauer" : "Violent rain showers";
    case 85: return de ? "Leichter Schneeschauer" : "Slight snow showers";
    case 86: return de ? "Starker Schneeschauer" : "Heavy snow showers";
    case 95: return de ? "Gewitter" : "Thunderstorm";
    case 96: return de ? "Gewitter mit leichtem Hagel" : "Thunderstorm with slight hail";
    case 99: return de ? "Gewitter mit starkem Hagel" : "Thunderstorm with heavy hail";
    default: return "";
  }
}

std::string compassFromDegrees(double deg) {
  if (!std::isfinite(deg)) return "";
  double norm = std::fmod(deg, 360.0);
  if (norm < 0.0) norm += 360.0;
  static const char* kDe[8] = {"N", "NO", "O", "SO", "S", "SW", "W", "NW"};
  static const char* kEn[8] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  const bool de = (std::strncmp(configManager.getConfig().language, "de", 2) == 0);
  const unsigned idx = static_cast<unsigned>(std::lround(norm / 45.0)) & 7u;
  return de ? kDe[idx] : kEn[idx];
}

void readWeatherLatLon(double& lat, double& lon) {
  lat = 50.6818;
  lon = 9.9299;
  std::ifstream in("/etc/hometiles/linux.conf");
  if (!in.is_open()) return;
  std::string line;
  while (std::getline(in, line)) {
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = line.substr(0, eq);
    std::string v = line.substr(eq + 1);
    auto trim = [](std::string& s) {
      while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
      while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
    };
    trim(k);
    trim(v);
    if (k == "weather_lat") {
      const double x = std::atof(v.c_str());
      if (std::isfinite(x) && x >= -90.0 && x <= 90.0 && x != 0.0) lat = x;
    } else if (k == "weather_lon") {
      const double x = std::atof(v.c_str());
      if (std::isfinite(x) && x >= -180.0 && x <= 180.0 && x != 0.0) lon = x;
    }
  }
}

void triggerWeatherEnrichmentIfDue() {
  const uint64_t now_s = static_cast<uint64_t>(std::time(nullptr));
  const uint64_t last_s = g_enrich_last_s.load();
  if (last_s != 0 && now_s - last_s < 1800) return;
  bool expected = false;
  if (!g_enrich_running.compare_exchange_strong(expected, true)) return;
  g_enrich_last_s.store(now_s);

  std::thread([]() {
    double lat = 50.6818, lon = 9.9299;
    readWeatherLatLon(lat, lon);
    char cmd[512];
    std::snprintf(
        cmd, sizeof(cmd),
        "curl -s --max-time 6 \"https://api.open-meteo.com/v1/dwd-icon?latitude=%.4f&longitude=%.4f"
        "&current=weather_code"
        "&daily=precipitation_probability_max,wind_speed_10m_max,wind_gusts_10m_max,wind_direction_10m_dominant"
        "&timezone=Europe%%2FBerlin&forecast_days=6\"",
        lat, lon);
    FILE* fp = popen(cmd, "r");
    std::string body;
    if (fp) {
      char buf[1024];
      size_t n = 0;
      while ((n = std::fread(buf, 1, sizeof(buf), fp)) > 0 && body.size() < 32768) {
        body.append(buf, n);
      }
      pclose(fp);
    }
    if (!body.empty()) {
      JsonDocument doc;
      if (deserializeJson(doc, body) == DeserializationError::Ok) {
        JsonObjectConst daily = doc["daily"].as<JsonObjectConst>();
        JsonArrayConst times = daily["time"].as<JsonArrayConst>();
        JsonArrayConst probs = daily["precipitation_probability_max"].as<JsonArrayConst>();
        JsonArrayConst winds = daily["wind_speed_10m_max"].as<JsonArrayConst>();
        JsonArrayConst gusts = daily["wind_gusts_10m_max"].as<JsonArrayConst>();
        JsonArrayConst dirs = daily["wind_direction_10m_dominant"].as<JsonArrayConst>();
        if (!times.isNull()) {
          std::map<std::string, EnrichedDay> parsed;
          for (size_t i = 0; i < times.size(); ++i) {
            const char* ds = times[i].as<const char*>();
            if (!ds || std::strlen(ds) < 10) continue;
            EnrichedDay ed;
            if (!probs.isNull() && i < probs.size() && !probs[i].isNull()) ed.prob = probs[i].as<double>();
            if (!winds.isNull() && i < winds.size() && !winds[i].isNull()) ed.wind = winds[i].as<double>();
            if (!gusts.isNull() && i < gusts.size() && !gusts[i].isNull()) ed.gust = gusts[i].as<double>();
            if (!dirs.isNull() && i < dirs.size() && !dirs[i].isNull()) ed.bearing = compassFromDegrees(dirs[i].as<double>());
            parsed[std::string(ds, 10)] = ed;
          }
          int cur_wmo = -1;
          JsonObjectConst cur = doc["current"].as<JsonObjectConst>();
          if (!cur.isNull() && !cur["weather_code"].isNull()) {
            cur_wmo = cur["weather_code"].as<int>();
          }
          if (!parsed.empty() || cur_wmo >= 0) {
            std::lock_guard<std::mutex> lock(g_enrich_mu);
            if (!parsed.empty()) g_enriched_by_date = std::move(parsed);
            if (cur_wmo >= 0) g_enriched_weather_code = cur_wmo;
            g_enrich_dirty.store(true);
          }
        }
      }
    }
    g_enrich_running.store(false);
  }).detach();
}

const char* firstStr(JsonVariantConst a, JsonVariantConst b = {},
                     JsonVariantConst c = {}, JsonVariantConst d = {}) {
  if (a.is<const char*>()) {
    const char* s = a.as<const char*>();
    if (s && s[0] != '\0') return s;
  }
  if (b.is<const char*>()) {
    const char* s = b.as<const char*>();
    if (s && s[0] != '\0') return s;
  }
  if (c.is<const char*>()) {
    const char* s = c.as<const char*>();
    if (s && s[0] != '\0') return s;
  }
  if (d.is<const char*>()) {
    const char* s = d.as<const char*>();
    if (s && s[0] != '\0') return s;
  }
  return "";
}

const char* activeLang() {
  const DeviceConfig& cfg = configManager.getConfig();
  return cfg.language[0] != '\0' ? cfg.language : "de";
}

String conditionToIcon(const String& cond) {
  if (cond.equalsIgnoreCase("sunny")) return "weather-sunny";
  if (cond.equalsIgnoreCase("clear-night")) return "weather-night";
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

int conditionSeverity(const String& icon) {
  if (icon.indexOf("lightning") >= 0) return 7;
  if (icon.indexOf("hail") >= 0) return 6;
  if (icon.indexOf("snowy") >= 0) return 5;
  if (icon.indexOf("pouring") >= 0) return 4;
  if (icon.indexOf("rainy") >= 0) return 3;
  if (icon.indexOf("fog") >= 0) return 2;
  if (icon.indexOf("cloudy") >= 0) return 1;
  return 0;
}

String extractDatePart(const char* iso) {
  if (!iso || std::strlen(iso) < 10) return String();
  char buf[11];
  std::memcpy(buf, iso, 10);
  buf[10] = '\0';
  return String(buf);
}

int extractHourPart(const char* iso) {
  if (!iso || std::strlen(iso) < 13) return -1;
  const char* t = std::strchr(iso, 'T');
  if (!t) t = std::strchr(iso, ' ');
  if (!t || std::strlen(t) < 3) return -1;
  return std::atoi(t + 1);
}

std::string formatDayHeading(const String& iso_date, uint8_t row_idx) {
  const char* lang = activeLang();
  const bool de = (std::strncmp(lang, "de", 2) == 0);
  if (row_idx == 0) return de ? "Heute" : "Today";
  if (row_idx == 1) return de ? "Morgen" : "Tomorrow";
  if (iso_date.length() >= 10 && iso_date[4] == '-' && iso_date[7] == '-') {
    // YYYY-MM-DD -> DD.MM.YYYY
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%.2s.%.2s.%.4s",
                  iso_date.c_str() + 8, iso_date.c_str() + 5, iso_date.c_str());
    return std::string(buf);
  }
  return "--";
}

std::string formatCompass(JsonVariantConst bearing_var) {
  if (bearing_var.isNull()) return "";
  if (bearing_var.is<const char*>()) {
    const char* s = bearing_var.as<const char*>();
    if (!s || s[0] == '\0') return "";
    std::string out(s);
    if (std::strncmp(activeLang(), "de", 2) == 0) {
      for (char& ch : out) {
        if (ch == 'E') ch = 'O';
      }
    }
    return out;
  }
  if (!bearing_var.is<double>() && !bearing_var.is<int>()) return "";
  const double deg = bearing_var.as<double>();
  if (!std::isfinite(deg)) return "";
  double norm = std::fmod(deg, 360.0);
  if (norm < 0.0) norm += 360.0;
  static const char* kDe[8] = {"N", "NO", "O", "SO", "S", "SW", "W", "NW"};
  static const char* kEn[8] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  const bool de = (std::strncmp(activeLang(), "de", 2) == 0);
  const unsigned idx = static_cast<unsigned>(std::lround(norm / 45.0)) & 7u;
  return de ? kDe[idx] : kEn[idx];
}

struct HourlyDaySummary {
  String slot_icon[kQuarterSlots];
  int slot_sev[kQuarterSlots] = {-1, -1, -1, -1};
  double precip_sum = 0.0;
  bool has_precip = false;
  double max_prob = -1.0;
  double max_wind = -1.0;
  double max_gust = -1.0;
  std::string bearing;
};

int quarterBucket(int hour) {
  if (hour < 0) return -1;
  if (hour <= 8) return 0;   // Morning
  if (hour <= 14) return 1;  // Noon
  if (hour <= 20) return 2;  // Evening
  return 3;                  // Night (21..23)
}

struct WeatherDetailClickData {
  String entity_id;
  String title;
  uint32_t bg_color = 0;
  bool colored_icons = true;
  String temperature_sensor;
  String humidity_sensor;
};

void onWeatherDetailCardClicked(lv_event_t* e) {
  auto* data = static_cast<WeatherDetailClickData*>(lv_event_get_user_data(e));
  if (!data || !data->entity_id.length()) return;
  WeatherPopupInit init;
  init.entity_id = data->entity_id;
  init.title = data->title;
  init.bg_color = data->bg_color;
  init.colored_icons = data->colored_icons;
  init.temperature_sensor = data->temperature_sensor;
  init.humidity_sensor = data->humidity_sensor;
  show_weather_popup(init);
}

void onWeatherDetailCardDeleted(lv_event_t* e) {
  delete static_cast<WeatherDetailClickData*>(lv_event_get_user_data(e));
}

}  // namespace

bool shouldUseWeatherDetailLayout(const Tile& tile) {
  return resolveDetailDayCount(tile) >= 3;
}

void resetWeatherDetailSlots() {
  for (auto& s : g_slots) s = WeatherDetailSlot{};
}

bool hasWeatherDetailSlot(uint8_t index) {
  return index < g_slots.size() && g_slots[index].card != nullptr;
}

lv_obj_t* renderWeatherDetailTile(lv_obj_t* parent, int col, int row,
                                  const Tile& tile, uint8_t index) {
  lv_obj_t* card = lv_button_create(parent);
  lv_obj_set_style_bg_color(card, lv_color_hex(ui_theme::card()), LV_PART_MAIN | LV_STATE_DEFAULT);
  lv_obj_set_style_bg_color(card, lv_color_hex(ui_theme::card()), LV_PART_MAIN | LV_STATE_PRESSED);
  lv_obj_set_style_radius(card, 22, 0);
  lv_obj_set_style_border_width(card, 0, 0);
  const uint8_t configured_days = std::max<uint8_t>(3, resolveDetailDayCount(tile));
  const bool compact = (tile.span_h <= 2);
  lv_obj_set_style_pad_hor(card, compact ? 14 : 18, 0);
  lv_obj_set_style_pad_ver(card, compact ? 10 : 14, 0);
  lv_obj_set_style_pad_row(card, compact ? 2 : 4, 0);
  lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_OFF);
  lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
  place_tile_card(card, col, row, tile);

  lv_obj_set_layout(card, LV_LAYOUT_FLEX);
  lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

  WeatherDetailSlot slot{};
  slot.card = card;
  slot.entity_id = tile.sensor_entity;

  // Compact header: location on the left, current temperature & condition on the right.
  lv_obj_t* hdr = lv_obj_create(card);
  lv_obj_remove_style_all(hdr);
  lv_obj_set_width(hdr, LV_PCT(100));
  lv_obj_set_height(hdr, LV_SIZE_CONTENT);
  lv_obj_set_layout(hdr, LV_LAYOUT_FLEX);
  lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_remove_flag(hdr, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(hdr, LV_OBJ_FLAG_EVENT_BUBBLE);

  auto pick_detail_day_font = [](uint8_t choice, bool is_compact) -> const lv_font_t* {
    switch (choice) {
      case 1: return &ui_font_20;
      case 2: return &ui_font_24;
      case 5: return &ui_font_28;
      case 3: return &ui_font_32;
      case 4: return &ui_font_40;
      default: return is_compact ? &ui_font_20 : &ui_font_24;
    }
  };
  auto pick_detail_meta_font = [](uint8_t choice, bool is_compact) -> const lv_font_t* {
    switch (choice) {
      case 1: return &ui_font_16;
      case 2: return &ui_font_20;
      case 5: return &ui_font_20;
      case 3: return &ui_font_24;
      case 4: return &ui_font_28;
      default: return is_compact ? &ui_font_16 : &ui_font_20;
    }
  };
  const lv_font_t* day_font = pick_detail_day_font(tile.sensor_value_font, compact);
  const lv_font_t* meta_font = pick_detail_meta_font(tile.sensor_value_font, compact);

  slot.header_title = lv_label_create(hdr);
  lv_label_set_text(slot.header_title, tile.title.length() ? tile.title.c_str() : "Wetter");
  lv_obj_set_style_text_font(slot.header_title, day_font, 0);
  lv_obj_set_style_text_color(slot.header_title, lv_color_hex(ui_theme::text()), 0);

  slot.header_now = lv_label_create(hdr);
  lv_label_set_text(slot.header_now, "--");
  lv_obj_set_style_text_font(slot.header_now, meta_font, 0);
  lv_obj_set_style_text_color(slot.header_now, lv_color_hex(ui_theme::text_secondary()), 0);

  // Optional wrapped DWD weather report text (hidden when empty).
  slot.report_label = lv_label_create(card);
  lv_obj_set_width(slot.report_label, LV_PCT(100));
  lv_label_set_long_mode(slot.report_label, LV_LABEL_LONG_WRAP);
  lv_label_set_text(slot.report_label, "");
  lv_obj_set_style_text_font(slot.report_label, tile.sensor_value_font ? meta_font : &ui_font_16, 0);
  lv_obj_set_style_text_color(slot.report_label, lv_color_hex(ui_theme::text_secondary()), 0);
  lv_obj_add_flag(slot.report_label, LV_OBJ_FLAG_HIDDEN);

  slot.max_days = configured_days;
  const uint32_t divider_col = ui_theme::light() ? 0xD1D5DBu : 0x2C2C2Eu;

  // Up to 6 vertical day rows (configured 3..6 via tile.sensor_decimals).
  for (uint8_t d = 0; d < configured_days; ++d) {
    lv_obj_t* div = lv_obj_create(card);
    lv_obj_remove_style_all(div);
    lv_obj_set_size(div, LV_PCT(100), 1);
    lv_obj_set_style_bg_color(div, lv_color_hex(divider_col), 0);
    lv_obj_set_style_bg_opa(div, LV_OPA_COVER, 0);
    lv_obj_remove_flag(div, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* r = lv_obj_create(card);
    lv_obj_remove_style_all(r);
    lv_obj_set_width(r, LV_PCT(100));
    lv_obj_set_flex_grow(r, 1);
    lv_obj_set_style_pad_ver(r, 4, 0);
    lv_obj_set_layout(r, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(r, LV_OBJ_FLAG_EVENT_BUBBLE);

    DetailDayRow dr{};
    dr.divider = div;
    dr.container = r;

    // Top line: Day label (left) + T: max/min°C (right).
    lv_obj_t* top = lv_obj_create(r);
    lv_obj_remove_style_all(top);
    lv_obj_set_width(top, LV_PCT(100));
    lv_obj_set_height(top, LV_SIZE_CONTENT);
    lv_obj_set_layout(top, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(top, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(top, LV_OBJ_FLAG_EVENT_BUBBLE);

    dr.day_label = lv_label_create(top);
    lv_label_set_text(dr.day_label, d == 0 ? "Heute" : (d == 1 ? "Morgen" : "--"));
    lv_obj_set_style_text_font(dr.day_label, day_font, 0);
    lv_obj_set_style_text_color(dr.day_label, lv_color_hex(ui_theme::text()), 0);

    dr.temp_label = lv_label_create(top);
    lv_label_set_text(dr.temp_label, "T: --/--°C");
    lv_obj_set_style_text_font(dr.temp_label, day_font, 0);
    lv_obj_set_style_text_color(dr.temp_label, lv_color_hex(ui_theme::text()), 0);

    // Middle line: 4 quarter-day weather icons.
    lv_obj_t* mid = lv_obj_create(r);
    lv_obj_remove_style_all(mid);
    lv_obj_set_width(mid, LV_PCT(100));
    lv_obj_set_height(mid, LV_SIZE_CONTENT);
    lv_obj_set_layout(mid, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(mid, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(mid, LV_FLEX_ALIGN_SPACE_AROUND, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(mid, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(mid, LV_OBJ_FLAG_EVENT_BUBBLE);

    for (uint8_t q = 0; q < kQuarterSlots; ++q) {
      lv_obj_t* ic = lv_label_create(mid);
      weather_icons::style_label(ic);
      lv_label_set_text(ic, "");
      lv_obj_set_style_text_color(ic, lv_color_hex(ui_theme::text()), 0);
      dr.icons[q] = ic;

      lv_obj_t* img = lv_image_create(mid);
      lv_obj_set_size(img, 48, 48);
      lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
      lv_obj_add_flag(img, LV_OBJ_FLAG_EVENT_BUBBLE);
      lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
      dr.icon_imgs[q] = img;
    }

    // Bottom line: Rain % / mm (left, sky blue) + Wind / Warning badge (right).
    lv_obj_t* bot = lv_obj_create(r);
    lv_obj_remove_style_all(bot);
    lv_obj_set_width(bot, LV_PCT(100));
    lv_obj_set_height(bot, LV_SIZE_CONTENT);
    lv_obj_set_layout(bot, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(bot, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bot, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(bot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(bot, LV_OBJ_FLAG_EVENT_BUBBLE);

    dr.rain_label = lv_label_create(bot);
    lv_label_set_text(dr.rain_label, "");
    lv_obj_set_style_text_font(dr.rain_label, meta_font, 0);
    lv_obj_set_style_text_color(dr.rain_label, lv_color_hex(0x60A5FA), 0);

    dr.wind_badge = lv_obj_create(bot);
    lv_obj_remove_style_all(dr.wind_badge);
    lv_obj_set_size(dr.wind_badge, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(dr.wind_badge, 6, 0);
    lv_obj_set_style_pad_hor(dr.wind_badge, 8, 0);
    lv_obj_set_style_pad_ver(dr.wind_badge, 2, 0);
    lv_obj_set_style_bg_opa(dr.wind_badge, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(dr.wind_badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(dr.wind_badge, LV_OBJ_FLAG_EVENT_BUBBLE);

    dr.wind_label = lv_label_create(dr.wind_badge);
    lv_label_set_text(dr.wind_label, "");
    lv_obj_set_style_text_font(dr.wind_label, meta_font, 0);
    lv_obj_set_style_text_color(dr.wind_label, lv_color_hex(ui_theme::text_secondary()), 0);

    slot.rows[d] = dr;
  }

  if (index < g_slots.size()) {
    g_slots[index] = slot;
  }

  // Tapping the vertical detail weather tile opens the full HomeTiles Weather popup.
  if (tile.sensor_entity.length()) {
    auto* click = new WeatherDetailClickData();
    click->entity_id = tile.sensor_entity;
    click->title = tile.title.length() ? tile.title : String("Wetter");
    click->bg_color = tile.bg_color;
    click->colored_icons = weatherColoredIcons(tile);
    click->temperature_sensor = tile.weather_temperature_sensor;
    click->humidity_sensor = tile.weather_humidity_sensor;
    lv_obj_add_event_cb(card, onWeatherDetailCardClicked, LV_EVENT_CLICKED, click);
    lv_obj_add_event_cb(card, onWeatherDetailCardDeleted, LV_EVENT_DELETE, click);
  }
  return card;
}

void applyWeatherDetailPayload(uint8_t index, const Tile& tile, const std::string& payload) {
  if (index >= g_slots.size() || !g_slots[index].card) return;
  WeatherDetailSlot& slot = g_slots[index];
  slot.has_last = true;
  slot.last_tile = tile;
  slot.last_payload = payload;
  triggerWeatherEnrichmentIfDue();

  std::map<std::string, EnrichedDay> enriched_copy;
  {
    std::lock_guard<std::mutex> lock(g_enrich_mu);
    enriched_copy = g_enriched_by_date;
  }

  JsonDocument doc;
  if (deserializeJson(doc, payload) != DeserializationError::Ok) return;

  const bool colored = weatherColoredIcons(tile);
  const weather_icons::Style icon_style =
      colored ? weather_icons::Style::Colored : weather_icons::Style::Outline;

  // Header summary: current temperature + localized condition.
  if (slot.header_now) {
    String cond(firstStr(doc["condition"], doc["state"]));
    String cond_disp = cond.length() ? i18n::weather_condition_label(activeLang(), cond) : String();
    char buf[96];
    if (!doc["temperature"].isNull()) {
      const double temp = doc["temperature"].as<double>();
      if (cond_disp.length()) {
        std::snprintf(buf, sizeof(buf), "%s · %.1f°C", cond_disp.c_str(), temp);
      } else {
        std::snprintf(buf, sizeof(buf), "%.1f°C", temp);
      }
    } else if (cond_disp.length()) {
      std::snprintf(buf, sizeof(buf), "%s", cond_disp.c_str());
    } else {
      std::snprintf(buf, sizeof(buf), "--");
    }
    lv_label_set_text(slot.header_now, buf);
  }

  // Optional long DWD weather report text if present in payload.
  if (slot.report_label) {
    const char* report = firstStr(doc["weather_report"], doc["report"],
                                  doc["description"], doc["summary"]);
    if (report && report[0] != '\0') {
      lv_label_set_text(slot.report_label, report);
      lv_obj_clear_flag(slot.report_label, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_add_flag(slot.report_label, LV_OBJ_FLAG_HIDDEN);
    }
  }

  // Aggregate hourly forecast by date (YYYY-MM-DD) for 4 quarter-day icons + rain/wind fallbacks.
  std::map<std::string, HourlyDaySummary> by_date;
  JsonArrayConst hourly = doc["hourly"].as<JsonArrayConst>();
  if (!hourly.isNull()) {
    for (JsonVariantConst item : hourly) {
      const char* dl = firstStr(item["date_local"], item["d"]);
      const char* dt = firstStr(item["datetime"]);
      String date_str = (dl && dl[0] != '\0') ? String(dl) : extractDatePart(dt);
      if (!date_str.length()) continue;

      int hour = -1;
      if (!item["hour_local"].isNull()) hour = item["hour_local"].as<int>();
      else if (!item["h"].isNull()) hour = item["h"].as<int>();
      else hour = extractHourPart(dt);
      const int q = quarterBucket(hour);

      String ic(firstStr(item["icon"], item["i"]));
      if (!ic.length()) {
        String c(firstStr(item["condition"], item["c"]));
        if (c.length()) ic = conditionToIcon(c);
      }

      HourlyDaySummary& sum = by_date[std::string(date_str.c_str())];
      if (q >= 0 && q < kQuarterSlots && ic.length()) {
        const int sev = conditionSeverity(ic);
        if (sev >= sum.slot_sev[q]) {
          sum.slot_sev[q] = sev;
          sum.slot_icon[q] = ic;
        }
      }

      const JsonVariantConst p_var = !item["precipitation"].isNull() ? item["precipitation"] : item["p"];
      if (!p_var.isNull()) {
        sum.precip_sum += p_var.as<double>();
        sum.has_precip = true;
      }
      const JsonVariantConst pp_var =
          !item["precipitation_probability"].isNull() ? item["precipitation_probability"] : item["pp"];
      if (!pp_var.isNull()) {
        sum.max_prob = std::max(sum.max_prob, pp_var.as<double>());
      }
      if (!item["wind_speed"].isNull()) {
        sum.max_wind = std::max(sum.max_wind, item["wind_speed"].as<double>());
      }
      if (!item["wind_gust_speed"].isNull()) {
        sum.max_gust = std::max(sum.max_gust, item["wind_gust_speed"].as<double>());
      }
      if (sum.bearing.empty() && !item["wind_bearing"].isNull()) {
        sum.bearing = formatCompass(item["wind_bearing"]);
      }
    }
  }

  // Fallback top-level current wind for day 0 if daily/hourly forecast lacks wind.
  const double cur_wind = !doc["wind_speed"].isNull() ? doc["wind_speed"].as<double>() : -1.0;
  const std::string cur_bearing = formatCompass(doc["wind_bearing"]);

  // Populate the configured vertical day rows (3..6).
  const uint8_t limit_days = std::min<uint8_t>(slot.max_days, kMaxDetailDays);
  JsonArrayConst fc = doc["forecast"].as<JsonArrayConst>();
  uint8_t d = 0;
  if (!fc.isNull()) {
    for (JsonVariantConst item : fc) {
      if (d >= limit_days) break;
      DetailDayRow& dr = slot.rows[d];
      if (!dr.container) break;

      const char* dl = firstStr(item["date_local"]);
      const char* dt = firstStr(item["datetime"], item["date"]);
      String date_str = (dl && dl[0] != '\0') ? String(dl) : extractDatePart(dt);

      // Day heading: Heute / Morgen / DD.MM.YYYY
      const std::string heading = formatDayHeading(date_str, d);
      lv_label_set_text(dr.day_label, heading.c_str());

      // Temperature: T: max/min°C
      const bool has_hi = !item["temperature"].isNull();
      const JsonVariantConst lo_var = !item["templow"].isNull() ? item["templow"] : item["low"];
      const bool has_lo = !lo_var.isNull();
      char tbuf[32];
      if (has_hi && has_lo) {
        std::snprintf(tbuf, sizeof(tbuf), "T: %.0f/%.0f°C",
                      item["temperature"].as<double>(), lo_var.as<double>());
      } else if (has_hi) {
        std::snprintf(tbuf, sizeof(tbuf), "T: %.0f°C", item["temperature"].as<double>());
      } else {
        std::snprintf(tbuf, sizeof(tbuf), "T: --");
      }
      lv_label_set_text(dr.temp_label, tbuf);

      // Daily fallback icon.
      String day_icon = item["icon"] | "";
      if (!day_icon.length()) {
        String c = item["condition"] | "";
        if (c.length()) day_icon = conditionToIcon(c);
      }

      const auto it_h = by_date.find(std::string(date_str.c_str()));
      const HourlyDaySummary* hsum = (it_h != by_date.end()) ? &it_h->second : nullptr;

      // 4 quarter-day icons (morning, noon, evening, night).
      for (uint8_t q = 0; q < kQuarterSlots; ++q) {
        String qicon = (hsum && hsum->slot_icon[q].length()) ? hsum->slot_icon[q] : day_icon;
        if (q == 3 && qicon.length()) {
          qicon = weather_icons::at_night(qicon);
        }
        const lv_image_dsc_t* pack_dsc =
            qicon.length() ? WeatherIconPacks::instance().findIcon(qicon.c_str()) : nullptr;
        if (pack_dsc && dr.icon_imgs[q]) {
          lv_obj_add_flag(dr.icons[q], LV_OBJ_FLAG_HIDDEN);
          lv_image_set_src(dr.icon_imgs[q], pack_dsc);
          lv_obj_remove_flag(dr.icon_imgs[q], LV_OBJ_FLAG_HIDDEN);
        } else {
          if (dr.icon_imgs[q]) lv_obj_add_flag(dr.icon_imgs[q], LV_OBJ_FLAG_HIDDEN);
          lv_obj_remove_flag(dr.icons[q], LV_OBJ_FLAG_HIDDEN);
          const String glyph = qicon.length() ? weather_icons::text(qicon, icon_style) : String();
          lv_label_set_text(dr.icons[q], glyph.c_str());
        }
      }

      // Precipitation: "<prob>% / <mm>mm" or "<mm> mm".
      const auto eit = enriched_copy.find(std::string(date_str.c_str()));
      const EnrichedDay* ed = (eit != enriched_copy.end()) ? &eit->second : nullptr;

      const bool has_prob = !item["precipitation_probability"].isNull() ||
                            (hsum && hsum->max_prob >= 0.0) || (ed && ed->prob >= 0.0);
      const double prob = !item["precipitation_probability"].isNull()
                              ? item["precipitation_probability"].as<double>()
                              : (hsum && hsum->max_prob >= 0.0 ? hsum->max_prob : (ed ? ed->prob : 0.0));
      const bool has_mm = !item["precipitation"].isNull() || (hsum && hsum->has_precip);
      const double mm = !item["precipitation"].isNull()
                            ? item["precipitation"].as<double>()
                            : (hsum ? hsum->precip_sum : 0.0);

      char rbuf[40] = "";
      if (has_prob && has_mm) {
        std::snprintf(rbuf, sizeof(rbuf), "%.0f%% / %.1f mm", prob, mm);
      } else if (has_mm) {
        std::snprintf(rbuf, sizeof(rbuf), "%.1f mm", mm);
      } else if (has_prob) {
        std::snprintf(rbuf, sizeof(rbuf), "%.0f%%", prob);
      }
      lv_label_set_text(dr.rain_label, rbuf);

      // Wind: "<bearing> <speed> km/h" with yellow warning badge for strong wind.
      double wind = -1.0;
      if (!item["wind_speed"].isNull()) wind = item["wind_speed"].as<double>();
      else if (hsum && hsum->max_wind >= 0.0) wind = hsum->max_wind;
      else if (ed && ed->wind >= 0.0) wind = ed->wind;
      else if (d == 0 && cur_wind >= 0.0) wind = cur_wind;

      double gust = -1.0;
      if (!item["wind_gust_speed"].isNull()) gust = item["wind_gust_speed"].as<double>();
      else if (hsum && hsum->max_gust >= 0.0) gust = hsum->max_gust;
      else if (ed && ed->gust >= 0.0) gust = ed->gust;

      std::string bearing = formatCompass(item["wind_bearing"]);
      if (bearing.empty() && hsum) bearing = hsum->bearing;
      if (bearing.empty() && ed) bearing = ed->bearing;
      if (bearing.empty() && d == 0) bearing = cur_bearing;

      const double display_wind = std::max(wind, gust);
      const bool strong_wind = (wind >= 35.0) || (gust >= 35.0);
      char wbuf[48] = "";
      if (strong_wind) {
        if (!bearing.empty()) {
          std::snprintf(wbuf, sizeof(wbuf), "starker Wind %s", bearing.c_str());
        } else {
          std::snprintf(wbuf, sizeof(wbuf), "starker Wind");
        }
        lv_obj_set_style_bg_color(dr.wind_badge, lv_color_hex(0xFACC15), 0);
        lv_obj_set_style_bg_opa(dr.wind_badge, LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(dr.wind_label, lv_color_hex(0x111111), 0);
      } else {
        if (display_wind >= 0.0) {
          if (!bearing.empty()) {
            std::snprintf(wbuf, sizeof(wbuf), "%s %.0f km/h", bearing.c_str(), display_wind);
          } else {
            std::snprintf(wbuf, sizeof(wbuf), "%.0f km/h", display_wind);
          }
        }
        lv_obj_set_style_bg_opa(dr.wind_badge, LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(dr.wind_label, lv_color_hex(ui_theme::text_secondary()), 0);
      }
      lv_label_set_text(dr.wind_label, wbuf);
      if (dr.divider) lv_obj_clear_flag(dr.divider, LV_OBJ_FLAG_HIDDEN);
      lv_obj_clear_flag(dr.container, LV_OBJ_FLAG_HIDDEN);
      ++d;
    }
  }
  for (; d < limit_days; ++d) {
    if (slot.rows[d].divider) lv_obj_add_flag(slot.rows[d].divider, LV_OBJ_FLAG_HIDDEN);
    if (slot.rows[d].container) lv_obj_add_flag(slot.rows[d].container, LV_OBJ_FLAG_HIDDEN);
  }
}

bool serviceWeatherDetailEnrichment() {
  if (!g_enrich_dirty.exchange(false)) return false;
  for (uint8_t i = 0; i < g_slots.size(); ++i) {
    if (g_slots[i].card && g_slots[i].has_last) {
      applyWeatherDetailPayload(i, g_slots[i].last_tile, g_slots[i].last_payload);
    }
  }
  return true;
}

std::string weatherDetailEnrichedSummary(const String& entity_id) {
  if (!entity_id.length()) return "";
  bool matches_detail_station = false;
  for (const auto& s : g_slots) {
    if (s.card && s.entity_id == entity_id) {
      matches_detail_station = true;
      break;
    }
  }
  if (!matches_detail_station) return "";
  triggerWeatherEnrichmentIfDue();
  int code = -1;
  {
    std::lock_guard<std::mutex> lock(g_enrich_mu);
    code = g_enriched_weather_code;
  }
  return wmoCodeDescription(code);
}

}  // namespace hometiles_linux
