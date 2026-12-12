#pragma once

#include <Client.h>

// POSIX TCP socket implementation of Arduino's NetworkClient.
class NetworkClient : public Client {
 public:
  NetworkClient() = default;
  ~NetworkClient() override;

  NetworkClient(const NetworkClient&) = delete;
  NetworkClient& operator=(const NetworkClient&) = delete;

  int connect(IPAddress ip, uint16_t port) override;
  int connect(const char* host, uint16_t port) override;
  int connect(const char* host, uint16_t port, int32_t timeout_ms);
  size_t write(uint8_t b) override;
  size_t write(const uint8_t* buf, size_t size) override;
  int available() override;
  int read() override;
  int read(uint8_t* buf, size_t size) override;
  int peek() override;
  void flush() override;
  void stop() override;
  uint8_t connected() override;
  operator bool() override { return fd_ >= 0; }

  void setTimeout(uint32_t seconds_or_ms);
  void setNoDelay(bool nodelay);

 private:
  int fd_ = -1;
  uint32_t timeout_ms_ = 5000;
  bool nodelay_ = true;
};
