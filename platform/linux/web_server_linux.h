#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

#include "bridge_worker.h"
#include "drivers/display_backend.h"
#include "drivers/input_evdev.h"
#include "runtime_config.h"

namespace hometiles_linux {

struct WebAdminCallbacks {
  std::function<void(uint8_t theme_mode)> on_theme_change;
  std::function<void()> on_mqtt_reconfigure;
  std::function<void()> on_restart_requested;
};

// Lightweight POSIX HTTP/1.1 Web Admin server for Linux / Raspberry Pi Zero.
class LinuxWebAdminServer {
 public:
  LinuxWebAdminServer() = default;
  ~LinuxWebAdminServer();

  LinuxWebAdminServer(const LinuxWebAdminServer&) = delete;
  LinuxWebAdminServer& operator=(const LinuxWebAdminServer&) = delete;

  bool start(uint16_t port, RuntimeConfig* cfg, const DisplayBackend* display,
             const EvdevTouchInput* touch, const BridgeWorker* bridge,
             WebAdminCallbacks callbacks);
  void stop();
  bool isRunning() const { return running_.load(); }
  uint16_t port() const { return port_; }

 private:
  void serveLoop();
  void handleClient(int client_fd);
  std::string buildResponse(const std::string& method, const std::string& target,
                            const std::string& body);

  int listen_fd_ = -1;
  uint16_t port_ = 0;
  std::atomic<bool> running_{false};
  std::thread thread_;

  RuntimeConfig* cfg_ = nullptr;
  const DisplayBackend* display_ = nullptr;
  const EvdevTouchInput* touch_ = nullptr;
  const BridgeWorker* bridge_ = nullptr;
  WebAdminCallbacks callbacks_{};
};

}  // namespace hometiles_linux
