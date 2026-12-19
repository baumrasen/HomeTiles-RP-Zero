#include "weather_icon_packs.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

extern "C" unsigned lodepng_decode32(unsigned char** out, unsigned* w, unsigned* h,
                                     const unsigned char* in, size_t insize);

namespace fs = std::filesystem;

namespace hometiles_linux {

namespace {

constexpr uint32_t kTargetIconSize = 48;

bool isValidPackName(const std::string& name) {
  if (name.empty()) return true;
  if (name.size() > 64) return false;
  for (unsigned char c : name) {
    if (!std::isalnum(c) && c != '_' && c != '-') return false;
  }
  return true;
}

std::string trimCopy(const std::string& s) {
  size_t b = 0;
  while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  size_t e = s.size();
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

// Candidate PNG filenames for each HomeTiles MDI weather icon name.
// Supports google5-style names, HA condition names, and MDI-style names.
std::vector<std::string> candidateFilenames(const std::string& raw_name) {
  std::string n = trimCopy(raw_name);
  if (n.rfind("mdi:", 0) == 0) n = n.substr(4);
  if (n == "weather-sunny" || n == "sunny") {
    return {"sunny.png", "clear-day.png", "clear_day.png"};
  }
  if (n == "weather-night" || n == "clear-night") {
    return {"clear_night.png", "clear-night.png", "night.png"};
  }
  if (n == "weather-partly-cloudy" || n == "partlycloudy") {
    return {"partly_cloudy.png", "partly-cloudy-day.png", "partlycloudy.png", "mostly_sunny.png"};
  }
  if (n == "weather-night-partly-cloudy" || n == "partlycloudy-night") {
    return {"partly_cloudy_night.png", "mostly_cloudy_night.png", "partly-cloudy-night.png", "mostly_clear_night.png"};
  }
  if (n == "weather-cloudy" || n == "cloudy") {
    return {"cloudy.png", "overcast.png"};
  }
  if (n == "weather-rainy" || n == "rainy") {
    return {"drizzle.png", "rainy.png", "rain.png", "showers.png"};
  }
  if (n == "weather-pouring" || n == "pouring") {
    return {"heavy_rain.png", "pouring.png", "rain.png", "drizzle.png"};
  }
  if (n == "weather-snowy" || n == "snowy") {
    return {"snow_showers.png", "heavy_snow.png", "snowy.png", "snow.png", "flurries.png"};
  }
  if (n == "weather-snowy-rainy" || n == "snowy-rainy") {
    return {"wintry_mix.png", "sleet.png", "snowy-rainy.png", "sleet_hail.png"};
  }
  if (n == "weather-hail" || n == "hail") {
    return {"sleet_hail.png", "hail.png", "icy.png", "wintry_mix.png"};
  }
  if (n == "weather-lightning" || n == "lightning") {
    return {"thunderstorms.png", "lightning.png", "strong_thunderstorms.png"};
  }
  if (n == "weather-lightning-rainy" || n == "lightning-rainy") {
    return {"strong_thunderstorms.png", "thunderstorms.png", "lightning-rainy.png"};
  }
  if (n == "weather-fog" || n == "fog") {
    return {"fog.png", "cloudy.png"};
  }
  if (n == "weather-windy" || n == "weather-windy-variant" || n == "windy" || n == "windy-variant") {
    return {"windy.png", "cloudy.png"};
  }
  if (n == "weather-tornado" || n == "exceptional") {
    return {"tornado.png", "hurricane.png", "windy.png"};
  }
  if (!n.empty()) {
    return {n + ".png", "cloudy.png"};
  }
  return {};
}

// Bilinearly resamples RGBA8888 to dst_w x dst_h and outputs LVGL ARGB8888 (BGRA byte order).
void resampleRgbaToLvglArgb(const uint8_t* src, uint32_t src_w, uint32_t src_h,
                            uint8_t* dst, uint32_t dst_w, uint32_t dst_h) {
  for (uint32_t y = 0; y < dst_h; ++y) {
    const float sy = (src_h > 1) ? (static_cast<float>(y) + 0.5f) * static_cast<float>(src_h) / static_cast<float>(dst_h) - 0.5f : 0.0f;
    const int y0 = std::max(0, std::min(static_cast<int>(src_h) - 1, static_cast<int>(std::floor(sy))));
    const int y1 = std::max(0, std::min(static_cast<int>(src_h) - 1, y0 + 1));
    const float fy = std::max(0.0f, std::min(1.0f, sy - static_cast<float>(y0)));
    for (uint32_t x = 0; x < dst_w; ++x) {
      const float sx = (src_w > 1) ? (static_cast<float>(x) + 0.5f) * static_cast<float>(src_w) / static_cast<float>(dst_w) - 0.5f : 0.0f;
      const int x0 = std::max(0, std::min(static_cast<int>(src_w) - 1, static_cast<int>(std::floor(sx))));
      const int x1 = std::max(0, std::min(static_cast<int>(src_w) - 1, x0 + 1));
      const float fx = std::max(0.0f, std::min(1.0f, sx - static_cast<float>(x0)));

      const uint8_t* p00 = src + (static_cast<size_t>(y0) * src_w + x0) * 4;
      const uint8_t* p10 = src + (static_cast<size_t>(y0) * src_w + x1) * 4;
      const uint8_t* p01 = src + (static_cast<size_t>(y1) * src_w + x0) * 4;
      const uint8_t* p11 = src + (static_cast<size_t>(y1) * src_w + x1) * 4;

      const float w00 = (1.0f - fx) * (1.0f - fy);
      const float w10 = fx * (1.0f - fy);
      const float w01 = (1.0f - fx) * fy;
      const float w11 = fx * fy;

      auto blend = [&](int c) -> uint8_t {
        const float v = p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11;
        return static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v + 0.5f)));
      };

      uint8_t* out = dst + (static_cast<size_t>(y) * dst_w + x) * 4;
      out[0] = blend(2);  // B
      out[1] = blend(1);  // G
      out[2] = blend(0);  // R
      out[3] = blend(3);  // A
    }
  }
}

}  // namespace

