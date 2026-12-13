#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hometiles_linux {

class LinkPairingManager;

struct InboundBridgeMessage {
  std::string topic;
  std::string payload;
};

// Single-owner network worker running on its own std::thread.
// Owns NetworkClient and BridgeTransportClient (MQTT PubSubClient or direct BridgeLinkClient).
class BridgeWorker {
 public:
  BridgeWorker() = default;
  ~BridgeWorker();

  BridgeWorker(const BridgeWorker&) = delete;
  BridgeWorker& operator=(const BridgeWorker&) = delete;

  void start(LinkPairingManager* pairing = nullptr);
  void stop();
  void requestReconnect();

  bool isConnected() const { return connected_.load(); }
  bool isLinkMode() const { return link_mode_.load(); }
  bool isPairMode() const { return pair_mode_.load(); }
  uint32_t connectGeneration() const { return connect_gen_.load(); }
  std::string deviceId() const { return device_id_; }
  std::string statusText() const;

  void enqueuePublish(const std::string& topic, const std::string& payload, bool retain = false);
  void enqueueSubscribe(const std::string& topic);
  size_t drainInbound(const std::function<void(const InboundBridgeMessage&)>& handler,
                      size_t max_messages = 16);

  static std::string computeLinuxDeviceId();

 private:
  struct OutboundItem {
    bool is_subscribe = false;
    std::string topic;
    std::string payload;
    bool retain = false;
  };

  void workerLoop();

  std::string device_id_;
  std::thread thread_;
  std::atomic<bool> running_{false};
  std::atomic<bool> connected_{false};
  std::atomic<bool> link_mode_{false};
  std::atomic<bool> pair_mode_{false};
  std::atomic<bool> reconnect_requested_{false};
  std::atomic<uint32_t> connect_gen_{0};
  LinkPairingManager* pairing_ = nullptr;

  mutable std::mutex out_mtx_;
  std::deque<OutboundItem> outbound_;

  mutable std::mutex in_mtx_;
  std::deque<InboundBridgeMessage> inbound_;

  mutable std::mutex status_mtx_;
  std::string status_text_ = "Offline";
};

}  // namespace hometiles_linux
