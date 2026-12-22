#include "src/types/buffer_tank/web_handler.h"

#include "src/types/buffer_tank/buffer_tank_model.h"

namespace {

const char* const kTempFields[buffer_tank::kMaxTempSensors] = {
    "buffer_temp1_entity",
    "buffer_temp2_entity",
    "buffer_temp3_entity",
    "buffer_temp4_entity",
};

}  // namespace

void apply_buffer_tank_fields_from_request(WebServer& server, Tile& tile) {
  tile.sensor_unit = "";
  tile.sensor_display_mode = 0;
  tile.key_modifier = 0;
  tile.key_code = 0;

  if (server.hasArg("sensor_value_font")) {
    const int raw = server.arg("sensor_value_font").toInt();
    tile.sensor_value_font = (raw >= 1 && raw <= SENSOR_VALUE_FONT_MAX)
                                 ? static_cast<uint8_t>(raw)
                                 : 0;
  }

  if (server.hasArg("buffer_level_entity")) {
    tile.sensor_entity = server.arg("buffer_level_entity");
    tile.sensor_entity.trim();
  } else if (server.hasArg("sensor_entity")) {
    tile.sensor_entity = server.arg("sensor_entity");
    tile.sensor_entity.trim();
  }

  if (server.hasArg("flow_entities")) {
    tile.flow_entities = server.arg("flow_entities");
  }

  bool picked = false;
  for (const char* field : kTempFields) {
    picked = picked || server.hasArg(field);
  }
  if (picked) {
    const String before = tile.flow_entities;
    String record;
    for (size_t i = 0; i < buffer_tank::kMaxTempSensors; ++i) {
      if (i) record += '\n';
      record += server.hasArg(kTempFields[i]) ? server.arg(kTempFields[i]) : flowEntityAt(before, i);
    }
    tile.flow_entities = record;
  }
  normalizeFlowEntities(tile);
}
