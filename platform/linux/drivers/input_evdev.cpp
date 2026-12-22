#include "drivers/input_evdev.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "linux_build_config.h"

#if HOMETILES_HAS_EVDEV
#include <cerrno>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace hometiles_linux {

namespace {

int32_t clampI32(int32_t v, int32_t lo, int32_t hi) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

#if HOMETILES_HAS_EVDEV
constexpr bool testBit(const unsigned long* bits, unsigned int bit) {
  constexpr unsigned int kBitsPerLong = sizeof(unsigned long) * 8U;
  return (bits[bit / kBitsPerLong] & (1UL << (bit % kBitsPerLong))) != 0;
}

bool probeTouchDevice(const std::string& path, bool& use_mt_out, std::string& name_out) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    return false;
  }

  constexpr size_t kBitsPerLong = sizeof(unsigned long) * 8U;
  unsigned long ev_bits[(EV_MAX + kBitsPerLong) / kBitsPerLong] = {};
  unsigned long abs_bits[(ABS_MAX + kBitsPerLong) / kBitsPerLong] = {};
  unsigned long key_bits[(KEY_MAX + kBitsPerLong) / kBitsPerLong] = {};

  bool ok = false;
  if (::ioctl(fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits) >= 0 &&
      testBit(ev_bits, EV_ABS) &&
      ::ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits) >= 0) {
    const bool has_st = testBit(abs_bits, ABS_X) && testBit(abs_bits, ABS_Y);
    const bool has_mt =
        testBit(abs_bits, ABS_MT_POSITION_X) && testBit(abs_bits, ABS_MT_POSITION_Y);
    bool has_touch_key = false;
    if (testBit(ev_bits, EV_KEY) &&
        ::ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits) >= 0) {
      has_touch_key = testBit(key_bits, BTN_TOUCH);
    }

    if ((has_mt || has_st) && has_touch_key) {
      use_mt_out = has_mt;
      char name_buf[128] = {};
      if (::ioctl(fd, EVIOCGNAME(sizeof(name_buf) - 1), name_buf) >= 0) {
        name_out = name_buf;
      } else {
        name_out = "HID Touchscreen";
      }
      ok = true;
    }
  }

  ::close(fd);
  return ok;
}
#endif

}  // namespace

TouchPoint mapTouchCoordinate(int32_t raw_x, int32_t raw_y, bool pressed,
                              const TouchCalibration& cal,
                              uint16_t screen_w, uint16_t screen_h) {
  const int32_t span_x = std::max<int32_t>(1, cal.max_x - cal.min_x);
  const int32_t span_y = std::max<int32_t>(1, cal.max_y - cal.min_y);

  double nx = static_cast<double>(clampI32(raw_x, cal.min_x, cal.max_x) - cal.min_x) /
              static_cast<double>(span_x);
  double ny = static_cast<double>(clampI32(raw_y, cal.min_y, cal.max_y) - cal.min_y) /
              static_cast<double>(span_y);

  if (cal.swap_xy) {
    std::swap(nx, ny);
  }
  if (cal.invert_x) {
    nx = 1.0 - nx;
  }
  if (cal.invert_y) {
    ny = 1.0 - ny;
  }

  double rx = nx;
  double ry = ny;
  switch (cal.rotation_deg) {
    case 90:
      rx = 1.0 - ny;
      ry = nx;
      break;
    case 180:
      rx = 1.0 - nx;
      ry = 1.0 - ny;
      break;
    case 270:
      rx = ny;
      ry = 1.0 - nx;
      break;
    default:
      break;
  }

  const int32_t max_px = std::max<int32_t>(0, static_cast<int32_t>(screen_w) - 1);
  const int32_t max_py = std::max<int32_t>(0, static_cast<int32_t>(screen_h) - 1);

  TouchPoint out;
  out.x = clampI32(static_cast<int32_t>(rx * static_cast<double>(max_px) + 0.5), 0, max_px);
  out.y = clampI32(static_cast<int32_t>(ry * static_cast<double>(max_py) + 0.5), 0, max_py);
  out.pressed = pressed;
  return out;
}

EvdevTouchInput::~EvdevTouchInput() {
  shutdown();
}

std::string EvdevTouchInput::discoverTouchDevice() {
#if HOMETILES_HAS_EVDEV
  for (int i = 0; i < 32; ++i) {
    char path[32];
    std::snprintf(path, sizeof(path), "/dev/input/event%d", i);
    bool use_mt = false;
    std::string name;
    if (probeTouchDevice(path, use_mt, name)) {
      return path;
    }
  }
#endif
  return "";
}

