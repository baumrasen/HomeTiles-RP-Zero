#pragma once

#include <cstdint>
#include <functional>

namespace hometiles_linux {

// Register callbacks invoked by HomeTiles navigate tiles (Folder / Back / Settings).
void setFolderSwitchCallback(std::function<void(uint16_t folder_id)> cb);
void setSettingsAccessCallback(std::function<void()> cb);

}  // namespace hometiles_linux
