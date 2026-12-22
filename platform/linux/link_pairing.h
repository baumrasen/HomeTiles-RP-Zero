#pragma once

#include <cstdint>
#include <mutex>
#include <string>

#include "src/network/secure/command_channel_core.h"

namespace hometiles_linux {

class BridgeWorker;

enum class LinkPairPhase : uint8_t {
  Idle = 0,
  Discoverable,
  WaitingLink,
  Asking,
  Compare,
  Confirmed,
  Done,
  Failed,
};

// Linux Direct Bridge Link pairing and key storage manager.
// Uses the exact wire format, X25519 transcript, 6-digit number derivation,
// HMAC confirmation, and PairingRecord format from command_channel_core.h.
class LinkPairingManager {
 public:
  void begin();

  bool hasKey() const;
  bool isSessionReady() const;
  bool getKey(uint8_t out_key[command_channel::kPairKeySize],
              char out_key_id[command_channel::kKeyIdHexSize]) const;
  std::string signAnnouncement(const std::string& topic, const std::string& payload) const;

  void openWindow();
  bool isWindowOpen() const;

  // Validate and accept POST /api/link from HomeTiles Bridge.
  bool acceptLinkSetup(const std::string& host, uint16_t port,
                       const std::string& base, const std::string& ha_prefix,
                       std::string& error_out);

  // Called on the main loop when BridgeWorker connects (in pair or session mode).
  void onLinkConnected(bool pair_mode, BridgeWorker& worker);

  // Publish an outbound panel message, sealing {base}/cmnd/<leaf> when paired.
  void publishCommand(const std::string& topic, const std::string& payload,
                      BridgeWorker& worker);

  // Returns true if the topic was a pairing or secure-channel topic and handled.
  bool handleInboundMessage(const std::string& topic, const std::string& payload,
                            BridgeWorker& worker);

  // Periodic housekeeping (confirm repeat & timeout).
  void service(BridgeWorker& worker);

  // User confirmed the 6-digit number on the panel/Web Admin.
  bool confirm(BridgeWorker& worker);
  void cancel();
  void clearKeyOnly();
  void clearPairing();

  LinkPairPhase phase() const;
  const char* phaseName() const;
  std::string pairingNumber() const;
  std::string lastError() const;

 private:
  struct Attempt {
    char id[command_channel::kPairIdHexSize] = {};
    uint8_t secret[command_channel::kPairKeySize] = {};
    uint8_t pk_p[command_channel::kPairKeySize] = {};
    uint8_t pk_b[command_channel::kPairKeySize] = {};
    uint8_t n_p[command_channel::kPairNonceSize] = {};
    uint8_t commit[ht_crypto::kSha256Size] = {};
    uint8_t key[command_channel::kPairKeySize] = {};
    uint8_t confirm_panel[ht_crypto::kSha256Size] = {};
    uint8_t confirm_bridge[ht_crypto::kSha256Size] = {};
    uint32_t number = 0;
    uint32_t started_ms = 0;
    uint32_t last_confirm_ms = 0;
    bool have_commit = false;
    bool have_number = false;
    bool local_confirmed = false;
    bool peer_confirmed = false;
  };

  std::string baseTopicUnlocked() const;
  void publishPairUnlocked(BridgeWorker& worker, const char* type, const char* field,
                           const uint8_t* bytes, size_t bytes_len, const char* text);
  void completePairingUnlocked(BridgeWorker& worker);
  void clearKeyUnlocked();
  void saveKeyUnlocked(const uint8_t key[command_channel::kPairKeySize]);
  void sendSessionHelloUnlocked(BridgeWorker& worker);
  bool sealAndPublishUnlocked(BridgeWorker& worker, const command_channel::Header& header,
                              const uint8_t* body, size_t body_len);
  bool handleSecureBridgeMessageUnlocked(const std::string& topic, const std::string& payload,
                                         BridgeWorker& worker);

  mutable std::mutex mtx_;
  bool has_key_ = false;
  uint8_t key_[command_channel::kPairKeySize] = {};
  command_channel::Keys keys_{};

  bool session_ready_ = false;
  uint8_t session_[command_channel::kSessionSize] = {};
  uint32_t next_seq_ = 1;
  bool challenge_pending_ = false;
  uint32_t last_hello_ms_ = 0;
  uint8_t hello_attempts_ = 0;
  char challenge_[2 * command_channel::kChallengeSize + 1] = {};
  bool has_held_ = false;
  uint32_t held_at_ms_ = 0;
  std::string held_topic_;
  std::string held_payload_;

  LinkPairPhase phase_ = LinkPairPhase::Idle;
  uint32_t window_until_ms_ = 0;
  std::string last_error_;
  bool attempt_active_ = false;
  Attempt attempt_{};
};

}  // namespace hometiles_linux
