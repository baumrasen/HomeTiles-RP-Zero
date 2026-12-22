#include "link_pairing.h"

#include <Arduino.h>
#include <Preferences.h>

#include <cstdio>
#include <cstring>

#include "bridge_worker.h"
#include "src/core/config/config_manager.h"
#include "src/core/security/secure_random.h"
#include "src/core/security/x25519.h"
#include "src/network/link/link_config.h"
#include "src/ui/status/panel_messages.h"
#include "src/ui/timers/voice_timers.h"
#include "src/audio/speaker.h"
#include "src/audio/speaker_contract.h"

namespace hometiles_linux {

namespace {

constexpr const char* kPrefsNamespace = "tab5_config";
constexpr const char* kRecordKey = "cmd_pairing";
constexpr uint32_t kWindowDurationMs = 120000;
constexpr uint32_t kConfirmRepeatMs = 2000;
constexpr uint32_t kHelloMinIntervalMs = 3000;
constexpr uint32_t kHelloRetryMs[] = {5000, 10000, 30000, 60000};
constexpr uint32_t kHoldMs = 5000;

bool linkTopicRootValid(const std::string& value, size_t max_len) {
  if (value.empty() || value.size() >= max_len || value.back() == '/') return false;
  for (char c : value) {
    if (c <= 0x20 || c > 0x7E || c == '"' || c == '\\' || c == '+' || c == '#') return false;
  }
  return true;
}

}  // namespace

void LinkPairingManager::begin() {
  std::lock_guard<std::mutex> lock(mtx_);
  has_key_ = false;
  ht_crypto::secureZero(key_, sizeof(key_));
  ht_crypto::secureZero(&keys_, sizeof(keys_));

  Preferences prefs;
  if (prefs.begin(kPrefsNamespace, true)) {
    command_channel::PairingRecord rec{};
    if (prefs.getBytesLength(kRecordKey) == sizeof(rec) &&
        prefs.getBytes(kRecordKey, &rec, sizeof(rec)) == sizeof(rec)) {
      if (command_channel::applyRecord(rec, key_)) {
        command_channel::deriveKeys(key_, keys_);
        has_key_ = true;
        std::printf("[LinkPair] Loaded stored pairing key (id=%s)\n", keys_.key_id);
      }
    }
    ht_crypto::secureZero(&rec, sizeof(rec));
    prefs.end();
  }
}

bool LinkPairingManager::hasKey() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return has_key_;
}

bool LinkPairingManager::isSessionReady() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return session_ready_;
}

bool LinkPairingManager::getKey(uint8_t out_key[command_channel::kPairKeySize],
                                char out_key_id[command_channel::kKeyIdHexSize]) const {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!has_key_) return false;
  if (out_key) std::memcpy(out_key, key_, command_channel::kPairKeySize);
  if (out_key_id) std::memcpy(out_key_id, keys_.key_id, command_channel::kKeyIdHexSize);
  return true;
}

std::string LinkPairingManager::signAnnouncement(const std::string& topic,
                                                 const std::string& payload) const {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!has_key_ || topic.empty() || payload.empty()) return payload;
  const size_t cap = payload.size() + command_channel::kAnnouncementSignatureOverhead + 16;
  std::string out(cap, '\0');
  const size_t len = command_channel::signAnnouncement(
      keys_.announce, topic.c_str(), payload.c_str(), payload.size(), out.data(), out.size());
  if (len == 0) return payload;
  out.resize(len);
  return out;
}

void LinkPairingManager::openWindow() {
  std::lock_guard<std::mutex> lock(mtx_);
  const uint32_t now = millis();
  window_until_ms_ = (now + kWindowDurationMs) ? (now + kWindowDurationMs) : 1;
  phase_ = LinkPairPhase::Discoverable;
  last_error_.clear();
  attempt_active_ = false;
  std::printf("[LinkPair] Pairing window opened for 120s\n");
}

