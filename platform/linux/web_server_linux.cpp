#include "web_server_linux.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <unistd.h>

#include <ArduinoJson.h>

#include "src/core/config/config_manager.h"
#include "src/core/firmware/firmware_version.h"
#include "src/devices/device.h"
#include "src/network/link/link_config.h"
#include "src/tiles/config/grid_layout.h"
#include "src/tiles/config/tile_config.h"
#include "src/ui/shared/ui_theme.h"

namespace hometiles_linux {

namespace {

std::string urlDecode(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '+') {
      out.push_back(' ');
    } else if (in[i] == '%' && i + 2 < in.size()) {
      char hex[3] = {in[i + 1], in[i + 2], '\0'};
      out.push_back(static_cast<char>(std::strtol(hex, nullptr, 16)));
      i += 2;
    } else {
      out.push_back(in[i]);
    }
  }
  return out;
}

std::map<std::string, std::string> parseFormBody(const std::string& body) {
  std::map<std::string, std::string> kv;
  size_t pos = 0;
  while (pos < body.size()) {
    size_t amp = body.find('&', pos);
    if (amp == std::string::npos) amp = body.size();
    const std::string pair = body.substr(pos, amp - pos);
    const size_t eq = pair.find('=');
    if (eq != std::string::npos) {
      kv[urlDecode(pair.substr(0, eq))] = urlDecode(pair.substr(eq + 1));
    }
    pos = amp + 1;
  }
  return kv;
}

std::string httpReply(int code, const char* status, const char* content_type,
                      const std::string& body) {
  std::ostringstream oss;
  oss << "HTTP/1.1 " << code << " " << status << "\r\n"
      << "Content-Type: " << content_type << "\r\n"
      << "Content-Length: " << body.size() << "\r\n"
      << "Connection: close\r\n"
      << "Cache-Control: no-store\r\n\r\n"
      << body;
  return oss.str();
}

}  // namespace

LinuxWebAdminServer::~LinuxWebAdminServer() {
  stop();
}

