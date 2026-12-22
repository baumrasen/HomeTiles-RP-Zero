#include "weather_anim.h"

#include "weather_icon_packs.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace hometiles_linux::weather_anim {

namespace {

enum class OverlayKind : uint8_t {
  None = 0,
  Rain,
  Pouring,
  Snow,
  Lightning,
  LightningRain,
  Sunny,
};

struct WeatherAnimEntry {
  lv_obj_t* anchor = nullptr;
  lv_obj_t* pack_img = nullptr;
  lv_obj_t* overlay = nullptr;
  lv_obj_t* particles[6] = {};
  lv_obj_t* glow = nullptr;
  uint8_t particle_count = 0;
  lv_timer_t* timer = nullptr;

  WeatherAnimMode mode = WeatherAnimMode::Off;
  OverlayKind overlay_kind = OverlayKind::None;
  const WeatherIconPacks::AnimatedIcon* anim_icon = nullptr;
  uint32_t tick = 0;
};

std::vector<WeatherAnimEntry*> g_entries;

std::string toLowerCopy(const char* s) {
  if (!s) return {};
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

OverlayKind classifyCondition(const char* icon_name, const char* condition) {
  const std::string text = toLowerCopy(condition) + " " + toLowerCopy(icon_name);
  if (text.find("lightning-rainy") != std::string::npos ||
      (text.find("lightning") != std::string::npos && text.find("rain") != std::string::npos)) {
    return OverlayKind::LightningRain;
  }
  if (text.find("lightning") != std::string::npos) {
    return OverlayKind::Lightning;
  }
  if (text.find("pouring") != std::string::npos) {
    return OverlayKind::Pouring;
  }
  if (text.find("snow") != std::string::npos || text.find("hail") != std::string::npos) {
    return OverlayKind::Snow;
  }
  if (text.find("rain") != std::string::npos) {
    return OverlayKind::Rain;
  }
  if (text.find("sunny") != std::string::npos) {
    return OverlayKind::Sunny;
  }
  return OverlayKind::None;
}

void destroyEntry(WeatherAnimEntry* entry, bool remove_delete_cb) {
  if (!entry) return;
  auto it = std::find(g_entries.begin(), g_entries.end(), entry);
  if (it != g_entries.end()) {
    g_entries.erase(it);
  }
  if (entry->timer) {
    lv_timer_delete(entry->timer);
    entry->timer = nullptr;
  }
  if (entry->overlay && lv_obj_is_valid(entry->overlay)) {
    lv_obj_delete(entry->overlay);
  }
  entry->overlay = nullptr;
  if (remove_delete_cb && entry->anchor && lv_obj_is_valid(entry->anchor)) {
    lv_obj_remove_event_cb_with_user_data(entry->anchor, nullptr, entry);
  }
  delete entry;
}

void onAnchorDelete(lv_event_t* e) {
  auto* entry = static_cast<WeatherAnimEntry*>(lv_event_get_user_data(e));
  if (!entry) return;
  entry->anchor = nullptr;
  entry->overlay = nullptr;  // Deleted with parent or cleaned up safely
  destroyEntry(entry, false);
}

void animTimerCb(lv_timer_t* timer) {
  auto* entry = static_cast<WeatherAnimEntry*>(lv_timer_get_user_data(timer));
  if (!entry || !entry->anchor || !lv_obj_is_valid(entry->anchor)) {
    destroyEntry(entry, false);
    return;
  }
  if (lv_obj_has_flag(entry->anchor, LV_OBJ_FLAG_HIDDEN)) {
    return;
  }

  ++entry->tick;

  // 1. Animated .panim icon pack playback
  if (entry->anim_icon && entry->pack_img && lv_obj_is_valid(entry->pack_img) &&
      !lv_obj_has_flag(entry->pack_img, LV_OBJ_FLAG_HIDDEN) &&
      !entry->anim_icon->frames.empty()) {
    const size_t idx = entry->tick % entry->anim_icon->frames.size();
    lv_image_set_src(entry->pack_img, &entry->anim_icon->frames[idx]);
    return;
  }

  // 2. Universal LVGL overlay effect
  if (!entry->overlay || !lv_obj_is_valid(entry->overlay)) return;

  const uint32_t t = entry->tick;
  if (entry->overlay_kind == OverlayKind::Rain ||
      entry->overlay_kind == OverlayKind::Pouring ||
      entry->overlay_kind == OverlayKind::LightningRain) {
    const int n = entry->particle_count;
    for (int i = 0; i < n; ++i) {
      lv_obj_t* drop = entry->particles[i];
      if (!drop) continue;
      // 12-step falling cycle per droplet with staggered phases
      const uint32_t step = (t + static_cast<uint32_t>(i * 3)) % 12u;
      const float u = static_cast<float>(step) / 11.0f;
      const int32_t base_x = 12 + (i * (32 / std::max(1, n - 1)));
      const int32_t x = base_x - static_cast<int32_t>(u * 4.0f);
      const int32_t y = 26 + static_cast<int32_t>(u * 24.0f);
      lv_obj_set_pos(drop, x, y);
      lv_opa_t opa = LV_OPA_90;
      if (step <= 1) opa = LV_OPA_40;
      else if (step >= 10) opa = LV_OPA_20;
      lv_obj_set_style_bg_opa(drop, opa, 0);
    }
  } else if (entry->overlay_kind == OverlayKind::Snow) {
    const int n = entry->particle_count;
    for (int i = 0; i < n; ++i) {
      lv_obj_t* flake = entry->particles[i];
      if (!flake) continue;
      const uint32_t step = (t + static_cast<uint32_t>(i * 5)) % 20u;
      const float u = static_cast<float>(step) / 19.0f;
      const int32_t base_x = 12 + i * 10;
      const int32_t sway = static_cast<int32_t>(std::sin(u * 6.28318f + i) * 3.5f);
      const int32_t y = 22 + static_cast<int32_t>(u * 28.0f);
      lv_obj_set_pos(flake, base_x + sway, y);
      lv_opa_t opa = LV_OPA_80;
      if (step <= 2) opa = LV_OPA_30;
      else if (step >= 17) opa = LV_OPA_20;
      lv_obj_set_style_bg_opa(flake, opa, 0);
    }
  }

  if (entry->glow) {
    if (entry->overlay_kind == OverlayKind::Lightning ||
        entry->overlay_kind == OverlayKind::LightningRain) {
      const uint32_t m = t % 26u;
      const lv_opa_t opa = (m == 0 || m == 2) ? 140 : (m == 1 ? 60 : 0);
      lv_obj_set_style_bg_opa(entry->glow, opa, 0);
    } else if (entry->overlay_kind == OverlayKind::Sunny) {
      const float s = 0.5f + 0.5f * std::sin(static_cast<float>(t) * 0.25f);
      const lv_opa_t opa = static_cast<lv_opa_t>(14 + s * 30.0f);
      lv_obj_set_style_bg_opa(entry->glow, opa, 0);
    }
  }
}

WeatherAnimEntry* findEntry(lv_obj_t* anchor) {
  for (WeatherAnimEntry* e : g_entries) {
    if (e && e->anchor == anchor) return e;
  }
  return nullptr;
}

}  // namespace

void detach(lv_obj_t* anchor) {
  if (WeatherAnimEntry* existing = findEntry(anchor)) {
    destroyEntry(existing, true);
  }
}

void attach(lv_obj_t* parent, lv_obj_t* anchor, lv_obj_t* pack_img,
            const char* icon_name, const char* condition) {
  if (!parent || !anchor) return;

  auto& packs = WeatherIconPacks::instance();
  const WeatherAnimMode mode = packs.animMode();
  if (mode == WeatherAnimMode::Off) {
    detach(anchor);
    return;
  }

  const WeatherIconPacks::AnimatedIcon* anim_icon = nullptr;
  if ((mode == WeatherAnimMode::Pack || mode == WeatherAnimMode::Auto) &&
      pack_img && lv_obj_is_valid(pack_img) &&
      !lv_obj_has_flag(pack_img, LV_OBJ_FLAG_HIDDEN)) {
    if (icon_name && *icon_name) {
      anim_icon = packs.findAnimatedIcon(icon_name);
    }
    if (!anim_icon && condition && *condition) {
      anim_icon = packs.findAnimatedIcon(condition);
    }
  }

  OverlayKind kind = OverlayKind::None;
  if (!anim_icon && (mode == WeatherAnimMode::Overlay || mode == WeatherAnimMode::Auto)) {
    kind = classifyCondition(icon_name, condition);
  }

  if (!anim_icon && kind == OverlayKind::None) {
    detach(anchor);
    return;
  }

  if (WeatherAnimEntry* existing = findEntry(anchor)) {
    if (existing->mode == mode &&
        existing->anim_icon == anim_icon &&
        existing->overlay_kind == kind &&
        existing->pack_img == pack_img) {
      return;
    }
    destroyEntry(existing, true);
  }

  auto* entry = new WeatherAnimEntry();
  entry->anchor = anchor;
  entry->pack_img = pack_img;
  entry->mode = mode;
  entry->anim_icon = anim_icon;
  entry->overlay_kind = kind;

  if (!anim_icon && kind != OverlayKind::None) {
    lv_obj_t* ov = lv_obj_create(parent);
    lv_obj_set_size(ov, 56, 56);
    lv_obj_set_style_bg_opa(ov, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ov, 0, 0);
    lv_obj_set_style_pad_all(ov, 0, 0);
    lv_obj_remove_flag(ov, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ov, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_align_to(ov, anchor, LV_ALIGN_CENTER, 0, 0);
    entry->overlay = ov;

    if (kind == OverlayKind::Lightning || kind == OverlayKind::LightningRain ||
        kind == OverlayKind::Sunny) {
      lv_obj_t* g = lv_obj_create(ov);
      lv_obj_set_size(g, 48, 48);
      lv_obj_center(g);
      lv_obj_set_style_radius(g, LV_RADIUS_CIRCLE, 0);
      lv_obj_set_style_border_width(g, 0, 0);
      lv_obj_set_style_bg_color(g, lv_color_hex(0xFFD54F), 0);
      lv_obj_set_style_bg_opa(g, LV_OPA_TRANSP, 0);
      lv_obj_remove_flag(g, LV_OBJ_FLAG_CLICKABLE);
      lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE);
      entry->glow = g;
    }

    if (kind == OverlayKind::Rain || kind == OverlayKind::Pouring ||
        kind == OverlayKind::LightningRain) {
      const uint8_t count = (kind == OverlayKind::Pouring) ? 5 : 3;
      entry->particle_count = count;
      for (uint8_t i = 0; i < count; ++i) {
        lv_obj_t* drop = lv_obj_create(ov);
        lv_obj_set_size(drop, 3, 8);
        lv_obj_set_style_radius(drop, 2, 0);
        lv_obj_set_style_border_width(drop, 0, 0);
        lv_obj_set_style_bg_color(drop, lv_color_hex(i % 2 ? 0x29B6F6 : 0x4FC3F7), 0);
        lv_obj_set_style_bg_opa(drop, LV_OPA_80, 0);
        lv_obj_remove_flag(drop, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(drop, LV_OBJ_FLAG_SCROLLABLE);
        entry->particles[i] = drop;
      }
    } else if (kind == OverlayKind::Snow) {
      entry->particle_count = 4;
      for (uint8_t i = 0; i < 4; ++i) {
        lv_obj_t* flake = lv_obj_create(ov);
        lv_obj_set_size(flake, 4, 4);
        lv_obj_set_style_radius(flake, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(flake, 0, 0);
        lv_obj_set_style_bg_color(flake, lv_color_hex(0xE1F5FE), 0);
        lv_obj_set_style_bg_opa(flake, LV_OPA_80, 0);
        lv_obj_remove_flag(flake, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(flake, LV_OBJ_FLAG_SCROLLABLE);
        entry->particles[i] = flake;
      }
    }
  }

  const uint32_t period_ms = anim_icon ? anim_icon->frame_ms : 110u;
  entry->timer = lv_timer_create(animTimerCb, period_ms, entry);
  lv_obj_add_event_cb(anchor, onAnchorDelete, LV_EVENT_DELETE, entry);
  g_entries.push_back(entry);
  animTimerCb(entry->timer);
}

}  // namespace hometiles_linux::weather_anim