bool EvdevTouchInput::tryOpenDevice(bool log_missing) {
#if !HOMETILES_HAS_EVDEV
  (void)log_missing;
  return false;
#else
  std::string path = configured_path_;
  if (path.empty()) {
    path = discoverTouchDevice();
  }
  if (path.empty()) {
    if (log_missing) {
      std::printf("[Input/evdev] No HID touchscreen found under /dev/input/event* (will retry automatically)\n");
    }
    return false;
  }

  bool use_mt = false;
  std::string name;
  if (!probeTouchDevice(path, use_mt, name)) {
    if (log_missing) {
      std::printf("[Input/evdev] Device %s does not expose HID touch capabilities\n", path.c_str());
    }
    return false;
  }

  fd_ = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd_ < 0) {
    if (log_missing) {
      std::printf("[Input/evdev] Failed to open %s: %s\n", path.c_str(), std::strerror(errno));
    }
    return false;
  }

  use_mt_ = use_mt;
  mt_slot_ = 0;
  pressed_ = false;
  device_path_ = path;
  device_name_ = name;

  struct input_absinfo abs_x {};
  struct input_absinfo abs_y {};
  const unsigned int code_x = use_mt_ ? ABS_MT_POSITION_X : ABS_X;
  const unsigned int code_y = use_mt_ ? ABS_MT_POSITION_Y : ABS_Y;
  if (::ioctl(fd_, EVIOCGABS(code_x), &abs_x) == 0 && abs_x.maximum > abs_x.minimum) {
    cal_.min_x = abs_x.minimum;
    cal_.max_x = abs_x.maximum;
  }
  if (::ioctl(fd_, EVIOCGABS(code_y), &abs_y) == 0 && abs_y.maximum > abs_y.minimum) {
    cal_.min_y = abs_y.minimum;
    cal_.max_y = abs_y.maximum;
  }

  std::printf("[Input/evdev] Opened %s (%s) mode=%s range=[%d..%d, %d..%d] -> %ux%u\n",
              device_path_.c_str(), device_name_.c_str(), use_mt_ ? "MT" : "ST",
              cal_.min_x, cal_.max_x, cal_.min_y, cal_.max_y,
              static_cast<unsigned>(screen_w_), static_cast<unsigned>(screen_h_));
  return true;
#endif
}

void EvdevTouchInput::closeDevice() {
#if HOMETILES_HAS_EVDEV
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
#endif
  pressed_ = false;
  device_path_.clear();
  device_name_.clear();
}

bool EvdevTouchInput::init(lv_display_t* display, const RuntimeConfig& cfg,
                           uint16_t logical_w, uint16_t logical_h) {
  shutdown();
  screen_w_ = logical_w;
  screen_h_ = logical_h;
  configured_path_ = cfg.touch_device;
  cal_.rotation_deg = cfg.rotation_deg;
  cal_.swap_xy = cfg.touch_swap_xy;
  cal_.invert_x = cfg.touch_invert_x;
  cal_.invert_y = cfg.touch_invert_y;
  last_probe_ms_ = lv_tick_get();

#if !HOMETILES_HAS_EVDEV
  (void)display;
  std::printf("[Input/evdev] Disabled in this build\n");
  return false;
#else
  // Always register the LVGL pointer indev so USB hotplug / late monitor wake
  // attaches seamlessly without restarting the process.
  indev_ = lv_indev_create();
  lv_indev_set_type(indev_, LV_INDEV_TYPE_POINTER);
  lv_indev_set_display(indev_, display);
  lv_indev_set_user_data(indev_, this);
  lv_indev_set_read_cb(indev_, lvglReadCb);

  tryOpenDevice(true);
  return true;
#endif
}

void EvdevTouchInput::shutdown() {
  if (indev_) {
    lv_indev_delete(indev_);
    indev_ = nullptr;
  }
  closeDevice();
}

void EvdevTouchInput::pollEvents() {
#if HOMETILES_HAS_EVDEV
  if (fd_ < 0) {
    const uint32_t now = lv_tick_get();
    if (static_cast<uint32_t>(now - last_probe_ms_) >= 2000u) {
      last_probe_ms_ = now;
      tryOpenDevice(false);
    }
    return;
  }

  struct input_event ev {};
  while (true) {
    const ssize_t n = ::read(fd_, &ev, sizeof(ev));
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
        break;
      }
      std::printf("[Input/evdev] Device %s disconnected (%s); waiting for reconnect\n",
                  device_path_.c_str(), std::strerror(errno));
      closeDevice();
      last_probe_ms_ = lv_tick_get();
      break;
    }
    if (n != static_cast<ssize_t>(sizeof(ev))) {
      break;
    }

    if (ev.type == EV_ABS) {
      if (use_mt_) {
        if (ev.code == ABS_MT_SLOT) {
          mt_slot_ = ev.value;
        } else if (mt_slot_ == 0) {
          if (ev.code == ABS_MT_TRACKING_ID) {
            pressed_ = (ev.value >= 0);
          } else if (ev.code == ABS_MT_POSITION_X) {
            raw_x_ = ev.value;
          } else if (ev.code == ABS_MT_POSITION_Y) {
            raw_y_ = ev.value;
          }
        }
      } else {
        if (ev.code == ABS_X) {
          raw_x_ = ev.value;
        } else if (ev.code == ABS_Y) {
          raw_y_ = ev.value;
        }
      }
    } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
      pressed_ = (ev.value != 0);
    }
  }
#endif
}

void EvdevTouchInput::lvglReadCb(lv_indev_t* indev, lv_indev_data_t* data) {
  auto* self = static_cast<EvdevTouchInput*>(lv_indev_get_user_data(indev));
  if (!self) return;

  self->pollEvents();
  self->last_mapped_ =
      mapTouchCoordinate(self->raw_x_, self->raw_y_, self->pressed_,
                         self->cal_, self->screen_w_, self->screen_h_);
  data->point.x = self->last_mapped_.x;
  data->point.y = self->last_mapped_.y;
  data->state = self->last_mapped_.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

}  // namespace hometiles_linux
