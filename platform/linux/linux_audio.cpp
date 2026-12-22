#include "linux_audio.h"

#include <ArduinoJson.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "src/audio/speaker.h"
#include "src/audio/speaker_contract.h"
#include "src/audio/timer_chime.h"
#include "src/network/mqtt/mqtt_topics.h"

namespace {

std::mutex g_audio_mu;
std::function<void(const std::string&, const std::string&, bool)> g_publish_cb;
std::string g_device = "plughw:0,0";
std::string g_state_dir = "/var/lib/hometiles";
std::string g_cmd_topic;
std::string g_stat_topic;

std::atomic<bool> g_supported{false};
std::atomic<bool> g_chime_playing{false};
std::atomic<bool> g_clip_playing{false};
std::atomic<bool> g_stop_flag{false};
std::atomic<bool> g_status_dirty{false};
std::atomic<pid_t> g_child_pid{-1};

float g_volume = 0.75f;
uint8_t g_volume_limit = 100;
bool g_muted = false;
std::string g_last_id;
std::string g_last_error;

std::string readConfigAudioDevice() {
  const char* env = std::getenv("HOMETILES_AUDIO_DEVICE");
  if (env && *env) return std::string(env);
  std::ifstream in("/etc/hometiles/linux.conf");
  if (!in.is_open()) return "plughw:0,0";
  std::string line;
  while (std::getline(in, line)) {
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = line.substr(0, eq);
    std::string v = line.substr(eq + 1);
    auto trim = [](std::string& s) {
      while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
      while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
    };
    trim(k);
    trim(v);
    if (k == "audio_device" && !v.empty()) return v;
  }
  return "plughw:0,0";
}

void loadPersistedVolume() {
  const char* env_dir = std::getenv("HOMETILES_STATE_DIR");
  if (env_dir && *env_dir) g_state_dir = env_dir;
  std::ifstream in(g_state_dir + "/audio_volume.txt");
  if (!in.is_open()) return;
  float vol = 0.75f;
  int lim = 100;
  if (in >> vol) {
    g_volume = std::clamp(vol, 0.0f, 1.0f);
  }
  if (in >> lim) {
    g_volume_limit = static_cast<uint8_t>(std::clamp(lim, static_cast<int>(speaker::kMinVolumeLimitPercent), 100));
  }
}

void savePersistedVolume() {
  std::ofstream out(g_state_dir + "/audio_volume.txt", std::ios::trunc);
  if (!out.is_open()) return;
  out << g_volume << " " << static_cast<int>(g_volume_limit) << "\n";
}

void refreshTopics() {
  const std::string base(mqttTopics.deviceBase().c_str());
  if (base.empty()) return;
  g_cmd_topic = base + speaker_contract::kCommandLeaf;
  g_stat_topic = base + speaker_contract::kStatusLeaf;
}

void publishStatusNow() {
  std::function<void(const std::string&, const std::string&, bool)> cb;
  std::string topic;
  float vol = 0.75f;
  bool muted = false;
  std::string id;
  std::string err;
  {
    std::lock_guard<std::mutex> lock(g_audio_mu);
    refreshTopics();
    cb = g_publish_cb;
    topic = g_stat_topic;
    vol = g_volume;
    muted = g_muted;
    id = g_last_id;
    err = g_last_error;
  }
  if (!cb || topic.empty()) return;

  const char* state_str = g_clip_playing.load() ? "playing" : "idle";
  char buf[512];
  if (!id.empty() && !err.empty()) {
    std::snprintf(buf, sizeof(buf),
                  "{\"v\":1,\"state\":\"%s\",\"volume\":%.2f,\"muted\":%s,"
                  "\"formats\":[\"mp3\",\"wav\"],\"max_bytes\":4194304,\"pausable\":false,"
                  "\"id\":\"%s\",\"error\":\"%s\"}",
                  state_str, static_cast<double>(vol), muted ? "true" : "false",
                  id.c_str(), err.c_str());
  } else if (!id.empty()) {
    std::snprintf(buf, sizeof(buf),
                  "{\"v\":1,\"state\":\"%s\",\"volume\":%.2f,\"muted\":%s,"
                  "\"formats\":[\"mp3\",\"wav\"],\"max_bytes\":4194304,\"pausable\":false,"
                  "\"id\":\"%s\"}",
                  state_str, static_cast<double>(vol), muted ? "true" : "false", id.c_str());
  } else {
    std::snprintf(buf, sizeof(buf),
                  "{\"v\":1,\"state\":\"%s\",\"volume\":%.2f,\"muted\":%s,"
                  "\"formats\":[\"mp3\",\"wav\"],\"max_bytes\":4194304,\"pausable\":false}",
                  state_str, static_cast<double>(vol), muted ? "true" : "false");
  }
  cb(topic, buf, true);
}

void stopActiveChild() {
  g_stop_flag.store(true);
  const pid_t pid = g_child_pid.exchange(-1);
  if (pid > 0) {
    kill(pid, SIGTERM);
  }
}

bool isSafeHttpUrl(const std::string& url) {
  if (url.size() < 8 || url.size() > speaker_contract::kMaxUrlLength) return false;
  if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) return false;
  for (unsigned char c : url) {
    if (c <= 0x20 || c == '\'' || c == '"' || c == '`' || c == '$' || c == ';' ||
        c == '|' || c == '&' || c == '\\' || c == '<' || c == '>') {
      return false;
    }
  }
  return true;
}

