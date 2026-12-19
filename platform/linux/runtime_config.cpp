#include "runtime_config.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

namespace hometiles_linux {

namespace {

std::string trim(const std::string& s) {
  size_t start = 0;
  while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
    ++start;
  }
  size_t end = s.size();
  while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
    --end;
  }
  return s.substr(start, end - start);
}

std::string toLower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

bool parseBool(const std::string& value, bool& out) {
  const std::string v = toLower(trim(value));
  if (v == "1" || v == "true" || v == "yes" || v == "on") {
    out = true;
    return true;
  }
  if (v == "0" || v == "false" || v == "no" || v == "off") {
    out = false;
    return true;
  }
  return false;
}

}  // namespace

RenderMode resolveRenderMode(RenderMode requested, unsigned cpu_cores,
                             const std::string& board_model) {
  if (requested != RenderMode::Auto) {
    return requested;
  }
  const std::string model_lc = toLower(board_model);
  if (model_lc.find("zero 2") != std::string::npos) {
    return RenderMode::Native1080p;
  }
  if (model_lc.find("raspberry pi zero") != std::string::npos || cpu_cores <= 1) {
    return RenderMode::Scaled720p;
  }
  return RenderMode::Native1080p;
}

Resolution resolutionForMode(RenderMode mode) {
  if (mode == RenderMode::Scaled720p) {
    return {1280, 720};
  }
  return {1920, 1080};
}

const char* renderModeName(RenderMode mode) {
  switch (mode) {
    case RenderMode::Auto:
      return "auto";
    case RenderMode::Native1080p:
      return "1080p";
    case RenderMode::Scaled720p:
      return "720p";
  }
  return "1080p";
}

const char* backendName(DisplayBackendKind backend) {
  switch (backend) {
    case DisplayBackendKind::Auto:
      return "auto";
    case DisplayBackendKind::Drm:
      return "drm";
    case DisplayBackendKind::Fbdev:
      return "fbdev";
    case DisplayBackendKind::Sdl:
      return "sdl";
    case DisplayBackendKind::Headless:
      return "headless";
  }
  return "auto";
}

bool parseRenderMode(const std::string& value, RenderMode& out) {
  const std::string v = toLower(trim(value));
  if (v == "auto") {
    out = RenderMode::Auto;
    return true;
  }
  if (v == "1080p" || v == "native" || v == "1920x1080" || v == "fhd") {
    out = RenderMode::Native1080p;
    return true;
  }
  if (v == "720p" || v == "scaled" || v == "1280x720" || v == "hd") {
    out = RenderMode::Scaled720p;
    return true;
  }
  return false;
}

bool parseBackendKind(const std::string& value, DisplayBackendKind& out) {
  const std::string v = toLower(trim(value));
  if (v == "auto") {
    out = DisplayBackendKind::Auto;
    return true;
  }
  if (v == "drm" || v == "kms") {
    out = DisplayBackendKind::Drm;
    return true;
  }
  if (v == "fbdev" || v == "fb") {
    out = DisplayBackendKind::Fbdev;
    return true;
  }
  if (v == "sdl" || v == "sdl2") {
    out = DisplayBackendKind::Sdl;
    return true;
  }
  if (v == "headless" || v == "dummy") {
    out = DisplayBackendKind::Headless;
    return true;
  }
  return false;
}

std::string defaultConfigPath() {
  if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && xdg[0] != '\0') {
    return std::string(xdg) + "/hometiles/linux.conf";
  }
  if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
    return std::string(home) + "/.config/hometiles/linux.conf";
  }
  return "/etc/hometiles/linux.conf";
}

std::string detectBoardModel() {
  std::ifstream f("/proc/device-tree/model", std::ios::binary);
  if (!f.is_open()) {
    return "Generic Linux";
  }
  std::ostringstream ss;
  ss << f.rdbuf();
  std::string model = ss.str();
  // Device-tree strings are NUL-terminated.
  model.erase(std::remove(model.begin(), model.end(), '\0'), model.end());
  model = trim(model);
  return model.empty() ? "Generic Linux" : model;
}

unsigned detectCpuCores() {
  const unsigned cores = std::thread::hardware_concurrency();
  return cores > 0 ? cores : 1;
}

