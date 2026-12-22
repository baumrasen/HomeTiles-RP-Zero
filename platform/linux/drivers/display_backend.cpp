#include "drivers/display_backend.h"

#include <cstdio>
#include <cstdlib>
#include <unistd.h>

#include "linux_build_config.h"

#if HOMETILES_HAS_DRM
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <drm_fourcc.h>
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

struct DisplayBackend::ScaledDrmState {
#if HOMETILES_HAS_DRM
  struct DumbBuf {
    uint32_t handle = 0;
    uint32_t fb_id = 0;
    uint32_t pitch = 0;
    uint64_t size = 0;
    uint8_t* map = nullptr;
  };
  int fd = -1;
  uint32_t conn_id = 0;
  uint32_t crtc_id = 0;
  uint32_t plane_id = 0;
  uint32_t mode_blob_id = 0;
  uint32_t crtc_w = 0;
  uint32_t crtc_h = 0;
  uint32_t src_w = 0;
  uint32_t src_h = 0;
  uint32_t prop_conn_crtc = 0;
  uint32_t prop_crtc_mode = 0;
  uint32_t prop_crtc_active = 0;
  uint32_t prop_plane_fb = 0;
  uint32_t prop_plane_crtc = 0;
  uint32_t prop_plane_src_x = 0;
  uint32_t prop_plane_src_y = 0;
  uint32_t prop_plane_src_w = 0;
  uint32_t prop_plane_src_h = 0;
  uint32_t prop_plane_crtc_x = 0;
  uint32_t prop_plane_crtc_y = 0;
  uint32_t prop_plane_crtc_w = 0;
  uint32_t prop_plane_crtc_h = 0;
  DumbBuf bufs[2]{};

  ~ScaledDrmState() {
    for (auto& b : bufs) {
      if (b.map && b.size) ::munmap(b.map, static_cast<size_t>(b.size));
      if (fd >= 0 && b.fb_id) drmModeRmFB(fd, b.fb_id);
      if (fd >= 0 && b.handle) {
        drm_mode_destroy_dumb dd{};
        dd.handle = b.handle;
        ::ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
      }
    }
    if (fd >= 0 && mode_blob_id) drmModeDestroyPropertyBlob(fd, mode_blob_id);
    if (fd >= 0) ::close(fd);
  }
#endif
};

#if HOMETILES_HAS_DRM
namespace {

uint32_t findDrmPropId(int fd, uint32_t obj_id, uint32_t obj_type, const char* name) {
  drmModeObjectProperties* props = drmModeObjectGetProperties(fd, obj_id, obj_type);
  if (!props) return 0;
  uint32_t found = 0;
  for (uint32_t i = 0; i < props->count_props; ++i) {
    drmModePropertyRes* prop = drmModeGetProperty(fd, props->props[i]);
    if (prop) {
      if (std::strcmp(prop->name, name) == 0) {
        found = prop->prop_id;
        drmModeFreeProperty(prop);
        break;
      }
      drmModeFreeProperty(prop);
    }
  }
  drmModeFreeObjectProperties(props);
  return found;
}

bool createDumbBuffer(int fd, uint32_t w, uint32_t h,
                      DisplayBackend::ScaledDrmState::DumbBuf& out) {
  drm_mode_create_dumb creq{};
  creq.width = w;
  creq.height = h;
  creq.bpp = 32;
  if (::ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) < 0) return false;
  out.handle = creq.handle;
  out.pitch = creq.pitch;
  out.size = creq.size;

  if (drmModeAddFB(fd, w, h, 24, 32, out.pitch, out.handle, &out.fb_id) != 0) {
    return false;
  }
  drm_mode_map_dumb mreq{};
  mreq.handle = out.handle;
  if (::ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) return false;
  void* ptr = ::mmap(nullptr, static_cast<size_t>(out.size), PROT_READ | PROT_WRITE,
                     MAP_SHARED, fd, static_cast<off_t>(mreq.offset));
  if (ptr == MAP_FAILED) return false;
  out.map = static_cast<uint8_t*>(ptr);
  std::memset(out.map, 0, static_cast<size_t>(out.size));
  return true;
}

