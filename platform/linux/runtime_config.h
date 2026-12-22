#pragma once

#include <cstdint>
#include <string>

namespace hometiles_linux {

enum class RenderMode : uint8_t {
  Auto = 0,
  Native1080p = 1,  // Option B: native 1920x1080 (default on Pi Zero 2 W / multi-core)
  Scaled720p = 2,   // Option A: logical 1280x720 scaled to 1920x1080 HDMI (default on Pi Zero 1)
};

enum class DisplayBackendKind : uint8_t {
  Auto = 0,
  Drm = 1,
  Fbdev = 2,
  Sdl = 3,
  Headless = 4,
};

struct Resolution {
  uint16_t width;
  uint16_t height;
};

struct RuntimeConfig {
  RenderMode requested_mode = RenderMode::Auto;
  RenderMode effective_mode = RenderMode::Native1080p;
  DisplayBackendKind backend = DisplayBackendKind::Auto;
  std::string drm_device = "/dev/dri/card0";
  std::string fb_device = "/dev/fb0";
  std::string touch_device;  // Empty = auto-discover HID touchscreen under /dev/input/event*
  std::string config_path;
  std::string data_dir;      // Empty = default (~/.local/share/hometiles)
  uint16_t rotation_deg = 0;  // 0, 90, 180, 270
  uint16_t http_port = 8080;  // 0 disables Web Admin HTTP server
  bool touch_swap_xy = false;
  bool touch_invert_x = false;
  bool touch_invert_y = false;
  uint16_t auto_cycle_sec = 0;        // 0 = disabled; 5..3600 seconds between auto page switches
  uint16_t auto_cycle_pause_sec = 60; // 0..3600 seconds pause after touch interaction
  std::string auto_cycle_pages;       // Comma-separated folder IDs (empty = all dashboards)
  bool smoke_test = false;
  bool show_help = false;

  // Detected host metadata (populated at startup).
  unsigned cpu_cores = 1;
  std::string board_model;
};

// Pure helper for smart Pi Zero 1 vs Pi Zero 2 W mode selection.
RenderMode resolveRenderMode(RenderMode requested, unsigned cpu_cores,
                             const std::string& board_model);

Resolution resolutionForMode(RenderMode mode);
const char* renderModeName(RenderMode mode);
const char* backendName(DisplayBackendKind backend);

bool parseRenderMode(const std::string& value, RenderMode& out);
bool parseBackendKind(const std::string& value, DisplayBackendKind& out);

std::string defaultConfigPath();
std::string detectBoardModel();
unsigned detectCpuCores();

bool loadConfigFile(const std::string& path, RuntimeConfig& cfg);
bool saveConfigFile(const std::string& path, const RuntimeConfig& cfg);

// Parses command-line arguments on top of loaded config defaults.
bool parseCliArgs(int argc, char** argv, RuntimeConfig& cfg, std::string& error_out);
void printUsage(const char* argv0);
void setActiveRuntimeConfig(const RuntimeConfig* cfg);
const RuntimeConfig* activeRuntimeConfig();

}  // namespace hometiles_linux
