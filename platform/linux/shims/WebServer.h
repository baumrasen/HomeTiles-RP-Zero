#pragma once

#include <Arduino.h>
#include <FS.h>
#include <Network.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#ifndef PGM_P
#define PGM_P const char*
#endif

#ifndef CONTENT_LENGTH_UNKNOWN
#define CONTENT_LENGTH_UNKNOWN ((size_t)-1)
#endif
#ifndef CONTENT_LENGTH_NOT_SET
#define CONTENT_LENGTH_NOT_SET ((size_t)-2)
#endif

enum HTTPMethod {
  HTTP_ANY = 0,
  HTTP_GET = 1,
  HTTP_HEAD = 2,
  HTTP_POST = 3,
  HTTP_PUT = 4,
  HTTP_PATCH = 5,
  HTTP_DELETE = 6,
  HTTP_OPTIONS = 7,
};

enum HTTPUploadStatus {
  UPLOAD_FILE_START = 0,
  UPLOAD_FILE_WRITE = 1,
  UPLOAD_FILE_END = 2,
  UPLOAD_FILE_ABORTED = 3,
};

enum HTTPRawStatus {
  RAW_START = 0,
  RAW_WRITE = 1,
  RAW_END = 2,
  RAW_ABORTED = 3,
};

struct HTTPUpload {
  HTTPUploadStatus status = UPLOAD_FILE_START;
  String filename;
  String name;
  String type;
  size_t totalSize = 0;
  size_t currentSize = 0;
  size_t contentLength = 0;
  uint8_t buf[2048] = {};
};

struct HTTPRaw {
  HTTPRawStatus status = RAW_START;
  size_t totalSize = 0;
  size_t currentSize = 0;
  uint8_t buf[2048] = {};
};

class WebServer;

class Middleware {
 public:
  using Callback = std::function<bool()>;
  using Function = std::function<bool(WebServer&, Callback)>;
  virtual ~Middleware() = default;
  virtual bool run(WebServer& server, Callback next) = 0;
};

class WebServerClient {
 public:
  WebServerClient() = default;
  explicit WebServerClient(int fd, IPAddress remote_ip = IPAddress(127, 0, 0, 1))
      : fd_(fd), remote_ip_(remote_ip) {}

  bool connected() const { return fd_ >= 0; }
  IPAddress remoteIP() const { return remote_ip_; }
  int fd() const { return fd_; }
  size_t write(const uint8_t* data, size_t len);
  size_t write(const char* str);
  void stop();

 private:
  int fd_ = -1;
  IPAddress remote_ip_{127, 0, 0, 1};
};

// POSIX TCP implementation of the Arduino ESP32 WebServer API so HomeTiles'
// original WebAdminServer runs unmodified on Linux / Raspberry Pi Zero.
class WebServer {
 public:
  using THandlerFunction = std::function<void(void)>;

  explicit WebServer(int port = 80);
  ~WebServer();

  void setPort(uint16_t port) { port_ = port; }
  uint16_t port() const { return port_; }

  void begin();
  void begin(uint16_t port);
  void stop();
  void handleClient();

  void on(const String& uri, THandlerFunction handler);
  void on(const String& uri, HTTPMethod method, THandlerFunction handler);
  void on(const String& uri, HTTPMethod method, THandlerFunction fn,
          THandlerFunction ufn);
  void onNotFound(THandlerFunction fn);

  void addMiddleware(Middleware::Function fn);
  void collectHeaders(const char* headerKeys[], size_t headerKeysCount);

  String uri() const { return current_uri_; }
  HTTPMethod method() const { return current_method_; }

  bool hasArg(const String& name) const;
  String arg(const String& name) const;
  String arg(int i) const;
  String argName(int i) const;
  int args() const { return static_cast<int>(current_args_.size()); }

  bool hasHeader(const String& name) const;
  String header(const String& name) const;

  void sendHeader(const String& name, const String& value, bool first = false);
  void setContentLength(size_t contentLength);
  void send(int code, const char* content_type = nullptr,
            const String& content = String());
  void send(int code, const String& content_type, const String& content);
  void send_P(int code, PGM_P content_type, PGM_P content);
  void send_P(int code, PGM_P content_type, PGM_P content, size_t contentLength);
  void sendContent(const String& content);
  void sendContent(const char* content, size_t contentLength);
  void sendContent_P(PGM_P content);
  void sendContent_P(PGM_P content, size_t size);
  size_t streamFile(fs::File& file, const String& contentType);

  WebServerClient client() const { return current_client_; }
  HTTPUpload& upload() { return current_upload_; }
  HTTPRaw& raw() { return current_raw_; }

 private:
  struct Route {
    std::string uri;
    HTTPMethod method = HTTP_ANY;
    THandlerFunction handler;
    THandlerFunction upload_handler;
  };

  void handleConnection(int client_fd, IPAddress remote_ip);
  void sendRawBytes(const void* data, size_t len);
  void flushHeaders(int code, const char* content_type, size_t body_len);

  uint16_t port_ = 80;
  int listen_fd_ = -1;

  std::vector<Route> routes_;
  THandlerFunction not_found_handler_;
  std::vector<Middleware::Function> middlewares_;

  // Per-request state (single-threaded handleClient() model, matching ESP32).
  WebServerClient current_client_;
  String current_uri_;
  HTTPMethod current_method_ = HTTP_GET;
  std::vector<std::pair<std::string, std::string>> current_args_;
  std::vector<std::pair<std::string, std::string>> current_headers_;
  std::vector<std::pair<std::string, std::string>> response_headers_;
  size_t content_length_ = CONTENT_LENGTH_NOT_SET;
  bool headers_sent_ = false;
  bool chunked_response_ = false;
  HTTPUpload current_upload_{};
  HTTPRaw current_raw_{};
};