bool LinkPairingManager::isWindowOpen() const {
  std::lock_guard<std::mutex> lock(mtx_);
  if (window_until_ms_ == 0) return false;
  return static_cast<int32_t>(window_until_ms_ - millis()) > 0;
}

std::string LinkPairingManager::baseTopicUnlocked() const {
  const DeviceConfig cfg = configManager.getConfig();
  if (cfg.mqtt_base_topic[0] != '\0') return std::string(cfg.mqtt_base_topic);
  return "tab5_lvgl";
}

void LinkPairingManager::clearKeyUnlocked() {
  has_key_ = false;
  ht_crypto::secureZero(key_, sizeof(key_));
  ht_crypto::secureZero(&keys_, sizeof(keys_));
  Preferences prefs;
  if (prefs.begin(kPrefsNamespace, false)) {
    prefs.remove(kRecordKey);
    prefs.end();
  }
}

void LinkPairingManager::saveKeyUnlocked(const uint8_t key[command_channel::kPairKeySize]) {
  std::memcpy(key_, key, command_channel::kPairKeySize);
  command_channel::deriveKeys(key_, keys_);
  has_key_ = true;

  command_channel::PairingRecord rec = command_channel::makeRecord(key_);
  Preferences prefs;
  if (prefs.begin(kPrefsNamespace, false)) {
    prefs.putBytes(kRecordKey, &rec, sizeof(rec));
    prefs.end();
  }
  ht_crypto::secureZero(&rec, sizeof(rec));
}

bool LinkPairingManager::acceptLinkSetup(const std::string& host, uint16_t port,
                                         const std::string& base,
                                         const std::string& ha_prefix,
                                         std::string& error_out) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (window_until_ms_ == 0 || static_cast<int32_t>(window_until_ms_ - millis()) <= 0) {
    error_out = "Press Pair on the panel first";
    return false;
  }
  if (!link_config::validHost(host.c_str()) || port == 0 ||
      !linkTopicRootValid(base, CONFIG_MQTT_BASE_MAX) ||
      !linkTopicRootValid(ha_prefix, CONFIG_HA_PREFIX_MAX)) {
    error_out = "Invalid link settings";
    return false;
  }

  DeviceConfig cfg = configManager.getConfig();
  std::snprintf(cfg.mqtt_base_topic, sizeof(cfg.mqtt_base_topic), "%s", base.c_str());
  std::snprintf(cfg.ha_prefix, sizeof(cfg.ha_prefix), "%s", ha_prefix.c_str());
  cfg.mqtt_host[0] = '\0';
  cfg.mqtt_user[0] = '\0';
  cfg.mqtt_pass[0] = '\0';
  cfg.configured = true;
  if (!configManager.save(cfg)) {
    error_out = "Could not store base topic";
    return false;
  }

  link_config::Settings settings{};
  std::snprintf(settings.host, sizeof(settings.host), "%s", host.c_str());
  settings.port = port;
  settings.pair_requested = true;
  if (!link_config::save(settings)) {
    error_out = "Could not store link settings";
    return false;
  }

  clearKeyUnlocked();
  window_until_ms_ = 0;
  phase_ = LinkPairPhase::WaitingLink;
  attempt_active_ = false;
  last_error_.clear();

  std::printf("[LinkPair] Accepted Bridge address %s:%u (base=%s, ha_prefix=%s)\n",
              host.c_str(), static_cast<unsigned>(port), base.c_str(), ha_prefix.c_str());
  return true;
}

void LinkPairingManager::publishPairUnlocked(BridgeWorker& worker, const char* type,
                                             const char* field, const uint8_t* bytes,
                                             size_t bytes_len, const char* text) {
  char buf[command_channel::kMaxPairMessageLength];
  const size_t len = command_channel::buildPairMessage(
      type, attempt_.id, field, bytes, bytes_len, text, buf, sizeof(buf));
  if (len == 0) return;
  const std::string topic = baseTopicUnlocked() + "/pair/panel";
  worker.enqueuePublish(topic, std::string(buf, len), false);
}