bool loadConfigFile(const std::string& path, RuntimeConfig& cfg) {
  std::ifstream in(path);
  if (!in.is_open()) {
    return false;
  }
  std::string line;
  while (std::getline(in, line)) {
    const std::string cleaned = trim(line);
    if (cleaned.empty() || cleaned[0] == '#' || cleaned[0] == ';') {
      continue;
    }
    const size_t eq = cleaned.find('=');
    if (eq == std::string::npos) {
      continue;
    }
    const std::string key = toLower(trim(cleaned.substr(0, eq)));
    const std::string val = trim(cleaned.substr(eq + 1));

    if (key == "resolution") {
      parseRenderMode(val, cfg.requested_mode);
    } else if (key == "backend") {
      parseBackendKind(val, cfg.backend);
    } else if (key == "drm_device" && !val.empty()) {
      cfg.drm_device = val;
    } else if (key == "fb_device" && !val.empty()) {
      cfg.fb_device = val;
    } else if (key == "touch_device") {
      cfg.touch_device = val;
    } else if (key == "data_dir") {
      cfg.data_dir = val;
    } else if (key == "rotation") {
      const int rot = std::atoi(val.c_str());
      if (rot == 0 || rot == 90 || rot == 180 || rot == 270) {
        cfg.rotation_deg = static_cast<uint16_t>(rot);
      }
    } else if (key == "http_port") {
      const int port = std::atoi(val.c_str());
      if (port >= 0 && port <= 65535) {
        cfg.http_port = static_cast<uint16_t>(port);
      }
    } else if (key == "touch_swap_xy") {
      parseBool(val, cfg.touch_swap_xy);
    } else if (key == "touch_invert_x") {
      parseBool(val, cfg.touch_invert_x);
    } else if (key == "touch_invert_y") {
      parseBool(val, cfg.touch_invert_y);
    } else if (key == "auto_cycle_sec") {
      const int sec = std::atoi(val.c_str());
      if (sec <= 0) {
        cfg.auto_cycle_sec = 0;
      } else {
        cfg.auto_cycle_sec = static_cast<uint16_t>(std::clamp(sec, 5, 3600));
      }
    } else if (key == "auto_cycle_pause_sec") {
      const int sec = std::atoi(val.c_str());
      cfg.auto_cycle_pause_sec = static_cast<uint16_t>(std::clamp(sec, 0, 3600));
    } else if (key == "auto_cycle_pages") {
      cfg.auto_cycle_pages = val;
    }
  }
  return true;
}

bool saveConfigFile(const std::string& path, const RuntimeConfig& cfg) {
  std::error_code ec;
  const std::filesystem::path p(path);
  if (p.has_parent_path()) {
    std::filesystem::create_directories(p.parent_path(), ec);
    if (ec) {
      return false;
    }
  }
  std::ofstream out(path, std::ios::trunc);
  if (!out.is_open()) {
    return false;
  }
  out << "# HomeTiles Linux runtime configuration\n";
  out << "resolution=" << renderModeName(cfg.requested_mode) << "\n";
  out << "backend=" << backendName(cfg.backend) << "\n";
  out << "drm_device=" << cfg.drm_device << "\n";
  out << "fb_device=" << cfg.fb_device << "\n";
  out << "touch_device=" << cfg.touch_device << "\n";
  if (!cfg.data_dir.empty()) {
    out << "data_dir=" << cfg.data_dir << "\n";
  }
  out << "rotation=" << cfg.rotation_deg << "\n";
  out << "http_port=" << cfg.http_port << "\n";
  out << "touch_swap_xy=" << (cfg.touch_swap_xy ? "1" : "0") << "\n";
  out << "touch_invert_x=" << (cfg.touch_invert_x ? "1" : "0") << "\n";
  out << "touch_invert_y=" << (cfg.touch_invert_y ? "1" : "0") << "\n";
  out << "auto_cycle_sec=" << cfg.auto_cycle_sec << "\n";
  out << "auto_cycle_pause_sec=" << cfg.auto_cycle_pause_sec << "\n";
  out << "auto_cycle_pages=" << cfg.auto_cycle_pages << "\n";
  return out.good();
}

