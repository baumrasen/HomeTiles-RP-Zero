#include <Network.h>

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

NetworkClient::~NetworkClient() {
  stop();
}

void NetworkClient::setTimeout(uint32_t value) {
  // Arduino NetworkClient takes seconds (small values) or ms.
  timeout_ms_ = (value <= 60) ? (value * 1000U) : value;
}

void NetworkClient::setNoDelay(bool nodelay) {
  nodelay_ = nodelay;
  if (fd_ >= 0) {
    int flag = nodelay_ ? 1 : 0;
    ::setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));
  }
}

int NetworkClient::connect(IPAddress ip, uint16_t port) {
  return connect(ip.toString().c_str(), port, static_cast<int32_t>(timeout_ms_));
}

int NetworkClient::connect(const char* host, uint16_t port) {
  return connect(host, port, static_cast<int32_t>(timeout_ms_));
}

int NetworkClient::connect(const char* host, uint16_t port, int32_t timeout_ms) {
  stop();
  if (!host || host[0] == '\0' || port == 0) return 0;

  struct addrinfo hints {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  char port_str[16];
  std::snprintf(port_str, sizeof(port_str), "%u", static_cast<unsigned>(port));

  struct addrinfo* res = nullptr;
  if (::getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
    return 0;
  }

  int sock = -1;
  for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
    sock = ::socket(p->ai_family, p->ai_socktype | SOCK_CLOEXEC, p->ai_protocol);
    if (sock < 0) continue;

    const int flags = ::fcntl(sock, F_GETFL, 0);
    ::fcntl(sock, F_SETFL, flags | O_NONBLOCK);

    int rc = ::connect(sock, p->ai_addr, p->ai_addrlen);
    if (rc < 0 && errno == EINPROGRESS) {
      struct pollfd pfd {};
      pfd.fd = sock;
      pfd.events = POLLOUT;
      const int pr = ::poll(&pfd, 1, timeout_ms > 0 ? timeout_ms : 5000);
      if (pr > 0) {
        int so_err = 0;
        socklen_t len = sizeof(so_err);
        if (::getsockopt(sock, SOL_SOCKET, SO_ERROR, &so_err, &len) == 0 && so_err == 0) {
          rc = 0;
        }
      }
    }

    if (rc == 0) {
      ::fcntl(sock, F_SETFL, flags);  // Restore blocking mode with timeouts.
      struct timeval tv {};
      const uint32_t ms = timeout_ms > 0 ? static_cast<uint32_t>(timeout_ms) : timeout_ms_;
      tv.tv_sec = static_cast<time_t>(ms / 1000U);
      tv.tv_usec = static_cast<suseconds_t>((ms % 1000U) * 1000U);
      ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
      ::setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
      int flag = nodelay_ ? 1 : 0;
      ::setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));
      fd_ = sock;
      break;
    }

    ::close(sock);
    sock = -1;
  }

  ::freeaddrinfo(res);
  return fd_ >= 0 ? 1 : 0;
}

size_t NetworkClient::write(uint8_t b) {
  return write(&b, 1);
}

size_t NetworkClient::write(const uint8_t* buf, size_t size) {
  if (fd_ < 0 || !buf || size == 0) return 0;
  size_t total = 0;
  while (total < size) {
    const ssize_t n = ::send(fd_, buf + total, size - total, MSG_NOSIGNAL);
    if (n <= 0) {
      if (n < 0 && errno == EINTR) continue;
      stop();
      break;
    }
    total += static_cast<size_t>(n);
  }
  return total;
}

int NetworkClient::available() {
  if (fd_ < 0) return 0;
  int bytes = 0;
  if (::ioctl(fd_, FIONREAD, &bytes) < 0) {
    return 0;
  }
  return bytes > 0 ? bytes : 0;
}

int NetworkClient::read() {
  uint8_t b = 0;
  return read(&b, 1) == 1 ? static_cast<int>(b) : -1;
}

int NetworkClient::read(uint8_t* buf, size_t size) {
  if (fd_ < 0 || !buf || size == 0) return 0;
  const ssize_t n = ::recv(fd_, buf, size, MSG_DONTWAIT);
  if (n > 0) return static_cast<int>(n);
  if (n == 0) {
    stop();
    return 0;
  }
  if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
    return 0;
  }
  stop();
  return 0;
}

int NetworkClient::peek() {
  if (fd_ < 0) return -1;
  uint8_t b = 0;
  const ssize_t n = ::recv(fd_, &b, 1, MSG_PEEK | MSG_DONTWAIT);
  return n == 1 ? static_cast<int>(b) : -1;
}

void NetworkClient::flush() {}

void NetworkClient::stop() {
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

uint8_t NetworkClient::connected() {
  if (fd_ < 0) return 0;
  uint8_t b = 0;
  const ssize_t n = ::recv(fd_, &b, 1, MSG_PEEK | MSG_DONTWAIT);
  if (n == 0) {
    stop();
    return 0;
  }
  if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
    stop();
    return 0;
  }
  return 1;
}