void LinkPairingManager::onLinkConnected(bool pair_mode, BridgeWorker& worker) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!pair_mode) {
    session_ready_ = false;
    challenge_pending_ = false;
    last_hello_ms_ = 0;
    hello_attempts_ = 0;
    next_seq_ = 1;
    if (has_key_) {
      const std::string base = baseTopicUnlocked();
      worker.enqueueSubscribe(base + "/secure/bridge");
      char status_buf[96];
      std::snprintf(status_buf, sizeof(status_buf),
                    "{\"v\":1,\"state\":\"active\",\"kid\":\"%s\"}", keys_.key_id);
      worker.enqueuePublish(base + "/stat/secure", status_buf, true);
      sendSessionHelloUnlocked(worker);
    }
    return;
  }

  // Start a fresh X25519 numeric-comparison pairing attempt over the link.
  ht_crypto::secureZero(&attempt_, sizeof(attempt_));
  uint8_t id_bytes[command_channel::kPairIdSize];
  secure_random::fill(id_bytes, sizeof(id_bytes));
  secure_random::fill(attempt_.secret, sizeof(attempt_.secret));
  secure_random::fill(attempt_.n_p, sizeof(attempt_.n_p));
  if (!x25519::publicKey(attempt_.secret, attempt_.pk_p)) {
    phase_ = LinkPairPhase::Failed;
    last_error_ = "RNG/X25519 failure";
    return;
  }
  ht_crypto::hexEncode(id_bytes, sizeof(id_bytes), attempt_.id, sizeof(attempt_.id));
  attempt_.started_ms = millis();
  attempt_active_ = true;
  phase_ = LinkPairPhase::Asking;
  last_error_.clear();

  const std::string sub_topic = baseTopicUnlocked() + "/pair/bridge";
  worker.enqueueSubscribe(sub_topic);
  publishPairUnlocked(worker, "start", "pk", attempt_.pk_p, sizeof(attempt_.pk_p), nullptr);
  std::printf("[LinkPair] Sent pairing start (id=%s) on %s/pair/panel\n",
              attempt_.id, baseTopicUnlocked().c_str());
}

void LinkPairingManager::completePairingUnlocked(BridgeWorker& worker) {
  saveKeyUnlocked(attempt_.key);
  link_config::setPairRequested(false);
  phase_ = LinkPairPhase::Done;
  attempt_active_ = false;
  ht_crypto::secureZero(attempt_.secret, sizeof(attempt_.secret));
  ht_crypto::secureZero(attempt_.key, sizeof(attempt_.key));
  std::printf("[LinkPair] Pairing completed! Key ID=%s — switching to encrypted session mode\n",
              keys_.key_id);
  worker.requestReconnect();
}

bool LinkPairingManager::sealAndPublishUnlocked(BridgeWorker& worker,
                                                const command_channel::Header& header,
                                                const uint8_t* body, size_t body_len) {
  if (!has_key_) return false;
  const std::string panel_topic = baseTopicUnlocked() + "/secure/panel";
  std::vector<uint8_t> plaintext(command_channel::kMaxPlaintextLength);
  std::vector<uint8_t> scratch(command_channel::kMaxPlaintextLength + ht_crypto::kAeadTagSize);
  std::vector<char> envelope(command_channel::kMaxEnvelopeLength + 1);
  const size_t pt_len = command_channel::buildPlaintext(
      header, body, body_len, plaintext.data(), plaintext.size());
  if (!pt_len) return false;
  uint8_t nonce[ht_crypto::kAeadNonceSize];
  secure_random::fill(nonce, sizeof(nonce));
  const size_t env_len = command_channel::sealEnvelope(
      keys_.panel_to_bridge, keys_.key_id, nonce, panel_topic.c_str(),
      plaintext.data(), pt_len, scratch.data(), envelope.data(), envelope.size());
  ht_crypto::secureZero(plaintext.data(), plaintext.size());
  ht_crypto::secureZero(scratch.data(), scratch.size());
  if (!env_len) return false;
  worker.enqueuePublish(panel_topic, std::string(envelope.data(), env_len), false);
  return true;
}

