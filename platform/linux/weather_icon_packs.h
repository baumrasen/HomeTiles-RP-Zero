#pragma once

#include <lvgl.h>
#include <string>
#include <vector>

namespace hometiles_linux {

enum class WeatherAnimMode : uint8_t {
  Off = 0,
  Overlay = 1,
  Pack = 2,
  Auto = 3,
};

const char* weatherAnimModeName(WeatherAnimMode mode);
bool parseWeatherAnimMode(const std::string& value, WeatherAnimMode& out);

// Manages optional runtime weather icon packs stored as PNG/PANIM subdirectories
// under /var/lib/hometiles/weather-icons/<pack>/.
// An empty pack name ("") selects the built-in HomeTiles weather icon font.
class WeatherIconPacks {
 public:
  struct AnimatedIcon {
    std::vector<std::vector<uint8_t>> frame_pixels;
    std::vector<lv_image_dsc_t> frames;
    uint16_t frame_ms = 110;
  };

  static WeatherIconPacks& instance();

  // Initializes base directory and loads the persisted active pack & anim mode.
  void init(const std::string& state_dir = "/var/lib/hometiles");

  // Returns all available pack folder names (excluding "" which is built-in).
  std::vector<std::string> listPacks() const;

  // Returns active pack name ("" for built-in).
  std::string activePack() const;

  // Sets and persists the active pack name, clearing and reloading the cache.
  // Returns false if pack_name is invalid or does not exist.
  bool setActivePack(const std::string& pack_name);

  // Gets/sets persisted weather icon animation mode (off|overlay|pack|auto).
  WeatherAnimMode animMode() const;
  bool setAnimMode(WeatherAnimMode mode);

  // Looks up a decoded 48x48 ARGB8888 icon for an MDI weather icon name
  // (e.g. "weather-cloudy", "weather-rainy", "weather-night-partly-cloudy").
  // Returns nullptr when built-in mode is active or no matching PNG/PANIM exists.
  const lv_image_dsc_t* findIcon(const std::string& mdi_icon_name);

  // Looks up a decoded 48x48 animated .panim sequence in the active pack.
  // Returns nullptr when built-in mode is active or no matching .panim exists.
  const AnimatedIcon* findAnimatedIcon(const std::string& mdi_icon_name);

  // Resolves the filesystem PNG path for mdi_icon_name in the active pack
  // (empty string when built-in mode is active or no matching PNG exists).
  std::string findIconPath(const std::string& mdi_icon_name) const;

 private:
  struct CachedIcon {
    std::vector<uint8_t> pixels;
    lv_image_dsc_t dsc{};
  };

  void clearCache();
  const lv_image_dsc_t* loadPngFile(const std::string& key, const std::string& path);
  const AnimatedIcon* loadPanimFile(const std::string& key, const std::string& path);
  std::string findAnimPath(const std::string& mdi_icon_name) const;

  std::string base_dir_ = "/var/lib/hometiles/weather-icons";
  std::string config_file_ = "/var/lib/hometiles/weather_icon_pack.txt";
  std::string anim_config_file_ = "/var/lib/hometiles/weather_icon_anim.txt";
  std::string active_pack_;
  WeatherAnimMode anim_mode_ = WeatherAnimMode::Auto;
  std::vector<std::pair<std::string, CachedIcon*>> cache_;
  std::vector<std::pair<std::string, AnimatedIcon*>> anim_cache_;
};

}  // namespace hometiles_linux