const char* weatherAnimModeName(WeatherAnimMode mode) {
  switch (mode) {
    case WeatherAnimMode::Off: return "off";
    case WeatherAnimMode::Overlay: return "overlay";
    case WeatherAnimMode::Pack: return "pack";
    case WeatherAnimMode::Auto: return "auto";
  }
  return "auto";
}

bool parseWeatherAnimMode(const std::string& value, WeatherAnimMode& out) {
  std::string v = trimCopy(value);
  std::transform(v.begin(), v.end(), v.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (v == "off" || v == "0" || v == "false" || v == "none") {
    out = WeatherAnimMode::Off;
    return true;
  }
  if (v == "overlay" || v == "effects") {
    out = WeatherAnimMode::Overlay;
    return true;
  }
  if (v == "pack" || v == "panim") {
    out = WeatherAnimMode::Pack;
    return true;
  }
  if (v == "auto" || v == "both") {
    out = WeatherAnimMode::Auto;
    return true;
  }
  return false;
}

WeatherIconPacks& WeatherIconPacks::instance() {
  static WeatherIconPacks inst;
  return inst;
}

void WeatherIconPacks::init(const std::string& state_dir) {
  const char* env_dir = std::getenv("HOMETILES_WEATHER_ICONS_DIR");
  base_dir_ = (env_dir && *env_dir) ? std::string(env_dir) : (state_dir + "/weather-icons");
  config_file_ = state_dir + "/weather_icon_pack.txt";
  anim_config_file_ = state_dir + "/weather_icon_anim.txt";

  std::error_code ec;
  fs::create_directories(base_dir_, ec);

  active_pack_.clear();
  std::ifstream in(config_file_);
  if (in) {
    std::string saved;
    std::getline(in, saved);
    saved = trimCopy(saved);
    if (!saved.empty() && isValidPackName(saved) && fs::is_directory(fs::path(base_dir_) / saved, ec)) {
      active_pack_ = saved;
    }
  }
  anim_mode_ = WeatherAnimMode::Auto;
  std::ifstream anim_in(anim_config_file_);
  if (anim_in) {
    std::string saved_anim;
    std::getline(anim_in, saved_anim);
    WeatherAnimMode parsed = WeatherAnimMode::Auto;
    if (parseWeatherAnimMode(saved_anim, parsed)) {
      anim_mode_ = parsed;
    }
  }
  clearCache();
  std::printf("[WeatherIcons] Init dir=%s active_pack=%s anim=%s\n",
              base_dir_.c_str(), active_pack_.empty() ? "(builtin)" : active_pack_.c_str(),
              weatherAnimModeName(anim_mode_));
}

std::vector<std::string> WeatherIconPacks::listPacks() const {
  std::vector<std::string> packs;
  std::error_code ec;
  if (!fs::is_directory(base_dir_, ec)) return packs;
  for (const auto& entry : fs::directory_iterator(base_dir_, ec)) {
    if (!entry.is_directory(ec)) continue;
    const std::string name = entry.path().filename().string();
    if (!isValidPackName(name) || name.empty()) continue;
    bool has_icon = false;
    for (const auto& f : fs::directory_iterator(entry.path(), ec)) {
      if (f.is_regular_file(ec) &&
          (f.path().extension() == ".png" || f.path().extension() == ".panim")) {
        has_icon = true;
        break;
      }
    }
    if (has_icon) packs.push_back(name);
  }
  std::sort(packs.begin(), packs.end());
  return packs;
}

std::string WeatherIconPacks::activePack() const { return active_pack_; }

bool WeatherIconPacks::setActivePack(const std::string& pack_name) {
  const std::string clean = trimCopy(pack_name);
  if (!isValidPackName(clean)) return false;
  std::error_code ec;
  if (!clean.empty() && !fs::is_directory(fs::path(base_dir_) / clean, ec)) {
    return false;
  }
  active_pack_ = clean;
  clearCache();
  std::ofstream out(config_file_, std::ios::trunc);
  if (out) {
    out << active_pack_ << "\n";
  }
  std::printf("[WeatherIcons] Active pack set to %s\n",
              active_pack_.empty() ? "(builtin)" : active_pack_.c_str());
  return true;
}

WeatherAnimMode WeatherIconPacks::animMode() const { return anim_mode_; }

bool WeatherIconPacks::setAnimMode(WeatherAnimMode mode) {
  anim_mode_ = mode;
  std::ofstream out(anim_config_file_, std::ios::trunc);
  if (out) {
    out << weatherAnimModeName(anim_mode_) << "\n";
  }
  std::printf("[WeatherIcons] Animation mode set to %s\n", weatherAnimModeName(anim_mode_));
  return true;
}

void WeatherIconPacks::clearCache() {
  for (auto& kv : cache_) {
    delete kv.second;
  }
  cache_.clear();
  for (auto& kv : anim_cache_) {
    delete kv.second;
  }
  anim_cache_.clear();
}

const lv_image_dsc_t* WeatherIconPacks::loadPngFile(const std::string& key, const std::string& path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) return nullptr;
  const std::streamsize sz = in.tellg();
  if (sz <= 0 || sz > 512 * 1024) return nullptr;
  in.seekg(0, std::ios::beg);
  std::vector<unsigned char> encoded(static_cast<size_t>(sz));
  if (!in.read(reinterpret_cast<char*>(encoded.data()), sz)) return nullptr;

  lv_draw_buf_t* decoded = nullptr;
  unsigned w = 0, h = 0;
  const unsigned err = lodepng_decode32(reinterpret_cast<unsigned char**>(&decoded),
                                        &w, &h, encoded.data(), encoded.size());
  if (err != 0 || !decoded || !decoded->data || w == 0 || h == 0) {
    if (decoded) lv_draw_buf_destroy(decoded);
    return nullptr;
  }

  auto* item = new CachedIcon();
  item->pixels.resize(static_cast<size_t>(kTargetIconSize) * kTargetIconSize * 4);
  resampleRgbaToLvglArgb(decoded->data, w, h, item->pixels.data(), kTargetIconSize, kTargetIconSize);
  lv_draw_buf_destroy(decoded);

  item->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  item->dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
  item->dsc.header.w = kTargetIconSize;
  item->dsc.header.h = kTargetIconSize;
  item->dsc.header.stride = kTargetIconSize * 4;
  item->dsc.data_size = static_cast<uint32_t>(item->pixels.size());
  item->dsc.data = item->pixels.data();

  cache_.push_back({key, item});
  return &item->dsc;
}