void LinkPairingManager::sendSessionHelloUnlocked(BridgeWorker& worker) {
  if (!has_key_) return;
  const uint32_t now = millis();
  uint8_t raw_challenge[command_channel::kChallengeSize];
  secure_random::fill(raw_challenge, sizeof(raw_challenge));
  ht_crypto::hexEncode(raw_challenge, sizeof(raw_challenge), challenge_, sizeof(challenge_));
  command_channel::Header header;
  header.type = command_channel::MessageType::Hello;
  std::snprintf(header.name, sizeof(header.name), "%s", challenge_);
  challenge_pending_ = sealAndPublishUnlocked(worker, header, nullptr, 0);
  last_hello_ms_ = now ? now : 1;
  if (hello_attempts_ < 0xff) ++hello_attempts_;
  std::printf("[SecureCmd] Session hello sent (kid=%s, attempt=%u)\n",
              keys_.key_id, static_cast<unsigned>(hello_attempts_));
}

void LinkPairingManager::publishCommand(const std::string& topic, const std::string& payload,
                                        BridgeWorker& worker) {
  std::lock_guard<std::mutex> lock(mtx_);
  const std::string base = baseTopicUnlocked();
  const char* leaf = has_key_ ? command_channel::sealedCommandLeaf(topic.c_str(), base.c_str(), base.size())
                              : nullptr;
  if (!leaf) {
    worker.enqueuePublish(topic, payload, false);
    return;
  }
  if (!session_ready_) {
    const uint32_t now = millis();
    held_topic_ = topic;
    held_payload_ = payload;
    held_at_ms_ = now ? now : 1;
    has_held_ = true;
    if (!challenge_pending_ || last_hello_ms_ == 0 ||
        static_cast<uint32_t>(now - last_hello_ms_) >= kHelloMinIntervalMs) {
      sendSessionHelloUnlocked(worker);
    }
    std::printf("[SecureCmd] Held command '%s' while waiting for Bridge session\n", leaf);
    return;
  }
  command_channel::Header header;
  header.type = command_channel::MessageType::Command;
  header.has_session = true;
  std::memcpy(header.session, session_, sizeof(session_));
  header.seq = next_seq_++;
  std::snprintf(header.name, sizeof(header.name), "%s", leaf);
  const bool ok = sealAndPublishUnlocked(
      worker, header, reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
  std::printf("[SecureCmd] Sealed command '%s' seq=%u (%s)\n",
              leaf, static_cast<unsigned>(header.seq), ok ? "sent" : "failed");
}

bool LinkPairingManager::handleSecureBridgeMessageUnlocked(const std::string& topic,
                                                           const std::string& payload,
                                                           BridgeWorker& worker) {
  const std::string base = baseTopicUnlocked();
  if (topic != base + "/secure/bridge") return false;
  if (!has_key_) return true;

  std::vector<uint8_t> plaintext(command_channel::kMaxPlaintextLength);
  std::vector<uint8_t> scratch(command_channel::kMaxPlaintextLength + ht_crypto::kAeadTagSize);
  size_t pt_len = 0;
  const command_channel::OpenResult res = command_channel::openEnvelope(
      keys_.bridge_to_panel, keys_.key_id, topic.c_str(),
      payload.c_str(), payload.size(), scratch.data(), plaintext.data(), &pt_len);
  if (res != command_channel::OpenResult::Ok) {
    std::printf("[SecureCmd] Bridge secure message ignored (res=%d)\n", static_cast<int>(res));
    return true;
  }
  command_channel::Header header;
  const uint8_t* body = nullptr;
  size_t body_len = 0;
  if (command_channel::parsePlaintext(plaintext.data(), pt_len, header, &body, &body_len)) {
    if (header.type == command_channel::MessageType::Session) {
      if (challenge_pending_ && header.has_session && std::strcmp(header.name, challenge_) == 0) {
        std::memcpy(session_, header.session, sizeof(session_));
        session_ready_ = true;
        next_seq_ = 1;
        challenge_pending_ = false;
        hello_attempts_ = 0;
        char status_buf[96];
        std::snprintf(status_buf, sizeof(status_buf),
                      "{\"v\":1,\"state\":\"active\",\"kid\":\"%s\"}", keys_.key_id);
        worker.enqueuePublish(base + "/stat/secure", status_buf, true);
        std::printf("[SecureCmd] Bridge session established (kid=%s)\n", keys_.key_id);
        const uint32_t now = millis();
        if (has_held_ && static_cast<uint32_t>(now - held_at_ms_) <= kHoldMs) {
          const std::string ht = held_topic_;
          const std::string hp = held_payload_;
          has_held_ = false;
          held_topic_.clear();
          held_payload_.clear();
          const char* leaf = command_channel::sealedCommandLeaf(ht.c_str(), base.c_str(), base.size());
          if (leaf) {
            command_channel::Header ch;
            ch.type = command_channel::MessageType::Command;
            ch.has_session = true;
            std::memcpy(ch.session, session_, sizeof(session_));
            ch.seq = next_seq_++;
            std::snprintf(ch.name, sizeof(ch.name), "%s", leaf);
            sealAndPublishUnlocked(worker, ch, reinterpret_cast<const uint8_t*>(hp.data()), hp.size());
            std::printf("[SecureCmd] Flushed held command '%s'\n", leaf);
          }
        } else if (has_held_) {
          has_held_ = false;
          held_topic_.clear();
          held_payload_.clear();
        }
      }
    } else if (header.type == command_channel::MessageType::Rekey) {
      session_ready_ = false;
      challenge_pending_ = false;
      hello_attempts_ = 0;
      last_hello_ms_ = 0;
      next_seq_ = 1;
      std::printf("[SecureCmd] Bridge asked for rekey; sending new hello\n");
      sendSessionHelloUnlocked(worker);
    } else if (header.type == command_channel::MessageType::Data &&
               body && body_len > 0 &&
               std::strcmp(header.name, panel_message::kSealedDataName) == 0) {
      panel_messages::handleCommandPayload(body, body_len);
    } else if (header.type == command_channel::MessageType::Data &&
               body && body_len > 0 &&
               std::strcmp(header.name, "assist") == 0) {
      voice_timers::handleCommandPayload(body, body_len);
    } else if (header.type == command_channel::MessageType::Data &&
               body && body_len > 0 &&
               std::strcmp(header.name, speaker_contract::kSealedDataName) == 0) {
      speaker::handleCommandPayload(body, body_len);
    }
  }
  ht_crypto::secureZero(plaintext.data(), plaintext.size());
  ht_crypto::secureZero(scratch.data(), scratch.size());
  return true;
}

bool LinkPairingManager::handleInboundMessage(const std::string& topic,
                                              const std::string& payload,
                                              BridgeWorker& worker) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (handleSecureBridgeMessageUnlocked(topic, payload, worker)) return true;
  const std::string expected_topic = baseTopicUnlocked() + "/pair/bridge";
  if (topic != expected_topic) return false;
  if (!attempt_active_) return true;

  command_channel::PairMessage msg;
  if (!command_channel::parsePairMessage(payload.c_str(), payload.size(), msg)) {
    return true;
  }
  if (std::strcmp(msg.id, attempt_.id) != 0) {
    return true;
  }

  switch (msg.type) {
    case command_channel::PairType::Commit: {
      if (phase_ != LinkPairPhase::Asking || attempt_.have_commit) return true;
      std::memcpy(attempt_.pk_b, msg.pk, sizeof(attempt_.pk_b));
      std::memcpy(attempt_.commit, msg.c, sizeof(attempt_.commit));
      attempt_.have_commit = true;
      publishPairUnlocked(worker, "nonce", "n", attempt_.n_p, sizeof(attempt_.n_p), nullptr);
      std::printf("[LinkPair] Received Bridge commit, sent panel nonce\n");
      break;
    }
    case command_channel::PairType::Nonce: {
      if (phase_ != LinkPairPhase::Asking || !attempt_.have_commit || attempt_.have_number) {
        return true;
      }
      uint8_t expected[ht_crypto::kSha256Size];
      command_channel::pairingCommit(attempt_.pk_b, attempt_.pk_p, msg.n, expected);
      if (!ht_crypto::equalConstantTime(expected, attempt_.commit, sizeof(expected))) {
        std::printf("[LinkPair] Commit verification failed; ignoring nonce\n");
        return true;
      }
      uint8_t shared[command_channel::kPairKeySize];
      uint8_t transcript[ht_crypto::kSha256Size];
      const std::string base = baseTopicUnlocked();
      if (!x25519::sharedSecret(attempt_.secret, attempt_.pk_b, shared) ||
          !command_channel::pairingTranscript(base.c_str(), attempt_.pk_p, attempt_.pk_b,
                                              attempt_.n_p, msg.n, transcript)) {
        ht_crypto::secureZero(shared, sizeof(shared));
        phase_ = LinkPairPhase::Failed;
        last_error_ = "X25519 shared secret failed";
        attempt_active_ = false;
        return true;
      }
      attempt_.number = command_channel::pairingNumber(transcript);
      command_channel::pairingKey(shared, transcript, attempt_.key);
      ht_crypto::secureZero(shared, sizeof(shared));
      command_channel::pairingConfirmation(attempt_.key, transcript, true,
                                           attempt_.confirm_panel);
      command_channel::pairingConfirmation(attempt_.key, transcript, false,
                                           attempt_.confirm_bridge);
      attempt_.have_number = true;
      phase_ = LinkPairPhase::Compare;

      char num_str[command_channel::kPairNumberDisplaySize];
      command_channel::formatPairingNumber(attempt_.number, num_str);
      std::printf("[LinkPair] Pairing code ready: %s (confirm on panel and in Home Assistant)\n",
                  num_str);
      break;
    }
    case command_channel::PairType::Confirm: {
      if (!attempt_.have_number) return true;
      if (!ht_crypto::equalConstantTime(msg.m, attempt_.confirm_bridge,
                                        sizeof(attempt_.confirm_bridge))) {
        std::printf("[LinkPair] Bridge confirmation MAC mismatch\n");
        return true;
      }
      attempt_.peer_confirmed = true;
      std::printf("[LinkPair] Home Assistant confirmed pairing code\n");
      if (attempt_.local_confirmed) {
        completePairingUnlocked(worker);
      }
      break;
    }
    case command_channel::PairType::Abort: {
      phase_ = LinkPairPhase::Failed;
      last_error_ = msg.reason[0] ? std::string("Bridge aborted: ") + msg.reason
                                  : std::string("Bridge aborted");
      attempt_active_ = false;
      link_config::setPairRequested(false);
      std::printf("[LinkPair] %s\n", last_error_.c_str());
      break;
    }
    default:
      break;
  }
  return true;
}

