#include <WebServer.h>

#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <unistd.h>

namespace {

std::string toLowerCopy(const std::string& s) {
  std::string out = s;
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

std::string trimCopy(const std::string& s) {
  size_t a = 0;
  while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
  size_t b = s.size();
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
  return s.substr(a, b - a);
}

std::string urlDecode(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '+') {
      out.push_back(' ');
    } else if (in[i] == '%' && i + 2 < in.size()) {
      auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
      };
      const int hi = hex(in[i + 1]);
      const int lo = hex(in[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
      } else {
        out.push_back(in[i]);
      }
    } else {
      out.push_back(in[i]);
    }
  }
  return out;
}

void parseQueryString(const std::string& qs,
                      std::vector<std::pair<std::string, std::string>>& out) {
  size_t pos = 0;
  while (pos < qs.size()) {
    size_t amp = qs.find('&', pos);
    if (amp == std::string::npos) amp = qs.size();
    const std::string pair = qs.substr(pos, amp - pos);
    const size_t eq = pair.find('=');
    if (eq != std::string::npos) {
      out.emplace_back(urlDecode(pair.substr(0, eq)), urlDecode(pair.substr(eq + 1)));
    } else if (!pair.empty()) {
      out.emplace_back(urlDecode(pair), "");
    }
    pos = amp + 1;
  }
}

void parseMultipartFormData(const std::string& content_type_raw, const std::string& body,
                            std::vector<std::pair<std::string, std::string>>& out) {
  const std::string low = toLowerCopy(content_type_raw);
  const size_t bpos = low.find("boundary=");
  if (bpos == std::string::npos) return;
  size_t start = bpos + 9;
  size_t end = content_type_raw.find(';', start);
  if (end == std::string::npos) end = content_type_raw.size();
  std::string boundary = trimCopy(content_type_raw.substr(start, end - start));
  if (boundary.size() >= 2 && boundary.front() == '"' && boundary.back() == '"') {
    boundary = boundary.substr(1, boundary.size() - 2);
  }
  if (boundary.empty()) return;

  const std::string delim = "--" + boundary;
  size_t pos = body.find(delim);
  while (pos != std::string::npos) {
    pos += delim.size();
    if (pos + 2 <= body.size() && body[pos] == '-' && body[pos + 1] == '-') break;
    if (pos + 2 <= body.size() && body[pos] == '\r' && body[pos + 1] == '\n') {
      pos += 2;
    } else if (pos < body.size() && body[pos] == '\n') {
      pos += 1;
    }

    const size_t next = body.find(delim, pos);
    if (next == std::string::npos) break;

    size_t part_end = next;
    if (part_end >= 2 && body[part_end - 2] == '\r' && body[part_end - 1] == '\n') {
      part_end -= 2;
    } else if (part_end >= 1 && body[part_end - 1] == '\n') {
      part_end -= 1;
    }

    size_t hdr_end = body.find("\r\n\r\n", pos);
    size_t sep_len = 4;
    if (hdr_end == std::string::npos || hdr_end > part_end) {
      hdr_end = body.find("\n\n", pos);
      sep_len = 2;
    }
    if (hdr_end != std::string::npos && hdr_end <= part_end) {
      const std::string part_hdrs = body.substr(pos, hdr_end - pos);
      const std::string part_val = body.substr(hdr_end + sep_len, part_end - (hdr_end + sep_len));
      const size_t npos = part_hdrs.find("name=\"");
      if (npos != std::string::npos) {
        const size_t nstart = npos + 6;
        const size_t nend = part_hdrs.find('"', nstart);
        if (nend != std::string::npos) {
          out.emplace_back(part_hdrs.substr(nstart, nend - nstart), part_val);
        }
      }
    }
    pos = next;
  }
}

HTTPMethod parseMethod(const std::string& m) {
  if (m == "GET") return HTTP_GET;
  if (m == "HEAD") return HTTP_HEAD;
  if (m == "POST") return HTTP_POST;
  if (m == "PUT") return HTTP_PUT;
  if (m == "PATCH") return HTTP_PATCH;
  if (m == "DELETE") return HTTP_DELETE;
  if (m == "OPTIONS") return HTTP_OPTIONS;
  return HTTP_ANY;
}

const char* httpReasonPhrase(int code) {
  switch (code) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 302: return "Found";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default: return "OK";
  }
}

