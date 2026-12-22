#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <freertos/FreeRTOS.h>
#include <string>

#ifndef PROGMEM
#define PROGMEM
#endif
#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif
#ifndef DRAM_ATTR
#define DRAM_ATTR
#endif
#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif
#ifndef F
#define F(str) (str)
#endif
#ifndef PSTR
#define PSTR(str) (str)
#endif
#ifndef pgm_read_byte
#define pgm_read_byte(addr) (*(const uint8_t*)(addr))
#endif
#ifndef pgm_read_byte_near
#define pgm_read_byte_near(addr) pgm_read_byte(addr)
#endif
#ifndef pgm_read_word
#define pgm_read_word(addr) (*(const uint16_t*)(addr))
#endif
#ifndef pgm_read_dword
#define pgm_read_dword(addr) (*(const uint32_t*)(addr))
#endif
#ifndef pgm_read_ptr
#define pgm_read_ptr(addr) (*(const void* const*)(addr))
#endif
#ifndef strncpy_P
#define strncpy_P(dest, src, n) std::strncpy((dest), (src), (n))
#endif
#ifndef strcpy_P
#define strcpy_P(dest, src) std::strcpy((dest), (src))
#endif
#ifndef strcmp_P
#define strcmp_P(a, b) std::strcmp((a), (b))
#endif
#ifndef strlen_P
#define strlen_P(s) std::strlen((s))
#endif

// glibc added strlcpy/strlcat in 2.38; provide BSD-compatible inline fallbacks
// for older Linux distributions such as Debian/Raspbian 11 (Bullseye, glibc 2.31).
#if defined(__GLIBC__) && ((__GLIBC__ < 2) || (__GLIBC__ == 2 && __GLIBC_MINOR__ < 38))
static inline size_t strlcpy(char* dst, const char* src, size_t size) {
  const size_t srclen = src ? std::strlen(src) : 0;
  if (size > 0 && dst) {
    const size_t copy = (srclen >= size) ? (size - 1) : srclen;
    if (copy > 0) std::memcpy(dst, src, copy);
    dst[copy] = '\0';
  }
  return srclen;
}
static inline size_t strlcat(char* dst, const char* src, size_t size) {
  const size_t srclen = src ? std::strlen(src) : 0;
  if (!dst || size == 0) return srclen;
  const size_t dstlen = strnlen(dst, size);
  if (dstlen == size) return size + srclen;
  const size_t avail = size - dstlen - 1;
  const size_t copy = (srclen > avail) ? avail : srclen;
  if (copy > 0) std::memcpy(dst + dstlen, src, copy);
  dst[dstlen + copy] = '\0';
  return dstlen + srclen;
}
#endif

using byte = uint8_t;
using boolean = bool;

#ifndef PI
#define PI 3.14159265358979323846
#endif

template <typename T, typename A, typename B>
inline T constrain(T x, A a, B b) {
  const T lo = static_cast<T>(a);
  const T hi = static_cast<T>(b);
  return x < lo ? lo : (x > hi ? hi : x);
}

using std::max;
using std::min;

// Arduino-compatible String backed by std::string.
class String {
 public:
  String() = default;
  String(const char* s) : data_(s ? s : "") {}
  String(const std::string& s) : data_(s) {}
  String(std::string&& s) : data_(std::move(s)) {}
  String(char c) : data_(1, c) {}
  explicit String(int v, int base = 10) : data_(formatInt(static_cast<long long>(v), base)) {}
  explicit String(unsigned int v, int base = 10)
      : data_(formatUint(static_cast<unsigned long long>(v), base)) {}
  explicit String(long v, int base = 10) : data_(formatInt(static_cast<long long>(v), base)) {}
  explicit String(unsigned long v, int base = 10)
      : data_(formatUint(static_cast<unsigned long long>(v), base)) {}
  explicit String(long long v, int base = 10) : data_(formatInt(v, base)) {}
  explicit String(unsigned long long v, int base = 10) : data_(formatUint(v, base)) {}
  explicit String(float v, int decimals = 2)
      : data_(formatFloat(v, decimals < 0 ? 0u : static_cast<unsigned int>(decimals))) {}
  explicit String(double v, int decimals = 2)
      : data_(formatFloat(v, decimals < 0 ? 0u : static_cast<unsigned int>(decimals))) {}

  const char* c_str() const { return data_.c_str(); }
  void toCharArray(char* buf, size_t bufsize, size_t index = 0) const {
    if (!buf || bufsize == 0) return;
    if (index >= data_.size()) {
      buf[0] = '\0';
      return;
    }
    const size_t n = std::min(bufsize - 1, data_.size() - index);
    if (n > 0) std::memcpy(buf, data_.data() + index, n);
    buf[n] = '\0';
  }
  size_t length() const { return data_.size(); }
  bool isEmpty() const { return data_.empty(); }
  void clear() { data_.clear(); }
  bool reserve(size_t size) {
    data_.reserve(size);
    return true;
  }