void LinkPairingManager::service(BridgeWorker& worker) {
  std::lock_guard<std::mutex> lock(mtx_);
  const uint32_t now = millis();
  if (phase_ == LinkPairPhase::Discoverable && window_until_ms_ != 0 &&
      static_cast<int32_t>(window_until_ms_ - now) <= 0) {
    window_until_ms_ = 0;
    phase_ = LinkPairPhase::Idle;
    std::printf("[LinkPair] Pairing window expired\n");
  }
  if (attempt_active_ && phase_ == LinkPairPhase::Confirmed &&
      now - attempt_.last_confirm_ms >= kConfirmRepeatMs) {
    publishPairUnlocked(worker, "confirm", "m", attempt_.confirm_panel,
                        sizeof(attempt_.confirm_panel), nullptr);
    attempt_.last_confirm_ms = now;
  }
  if (has_held_ && static_cast<uint32_t>(now - held_at_ms_) > kHoldMs) {
    has_held_ = false;
    held_topic_.clear();
    held_payload_.clear();
  }
  if (has_key_ && !session_ready_ && worker.isConnected() && !worker.isPairMode()) {
    const size_t retry_count = sizeof(kHelloRetryMs) / sizeof(kHelloRetryMs[0]);
    const size_t idx = (hello_attempts_ == 0)
                           ? 0
                           : ((hello_attempts_ - 1) < retry_count ? (hello_attempts_ - 1) : (retry_count - 1));
    const uint32_t wait_ms = (hello_attempts_ == 0) ? 0 : kHelloRetryMs[idx];
    if (last_hello_ms_ == 0 || static_cast<uint32_t>(now - last_hello_ms_) >= wait_ms) {
      sendSessionHelloUnlocked(worker);
    }
  }
}

