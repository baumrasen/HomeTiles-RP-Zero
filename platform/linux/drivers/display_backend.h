#pragma once

#include <cstdint>
#include <vector>

#include <lvgl.h>

#include "runtime_config.h"

namespace hometiles_linux {

class DisplayBackend {
 public:
  DisplayBackend() = default;
  ~DisplayBackend();

  DisplayBackend(const DisplayBackend&) = delete;
  DisplayBackend& operator=(const DisplayBackend&) = delete;

  bool init(const RuntimeConfig& cfg);
  void shutdown();

  lv_display_t* display() const { return disp_; }
  DisplayBackendKind activeBackend() const { return active_backend_; }
  uint16_t logicalWidth() const { return logical_w_; }
  uint16_t logicalHeight() const { return logical_h_; }
  bool isHardwareScaled() const { return hardware_scaled_; }

  // Best-effort HDMI DPMS power control (active on DRM/KMS vc4-kms-v3d).
  bool setDpmsPower(bool on);

  struct ScaledDrmState;

 private:
  bool tryInitDrmScaled(const RuntimeConfig& cfg, Resolution target);
  bool tryInitDrm(const RuntimeConfig& cfg, Resolution target);
  bool tryInitSdl(const RuntimeConfig& cfg, Resolution target);
  bool tryInitFbdev(const RuntimeConfig& cfg, Resolution target);
  bool initHeadless(Resolution target);
  void applyRotation(uint16_t rotation_deg);

  static void headlessFlushCb(lv_display_t* disp, const lv_area_t* area, uint8_t* px_map);
  static void scaledDrmFlushCb(lv_display_t* disp, const lv_area_t* area, uint8_t* px_map);

  lv_display_t* disp_ = nullptr;
  DisplayBackendKind active_backend_ = DisplayBackendKind::Headless;
  std::string drm_device_path_;
  uint16_t logical_w_ = 1920;
  uint16_t logical_h_ = 1080;
  bool hardware_scaled_ = false;
  std::vector<uint16_t> headless_buf_;
  ScaledDrmState* scaled_drm_ = nullptr;
};

}  // namespace hometiles_linux