bool commitScaledPlane(DisplayBackend::ScaledDrmState& st, uint32_t fb_id, bool modeset) {
  drmModeAtomicReq* req = drmModeAtomicAlloc();
  if (!req) return false;
  uint32_t flags = 0;
  if (modeset) {
    drmModeAtomicAddProperty(req, st.conn_id, st.prop_conn_crtc, st.crtc_id);
    drmModeAtomicAddProperty(req, st.crtc_id, st.prop_crtc_mode, st.mode_blob_id);
    drmModeAtomicAddProperty(req, st.crtc_id, st.prop_crtc_active, 1);
    flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
  }
  drmModeAtomicAddProperty(req, st.plane_id, st.prop_plane_fb, fb_id);
  drmModeAtomicAddProperty(req, st.plane_id, st.prop_plane_crtc, st.crtc_id);
  drmModeAtomicAddProperty(req, st.plane_id, st.prop_plane_src_x, 0);
  drmModeAtomicAddProperty(req, st.plane_id, st.prop_plane_src_y, 0);
  drmModeAtomicAddProperty(req, st.plane_id, st.prop_plane_src_w, static_cast<uint64_t>(st.src_w) << 16);
  drmModeAtomicAddProperty(req, st.plane_id, st.prop_plane_src_h, static_cast<uint64_t>(st.src_h) << 16);
  drmModeAtomicAddProperty(req, st.plane_id, st.prop_plane_crtc_x, 0);
  drmModeAtomicAddProperty(req, st.plane_id, st.prop_plane_crtc_y, 0);
  drmModeAtomicAddProperty(req, st.plane_id, st.prop_plane_crtc_w, st.crtc_w);
  drmModeAtomicAddProperty(req, st.plane_id, st.prop_plane_crtc_h, st.crtc_h);

  const int rc = drmModeAtomicCommit(st.fd, req, flags, nullptr);
  drmModeAtomicFree(req);
  if (rc != 0) {
    std::printf("[Display/DRM] Scaled atomic commit failed: %s (%d)\n", std::strerror(errno), errno);
    return false;
  }
  return true;
}

}  // namespace
#endif

void DisplayBackend::scaledDrmFlushCb(lv_display_t* disp, const lv_area_t*, uint8_t* px_map) {
#if HOMETILES_HAS_DRM
  auto* st = static_cast<ScaledDrmState*>(lv_display_get_user_data(disp));
  if (st && lv_display_flush_is_last(disp)) {
    const uint32_t fb_id = (px_map == st->bufs[1].map) ? st->bufs[1].fb_id : st->bufs[0].fb_id;
    commitScaledPlane(*st, fb_id, false);
  }
#else
  (void)px_map;
#endif
  lv_display_flush_ready(disp);
}