bool LinuxWebAdminServer::start(uint16_t port, RuntimeConfig* cfg,
                                const DisplayBackend* display,
                                const EvdevTouchInput* touch,
                                BridgeWorker* bridge,
                                WebAdminCallbacks callbacks,
                                LinkPairingManager* pairing) {
  stop();
  if (port == 0) return false;

  cfg_ = cfg;
  display_ = display;
  touch_ = touch;
  bridge_ = bridge;
  pairing_ = pairing;
  callbacks_ = std::move(callbacks);

  listen_fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (listen_fd_ < 0) {
    std::printf("[WebAdmin] socket() failed: %s\n", std::strerror(errno));
    return false;
  }

  int reuse = 1;
  ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

  struct sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = INADDR_ANY;
  addr.sin_port = htons(port);

  if (::bind(listen_fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
    std::printf("[WebAdmin] bind(:%u) failed: %s\n", static_cast<unsigned>(port),
                std::strerror(errno));
    ::close(listen_fd_);
    listen_fd_ = -1;
    return false;
  }

  if (::listen(listen_fd_, 8) < 0) {
    std::printf("[WebAdmin] listen() failed: %s\n", std::strerror(errno));
    ::close(listen_fd_);
    listen_fd_ = -1;
    return false;
  }

  port_ = port;
  running_.store(true);
  thread_ = std::thread(&LinuxWebAdminServer::serveLoop, this);
  std::printf("[WebAdmin] Listening on http://0.0.0.0:%u/\n", static_cast<unsigned>(port_));
  return true;
}

void LinuxWebAdminServer::stop() {
  if (!running_.exchange(false)) return;
  if (listen_fd_ >= 0) {
    ::shutdown(listen_fd_, SHUT_RDWR);
    ::close(listen_fd_);
    listen_fd_ = -1;
  }
  if (thread_.joinable()) {
    thread_.join();
  }
}

void LinuxWebAdminServer::serveLoop() {
  while (running_.load()) {
    struct pollfd pfd {};
    pfd.fd = listen_fd_;
    pfd.events = POLLIN;
    const int pr = ::poll(&pfd, 1, 200);
    if (pr <= 0) continue;

    int client_fd = ::accept(listen_fd_, nullptr, nullptr);
    if (client_fd < 0) continue;
    handleClient(client_fd);
    ::close(client_fd);
  }
}

void LinuxWebAdminServer::handleClient(int client_fd) {
  struct timeval tv {};
  tv.tv_sec = 2;
  ::setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  ::setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  std::string req;
  char buf[2048];
  size_t header_end = std::string::npos;
  size_t content_length = 0;

  while (req.size() < 65536) {
    const ssize_t n = ::recv(client_fd, buf, sizeof(buf), 0);
    if (n <= 0) break;
    req.append(buf, static_cast<size_t>(n));
    if (header_end == std::string::npos) {
      header_end = req.find("\r\n\r\n");
      if (header_end != std::string::npos) {
        std::string headers = req.substr(0, header_end);
        std::string headers_lower = headers;
        for (char& ch : headers_lower) {
          ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        const size_t cl_pos = headers_lower.find("content-length:");
        if (cl_pos != std::string::npos) {
          content_length = static_cast<size_t>(std::strtoul(headers.c_str() + cl_pos + 15, nullptr, 10));
        }
      }
    }
    if (header_end != std::string::npos && req.size() >= header_end + 4 + content_length) {
      break;
    }
  }

  if (header_end == std::string::npos) return;

  const size_t line_end = req.find("\r\n");
  if (line_end == std::string::npos) return;
  std::istringstream rl(req.substr(0, line_end));
  std::string method, target;
  rl >> method >> target;
  const std::string body = req.substr(header_end + 4, content_length);

  const std::string reply = buildResponse(method, target, body);
  size_t sent = 0;
  while (sent < reply.size()) {
    const ssize_t n = ::send(client_fd, reply.data() + sent, reply.size() - sent, MSG_NOSIGNAL);
    if (n <= 0) break;
    sent += static_cast<size_t>(n);
  }
}

std::string LinuxWebAdminServer::buildResponse(const std::string& method,
                                               const std::string& target,
                                               const std::string& body) {
  const size_t q = target.find('?');
  const std::string path = (q == std::string::npos) ? target : target.substr(0, q);
  const std::string query = (q == std::string::npos) ? "" : target.substr(q + 1);

  if (method == "GET" && (path == "/api/status" || path == "/status")) {
    JsonDocument doc;
    doc["firmware"] = FW_VERSION;
    doc["device"] = Device::profile().key;
    doc["display_name"] = Device::displayName();
    doc["board"] = cfg_ ? cfg_->board_model : "Linux";
    doc["cpu_cores"] = cfg_ ? cfg_->cpu_cores : 1;
    doc["resolution_requested"] = cfg_ ? renderModeName(cfg_->requested_mode) : "auto";
    doc["resolution_effective"] = cfg_ ? renderModeName(cfg_->effective_mode) : "1080p";
    doc["width"] = display_ ? display_->logicalWidth() : 1920;
    doc["height"] = display_ ? display_->logicalHeight() : 1080;
    doc["grid_cols"] = grid_layout::shown().cols;
    doc["grid_rows"] = grid_layout::shown().rows;
    doc["backend"] = display_ ? backendName(display_->activeBackend()) : "unknown";
    doc["touch"] = (touch_ && touch_->isOpen()) ? touch_->devicePath() : "none";
    doc["theme"] = ui_theme::theme_light() ? "light" : "dark";
    doc["device_id"] = bridge_ ? bridge_->deviceId() : "";
    doc["bridge_connected"] = bridge_ ? bridge_->isConnected() : false;
    doc["bridge_status"] = bridge_ ? bridge_->statusText() : "Offline";
    std::string out;
    serializeJson(doc, out);
    return httpReply(200, "OK", "application/json", out);
  }

  if (method == "GET" && path == "/api/link") {
    const DeviceConfig dcfg = configManager.getConfig();
    JsonDocument doc;
    doc["device_id"] = bridge_ ? bridge_->deviceId() : BridgeWorker::computeLinuxDeviceId();
    doc["name"] = Device::displayName();
    doc["model"] = Device::profile().key;
    doc["device"] = Device::profile().key;
    doc["firmware"] = FW_VERSION;
    doc["base_topic"] = dcfg.mqtt_base_topic[0] ? dcfg.mqtt_base_topic : "tab5_lvgl";
    doc["ha_prefix"] = dcfg.ha_prefix[0] ? dcfg.ha_prefix : "ha/statestream";
    doc["link"] = 1;
    doc["pair"] = pairing_ ? pairing_->isWindowOpen() : false;
    std::string out;
    serializeJson(doc, out);
    return httpReply(200, "OK", "application/json", out);
  }

  if (method == "POST" && path == "/api/link") {
    const auto form = parseFormBody(body);
    std::string host;
    uint16_t port = 8140;
    std::string base = "tab5_lvgl";
    std::string ha_prefix = "ha/statestream";
    if (auto it = form.find("host"); it != form.end()) host = it->second;
    if (auto it = form.find("port"); it != form.end()) {
      const int p = std::atoi(it->second.c_str());
      if (p > 0 && p <= 65535) port = static_cast<uint16_t>(p);
    }
    if (auto it = form.find("base"); it != form.end() && !it->second.empty()) base = it->second;
    if (auto it = form.find("ha_prefix"); it != form.end() && !it->second.empty()) {
      ha_prefix = it->second;
    }
    if (host.empty()) {
      JsonDocument in;
      if (deserializeJson(in, body) == DeserializationError::Ok) {
        if (in["host"].is<const char*>()) host = in["host"].as<const char*>();
        if (in["port"].is<int>()) {
          const int p = in["port"].as<int>();
          if (p > 0 && p <= 65535) port = static_cast<uint16_t>(p);
        }
        if (in["base"].is<const char*>()) base = in["base"].as<const char*>();
        if (in["ha_prefix"].is<const char*>()) ha_prefix = in["ha_prefix"].as<const char*>();
      }
    }
    if (pairing_) {
      std::string err;
      if (!pairing_->acceptLinkSetup(host, port, base, ha_prefix, err)) {
        const int code = (err.find("Pair") != std::string::npos) ? 403 : 400;
        JsonDocument resp;
        resp["ok"] = false;
        resp["error"] = err;
        std::string out;
        serializeJson(resp, out);
        return httpReply(code, code == 403 ? "Forbidden" : "Bad Request", "application/json", out);
      }
      if (callbacks_.on_mqtt_reconfigure) callbacks_.on_mqtt_reconfigure();
      return httpReply(200, "OK", "application/json", "{\"ok\":true}");
    }
    if (!link_config::validHost(host.c_str())) {
      return httpReply(400, "Bad Request", "application/json",
                       "{\"ok\":false,\"error\":\"invalid_host\"}");
    }
    link_config::Settings ls{};
    std::snprintf(ls.host, sizeof(ls.host), "%s", host.c_str());
    ls.port = port;
    ls.pair_requested = true;
    const bool ok = link_config::save(ls);
    if (ok && callbacks_.on_mqtt_reconfigure) callbacks_.on_mqtt_reconfigure();
    return httpReply(ok ? 200 : 500, ok ? "OK" : "Internal Server Error", "application/json",
                     std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
  }

  if (method == "GET" && path == "/api/pair/status") {
    JsonDocument doc;
    doc["paired"] = pairing_ ? pairing_->hasKey() : false;
    doc["window_open"] = pairing_ ? pairing_->isWindowOpen() : false;
    doc["phase"] = pairing_ ? pairing_->phaseName() : "idle";
    doc["number"] = pairing_ ? pairing_->pairingNumber() : "";
    doc["error"] = pairing_ ? pairing_->lastError() : "";
    doc["connected"] = bridge_ ? bridge_->isConnected() : false;
    doc["link_mode"] = bridge_ ? bridge_->isLinkMode() : false;
    std::string out;
    serializeJson(doc, out);
    return httpReply(200, "OK", "application/json", out);
  }

  if (method == "POST" && path == "/api/pair/start") {
    if (!pairing_) {
      return httpReply(503, "Service Unavailable", "application/json", "{\"ok\":false}");
    }
    pairing_->openWindow();
    return httpReply(200, "OK", "application/json", "{\"ok\":true,\"phase\":\"discoverable\"}");
  }

  if (method == "POST" && path == "/api/pair/confirm") {
    if (!pairing_ || !bridge_) {
      return httpReply(503, "Service Unavailable", "application/json", "{\"ok\":false}");
    }
    const bool ok = pairing_->confirm(*bridge_);
    return httpReply(ok ? 200 : 409, ok ? "OK" : "Conflict", "application/json",
                     std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
  }

  if (method == "POST" && path == "/api/pair/cancel") {
    if (pairing_) pairing_->cancel();
    return httpReply(200, "OK", "application/json", "{\"ok\":true}");
  }

  if (method == "POST" && path == "/restart") {
    if (callbacks_.on_restart_requested) callbacks_.on_restart_requested();
    return httpReply(200, "OK", "application/json", "{\"ok\":true,\"restarting\":true}");
  }

  if (method == "GET" && path == "/api/tiles") {
    uint16_t folder_id = 0;
    const auto qparams = parseFormBody(query);
    if (auto it = qparams.find("folder"); it != qparams.end()) {
      folder_id = static_cast<uint16_t>(std::atoi(it->second.c_str()));
    }
    TileGridConfig grid{};
    tileConfig.loadFolderGrid(folder_id, grid);
    JsonDocument doc;
    doc["folder"] = folder_id;
    JsonArray arr = doc["tiles"].to<JsonArray>();
    for (size_t i = 0; i < TILES_PER_GRID; ++i) {
      const Tile& t = grid.tiles[i];
      if (t.type == TILE_EMPTY) continue;
      JsonObject obj = arr.add<JsonObject>();
      obj["index"] = i;
      obj["type"] = static_cast<int>(t.type);
      obj["title"] = t.title.c_str();
      obj["col"] = t.col;
      obj["row"] = t.row;
      obj["span_w"] = t.span_w;
      obj["span_h"] = t.span_h;
      obj["entity"] = t.sensor_entity.c_str();
    }
    std::string out;
    serializeJson(doc, out);
    return httpReply(200, "OK", "application/json", out);
  }

  if (method == "POST" && path == "/api/tiles/apply") {
    JsonDocument in;
    if (deserializeJson(in, body) != DeserializationError::Ok || !in["tiles"].is<JsonArray>()) {
      return httpReply(400, "Bad Request", "application/json",
                       "{\"ok\":false,\"error\":\"invalid_json\"}");
    }
    uint16_t folder_id = in["folder"] | 0;
    const std::string folder_name = in["name"] | "";
    const std::string folder_icon = in["folder_icon"] | "folder";
    if (folder_id > 0) {
      if (tileConfig.getFolder(folder_id)) {
        if (!folder_name.empty()) {
          tileConfig.updateFolder(folder_id, String(folder_name.c_str()),
                                  String(folder_icon.c_str()));
        }
      } else {
        uint16_t created_id = 0;
        const String nm = folder_name.empty() ? (String("Seite ") + String(folder_id))
                                              : String(folder_name.c_str());
        if (tileConfig.createFolder(0, nm, String(folder_icon.c_str()), created_id)) {
          folder_id = created_id;
        }
      }
    }
    TileGridConfig grid{};
    for (size_t i = 0; i < TILES_PER_GRID; ++i) {
      grid.tiles[i].type = TILE_EMPTY;
    }
    size_t idx = 0;
    for (JsonObject obj : in["tiles"].as<JsonArray>()) {
      if (idx >= TILES_PER_GRID) break;
      Tile& t = grid.tiles[idx++];
      t.type = static_cast<TileType>(obj["type"] | static_cast<int>(TILE_EMPTY));
      t.col = obj["col"] | 0;
      t.row = obj["row"] | 0;
      t.span_w = obj["span_w"] | 1.0f;
      t.span_h = obj["span_h"] | 1.0f;
      t.title = obj["title"] | "";
      t.icon_name = obj["icon"] | "";
      t.sensor_entity = obj["entity"] | "";
      t.sensor_unit = obj["unit"] | "";
      t.sensor_decimals = obj["decimals"] | 0xFF;
      t.sensor_display_mode = obj["display_mode"] | 0;
      t.sensor_gauge_min = obj["gauge_min"] | 0;
      t.sensor_gauge_max = obj["gauge_max"] | 100;
      t.bg_color = obj["bg_color"] | 0;
      t.icon_colors = obj["icon_colors"] | "";
      t.flow_entities = obj["flow_entities"] | "";
      t.weather_temperature_sensor = obj["weather_temp_sensor"] | "";
      t.weather_humidity_sensor = obj["weather_hum_sensor"] | "";
    }
    tileConfig.saveFolderGrid(folder_id, grid);
    if (callbacks_.on_grid_change) callbacks_.on_grid_change();
    return httpReply(200, "OK", "application/json",
                     std::string("{\"ok\":true,\"folder\":") + std::to_string(folder_id) + "}");
  }

  if (method == "POST" && path == "/api/display/resolution" && cfg_) {
    const auto form = parseFormBody(body);
    auto it = form.find("resolution");
    RenderMode mode = RenderMode::Auto;
    if (it == form.end() || !parseRenderMode(it->second, mode)) {
      return httpReply(400, "Bad Request", "application/json",
                       "{\"ok\":false,\"error\":\"expected resolution=auto|1080p|720p\"}");
    }
    cfg_->requested_mode = mode;
    const bool ok = saveConfigFile(cfg_->config_path, *cfg_);
    return httpReply(ok ? 200 : 500, ok ? "OK" : "Internal Server Error", "application/json",
                     std::string("{\"ok\":") + (ok ? "true" : "false") +
                         ",\"resolution\":\"" + renderModeName(mode) + "\"}");
  }

  if (method == "POST" && path == "/api/display/language") {
    const auto form = parseFormBody(body);
    auto it = form.find("language");
    if (it == form.end() || it->second.empty() || it->second.size() >= CONFIG_LANG_MAX) {
      return httpReply(400, "Bad Request", "application/json",
                       "{\"ok\":false,\"error\":\"invalid_language\"}");
    }
    DeviceConfig dcfg = configManager.getConfig();
    std::snprintf(dcfg.language, sizeof(dcfg.language), "%s", it->second.c_str());
    dcfg.configured = true;
    const bool ok = configManager.save(dcfg);
    if (ok && callbacks_.on_grid_change) callbacks_.on_grid_change();
    return httpReply(ok ? 200 : 500, ok ? "OK" : "Internal Server Error", "application/json",
                     std::string("{\"ok\":") + (ok ? "true" : "false") +
                         ",\"language\":\"" + it->second + "\"}");
  }

  if (method == "POST" && path == "/api/display/theme") {
    const auto form = parseFormBody(body);
    auto it = form.find("theme");
    const uint8_t mode = (it != form.end() && (it->second == "1" || it->second == "light")) ? 1 : 0;
    configManager.saveTheme(mode);
    if (callbacks_.on_theme_change) callbacks_.on_theme_change(mode);
    return httpReply(200, "OK", "application/json",
                     std::string("{\"ok\":true,\"theme\":\"") + (mode ? "light" : "dark") + "\"}");
  }

  if (method == "POST" && path == "/mqtt") {
    const auto form = parseFormBody(body);
    DeviceConfig dcfg = configManager.getConfig();
    if (auto it = form.find("host"); it != form.end()) {
      std::snprintf(dcfg.mqtt_host, sizeof(dcfg.mqtt_host), "%s", it->second.c_str());
    }
    if (auto it = form.find("port"); it != form.end()) {
      const int p = std::atoi(it->second.c_str());
      if (p > 0 && p <= 65535) dcfg.mqtt_port = static_cast<uint16_t>(p);
    }
    if (auto it = form.find("user"); it != form.end()) {
      std::snprintf(dcfg.mqtt_user, sizeof(dcfg.mqtt_user), "%s", it->second.c_str());
    }
    if (auto it = form.find("pass"); it != form.end()) {
      std::snprintf(dcfg.mqtt_pass, sizeof(dcfg.mqtt_pass), "%s", it->second.c_str());
    }
    dcfg.configured = true;
    const bool ok = configManager.save(dcfg);
    if (ok && callbacks_.on_mqtt_reconfigure) callbacks_.on_mqtt_reconfigure();
    return httpReply(ok ? 200 : 500, ok ? "OK" : "Internal Server Error", "application/json",
                     std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
  }

  if (method == "GET" && path == "/") {
    const DeviceConfig& dcfg = configManager.getConfig();
    std::ostringstream html;
    html << "<!doctype html><html><head><meta charset='utf-8'>"
         << "<title>HomeTiles Linux Admin</title>"
         << "<style>body{font-family:system-ui,sans-serif;background:#111;color:#eee;max-width:720px;margin:2rem auto;padding:0 1rem;}"
         << ".card{background:#1c1c1e;border:1px solid #2c2c2e;border-radius:14px;padding:1.2rem;margin-bottom:1rem;}"
         << "input,select,button{padding:.5rem .7rem;border-radius:8px;border:1px solid #444;background:#2c2c2e;color:#fff;margin:.25rem 0;}"
         << "button{background:#2b7fff;border:none;cursor:pointer;}</style></head><body>"
         << "<h1>HomeTiles Linux (" << FW_VERSION << ")</h1>"
         << "<div class='card'><strong>Display:</strong> "
         << (display_ ? display_->logicalWidth() : 1920) << "x"
         << (display_ ? display_->logicalHeight() : 1080)
         << " (" << (cfg_ ? renderModeName(cfg_->effective_mode) : "1080p") << ") | "
         << "<strong>Bridge:</strong> " << (bridge_ ? bridge_->statusText() : "Offline")
         << "</div>"
         << "<div class='card'><h3>Display Resolution (Next Boot)</h3>"
         << "<form method='post' action='/api/display/resolution'>"
         << "<select name='resolution'><option value='auto'>Auto (Smart Default)</option>"
         << "<option value='1080p'>Option B: Native 1920x1080</option>"
         << "<option value='720p'>Option A: Scaled 1280x720</option></select> "
         << "<button type='submit'>Save Resolution</button></form>"
         << "<form method='post' action='/api/display/theme' style='margin-top:.6rem'>"
         << "<button name='theme' value='0'>Dark Theme</button> "
         << "<button name='theme' value='1'>Light Theme</button></form></div>"
         << "<div class='card'><h3>MQTT Broker</h3>"
         << "<form method='post' action='/mqtt'>"
         << "Host: <input name='host' value='" << dcfg.mqtt_host << "'><br>"
         << "Port: <input name='port' value='" << (dcfg.mqtt_port ? dcfg.mqtt_port : 1883) << "'><br>"
         << "User: <input name='user' value='" << dcfg.mqtt_user << "'><br>"
         << "Pass: <input name='pass' type='password'><br>"
         << "<button type='submit'>Save &amp; Reconnect</button></form></div>"
         << "</body></html>";
    return httpReply(200, "OK", "text/html; charset=utf-8", html.str());
  }

  return httpReply(404, "Not Found", "application/json", "{\"error\":\"not_found\"}");
}

}  // namespace hometiles_linux