// Spawn aplay receiving raw S16_LE mono 22050 Hz PCM on stdin.
void playPcmChimeWorker(uint8_t chime, uint8_t repeats, float volume) {
  timer_chime::ChimeSynth synth;
  if (!synth.begin(chime, repeats, timer_chime::kSampleRate)) {
    g_chime_playing.store(false);
    return;
  }

  int pipefd[2];
  if (pipe(pipefd) != 0) {
    g_chime_playing.store(false);
    return;
  }

  std::string dev;
  float eff_vol = 0.0f;
  {
    std::lock_guard<std::mutex> lock(g_audio_mu);
    dev = g_device;
    eff_vol = std::clamp(volume, 0.0f, 1.0f) * (static_cast<float>(g_volume_limit) / 100.0f);
  }

  pid_t pid = fork();
  if (pid == 0) {
    close(pipefd[1]);
    dup2(pipefd[0], STDIN_FILENO);
    close(pipefd[0]);
    execlp("aplay", "aplay", "-q", "-D", dev.c_str(), "-f", "S16_LE",
           "-r", "22050", "-c", "1", static_cast<char*>(nullptr));
    _exit(127);
  }
  close(pipefd[0]);
  if (pid < 0) {
    close(pipefd[1]);
    g_chime_playing.store(false);
    return;
  }
  g_child_pid.store(pid);

  int16_t buf[512];
  while (!synth.done() && !g_stop_flag.load()) {
    const size_t n = synth.render(buf, 512);
    if (n == 0) break;
    for (size_t i = 0; i < n; ++i) {
      buf[i] = static_cast<int16_t>(std::lround(static_cast<float>(buf[i]) * eff_vol));
    }
    const uint8_t* p = reinterpret_cast<const uint8_t*>(buf);
    size_t left = n * sizeof(int16_t);
    while (left > 0 && !g_stop_flag.load()) {
      const ssize_t w = write(pipefd[1], p, left);
      if (w <= 0) {
        left = 0;
        g_stop_flag.store(true);
        break;
      }
      p += w;
      left -= static_cast<size_t>(w);
    }
  }
  close(pipefd[1]);
  int status = 0;
  waitpid(pid, &status, 0);
  pid_t expected = pid;
  g_child_pid.compare_exchange_strong(expected, -1);
  g_chime_playing.store(false);
}

