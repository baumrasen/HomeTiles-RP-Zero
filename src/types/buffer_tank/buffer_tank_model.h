#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>

namespace buffer_tank {

inline constexpr size_t kMaxTempSensors = 4;

inline uint32_t lerp_rgb(uint32_t a, uint32_t b, float t) {
  if (t <= 0.0f) return a;
  if (t >= 1.0f) return b;
  const int ar = static_cast<int>((a >> 16) & 0xFFu);
  const int ag = static_cast<int>((a >> 8) & 0xFFu);
  const int ab = static_cast<int>(a & 0xFFu);
  const int br = static_cast<int>((b >> 16) & 0xFFu);
  const int bg = static_cast<int>((b >> 8) & 0xFFu);
  const int bb = static_cast<int>(b & 0xFFu);
  const uint32_t r = static_cast<uint32_t>(lroundf(ar + (br - ar) * t)) & 0xFFu;
  const uint32_t g = static_cast<uint32_t>(lroundf(ag + (bg - ag) * t)) & 0xFFu;
  const uint32_t bl = static_cast<uint32_t>(lroundf(ab + (bb - ab) * t)) & 0xFFu;
  return (r << 16) | (g << 8) | bl;
}

// Smooth thermal color ramp for buffer tank temperatures (Celsius):
// <= 25°C cool blue -> 40°C cyan-teal -> 52°C warm amber -> 62°C orange -> >= 72°C red-orange.
inline uint32_t temp_to_rgb(float celsius) {
  if (!isfinite(celsius)) return 0x6B7280u;
  struct Stop {
    float temp;
    uint32_t rgb;
  };
  static constexpr Stop kStops[] = {
      {25.0f, 0x3B9EFFu},
      {40.0f, 0x4FD1C5u},
      {52.0f, 0xF6AD55u},
      {62.0f, 0xF97316u},
      {72.0f, 0xFF5A36u},
  };
  constexpr size_t kCount = sizeof(kStops) / sizeof(kStops[0]);
  if (celsius <= kStops[0].temp) return kStops[0].rgb;
  if (celsius >= kStops[kCount - 1].temp) return kStops[kCount - 1].rgb;
  for (size_t i = 0; i + 1 < kCount; ++i) {
    if (celsius <= kStops[i + 1].temp) {
      const float span = kStops[i + 1].temp - kStops[i].temp;
      const float t = span > 0.0f ? (celsius - kStops[i].temp) / span : 0.0f;
      return lerp_rgb(kStops[i].rgb, kStops[i + 1].rgb, t);
    }
  }
  return kStops[kCount - 1].rgb;
}

inline float clamp_percent(float pct) {
  if (!isfinite(pct)) return 0.0f;
  if (pct < 0.0f) return 0.0f;
  if (pct > 100.0f) return 100.0f;
  return pct;
}

}  // namespace buffer_tank