void sendAllFd(int fd, const void* data, size_t len) {
  if (fd < 0 || !data || len == 0) return;
  const uint8_t* p = static_cast<const uint8_t*>(data);
  size_t sent = 0;
  while (sent < len) {
    const ssize_t n = ::send(fd, p + sent, len - sent, MSG_NOSIGNAL);
    if (n <= 0) {
      if (errno == EINTR) continue;
      break;
    }
    sent += static_cast<size_t>(n);
  }
}

}  // namespace

size_t WebServerClient::write(const uint8_t* data, size_t len) {
  if (fd_ < 0 || !data || len == 0) return 0;
  sendAllFd(fd_, data, len);
  return len;
}

size_t WebServerClient::write(const char* str) {
  if (!str) return 0;
  return write(reinterpret_cast<const uint8_t*>(str), std::strlen(str));
}

void WebServerClient::stop() {
  if (fd_ >= 0) {
    ::shutdown(fd_, SHUT_RDWR);
    ::close(fd_);
    fd_ = -1;
  }
}

WebServer::WebServer(int port) : port_(static_cast<uint16_t>(port)) {}

WebServer::~WebServer() {
  stop();
}

void WebServer::begin() {
  begin(port_);
}

void WebServer::begin(uint16_t port) {
  stop();
  port_ = port;
  listen_fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (listen_fd_ < 0) {
    std::printf("[WebServer] socket() failed: %s\n", std::strerror(errno));
    return;
  }
  int reuse = 1;
  ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
  const int flags = ::fcntl(listen_fd_, F_GETFL, 0);
  if (flags >= 0) ::fcntl(listen_fd_, F_SETFL, flags | O_NONBLOCK);

  struct sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = INADDR_ANY;
  addr.sin_port = htons(port_);
  if (::bind(listen_fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
    std::printf("[WebServer] bind(:%u) failed: %s\n", static_cast<unsigned>(port_),
                std::strerror(errno));
    ::close(listen_fd_);
    listen_fd_ = -1;
    return;
  }
  if (::listen(listen_fd_, 16) < 0) {
    std::printf("[WebServer] listen() failed: %s\n", std::strerror(errno));
    ::close(listen_fd_);
    listen_fd_ = -1;
    return;
  }
  std::printf("[WebServer] Listening on http://0.0.0.0:%u/\n", static_cast<unsigned>(port_));
}

void WebServer::stop() {
  if (listen_fd_ >= 0) {
    ::shutdown(listen_fd_, SHUT_RDWR);
    ::close(listen_fd_);
    listen_fd_ = -1;
  }
}

void WebServer::on(const String& uri, THandlerFunction handler) {
  on(uri, HTTP_ANY, std::move(handler), nullptr);
}

void WebServer::on(const String& uri, HTTPMethod method, THandlerFunction handler) {
  on(uri, method, std::move(handler), nullptr);
}

void WebServer::on(const String& uri, HTTPMethod method, THandlerFunction fn,
                   THandlerFunction ufn) {
  routes_.push_back({std::string(uri.c_str()), method, std::move(fn), std::move(ufn)});
}

void WebServer::onNotFound(THandlerFunction fn) {
  not_found_handler_ = std::move(fn);
}

void WebServer::addMiddleware(Middleware::Function fn) {
  if (fn) middlewares_.push_back(std::move(fn));
}

void WebServer::collectHeaders(const char* /*headerKeys*/[], size_t /*headerKeysCount*/) {
  // Linux WebServer collects all incoming headers automatically.
}

bool WebServer::hasArg(const String& name) const {
  const std::string key(name.c_str());
  for (const auto& kv : current_args_) {
    if (kv.first == key) return true;
  }
  return false;
}

String WebServer::arg(const String& name) const {
  const std::string key(name.c_str());
  for (const auto& kv : current_args_) {
    if (kv.first == key) return String(kv.second.c_str());
  }
  return String();
}

String WebServer::arg(int i) const {
  if (i < 0 || static_cast<size_t>(i) >= current_args_.size()) return String();
  return String(current_args_[static_cast<size_t>(i)].second.c_str());
}

String WebServer::argName(int i) const {
  if (i < 0 || static_cast<size_t>(i) >= current_args_.size()) return String();
  return String(current_args_[static_cast<size_t>(i)].first.c_str());
}

bool WebServer::hasHeader(const String& name) const {
  const std::string key = toLowerCopy(std::string(name.c_str()));
  for (const auto& kv : current_headers_) {
    if (kv.first == key) return true;
  }
  return false;
}

String WebServer::header(const String& name) const {
  const std::string key = toLowerCopy(std::string(name.c_str()));
  for (const auto& kv : current_headers_) {
    if (kv.first == key) return String(kv.second.c_str());
  }
  return String();
}

void WebServer::sendHeader(const String& name, const String& value, bool first) {
  if (first) {
    response_headers_.insert(response_headers_.begin(),
                             {std::string(name.c_str()), std::string(value.c_str())});
  } else {
    response_headers_.emplace_back(std::string(name.c_str()), std::string(value.c_str()));
  }
}

void WebServer::setContentLength(size_t contentLength) {
  content_length_ = contentLength;
}

void WebServer::sendRawBytes(const void* data, size_t len) {
  sendAllFd(current_client_.fd(), data, len);
}

void WebServer::flushHeaders(int code, const char* content_type, size_t body_len) {
  if (headers_sent_) return;
  headers_sent_ = true;
  std::ostringstream oss;
  oss << "HTTP/1.1 " << code << " " << httpReasonPhrase(code) << "\r\n";
  if (content_type && *content_type) {
    oss << "Content-Type: " << content_type << "\r\n";
  }
  chunked_response_ = (content_length_ == CONTENT_LENGTH_UNKNOWN);
  if (chunked_response_) {
    oss << "Transfer-Encoding: chunked\r\n";
  } else if (content_length_ != CONTENT_LENGTH_NOT_SET) {
    oss << "Content-Length: " << content_length_ << "\r\n";
  } else {
    oss << "Content-Length: " << body_len << "\r\n";
  }
  for (const auto& kv : response_headers_) {
    oss << kv.first << ": " << kv.second << "\r\n";
  }
  oss << "Connection: close\r\n\r\n";
  const std::string hdr = oss.str();
  sendRawBytes(hdr.data(), hdr.size());
  response_headers_.clear();
}

void WebServer::send(int code, const char* content_type, const String& content) {
  flushHeaders(code, content_type, content.length());
  if (content.length() > 0 && current_method_ != HTTP_HEAD) {
    sendContent(content.c_str(), content.length());
  }
}

void WebServer::send(int code, const String& content_type, const String& content) {
  send(code, content_type.c_str(), content);
}

void WebServer::send_P(int code, PGM_P content_type, PGM_P content) {
  send_P(code, content_type, content, content ? std::strlen(content) : 0);
}

void WebServer::send_P(int code, PGM_P content_type, PGM_P content, size_t contentLength) {
  flushHeaders(code, content_type, contentLength);
  if (content && contentLength > 0 && current_method_ != HTTP_HEAD) {
    sendContent(content, contentLength);
  }
}

void WebServer::sendContent(const String& content) {
  sendContent(content.c_str(), content.length());
}

void WebServer::sendContent(const char* content, size_t contentLength) {
  if (!content || contentLength == 0) return;
  if (chunked_response_) {
    char chunk_hdr[32];
    const int n = std::snprintf(chunk_hdr, sizeof(chunk_hdr), "%zx\r\n", contentLength);
    sendRawBytes(chunk_hdr, static_cast<size_t>(n));
    sendRawBytes(content, contentLength);
    sendRawBytes("\r\n", 2);
  } else {
    sendRawBytes(content, contentLength);
  }
}

void WebServer::sendContent_P(PGM_P content) {
  if (!content) return;
  sendContent(content, std::strlen(content));
}

void WebServer::sendContent_P(PGM_P content, size_t size) {
  sendContent(content, size);
}

size_t WebServer::streamFile(fs::File& file, const String& contentType) {
  const size_t total = file.size();
  setContentLength(total);
  send(200, contentType.c_str(), "");
  uint8_t buf[4096];
  size_t sent = 0;
  while (file.available()) {
    const size_t n = file.read(buf, sizeof(buf));
    if (n == 0) break;
    sendContent(reinterpret_cast<const char*>(buf), n);
    sent += n;
  }
  return sent;
}

void WebServer::handleClient() {
  if (listen_fd_ < 0) return;
  for (int handled = 0; handled < 4; ++handled) {
    struct pollfd pfd {};
    pfd.fd = listen_fd_;
    pfd.events = POLLIN;
    if (::poll(&pfd, 1, 0) <= 0) break;

    struct sockaddr_in peer {};
    socklen_t peer_len = sizeof(peer);
    const int client_fd = ::accept(listen_fd_, reinterpret_cast<struct sockaddr*>(&peer), &peer_len);
    if (client_fd < 0) break;

    const uint32_t ip_be = peer.sin_addr.s_addr;
    IPAddress remote_ip(static_cast<uint8_t>(ip_be & 0xFF),
                        static_cast<uint8_t>((ip_be >> 8) & 0xFF),
                        static_cast<uint8_t>((ip_be >> 16) & 0xFF),
                        static_cast<uint8_t>((ip_be >> 24) & 0xFF));
    handleConnection(client_fd, remote_ip);
  }
}

void WebServer::handleConnection(int client_fd, IPAddress remote_ip) {
  struct timeval tv {};
  tv.tv_sec = 5;
  ::setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  ::setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  std::string raw_req;
  char buf[4096];
  size_t header_end = std::string::npos;
  size_t content_len = 0;
  constexpr size_t kMaxBodyBytes = 1024U * 1024U;

  while (raw_req.size() < kMaxBodyBytes + 16384U) {
    const ssize_t n = ::recv(client_fd, buf, sizeof(buf), 0);
    if (n <= 0) break;
    raw_req.append(buf, static_cast<size_t>(n));
    if (header_end == std::string::npos) {
      header_end = raw_req.find("\r\n\r\n");
      if (header_end != std::string::npos) {
        const std::string hdrs_low = toLowerCopy(raw_req.substr(0, header_end));
        const size_t cl_pos = hdrs_low.find("content-length:");
        if (cl_pos != std::string::npos) {
          content_len = static_cast<size_t>(
              std::strtoul(raw_req.c_str() + cl_pos + 15, nullptr, 10));
        }
      }
    }
    if (header_end != std::string::npos && raw_req.size() >= header_end + 4 + content_len) {
      break;
    }
  }

  if (header_end == std::string::npos) {
    ::close(client_fd);
    return;
  }

  current_client_ = WebServerClient(client_fd, remote_ip);
  current_args_.clear();
  current_headers_.clear();
  response_headers_.clear();
  content_length_ = CONTENT_LENGTH_NOT_SET;
  headers_sent_ = false;
  chunked_response_ = false;

  const size_t line_end = raw_req.find("\r\n");
  std::istringstream rl(raw_req.substr(0, line_end));
  std::string method_str, target;
  rl >> method_str >> target;
  current_method_ = parseMethod(method_str);

  std::string path = target;
  std::string query;
  const size_t qpos = target.find('?');
  if (qpos != std::string::npos) {
    path = target.substr(0, qpos);
    query = target.substr(qpos + 1);
  }
  current_uri_ = String(path.c_str());

  // Parse headers (case-insensitive keys).
  size_t hpos = line_end + 2;
  while (hpos < header_end) {
    size_t nl = raw_req.find("\r\n", hpos);
    if (nl == std::string::npos || nl > header_end) nl = header_end;
    const std::string line = raw_req.substr(hpos, nl - hpos);
    const size_t colon = line.find(':');
    if (colon != std::string::npos) {
      current_headers_.emplace_back(toLowerCopy(trimCopy(line.substr(0, colon))),
                                    trimCopy(line.substr(colon + 1)));
    }
    hpos = nl + 2;
  }

  if (!query.empty()) {
    parseQueryString(query, current_args_);
  }

  const std::string body =
      raw_req.substr(header_end + 4, std::min(content_len, raw_req.size() - (header_end + 4)));
  const std::string ctype_raw(header("Content-Type").c_str());
  const std::string ctype = toLowerCopy(ctype_raw);
  if (!body.empty()) {
    if (ctype.find("multipart/form-data") != std::string::npos) {
      parseMultipartFormData(ctype_raw, body, current_args_);
    } else if (ctype.find("application/x-www-form-urlencoded") != std::string::npos) {
      parseQueryString(body, current_args_);
    } else {
      // Raw body (JSON or text) is exposed as "plain" in Arduino WebServer.
      current_args_.emplace_back("plain", body);
      if (ctype.empty() && body.find('=') != std::string::npos && body[0] != '{' && body[0] != '[') {
        parseQueryString(body, current_args_);
      }
    }
  }

  auto dispatchRoute = [&]() -> bool {
    for (const auto& r : routes_) {
      if (r.uri == path && (r.method == HTTP_ANY || r.method == current_method_)) {
        if (r.handler) r.handler();
        return true;
      }
    }
    if (not_found_handler_) {
      not_found_handler_();
    } else {
      send(404, "text/plain", "Not Found");
    }
    return false;
  };

  // Run middlewares in registration order.
  std::function<bool(size_t)> runChain = [&](size_t idx) -> bool {
    if (idx >= middlewares_.size()) return dispatchRoute();
    return middlewares_[idx](*this, [&]() { return runChain(idx + 1); });
  };
  runChain(0);

  if (chunked_response_ && headers_sent_) {
    sendRawBytes("0\r\n\r\n", 5);
  }
  current_client_.stop();
}