  char charAt(size_t index) const { return index < data_.size() ? data_[index] : '\0'; }
  void setCharAt(size_t index, char c) {
    if (index < data_.size()) data_[index] = c;
  }
  char operator[](size_t index) const { return charAt(index); }
  char& operator[](size_t index) { return data_[index]; }

  String& operator=(const char* s) {
    data_ = s ? s : "";
    return *this;
  }
  String& operator=(const std::string& s) {
    data_ = s;
    return *this;
  }

  bool concat(const String& s) {
    data_ += s.data_;
    return true;
  }
  bool concat(const char* s) {
    if (s) data_ += s;
    return true;
  }
  bool concat(const char* s, size_t len) {
    if (s && len > 0) data_.append(s, len);
    return true;
  }
  bool concat(char c) {
    data_.push_back(c);
    return true;
  }
  bool concat(int v) { return concat(String(v)); }
  bool concat(unsigned int v) { return concat(String(v)); }
  bool concat(long v) { return concat(String(v)); }
  bool concat(unsigned long v) { return concat(String(v)); }
  bool concat(float v) { return concat(String(v)); }
  bool concat(double v) { return concat(String(v)); }

  String& operator+=(const String& s) {
    concat(s);
    return *this;
  }
  String& operator+=(const char* s) {
    concat(s);
    return *this;
  }
  String& operator+=(char c) {
    concat(c);
    return *this;
  }
  String& operator+=(int v) {
    concat(v);
    return *this;
  }
  String& operator+=(unsigned int v) {
    concat(v);
    return *this;
  }
  String& operator+=(long v) {
    concat(v);
    return *this;
  }
  String& operator+=(unsigned long v) {
    concat(v);
    return *this;
  }

  bool equals(const String& other) const { return data_ == other.data_; }
  bool equals(const char* other) const { return data_ == (other ? other : ""); }
  bool equalsIgnoreCase(const String& other) const { return equalsIgnoreCase(other.c_str()); }
  bool equalsIgnoreCase(const char* other) const {
    if (!other) return data_.empty();
    const size_t n = std::strlen(other);
    if (n != data_.size()) return false;
    for (size_t i = 0; i < n; ++i) {
      if (std::tolower(static_cast<unsigned char>(data_[i])) !=
          std::tolower(static_cast<unsigned char>(other[i]))) {
        return false;
      }
    }
    return true;
  }

  bool startsWith(const String& prefix) const { return startsWith(prefix.c_str()); }
  bool startsWith(const char* prefix) const {
    if (!prefix) return true;
    const size_t n = std::strlen(prefix);
    return data_.size() >= n && data_.compare(0, n, prefix) == 0;
  }
  bool endsWith(const String& suffix) const { return endsWith(suffix.c_str()); }
  bool endsWith(const char* suffix) const {
    if (!suffix) return true;
    const size_t n = std::strlen(suffix);
    return data_.size() >= n && data_.compare(data_.size() - n, n, suffix) == 0;
  }

  int indexOf(char c, size_t from = 0) const {
    if (from >= data_.size()) return -1;
    const size_t pos = data_.find(c, from);
    return pos == std::string::npos ? -1 : static_cast<int>(pos);
  }
  int indexOf(const char* s, size_t from = 0) const {
    if (!s || from > data_.size()) return -1;
    const size_t pos = data_.find(s, from);
    return pos == std::string::npos ? -1 : static_cast<int>(pos);
  }
  int indexOf(const String& s, size_t from = 0) const { return indexOf(s.c_str(), from); }

  int lastIndexOf(char c) const {
    const size_t pos = data_.rfind(c);
    return pos == std::string::npos ? -1 : static_cast<int>(pos);
  }
  int lastIndexOf(char c, size_t from) const {
    const size_t pos = data_.rfind(c, from);
    return pos == std::string::npos ? -1 : static_cast<int>(pos);
  }
  int lastIndexOf(const char* s) const {
    if (!s) return -1;
    const size_t pos = data_.rfind(s);
    return pos == std::string::npos ? -1 : static_cast<int>(pos);
  }

  String substring(size_t begin) const {
    if (begin >= data_.size()) return String();
    return String(data_.substr(begin));
  }
  String substring(size_t begin, size_t end) const {
    if (begin > end) std::swap(begin, end);
    if (begin >= data_.size()) return String();
    return String(data_.substr(begin, end - begin));
  }

  void trim() {
    size_t start = 0;
    while (start < data_.size() && std::isspace(static_cast<unsigned char>(data_[start]))) {
      ++start;
    }
    size_t end = data_.size();
    while (end > start && std::isspace(static_cast<unsigned char>(data_[end - 1]))) {
      --end;
    }
    data_ = data_.substr(start, end - start);
  }

