#include "drivers/display_backend.h"

#include <cstdio>
#include <cstdlib>
#include <unistd.h>

#include "linux_build_config.h"

#if HOMETILES_HAS_DRM
#include <cstring>
#include <fcntl.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#endif

namespace hometiles_linux {

DisplayBackend::~DisplayBackend() {
  shutdown();
}

void DisplayBackend::headlessFlushCb(lv_display_t* disp, const lv_area_t*, uint8_t*) {
  lv_display_flush_ready(disp);
}

void DisplayBackend::applyRotation(uint16_t rotation_deg) {
  if (!disp_) return;
  switch (rotation_deg) {
    case 90:
      lv_display_set_rotation(disp_, LV_DISPLAY_ROTATION_90);
      break;
    case 180:
      lv_display_set_rotation(disp_, LV_DISPLAY_ROTATION_180);
      break;
    case 270:
      lv_display_set_rotation(disp_, LV_DISPLAY_ROTATION_270);
      break;
    default:
      lv_display_set_rotation(disp_, LV_DISPLAY_ROTATION_0);
      break;
  }
}

bool DisplayBackend::tryInitDrm(const RuntimeConfig& cfg, Resolution target) {
#if HOMETILES_HAS_DRM
  if (::access(cfg.drm_device.c_str(), R_OK | W_OK) != 0) {
    std::printf("[Display/DRM] Device %s not accessible\n", cfg.drm_device.c_str());
    return false;
  }
  disp_ = lv_linux_drm_create();
  if (!disp_) {
    std::printf("[Display/DRM] lv_linux_drm_create() failed\n");
    return false;
  }
  lv_linux_drm_set_file(disp_, cfg.drm_device.c_str(), -1);

  if (cfg.effective_mode == RenderMode::Scaled720p) {
    // Option A: render logically at 1280x720; vc4-kms-v3d HVS scales to 1920x1080 HDMI.
    lv_display_set_resolution(disp_, target.width, target.height);
    hardware_scaled_ = true;
  } else {
    hardware_scaled_ = false;
  }

  logical_w_ = static_cast<uint16_t>(lv_display_get_horizontal_resolution(disp_));
  logical_h_ = static_cast<uint16_t>(lv_display_get_vertical_resolution(disp_));
  drm_device_path_ = cfg.drm_device;
  active_backend_ = DisplayBackendKind::Drm;
  applyRotation(cfg.rotation_deg);
  std::printf("[Display/DRM] Ready on %s (%ux%u, scaled_720p=%s)\n",
              cfg.drm_device.c_str(), static_cast<unsigned>(logical_w_),
              static_cast<unsigned>(logical_h_), hardware_scaled_ ? "yes" : "no");
  return true;
#else
  (void)cfg;
  (void)target;
  return false;
#endif
}

bool DisplayBackend::tryInitSdl(const RuntimeConfig& cfg, Resolution target) {
#if HOMETILES_HAS_SDL
  const char* display_env = std::getenv("DISPLAY");
  const char* wayland_env = std::getenv("WAYLAND_DISPLAY");
  if ((!display_env || display_env[0] == '\0') &&
      (!wayland_env || wayland_env[0] == '\0')) {
    std::printf("[Display/SDL] No graphical session (DISPLAY/WAYLAND_DISPLAY unset)\n");
    return false;
  }
  disp_ = lv_sdl_window_create(target.width, target.height);
  if (!disp_) {
    std::printf("[Display/SDL] lv_sdl_window_create() failed\n");
    return false;
  }
  lv_sdl_window_set_title(disp_, "HomeTiles Linux");
  lv_sdl_mouse_create();
  logical_w_ = target.width;
  logical_h_ = target.height;
  hardware_scaled_ = (cfg.effective_mode == RenderMode::Scaled720p);
  active_backend_ = DisplayBackendKind::Sdl;
  applyRotation(cfg.rotation_deg);
  std::printf("[Display/SDL] Ready (%ux%u)\n",
              static_cast<unsigned>(logical_w_), static_cast<unsigned>(logical_h_));
  return true;
#else
  (void)cfg;
  (void)target;
  return false;
#endif
}

bool DisplayBackend::tryInitFbdev(const RuntimeConfig& cfg, Resolution target) {
#if HOMETILES_HAS_FBDEV
  if (::access(cfg.fb_device.c_str(), R_OK | W_OK) != 0) {
    std::printf("[Display/FBDEV] Device %s not accessible\n", cfg.fb_device.c_str());
    return false;
  }
  disp_ = lv_linux_fbdev_create();
  if (!disp_) {
    std::printf("[Display/FBDEV] lv_linux_fbdev_create() failed\n");
    return false;
  }
  lv_linux_fbdev_set_file(disp_, cfg.fb_device.c_str());
  if (cfg.effective_mode == RenderMode::Scaled720p) {
    lv_display_set_resolution(disp_, target.width, target.height);
  }
  logical_w_ = static_cast<uint16_t>(lv_display_get_horizontal_resolution(disp_));
  logical_h_ = static_cast<uint16_t>(lv_display_get_vertical_resolution(disp_));
  hardware_scaled_ = false;
  active_backend_ = DisplayBackendKind::Fbdev;
  applyRotation(cfg.rotation_deg);
  std::printf("[Display/FBDEV] Ready on %s (%ux%u)\n",
              cfg.fb_device.c_str(), static_cast<unsigned>(logical_w_),
              static_cast<unsigned>(logical_h_));
  return true;
#else
  (void)cfg;
  (void)target;
  return false;
#endif
}

bool DisplayBackend::initHeadless(Resolution target) {
  disp_ = lv_display_create(target.width, target.height);
  if (!disp_) {
    return false;
  }
  const size_t band_lines = 40;
  headless_buf_.assign(static_cast<size_t>(target.width) * band_lines, 0);
  lv_display_set_buffers(disp_, headless_buf_.data(), nullptr,
                         headless_buf_.size() * sizeof(uint16_t),
                         LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(disp_, headlessFlushCb);
  logical_w_ = target.width;
  logical_h_ = target.height;
  hardware_scaled_ = false;
  active_backend_ = DisplayBackendKind::Headless;
  std::printf("[Display/Headless] Ready (%ux%u)\n",
              static_cast<unsigned>(logical_w_), static_cast<unsigned>(logical_h_));
  return true;
}

bool DisplayBackend::init(const RuntimeConfig& cfg) {
  shutdown();
  const Resolution target = resolutionForMode(cfg.effective_mode);

  switch (cfg.backend) {
    case DisplayBackendKind::Drm:
      return tryInitDrm(cfg, target);
    case DisplayBackendKind::Sdl:
      return tryInitSdl(cfg, target);
    case DisplayBackendKind::Fbdev:
      return tryInitFbdev(cfg, target);
    case DisplayBackendKind::Headless:
      return initHeadless(target);
    case DisplayBackendKind::Auto:
      if (tryInitDrm(cfg, target)) return true;
      if (tryInitSdl(cfg, target)) return true;
      if (tryInitFbdev(cfg, target)) return true;
      std::printf("[Display] No hardware backend available; falling back to headless\n");
      return initHeadless(target);
  }
  return false;
}

void DisplayBackend::shutdown() {
  if (disp_) {
    lv_display_delete(disp_);
    disp_ = nullptr;
  }
  headless_buf_.clear();
}

bool DisplayBackend::setDpmsPower(bool on) {
#if HOMETILES_HAS_DRM
  if (active_backend_ != DisplayBackendKind::Drm || drm_device_path_.empty()) {
    return false;
  }
  const int fd = ::open(drm_device_path_.c_str(), O_RDWR | O_CLOEXEC);
  if (fd < 0) return false;

  bool applied = false;
  drmModeRes* res = drmModeGetResources(fd);
  if (res) {
    for (int i = 0; i < res->count_connectors; ++i) {
      drmModeConnector* conn = drmModeGetConnector(fd, res->connectors[i]);
      if (!conn) continue;
      if (conn->connection == DRM_MODE_CONNECTED) {
        for (int p = 0; p < conn->count_props; ++p) {
          drmModePropertyRes* prop = drmModeGetProperty(fd, conn->props[p]);
          if (prop && std::strcmp(prop->name, "DPMS") == 0) {
            const uint64_t val = on ? DRM_MODE_DPMS_ON : DRM_MODE_DPMS_OFF;
            if (drmModeConnectorSetProperty(fd, conn->connector_id, prop->prop_id, val) == 0) {
              applied = true;
            }
          }
          if (prop) drmModeFreeProperty(prop);
        }
      }
      drmModeFreeConnector(conn);
    }
    drmModeFreeResources(res);
  }
  ::close(fd);
  std::printf("[Display/DRM] DPMS %s (%s)\n", on ? "ON" : "OFF", applied ? "ok" : "unsupported");
  return applied;
#else
  (void)on;
  return false;
#endif
}

}  // namespace hometiles_linux