std::string WeatherIconPacks::findIconPath(const std::string& mdi_icon_name) const {
  if (active_pack_.empty() || mdi_icon_name.empty()) return {};
  const fs::path pack_dir = fs::path(base_dir_) / active_pack_;
  std::error_code ec;
  for (const std::string& fname : candidateFilenames(mdi_icon_name)) {
    const fs::path p = pack_dir / fname;
    if (fs::is_regular_file(p, ec)) {
      return p.string();
    }
  }
  return {};
}

std::string WeatherIconPacks::findAnimPath(const std::string& mdi_icon_name) const {
  if (active_pack_.empty() || mdi_icon_name.empty()) return {};
  const fs::path pack_dir = fs::path(base_dir_) / active_pack_;
  std::error_code ec;
  for (const std::string& fname : candidateFilenames(mdi_icon_name)) {
    fs::path p = pack_dir / fname;
    p.replace_extension(".panim");
    if (fs::is_regular_file(p, ec)) {
      return p.string();
    }
  }
  return {};
}

const WeatherIconPacks::AnimatedIcon* WeatherIconPacks::loadPanimFile(
    const std::string& key, const std::string& path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) return nullptr;
  const std::streamsize sz = in.tellg();
  if (sz < 12 || sz > 2 * 1024 * 1024) return nullptr;
  in.seekg(0, std::ios::beg);
  std::vector<uint8_t> raw(static_cast<size_t>(sz));
  if (!in.read(reinterpret_cast<char*>(raw.data()), sz)) return nullptr;

  // PAN2 little-endian header: magic(4), w(2), h(2), frame_count(2), frame_ms(2)
  if (raw[0] != 'P' || raw[1] != 'A' || raw[2] != 'N' || raw[3] != '2') return nullptr;
  auto rd16 = [&](size_t off) -> uint16_t {
    return static_cast<uint16_t>(raw[off] | (static_cast<uint16_t>(raw[off + 1]) << 8));
  };
  const uint16_t w = rd16(4);
  const uint16_t h = rd16(6);
  const uint16_t frame_count = rd16(8);
  const uint16_t frame_ms = rd16(10);
  if (w == 0 || h == 0 || w > 128 || h > 128 || frame_count < 2 || frame_count > 32) {
    return nullptr;
  }
  const size_t src_frame_bytes = static_cast<size_t>(w) * h * 4;
  if (12u + src_frame_bytes * frame_count > raw.size()) return nullptr;

  auto* item = new AnimatedIcon();
  item->frame_ms = std::clamp<uint16_t>(frame_ms ? frame_ms : 110, 90, 500);
  item->frame_pixels.resize(frame_count);
  item->frames.resize(frame_count);
  for (uint16_t f = 0; f < frame_count; ++f) {
    const uint8_t* src = raw.data() + 12u + f * src_frame_bytes;
    auto& dst = item->frame_pixels[f];
    dst.resize(static_cast<size_t>(kTargetIconSize) * kTargetIconSize * 4);
    resampleRgbaToLvglArgb(src, w, h, dst.data(), kTargetIconSize, kTargetIconSize);
    lv_image_dsc_t& dsc = item->frames[f];
    dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    dsc.header.w = kTargetIconSize;
    dsc.header.h = kTargetIconSize;
    dsc.header.stride = kTargetIconSize * 4;
    dsc.data_size = static_cast<uint32_t>(dst.size());
    dsc.data = dst.data();
  }

  anim_cache_.push_back({key, item});
  return item;
}

