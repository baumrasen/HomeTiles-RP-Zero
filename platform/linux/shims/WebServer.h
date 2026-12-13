#pragma once

#include <Arduino.h>

// Minimal Arduino WebServer forward/stub declaration for Linux builds.
// Linux hosts its own HTTP server in platform/linux/web_server_linux.cpp,
// while shared type registry headers only reference WebServer& in signatures.
class WebServer {
 public:
  WebServer() = default;
  explicit WebServer(int /*port*/) {}
  bool hasArg(const String& /*name*/) const { return false; }
  String arg(const String& /*name*/) const { return String(); }
  void send(int /*code*/, const char* /*content_type*/ = nullptr,
            const String& /*content*/ = String()) {}
};