bool LinkPairingManager::confirm(BridgeWorker& worker) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!attempt_active_ || phase_ != LinkPairPhase::Compare) return false;
  attempt_.local_confirmed = true;
  phase_ = LinkPairPhase::Confirmed;
  attempt_.last_confirm_ms = millis();
  publishPairUnlocked(worker, "confirm", "m", attempt_.confirm_panel,
                      sizeof(attempt_.confirm_panel), nullptr);
  std::printf("[LinkPair] Panel confirmed pairing code\n");
  if (attempt_.peer_confirmed) {
    completePairingUnlocked(worker);
  }
  return true;
}

void LinkPairingManager::cancel() {
  std::lock_guard<std::mutex> lock(mtx_);
  window_until_ms_ = 0;
  attempt_active_ = false;
  phase_ = LinkPairPhase::Idle;
  last_error_.clear();
}

void LinkPairingManager::clearKeyOnly() {
  std::lock_guard<std::mutex> lock(mtx_);
  clearKeyUnlocked();
  attempt_active_ = false;
  phase_ = LinkPairPhase::WaitingLink;
  last_error_.clear();
}

void LinkPairingManager::clearPairing() {
  std::lock_guard<std::mutex> lock(mtx_);
  clearKeyUnlocked();
  link_config::clear();
  window_until_ms_ = 0;
  attempt_active_ = false;
  phase_ = LinkPairPhase::Idle;
  last_error_.clear();
}

LinkPairPhase LinkPairingManager::phase() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return phase_;
}

const char* LinkPairingManager::phaseName() const {
  switch (phase()) {
    case LinkPairPhase::Idle: return "idle";
    case LinkPairPhase::Discoverable: return "discoverable";
    case LinkPairPhase::WaitingLink: return "waiting_link";
    case LinkPairPhase::Asking: return "asking";
    case LinkPairPhase::Compare: return "compare";
    case LinkPairPhase::Confirmed: return "confirmed";
    case LinkPairPhase::Done: return "done";
    case LinkPairPhase::Failed: return "failed";
  }
  return "idle";
}

std::string LinkPairingManager::pairingNumber() const {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!attempt_active_ || !attempt_.have_number) return std::string();
  char buf[command_channel::kPairNumberDisplaySize];
  command_channel::formatPairingNumber(attempt_.number, buf);
  return std::string(buf);
}

std::string LinkPairingManager::lastError() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return last_error_;
}

}  // namespace hometiles_linux