void playUrlWorker(std::string url, std::string id, float vol, bool muted) {
  std::string dev;
  uint8_t limit = 100;
  {
    std::lock_guard<std::mutex> lock(g_audio_mu);
    dev = g_device;
    limit = g_volume_limit;
  }

  // Download clip to a temp file (avoids broken pipes on slow Pi Zero networks
  // and lets us inspect RIFF/WAV vs MP3 cleanly).
  char tmp_path[64];
  std::snprintf(tmp_path, sizeof(tmp_path), "/tmp/hometiles-audio-%d.bin", static_cast<int>(getpid()));

  bool ok = false;
  pid_t dl_pid = fork();
  if (dl_pid == 0) {
    execlp("curl", "curl", "-sSL", "--max-time", "25", "--max-filesize", "4194304",
           "-o", tmp_path, url.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
  if (dl_pid > 0) {
    g_child_pid.store(dl_pid);
    int st = 0;
    waitpid(dl_pid, &st, 0);
    pid_t expected = dl_pid;
    g_child_pid.compare_exchange_strong(expected, -1);
    ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
  }

  if (!ok || g_stop_flag.load()) {
    unlink(tmp_path);
    if (!g_stop_flag.load()) {
      std::lock_guard<std::mutex> lock(g_audio_mu);
      g_last_id = id;
      g_last_error = "download_failed";
    }
    g_clip_playing.store(false);
    g_status_dirty.store(true);
    return;
  }

  // Detect WAV vs MP3 by header magic.
  bool is_wav = false;
  {
    std::ifstream in(tmp_path, std::ios::binary);
    char hdr[4] = {};
    if (in.read(hdr, 4) && std::memcmp(hdr, "RIFF", 4) == 0) {
      is_wav = true;
    }
  }

  const float eff = muted ? 0.0f : (std::clamp(vol, 0.0f, 1.0f) * (static_cast<float>(limit) / 100.0f));
  const int mpg_scale = std::clamp(static_cast<int>(std::lround(eff * 32768.0f)), 0, 32768);
  char scale_arg[16];
  std::snprintf(scale_arg, sizeof(scale_arg), "%d", mpg_scale);

  pid_t play_pid = fork();
  if (play_pid == 0) {
    if (is_wav) {
      execlp("aplay", "aplay", "-q", "-D", dev.c_str(), tmp_path, static_cast<char*>(nullptr));
    } else {
      execlp("mpg123", "mpg123", "-q", "-o", "alsa", "-a", dev.c_str(),
             "--scale", scale_arg, tmp_path, static_cast<char*>(nullptr));
    }
    _exit(127);
  }
  if (play_pid > 0) {
    g_child_pid.store(play_pid);
    int st = 0;
    waitpid(play_pid, &st, 0);
    pid_t expected = play_pid;
    g_child_pid.compare_exchange_strong(expected, -1);
    if (!g_stop_flag.load() && !(WIFEXITED(st) && WEXITSTATUS(st) == 0)) {
      std::lock_guard<std::mutex> lock(g_audio_mu);
      g_last_id = id;
      g_last_error = "decode_failed";
    }
  }
  unlink(tmp_path);
  g_clip_playing.store(false);
  g_status_dirty.store(true);
}

}  // namespace

namespace hometiles_linux {

void setAudioPublishCallback(
    std::function<void(const std::string& topic, const std::string& payload, bool retain)> cb) {
  std::lock_guard<std::mutex> lock(g_audio_mu);
  g_publish_cb = std::move(cb);
}

}  // namespace hometiles_linux

namespace speaker {

bool supported() { return g_supported.load(); }
bool ready() { return g_supported.load(); }
bool bridgeCapability() { return g_supported.load(); }
bool micCapability() { return false; }

void begin() {
  const bool has_aplay = (access("/usr/bin/aplay", X_OK) == 0);
  bool has_card = false;
  {
    std::ifstream cards("/proc/asound/cards");
    std::string line;
    while (std::getline(cards, line)) {
      if (line.find('[') != std::string::npos) {
        has_card = true;
        break;
      }
    }
  }
  {
    std::lock_guard<std::mutex> lock(g_audio_mu);
    g_device = readConfigAudioDevice();
    loadPersistedVolume();
    refreshTopics();
  }
  g_supported.store(has_aplay && has_card);
  std::printf("[Audio] Linux ALSA speaker %s (device=%s, vol=%.0f%%, limit=%u%%)\n",
              g_supported.load() ? "ready" : "unavailable",
              g_device.c_str(),
              static_cast<double>(g_volume * 100.0f),
              static_cast<unsigned>(g_volume_limit));
}

void service() {
  if (g_status_dirty.exchange(false)) {
    publishStatusNow();
  }
}

void onMqttConnected() {
  if (!g_supported.load()) return;
  {
    std::lock_guard<std::mutex> lock(g_audio_mu);
    refreshTopics();
  }
  publishStatusNow();
}

const char* commandTopic() {
  if (!g_supported.load()) return nullptr;
  std::lock_guard<std::mutex> lock(g_audio_mu);
  refreshTopics();
  return g_cmd_topic.empty() ? nullptr : g_cmd_topic.c_str();
}

bool isCommandTopic(const char* topic) {
  if (!topic || !*topic || !g_supported.load()) return false;
  std::lock_guard<std::mutex> lock(g_audio_mu);
  refreshTopics();
  return !g_cmd_topic.empty() && g_cmd_topic == topic;
}

const char* assistCommandTopic() { return nullptr; }
bool isAssistCommandTopic(const char*) { return false; }

bool handleMqttMessage(const char* topic, const uint8_t* payload, size_t length) {
  if (!isCommandTopic(topic)) return false;
  handleCommandPayload(payload, length);
  return true;
}

void handleCommandPayload(const uint8_t* payload, size_t length) {
  if (!g_supported.load() || !payload || length == 0 ||
      length > speaker_contract::kMaxRequestPayloadBytes) {
    return;
  }
  JsonDocument doc;
  if (deserializeJson(doc, payload, length) != DeserializationError::Ok) return;
  const char* op = doc["op"] | "";
  if (!op[0]) return;

  if (std::strcmp(op, "stop") == 0) {
    stopActiveChild();
    g_clip_playing.store(false);
    g_chime_playing.store(false);
    g_status_dirty.store(true);
    return;
  }
  if (std::strcmp(op, "volume") == 0 && !doc["volume"].isNull()) {
    setVolume(doc["volume"].as<float>());
    return;
  }
  if (std::strcmp(op, "mute") == 0 && !doc["muted"].isNull()) {
    {
      std::lock_guard<std::mutex> lock(g_audio_mu);
      g_muted = doc["muted"].as<bool>();
    }
    g_status_dirty.store(true);
    return;
  }
  if (std::strcmp(op, "play") == 0) {
    const std::string url = doc["url"] | "";
    const std::string id = doc["id"] | "";
    if (!isSafeHttpUrl(url)) {
      std::lock_guard<std::mutex> lock(g_audio_mu);
      g_last_id = id;
      g_last_error = "invalid_url";
      g_status_dirty.store(true);
      return;
    }
    stopActiveChild();
    g_stop_flag.store(false);
    float vol = 0.75f;
    bool muted = false;
    {
      std::lock_guard<std::mutex> lock(g_audio_mu);
      g_last_id = id;
      g_last_error.clear();
      vol = g_volume;
      muted = g_muted;
    }
    g_clip_playing.store(true);
    publishStatusNow();
    std::thread(playUrlWorker, url, id, vol, muted).detach();
  }
}

void handleAssistCommandPayload(const uint8_t*, size_t, bool) {}

bool micEnabled() { return false; }
void setMicEnabled(bool, const char*) {}

float volume() {
  std::lock_guard<std::mutex> lock(g_audio_mu);
  return g_volume;
}

void setVolume(float v) {
  {
    std::lock_guard<std::mutex> lock(g_audio_mu);
    g_volume = std::clamp(v, 0.0f, 1.0f);
    savePersistedVolume();
  }
  g_status_dirty.store(true);
}

uint8_t micGainStep() { return kDefaultMicGainStep; }
void setMicGainStep(uint8_t) {}

uint8_t volumeLimitPercent() {
  std::lock_guard<std::mutex> lock(g_audio_mu);
  return g_volume_limit;
}

uint8_t defaultVolumeLimitPercent() { return 100; }

void setVolumeLimitPercent(uint8_t percent) {
  std::lock_guard<std::mutex> lock(g_audio_mu);
  g_volume_limit = static_cast<uint8_t>(std::clamp<int>(percent, kMinVolumeLimitPercent, 100));
  savePersistedVolume();
}

bool playChime(uint8_t chime, uint8_t repeats, float vol) {
  if (!g_supported.load() || repeats == 0 || !timer_chime::spec(chime)) return false;
  stopActiveChild();
  g_stop_flag.store(false);
  g_chime_playing.store(true);
  std::thread(playPcmChimeWorker, chime, repeats, vol).detach();
  return true;
}

void stopChime() {
  if (g_chime_playing.load()) {
    stopActiveChild();
  }
}

bool chimePlaying() { return g_chime_playing.load(); }
bool outputBusy() { return g_chime_playing.load() || g_clip_playing.load(); }
uint32_t cameraSyncDelayMs() { return 0; }
bool micActive() { return false; }
void setWakeChime(uint8_t, float) {}
uint32_t wakeWordsHeard() { return 0; }
void shutdown(const char*) { stopActiveChild(); }

}  // namespace speaker
