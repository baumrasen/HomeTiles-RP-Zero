#pragma once

#include <Arduino.h>

#include <cstddef>
#include <cstdint>

class IPAddress {
 public:
  IPAddress() = default;
  IPAddress(uint8_t a, uint8_t b, uint8_t c, uint8_t d) : octets_{a, b, c, d} {}
  explicit IPAddress(uint32_t addr) {
    octets_[0] = static_cast<uint8_t>(addr & 0xFFu);
    octets_[1] = static_cast<uint8_t>((addr >> 8) & 0xFFu);
    octets_[2] = static_cast<uint8_t>((addr >> 16) & 0xFFu);
    octets_[3] = static_cast<uint8_t>((addr >> 24) & 0xFFu);
  }

  uint8_t operator[](int index) const {
    return (index >= 0 && index < 4) ? octets_[index] : 0;
  }
  uint8_t& operator[](int index) { return octets_[index & 3]; }

  String toString() const {
    char buf[20];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u",
                  octets_[0], octets_[1], octets_[2], octets_[3]);
    return String(buf);
  }

  bool fromString(const char* address) {
    if (!address) return false;
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (std::sscanf(address, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return false;
    if (a > 255 || b > 255 || c > 255 || d > 255) return false;
    octets_[0] = static_cast<uint8_t>(a);
    octets_[1] = static_cast<uint8_t>(b);
    octets_[2] = static_cast<uint8_t>(c);
    octets_[3] = static_cast<uint8_t>(d);
    return true;
  }

  bool operator==(const IPAddress& other) const {
    return octets_[0] == other.octets_[0] && octets_[1] == other.octets_[1] &&
           octets_[2] == other.octets_[2] && octets_[3] == other.octets_[3];
  }
  bool operator!=(const IPAddress& other) const { return !(*this == other); }

 private:
  uint8_t octets_[4] = {0, 0, 0, 0};
};

// Arduino Stream/Client base class for PubSubClient and BridgeLinkClient.
class Client {
 public:
  virtual ~Client() = default;
  virtual int connect(IPAddress ip, uint16_t port) = 0;
  virtual int connect(const char* host, uint16_t port) = 0;
  virtual size_t write(uint8_t b) = 0;
  virtual size_t write(const uint8_t* buf, size_t size) = 0;
  virtual int available() = 0;
  virtual int read() = 0;
  virtual int read(uint8_t* buf, size_t size) = 0;
  virtual int peek() = 0;
  virtual void flush() = 0;
  virtual void stop() = 0;
  virtual uint8_t connected() = 0;
  virtual operator bool() = 0;
};