bool parseCliArgs(int argc, char** argv, RuntimeConfig& cfg, std::string& error_out) {
  // First pass: check for --config so CLI flags always override config file values.
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--config" && i + 1 < argc) {
      cfg.config_path = argv[++i];
    } else if (arg.rfind("--config=", 0) == 0) {
      cfg.config_path = arg.substr(9);
    }
  }

  if (cfg.config_path.empty()) {
    cfg.config_path = defaultConfigPath();
  }
  loadConfigFile(cfg.config_path, cfg);

  // Second pass: apply CLI overrides.
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    auto nextVal = [&](const char* name, std::string& out) -> bool {
      const std::string prefix = std::string(name) + "=";
      if (arg.rfind(prefix, 0) == 0) {
        out = arg.substr(prefix.size());
        return true;
      }
      if (arg == name && i + 1 < argc) {
        out = argv[++i];
        return true;
      }
      return false;
    };

    std::string val;
    if (arg == "-h" || arg == "--help") {
      cfg.show_help = true;
      return true;
    }
    if (arg == "--smoke-test") {
      cfg.smoke_test = true;
      continue;
    }
    if (nextVal("--config", val)) {
      continue;
    }
    if (nextVal("--resolution", val)) {
      if (!parseRenderMode(val, cfg.requested_mode)) {
        error_out = "Invalid --resolution value: " + val + " (expected auto|1080p|720p)";
        return false;
      }
      continue;
    }
    if (nextVal("--backend", val)) {
      if (!parseBackendKind(val, cfg.backend)) {
        error_out = "Invalid --backend value: " + val + " (expected auto|drm|fbdev|sdl|headless)";
        return false;
      }
      continue;
    }
    if (nextVal("--drm-device", val)) {
      cfg.drm_device = val;
      continue;
    }
    if (nextVal("--fb-device", val)) {
      cfg.fb_device = val;
      continue;
    }
    if (nextVal("--touch-device", val)) {
      cfg.touch_device = val;
      continue;
    }
    if (nextVal("--data-dir", val)) {
      cfg.data_dir = val;
      continue;
    }
    if (nextVal("--rotation", val)) {
      const int rot = std::atoi(val.c_str());
      if (rot != 0 && rot != 90 && rot != 180 && rot != 270) {
        error_out = "Invalid --rotation value: " + val + " (expected 0|90|180|270)";
        return false;
      }
      cfg.rotation_deg = static_cast<uint16_t>(rot);
      continue;
    }
    if (nextVal("--http-port", val)) {
      const int port = std::atoi(val.c_str());
      if (port < 0 || port > 65535) {
        error_out = "Invalid --http-port value: " + val;
        return false;
      }
      cfg.http_port = static_cast<uint16_t>(port);
      continue;
    }
    if (arg == "--touch-swap-xy") {
      cfg.touch_swap_xy = true;
      continue;
    }
    if (arg == "--touch-invert-x") {
      cfg.touch_invert_x = true;
      continue;
    }
    if (arg == "--touch-invert-y") {
      cfg.touch_invert_y = true;
      continue;
    }

    error_out = "Unknown argument: " + arg;
    return false;
  }

  cfg.cpu_cores = detectCpuCores();
  cfg.board_model = detectBoardModel();
  cfg.effective_mode = resolveRenderMode(cfg.requested_mode, cfg.cpu_cores, cfg.board_model);
  return true;
}

void printUsage(const char* argv0) {
  std::printf(
      "Usage: %s [options]\n"
      "  --resolution=auto|1080p|720p   Render mode (auto: 720p on Pi Zero 1, 1080p on Pi Zero 2 W)\n"
      "  --backend=auto|drm|fbdev|sdl|headless\n"
      "  --drm-device=<path>            DRM device path (default: /dev/dri/card0)\n"
      "  --fb-device=<path>             Framebuffer path (default: /dev/fb0)\n"
      "  --touch-device=<path>          HID evdev path (default: auto-discover /dev/input/event*)\n"
      "  --rotation=0|90|180|270        Display & touch rotation in degrees\n"
      "  --http-port=<port>             Web Admin HTTP port (default: 8080, 0 = off)\n"
      "  --touch-swap-xy                Swap X/Y touch axes before rotation\n"
      "  --touch-invert-x               Invert X touch axis\n"
      "  --touch-invert-y               Invert Y touch axis\n"
      "  --config=<path>                Path to runtime config file\n"
      "  --data-dir=<path>              Persistent data directory (tiles, NVS, icons)\n"
      "  --smoke-test                   Render 5 frames and exit (for automated tests)\n"
      "  -h, --help                     Show this help\n",
      argv0 ? argv0 : "hometiles-linux");
}

namespace {
const RuntimeConfig* g_active_runtime_cfg = nullptr;
}  // namespace

void setActiveRuntimeConfig(const RuntimeConfig* cfg) {
  g_active_runtime_cfg = cfg;
}

const RuntimeConfig* activeRuntimeConfig() {
  return g_active_runtime_cfg;
}

}  // namespace hometiles_linux
