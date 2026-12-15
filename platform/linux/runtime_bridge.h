#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct TileGridConfig;

namespace hometiles_linux {

// Register callbacks invoked by HomeTiles navigate tiles (Folder / Back / Settings).
void setFolderSwitchCallback(std::function<void(uint16_t folder_id)> cb);
void setSettingsAccessCallback(std::function<void()> cb);

// Reset per-slot widget bindings before rebuilding the active folder grid.
void resetTileWidgetSlots(const TileGridConfig* active_grid);

// Apply live MQTT/Bridge state updates to currently rendered tiles on the LVGL thread.
void applySensorStateUpdate(const std::string& entity_id, const std::string& payload);
void applyWeatherStateUpdate(const std::string& entity_id, const std::string& payload);
void applyHistoryResponse(const std::string& payload);

// Re-apply cached sensor, weather, and 24h history values after a grid rebuild.
void refreshActiveTilesFromCache();

// Collect unique entity IDs referenced by Sensor, Energy, Power Flow, and Weather tiles.
void collectGridEntities(const TileGridConfig& grid,
                         std::vector<std::string>& sensor_entities,
                         std::vector<std::string>& weather_entities);

// Collect unique entity IDs for Sensor tiles that display a 24h history graph.
void collectGraphEntities(const TileGridConfig& grid, std::vector<std::string>& out);

// Lookup cached sensor or weather payload for Web Admin live previews.
bool getCachedEntityPayload(const char* entity_id, std::string& out);

class BridgeWorker;
class LinkPairingManager;

struct WebAdminRuntimeHooks {
  std::function<void()> on_grid_reload;
  std::function<void(uint16_t folder_id)> on_folder_switch;
  std::function<void()> on_mqtt_reconfigure;
  std::function<void()> on_restart;
  BridgeWorker* bridge = nullptr;
  LinkPairingManager* pairing = nullptr;
};

void setWebAdminRuntimeHooks(WebAdminRuntimeHooks hooks);

}  // namespace hometiles_linux
