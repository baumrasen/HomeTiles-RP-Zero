#pragma once

#include <lvgl.h>

namespace hometiles_linux::weather_anim {

// Attaches or updates an animated weather effect (either animated .panim frames
// from the active WeatherIconPacks or a lightweight LVGL overlay effect such as
// falling raindrops, snowflakes, lightning flash, or sun glow) on a weather
// tile's current-condition icon. Automatically cleans up when `anchor` is deleted.
void attach(lv_obj_t* parent, lv_obj_t* anchor, lv_obj_t* pack_img,
            const char* icon_name, const char* condition);

// Detaches and destroys any running animation bound to `anchor`.
void detach(lv_obj_t* anchor);

}  // namespace hometiles_linux::weather_anim
