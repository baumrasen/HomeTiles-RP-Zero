#include "bridge_worker.h"

#include <Arduino.h>
#include <Network.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "link_pairing.h"
#include "src/core/config/config_manager.h"
#include "src/network/link/bridge_transport_client.h"
#include "src/network/link/link_config.h"

namespace hometiles_linux {

namespace {

constexpr size_t kMaxQueueDepth = 256;

std::string readFirstMacHex() {
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator("/sys/class/net", ec)) {
    const std::string iface = entry.path().filename().string();
    if (iface == "lo") continue;
    std::ifstream f(entry.path() / "address");
    std::string mac;
    if (std::getline(f, mac)) {
      std::string hex;
      for (char c : mac) {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
          hex.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
      }
      if (hex.size() == 12 && hex != "000000000000") {
        return hex;
      }
    }
  }
  return "024854000001";
}

}  // namespace

std::string BridgeWorker::computeLinuxDeviceId() {
  return readFirstMacHex();
}

BridgeWorker::~BridgeWorker() {
  stop();
}

void BridgeWorker::start(LinkPairingManager* pairing) {
  if (running_.exchange(true)) return;
  pairing_ = pairing;
  device_id_ = computeLinuxDeviceId();
  thread_ = std::thread(&BridgeWorker::workerLoop, this);
}

void BridgeWorker::stop() {
  if (!running_.exchange(false)) return;
  if (thread_.joinable()) {
    thread_.join();
  }
  connected_.store(false);
}

void BridgeWorker::requestReconnect() {
  reconnect_requested_.store(true);
}

std::string BridgeWorker::statusText() const {
  std::lock_guard<std::mutex> lock(status_mtx_);
  return status_text_;
}

void BridgeWorker::enqueuePublish(const std::string& topic, const std::string& payload,
                                  bool retain) {
  std::lock_guard<std::mutex> lock(out_mtx_);
  if (outbound_.size() >= kMaxQueueDepth) outbound_.pop_front();
  outbound_.push_back({false, topic, payload, retain});
}

void BridgeWorker::enqueueSubscribe(const std::string& topic) {
  std::lock_guard<std::mutex> lock(out_mtx_);
  if (outbound_.size() >= kMaxQueueDepth) outbound_.pop_front();
  outbound_.push_back({true, topic, "", false});
}

size_t BridgeWorker::drainInbound(const std::function<void(const InboundBridgeMessage&)>& handler,
                                  size_t max_messages) {
  size_t count = 0;
  while (max_messages == 0 || count < max_messages) {
    InboundBridgeMessage msg;
    {
      std::lock_guard<std::mutex> lock(in_mtx_);
      if (inbound_.empty()) break;
      msg = std::move(inbound_.front());
      inbound_.pop_front();
    }
    if (handler) handler(msg);
    ++count;
  }
  return count;
}

