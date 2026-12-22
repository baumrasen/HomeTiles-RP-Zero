#include "src/types/dual_graph/web_handler.h"

void apply_dual_graph_fields_from_request(WebServer& server, Tile& tile) {
  tile.sensor_display_mode = 0;
  tile.key_modifier = 0;
  tile.key_code = 0;

  if (server.hasArg("dual_sensor1_entity")) {
    tile.sensor_entity = server.arg("dual_sensor1_entity");
    tile.sensor_entity.trim();
  } else if (server.hasArg("sensor_entity")) {
    tile.sensor_entity = server.arg("sensor_entity");
    tile.sensor_entity.trim();
  }

  if (server.hasArg("dual_sensor2_entity")) {
    String s2 = server.arg("dual_sensor2_entity");
    s2.trim();
    tile.flow_entities = s2;
  } else if (server.hasArg("flow_entities")) {
    tile.flow_entities = server.arg("flow_entities");
  }
  normalizeFlowEntities(tile);

  if (server.hasArg("dual_unit1")) {
    tile.sensor_unit = server.arg("dual_unit1");
    tile.sensor_unit.trim();
  } else if (server.hasArg("sensor_unit")) {
    tile.sensor_unit = server.arg("sensor_unit");
    tile.sensor_unit.trim();
  }

  if (server.hasArg("dual_unit2")) {
    tile.scene_alias = server.arg("dual_unit2");
    tile.scene_alias.trim();
  }

  if (server.hasArg("sensor_value_font")) {
    const int raw = server.arg("sensor_value_font").toInt();
    tile.sensor_value_font = (raw >= 1 && raw <= SENSOR_VALUE_FONT_MAX)
                                 ? static_cast<uint8_t>(raw)
                                 : 0;
  }
}
