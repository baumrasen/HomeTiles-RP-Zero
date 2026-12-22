#include "src/types/energy_chart/web_handler.h"

namespace {

const char* const kFields[3] = {
    "energy_chart_grid_in",
    "energy_chart_grid_out",
    "energy_chart_pv",
};

}  // namespace

void apply_energy_chart_fields_from_request(WebServer& server, Tile& tile) {
  tile.sensor_entity = "";
  tile.sensor_unit = "";
  tile.sensor_display_mode = 0;
  tile.key_modifier = 0;
  tile.key_code = 0;

  if (server.hasArg("flow_entities")) {
    tile.flow_entities = server.arg("flow_entities");
  }
  bool picked = false;
  for (const char* f : kFields) {
    picked = picked || server.hasArg(f);
  }
  if (picked) {
    const String before = tile.flow_entities;
    String record;
    for (size_t i = 0; i < 3; ++i) {
      if (i) record += '\n';
      record += server.hasArg(kFields[i]) ? server.arg(kFields[i]) : flowEntityAt(before, i);
    }
    tile.flow_entities = record;
  }
  normalizeFlowEntities(tile);
}
