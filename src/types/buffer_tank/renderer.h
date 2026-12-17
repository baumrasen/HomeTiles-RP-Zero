#pragma once

#include <lvgl.h>
#include "src/tiles/config/tile_config.h"
#include "src/tiles/runtime/tile_renderer.h"

lv_obj_t* render_buffer_tank_tile(lv_obj_t* parent, int col, int row, const Tile& tile,
                                  uint8_t index, GridType grid_type);

// Updates any visible buffer tank tiles subscribed to entity_id.
// Returns true if at least one live buffer tank tile matched entity_id.
bool buffer_tank_entity_changed(const char* entity_id, const char* payload);