bool DisplayBackend::tryInitDrmScaled(const RuntimeConfig& cfg, Resolution target) {
#if HOMETILES_HAS_DRM
  if (::access(cfg.drm_device.c_str(), R_OK | W_OK) != 0) return false;
  auto* st = new ScaledDrmState();
  st->fd = ::open(cfg.drm_device.c_str(), O_RDWR | O_CLOEXEC);
  if (st->fd < 0) {
    delete st;
    return false;
  }
  if (drmSetClientCap(st->fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1) != 0 ||
      drmSetClientCap(st->fd, DRM_CLIENT_CAP_ATOMIC, 1) != 0) {
    delete st;
    return false;
  }

  drmModeRes* res = drmModeGetResources(st->fd);
  if (!res) {
    delete st;
    return false;
  }

  drmModeModeInfo mode{};
  bool have_mode = false;
  uint32_t crtc_idx = 0;
  for (int i = 0; i < res->count_connectors && !have_mode; ++i) {
    drmModeConnector* conn = drmModeGetConnector(st->fd, res->connectors[i]);
    if (!conn) continue;
    if (conn->connection == DRM_MODE_CONNECTED && conn->count_modes > 0) {
      st->conn_id = conn->connector_id;
      mode = conn->modes[0];
      for (int m = 0; m < conn->count_modes; ++m) {
        if (conn->modes[m].type & DRM_MODE_TYPE_PREFERRED) {
          mode = conn->modes[m];
          break;
        }
      }
      if (conn->encoder_id) {
        drmModeEncoder* enc = drmModeGetEncoder(st->fd, conn->encoder_id);
        if (enc) {
          st->crtc_id = enc->crtc_id;
          drmModeFreeEncoder(enc);
        }
      }
      if (!st->crtc_id && res->count_crtcs > 0) {
        st->crtc_id = res->crtcs[0];
      }
      for (int c = 0; c < res->count_crtcs; ++c) {
        if (res->crtcs[c] == st->crtc_id) {
          crtc_idx = static_cast<uint32_t>(c);
          break;
        }
      }
      have_mode = (st->crtc_id != 0);
    }
    drmModeFreeConnector(conn);
  }
  drmModeFreeResources(res);

  if (!have_mode) {
    delete st;
    return false;
  }

  // Find primary plane for this CRTC supporting XRGB8888.
  drmModePlaneRes* pres = drmModeGetPlaneResources(st->fd);
  if (pres) {
    for (uint32_t i = 0; i < pres->count_planes && !st->plane_id; ++i) {
      drmModePlane* plane = drmModeGetPlane(st->fd, pres->planes[i]);
      if (!plane) continue;
      if (plane->possible_crtcs & (1u << crtc_idx)) {
        bool has_xrgb = false;
        for (uint32_t f = 0; f < plane->count_formats; ++f) {
          if (plane->formats[f] == DRM_FORMAT_XRGB8888) {
            has_xrgb = true;
            break;
          }
        }
        if (has_xrgb) {
          const uint32_t type_prop = findDrmPropId(st->fd, plane->plane_id, DRM_MODE_OBJECT_PLANE, "type");
          drmModeObjectProperties* oprops = drmModeObjectGetProperties(st->fd, plane->plane_id, DRM_MODE_OBJECT_PLANE);
          if (oprops) {
            for (uint32_t p = 0; p < oprops->count_props; ++p) {
              if (oprops->props[p] == type_prop && oprops->prop_values[p] == DRM_PLANE_TYPE_PRIMARY) {
                st->plane_id = plane->plane_id;
                break;
              }
            }
            drmModeFreeObjectProperties(oprops);
          }
        }
      }
      drmModeFreePlane(plane);
    }
    drmModeFreePlaneResources(pres);
  }

  if (!st->plane_id) {
    delete st;
    return false;
  }

  st->prop_conn_crtc = findDrmPropId(st->fd, st->conn_id, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID");
  st->prop_crtc_mode = findDrmPropId(st->fd, st->crtc_id, DRM_MODE_OBJECT_CRTC, "MODE_ID");
  st->prop_crtc_active = findDrmPropId(st->fd, st->crtc_id, DRM_MODE_OBJECT_CRTC, "ACTIVE");
  st->prop_plane_fb = findDrmPropId(st->fd, st->plane_id, DRM_MODE_OBJECT_PLANE, "FB_ID");
  st->prop_plane_crtc = findDrmPropId(st->fd, st->plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_ID");
  st->prop_plane_src_x = findDrmPropId(st->fd, st->plane_id, DRM_MODE_OBJECT_PLANE, "SRC_X");
  st->prop_plane_src_y = findDrmPropId(st->fd, st->plane_id, DRM_MODE_OBJECT_PLANE, "SRC_Y");
  st->prop_plane_src_w = findDrmPropId(st->fd, st->plane_id, DRM_MODE_OBJECT_PLANE, "SRC_W");
  st->prop_plane_src_h = findDrmPropId(st->fd, st->plane_id, DRM_MODE_OBJECT_PLANE, "SRC_H");
  st->prop_plane_crtc_x = findDrmPropId(st->fd, st->plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_X");
  st->prop_plane_crtc_y = findDrmPropId(st->fd, st->plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_Y");
  st->prop_plane_crtc_w = findDrmPropId(st->fd, st->plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_W");
  st->prop_plane_crtc_h = findDrmPropId(st->fd, st->plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_H");

  if (!st->prop_conn_crtc || !st->prop_crtc_mode || !st->prop_crtc_active ||
      !st->prop_plane_fb || !st->prop_plane_crtc || !st->prop_plane_src_w || !st->prop_plane_crtc_w) {
    delete st;
    return false;
  }

  if (drmModeCreatePropertyBlob(st->fd, &mode, sizeof(mode), &st->mode_blob_id) != 0) {
    delete st;
    return false;
  }

  st->src_w = target.width;
  st->src_h = target.height;
  st->crtc_w = mode.hdisplay;
  st->crtc_h = mode.vdisplay;

  if (!createDumbBuffer(st->fd, st->src_w, st->src_h, st->bufs[0]) ||
      !createDumbBuffer(st->fd, st->src_w, st->src_h, st->bufs[1])) {
    delete st;
    return false;
  }

  if (!commitScaledPlane(*st, st->bufs[0].fb_id, true)) {
    delete st;
    return false;
  }

  disp_ = lv_display_create(static_cast<int32_t>(st->src_w), static_cast<int32_t>(st->src_h));
  if (!disp_) {
    delete st;
    return false;
  }
  lv_display_set_color_format(disp_, LV_COLOR_FORMAT_XRGB8888);
  lv_display_set_buffers_with_stride(disp_, st->bufs[0].map, st->bufs[1].map,
                                     static_cast<uint32_t>(st->bufs[0].size),
                                     st->bufs[0].pitch, LV_DISPLAY_RENDER_MODE_DIRECT);
  lv_display_set_user_data(disp_, st);
  lv_display_set_flush_cb(disp_, scaledDrmFlushCb);

  scaled_drm_ = st;
  logical_w_ = static_cast<uint16_t>(st->src_w);
  logical_h_ = static_cast<uint16_t>(st->src_h);
  hardware_scaled_ = (st->src_w != st->crtc_w || st->src_h != st->crtc_h);
  drm_device_path_ = cfg.drm_device;
  active_backend_ = DisplayBackendKind::Drm;
  applyRotation(cfg.rotation_deg);
  std::printf("[Display/DRM] Ready on %s (%ux%u -> %ux%u hardware-scaled plane)\n",
              cfg.drm_device.c_str(), static_cast<unsigned>(st->src_w),
              static_cast<unsigned>(st->src_h), static_cast<unsigned>(st->crtc_w),
              static_cast<unsigned>(st->crtc_h));
  return true;
#else
  (void)cfg;
  (void)target;
  return false;
#endif
}

bool DisplayBackend::tryInitDrm(const RuntimeConfig& cfg, Resolution target) {
#if HOMETILES_HAS_DRM
  if (cfg.effective_mode == RenderMode::Scaled720p) {
    if (tryInitDrmScaled(cfg, target)) {
      return true;
    }
    std::printf("[Display/DRM] Hardware-scaled 720p plane unavailable; falling back to native DRM\n");
  }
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

  // LVGL's built-in linux_drm driver commits SRC_W == CRTC_W (1:1 native panel mode).
  // Keep LVGL's logical resolution equal to the active DRM mode so the UI fills the
  // entire HDMI panel and HID touch coordinates match 1:1.
  logical_w_ = static_cast<uint16_t>(lv_display_get_horizontal_resolution(disp_));
  logical_h_ = static_cast<uint16_t>(lv_display_get_vertical_resolution(disp_));
  hardware_scaled_ = false;
  drm_device_path_ = cfg.drm_device;
  active_backend_ = DisplayBackendKind::Drm;
  applyRotation(cfg.rotation_deg);
  std::printf("[Display/DRM] Ready on %s (%ux%u, native 1:1 DRM mode)\n",
              cfg.drm_device.c_str(), static_cast<unsigned>(logical_w_),
              static_cast<unsigned>(logical_h_));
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
  delete scaled_drm_;
  scaled_drm_ = nullptr;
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
