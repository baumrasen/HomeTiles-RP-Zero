#pragma once

#include <functional>
#include <string>

namespace hometiles_linux {

// Wire the Linux speaker backend to publish retained {base}/stat/audio updates.
void setAudioPublishCallback(
    std::function<void(const std::string& topic, const std::string& payload, bool retain)> cb);

}  // namespace hometiles_linux