void BridgeWorker::workerLoop() {
  static BridgeWorker* g_active_worker = nullptr;
  g_active_worker = this;

  NetworkClient net_client;
  BridgeTransportClient client;
  client.setClient(net_client);
  client.setBufferSize(24576);
  client.setCallback([](char* topic, uint8_t* payload, unsigned int length) {
    if (!g_active_worker || !topic) return;
    std::lock_guard<std::mutex> lock(g_active_worker->in_mtx_);
    if (g_active_worker->inbound_.size() >= kMaxQueueDepth) g_active_worker->inbound_.pop_front();
    g_active_worker->inbound_.push_back({
        std::string(topic),
        payload && length > 0 ? std::string(reinterpret_cast<const char*>(payload), length)
                              : std::string(),
    });
  });

  auto setStatus = [this](const std::string& s) {
    std::lock_guard<std::mutex> lock(status_mtx_);
    status_text_ = s;
  };

  uint32_t next_retry_ms = 0;

  while (running_.load()) {
    if (reconnect_requested_.exchange(false)) {
      if (client.connected()) client.disconnect();
      connected_.store(false);
      next_retry_ms = 0;
    }

    if (!client.connected()) {
      connected_.store(false);
      const uint32_t now = millis();
      if (now >= next_retry_ms) {
        const DeviceConfig cfg = configManager.getConfig();
        const bool has_link = link_config::load() && link_config::configured();
        const link_config::Settings& link_cfg = link_config::current();

        if (has_link) {
          link_mode_.store(true);
          client.useLink(true);
          client.setServer(link_cfg.host, link_cfg.port);
          const std::string base =
              cfg.mqtt_base_topic[0] != '\0' ? std::string(cfg.mqtt_base_topic) : "tab5_lvgl";
          uint8_t key[command_channel::kPairKeySize] = {};
          char key_id[command_channel::kKeyIdHexSize] = {};
          const bool have_key = pairing_ && pairing_->getKey(key, key_id);
          const bool want_pair = link_cfg.pair_requested || !have_key;

          setStatus(std::string(want_pair ? "Pairing Link " : "Connecting Link ") +
                    link_cfg.host + ":" + std::to_string(link_cfg.port));
          const bool ok = want_pair
                              ? client.link().connect(device_id_.c_str(), base.c_str(), nullptr, nullptr)
                              : client.link().connect(device_id_.c_str(), base.c_str(), key, key_id);
          ht_crypto::secureZero(key, sizeof(key));
          if (ok) {
            pair_mode_.store(want_pair);
            connected_.store(true);
            connect_gen_.fetch_add(1);
            setStatus(std::string(want_pair ? "Link pairing: " : "Bridge Link: ") + link_cfg.host);
            std::printf("[BridgeWorker] Connected Direct Link %s:%u (%s)\n",
                        link_cfg.host, static_cast<unsigned>(link_cfg.port),
                        want_pair ? "pair-mode" : "session-mode");
          } else {
            pair_mode_.store(false);
            setStatus(std::string("Link retry (") + std::to_string(client.link().state()) +
                      "): " + link_cfg.host);
            std::printf("[BridgeWorker] Direct Link connect failed (%s:%u, state=%d, refuse='%s')\n",
                        link_cfg.host, static_cast<unsigned>(link_cfg.port),
                        client.link().state(), client.link().refuseReason());
            next_retry_ms = now + 3000;
          }
        } else if (cfg.mqtt_host[0] != '\0' && cfg.mqtt_port > 0) {
          link_mode_.store(false);
          pair_mode_.store(false);
          client.useLink(false);
          client.setServer(cfg.mqtt_host, cfg.mqtt_port);

          const std::string client_id =
              cfg.mqtt_client_id[0] != '\0' ? std::string(cfg.mqtt_client_id)
                                            : ("hometiles-" + device_id_);
          const char* user = cfg.mqtt_user[0] != '\0' ? cfg.mqtt_user : nullptr;
          const char* pass = cfg.mqtt_pass[0] != '\0' ? cfg.mqtt_pass : nullptr;

          setStatus(std::string("Connecting MQTT ") + cfg.mqtt_host + ":" +
                    std::to_string(cfg.mqtt_port));
          if (client.mqtt().connect(client_id.c_str(), user, pass)) {
            connected_.store(true);
            connect_gen_.fetch_add(1);
            setStatus(std::string("MQTT connected: ") + cfg.mqtt_host);
            std::printf("[BridgeWorker] Connected to MQTT %s:%u as %s\n",
                        cfg.mqtt_host, static_cast<unsigned>(cfg.mqtt_port), client_id.c_str());
            const std::string base =
                cfg.mqtt_base_topic[0] != '\0' ? std::string(cfg.mqtt_base_topic) : "tab5_lvgl";
            client.publish((base + "/stat/" + device_id_ + "/availability").c_str(), "online", true);
          } else {
            setStatus(std::string("MQTT retry: ") + cfg.mqtt_host);
            next_retry_ms = now + 5000;
          }
        } else {
          setStatus("Not configured (open Web Admin)");
          next_retry_ms = now + 3000;
        }
      }
    } else {
      client.loop();
      connected_.store(client.connected());

      for (int i = 0; i < 8 && client.connected(); ++i) {
        OutboundItem item;
        {
          std::lock_guard<std::mutex> lock(out_mtx_);
          if (outbound_.empty()) break;
          item = std::move(outbound_.front());
          outbound_.pop_front();
        }
        if (item.is_subscribe) {
          client.subscribe(item.topic.c_str());
        } else {
          client.publish(item.topic.c_str(),
                         reinterpret_cast<const uint8_t*>(item.payload.data()),
                         static_cast<unsigned int>(item.payload.size()), item.retain);
        }
      }
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  if (client.connected()) {
    client.disconnect();
  }
  connected_.store(false);
}

}  // namespace hometiles_linux