const WeatherIconPacks::AnimatedIcon* WeatherIconPacks::findAnimatedIcon(
    const std::string& mdi_icon_name) {
  if (active_pack_.empty() || mdi_icon_name.empty()) return nullptr;
  for (const auto& kv : anim_cache_) {
    if (kv.first == mdi_icon_name) {
      return kv.second;
    }
  }
  const std::string path = findAnimPath(mdi_icon_name);
  if (!path.empty()) {
    if (const AnimatedIcon* anim = loadPanimFile(mdi_icon_name, path)) {
      return anim;
    }
  }
  anim_cache_.push_back({mdi_icon_name, nullptr});
  return nullptr;
}

const lv_image_dsc_t* WeatherIconPacks::findIcon(const std::string& mdi_icon_name) {
  if (active_pack_.empty() || mdi_icon_name.empty()) return nullptr;

  for (const auto& kv : cache_) {
    if (kv.first == mdi_icon_name) {
      return kv.second ? &kv.second->dsc : nullptr;
    }
  }

  const std::string path = findIconPath(mdi_icon_name);
  if (!path.empty()) {
    if (const lv_image_dsc_t* dsc = loadPngFile(mdi_icon_name, path)) {
      return dsc;
    }
  }
  if (const AnimatedIcon* anim = findAnimatedIcon(mdi_icon_name)) {
    if (!anim->frames.empty()) {
      return &anim->frames[0];
    }
  }

  cache_.push_back({mdi_icon_name, nullptr});
  return nullptr;
}

}  // namespace hometiles_linux