  void toLowerCase() {
    for (char& c : data_) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  void toUpperCase() {
    for (char& c : data_) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }

  int compareTo(const String& s) const { return data_.compare(s.data_); }
  int compareTo(const char* s) const { return data_.compare(s ? s : ""); }

  void replace(const String& find, const String& rep) {
    if (find.isEmpty()) return;
    size_t pos = 0;
    while ((pos = data_.find(find.data_, pos)) != std::string::npos) {
      data_.replace(pos, find.data_.size(), rep.data_);
      pos += rep.data_.size();
    }
  }
  void replace(char find, char rep) {
    for (char& c : data_) {
      if (c == find) c = rep;
    }
  }

  void remove(size_t index) {
    if (index < data_.size()) data_.erase(index);
  }
  void remove(size_t index, size_t count) {
    if (index < data_.size()) data_.erase(index, count);
  }

  long toInt() const { return std::strtol(data_.c_str(), nullptr, 10); }
  float toFloat() const { return std::strtof(data_.c_str(), nullptr); }
  double toDouble() const { return std::strtod(data_.c_str(), nullptr); }

  bool operator==(const String& rhs) const { return data_ == rhs.data_; }
  bool operator==(const char* rhs) const { return equals(rhs); }
  bool operator!=(const String& rhs) const { return data_ != rhs.data_; }
  bool operator!=(const char* rhs) const { return !equals(rhs); }
  bool operator<(const String& rhs) const { return data_ < rhs.data_; }

  const std::string& stdString() const { return data_; }

 private:
  static std::string formatInt(long long v, int base) {
    char buf[64];
    if (base == 16) {
      std::snprintf(buf, sizeof(buf), "%llx", static_cast<unsigned long long>(v));
    } else {
      std::snprintf(buf, sizeof(buf), "%lld", v);
    }
    return buf;
  }
  static std::string formatUint(unsigned long long v, int base) {
    char buf[64];
    if (base == 16) {
      std::snprintf(buf, sizeof(buf), "%llx", v);
    } else {
      std::snprintf(buf, sizeof(buf), "%llu", v);
    }
    return buf;
  }
  static std::string formatFloat(double v, unsigned int decimals) {
    char fmt[16];
    std::snprintf(fmt, sizeof(fmt), "%%.%uf", decimals);
    char buf[64];
    std::snprintf(buf, sizeof(buf), fmt, v);
    return buf;
  }

  std::string data_;
};

inline String operator+(const String& lhs, const String& rhs) {
  String out(lhs);
  out += rhs;
  return out;
}
inline String operator+(const String& lhs, const char* rhs) {
  String out(lhs);
  out += rhs;
  return out;
}
inline String operator+(const char* lhs, const String& rhs) {
  String out(lhs);
  out += rhs;
  return out;
}
inline String operator+(const String& lhs, char rhs) {
  String out(lhs);
  out += rhs;
  return out;
}
inline bool operator==(const char* lhs, const String& rhs) { return rhs == lhs; }
inline bool operator!=(const char* lhs, const String& rhs) { return rhs != lhs; }

class Print {
 public:
  virtual ~Print() = default;
  virtual size_t write(uint8_t b) = 0;
  virtual size_t write(const uint8_t* buf, size_t size) = 0;
};

class LinuxSerial {
 public:
  void begin(unsigned long) {}
  void setTxBufferSize(size_t) {}
  void flush() { std::fflush(stdout); }

  size_t printf(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const int n = std::vprintf(fmt, args);
    va_end(args);
    return n > 0 ? static_cast<size_t>(n) : 0;
  }
  size_t print(const char* s) { return s ? static_cast<size_t>(std::fputs(s, stdout) >= 0 ? std::strlen(s) : 0) : 0; }
  size_t print(const String& s) { return print(s.c_str()); }
  size_t print(int v) { return printf("%d", v); }
  size_t print(unsigned int v) { return printf("%u", v); }
  size_t print(long v) { return printf("%ld", v); }
  size_t print(unsigned long v) { return printf("%lu", v); }
  size_t println() { return print("\n"); }
  size_t println(const char* s) { return printf("%s\n", s ? s : ""); }
  size_t println(const String& s) { return printf("%s\n", s.c_str()); }
  size_t println(int v) { return printf("%d\n", v); }
  size_t println(unsigned int v) { return printf("%u\n", v); }
};

extern LinuxSerial Serial;

uint32_t millis();
uint64_t micros();
void delay(uint32_t ms);
void delayMicroseconds(uint32_t us);
void yield();

inline bool getLocalTime(struct tm* info, uint32_t = 5000) {
  if (!info) return false;
  const std::time_t now = std::time(nullptr);
  return localtime_r(&now, info) != nullptr;
}

class LinuxEspClass {
 public:
  uint32_t getFreeHeap() const { return 64U * 1024U * 1024U; }
  uint32_t getHeapSize() const { return 128U * 1024U * 1024U; }
  uint32_t getMinFreeHeap() const { return 32U * 1024U * 1024U; }
  uint32_t getMaxAllocHeap() const { return 32U * 1024U * 1024U; }
  uint32_t getFreePsram() const { return 0; }
  uint32_t getPsramSize() const { return 0; }
  uint32_t getCpuFreqMHz() const { return 1000; }
  uint32_t getSketchSize() const { return 0; }
  uint32_t getFreeSketchSpace() const { return 0; }
  const char* getChipModel() const { return "Linux-RPZ"; }
  void restart() const {}
};

extern LinuxEspClass ESP;

inline bool isDigit(int c) {
  return std::isdigit(static_cast<unsigned char>(c)) != 0;
}
