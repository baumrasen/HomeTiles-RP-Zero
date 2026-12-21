#pragma once

#include <lvgl.h>
#include <cstdint>
#include <string>

#include "src/tiles/config/tile_config.h"

namespace hometiles_linux {

// Vertical 5-day detailed weather tile for tall weather tiles (span_h >= 3) on Linux.
// Displays a compact current-weather header (with optional wrapped DWD report text)
// followed by 5 day rows: day label + max/min temperature, 4 quarter-day weather icons
// (morning/noon/evening/night from hourly forecast), precipitation (% / mm), and
// wind speed/direction with a yellow highlight badge for strong wind.

// Returns true when a TILE_WEATHER tile should render the vertical detail layout:
// - span_h >= 2 and sensor_decimals in [3..6] (explicitly configured 3..6 vertical days), OR
// - span_h >= 3 and sensor_decimals == 0xFF (legacy unset default -> 5 vertical days).
bool shouldUseWeatherDetailLayout(const Tile& tile);

void resetWeatherDetailSlots();

lv_obj_t* renderWeatherDetailTile(lv_obj_t* parent, int col, int row,
                                  const Tile& tile, uint8_t index);

bool hasWeatherDetailSlot(uint8_t index);

void applyWeatherDetailPayload(uint8_t index, const Tile& tile, const std::string& payload);

// Non-blocking loop service: re-applies cached weather detail tiles when
// background DWD ICON-D2 enrichment (rain %, wind speed/gusts/bearing, current WMO) arrives.
// Returns true when fresh enrichment data was just applied.
bool serviceWeatherDetailEnrichment();

// Returns the localized DWD WMO current-weather description (e.g. "Bewölkung zunehmend")
// for an entity matching the enriched station, or empty string if unavailable.
std::string weatherDetailEnrichedSummary(const String& entity_id);

}  // namespace hometiles_linux
