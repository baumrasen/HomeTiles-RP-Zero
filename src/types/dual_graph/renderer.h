#pragma once

#include <lvgl.h>
#include <stddef.h>
#include <stdint.h>
#include <vector>

#include "src/tiles/config/tile_config.h"
#include "src/tiles/runtime/tile_renderer.h"

lv_obj_t* render_dual_graph_tile(lv_obj_t* parent,
                                 int col,
                                 int row,
                                 const Tile& tile,
                                 uint8_t index,
                                 GridType grid_type);

namespace dual_graph_tile {

void on_state(const char* entity_id, const char* raw_value);
void on_history(const char* entity_id, const std::vector<float>& values);
void clear_widgets();

}  // namespace dual_graph_tile
