#pragma once

#include <cstdint>
#include <string>

#include <lvgl.h>

#include "runtime_config.h"

namespace hometiles_linux {

struct TouchCalibration {
  int32_t min_x = 0;
  int32_t max_x = 4095;
  int32_t min_y = 0;
  int32_t max_y = 4095;
  uint16_t rotation_deg = 0;
  bool swap_xy = false;
  bool invert_x = false;
  bool invert_y = false;
};

struct TouchPoint {
  int32_t x = 0;
  int32_t y = 0;
  bool pressed = false;
};

// Pure coordinate normalization helper (unit-testable without evdev hardware).
TouchPoint mapTouchCoordinate(int32_t raw_x, int32_t raw_y, bool pressed,
                              const TouchCalibration& cal,
                              uint16_t screen_w, uint16_t screen_h);

class EvdevTouchInput {
 public:
  EvdevTouchInput() = default;
  ~EvdevTouchInput();

  EvdevTouchInput(const EvdevTouchInput&) = delete;
  EvdevTouchInput& operator=(const EvdevTouchInput&) = delete;

  bool init(lv_display_t* display, const RuntimeConfig& cfg,
            uint16_t logical_w, uint16_t logical_h);
  void shutdown();

  bool isOpen() const { return fd_ >= 0; }
  const std::string& devicePath() const { return device_path_; }
  const std::string& deviceName() const { return device_name_; }
  TouchPoint lastPoint() const { return last_mapped_; }

  static std::string discoverTouchDevice();

 private:
  static void lvglReadCb(lv_indev_t* indev, lv_indev_data_t* data);
  bool tryOpenDevice(bool log_missing);
  void closeDevice();
  void pollEvents();

  int fd_ = -1;
  bool use_mt_ = false;
  int32_t mt_slot_ = 0;
  int32_t raw_x_ = 0;
  int32_t raw_y_ = 0;
  bool pressed_ = false;
  uint16_t screen_w_ = 1920;
  uint16_t screen_h_ = 1080;
  uint32_t last_probe_ms_ = 0;
  TouchCalibration cal_{};
  TouchPoint last_mapped_{};
  std::string configured_path_;
  std::string device_path_;
  std::string device_name_;
  lv_indev_t* indev_ = nullptr;
};

}  // namespace hometiles_linux
