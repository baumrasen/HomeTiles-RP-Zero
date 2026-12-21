#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct TileGridConfig;

namespace hometiles_linux {

// Register callbacks invoked by HomeTiles navigate tiles (Folder / Back / Settings)
// and popup history/weather requests.
void setFolderSwitchCallback(std::function<void(uint16_t folder_id)> cb);
void setSettingsAccessCallback(std::function<void()> cb);
void setBridgePublishCallback(std::function<void(const std::string& topic, const std::string& payload)> cb);
void setBridgeSubscribeCallback(std::function<void(const std::string& topic)> cb);

// Reset per-slot widget bindings before rebuilding the active folder grid.
void resetTileWidgetSlots(const TileGridConfig* active_grid);

// Apply live MQTT/Bridge state updates to currently rendered tiles on the LVGL thread.
void applySensorStateUpdate(const std::string& entity_id, const std::string& payload);
void applyEditableControlUpdate(const std::string& entity_id, const std::string& payload);
void applyWeatherStateUpdate(const std::string& entity_id, const std::string& payload);
void refreshSimpleWeatherEnrichment();
void applyHistoryResponse(const std::string& payload);
void applyEnergyResponse(const std::string& payload);
void serviceLinuxEnergyPeriodic();

// Re-apply cached sensor, weather, control, and 24h history values after a grid rebuild.
void refreshActiveTilesFromCache();

// Collect unique entity IDs referenced by tiles in a grid for Bridge subscriptions.
void collectGridEntities(const TileGridConfig& grid,
                         std::vector<std::string>& sensor_entities,
                         std::vector<std::string>& weather_entities,
                         std::vector<std::string>* control_entities = nullptr,
                         std::vector<std::string>* media_entities = nullptr);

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
  std::function<void(uint8_t tab)> on_status_menu_open;
  BridgeWorker* bridge = nullptr;
  LinkPairingManager* pairing = nullptr;
};

void setWebAdminRuntimeHooks(WebAdminRuntimeHooks hooks);

}  // namespace hometiles_linux
