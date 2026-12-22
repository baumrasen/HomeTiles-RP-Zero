#include <Arduino.h>
#include <FS.h>
#include <Preferences.h>
#include <esp_system.h>

#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <random>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

LinuxSerial Serial;
LinuxEspClass ESP;

namespace {
const auto kBootTime = std::chrono::steady_clock::now();
std::string g_nvs_base_dir = "/tmp/hometiles/nvs";

constexpr uint32_t kNvsMagic = 0x48544E56U;  // "HTNV"
constexpr uint16_t kNvsVersion = 1;

void fsyncFilePath(const std::string& path) {
  const int fd = ::open(path.c_str(), O_RDONLY);
  if (fd >= 0) {
    (void)::fsync(fd);
    ::close(fd);
  }
}

void fsyncParentDir(const std::filesystem::path& p) {
  if (!p.has_parent_path()) return;
  const int dfd = ::open(p.parent_path().c_str(), O_RDONLY | O_DIRECTORY);
  if (dfd >= 0) {
    (void)::fsync(dfd);
    ::close(dfd);
  }
}
}  // namespace

uint32_t millis() {
  const auto now = std::chrono::steady_clock::now();
  return static_cast<uint32_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(now - kBootTime).count());
}

uint64_t micros() {
  const auto now = std::chrono::steady_clock::now();
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(now - kBootTime).count());
}

void delay(uint32_t ms) {
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

void delayMicroseconds(uint32_t us) {
  std::this_thread::sleep_for(std::chrono::microseconds(us));
}

void yield() {
  std::this_thread::yield();
}

uint32_t esp_random() {
  static std::random_device rd;
  return rd();
}

void esp_fill_random(void* buf, size_t len) {
  if (!buf || len == 0) return;
  auto* p = static_cast<uint8_t*>(buf);
  static std::random_device rd;
  size_t i = 0;
  while (i < len) {
    const uint32_t r = rd();
    const size_t chunk = std::min<size_t>(sizeof(r), len - i);
    std::memcpy(p + i, &r, chunk);
    i += chunk;
  }
}

// ============================================================================
// fs::File and fs::FS
// ============================================================================

namespace fs {

File::File(std::string rel_path, std::string full_path, FILE* fp, bool is_dir)
    : rel_path_(std::move(rel_path)),
      full_path_(std::move(full_path)),
      fp_(fp),
      is_dir_(is_dir) {
  const size_t slash = rel_path_.find_last_of('/');
  name_ = (slash == std::string::npos) ? rel_path_ : rel_path_.substr(slash + 1);
  if (is_dir_) {
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(full_path_, ec)) {
      dir_entries_.push_back(entry.path().filename().string());
    }
  }
}

File::File(File&& other) noexcept
    : rel_path_(std::move(other.rel_path_)),
      name_(std::move(other.name_)),
      full_path_(std::move(other.full_path_)),
      fp_(other.fp_),
      is_dir_(other.is_dir_),
      dir_entries_(std::move(other.dir_entries_)),
      dir_index_(other.dir_index_) {
  other.fp_ = nullptr;
  other.is_dir_ = false;
  other.dir_index_ = 0;
}

File& File::operator=(File&& other) noexcept {
  if (this != &other) {
    close();
    rel_path_ = std::move(other.rel_path_);
    name_ = std::move(other.name_);
    full_path_ = std::move(other.full_path_);
    fp_ = other.fp_;
    is_dir_ = other.is_dir_;
    dir_entries_ = std::move(other.dir_entries_);
    dir_index_ = other.dir_index_;
    other.fp_ = nullptr;
    other.is_dir_ = false;
    other.dir_index_ = 0;
  }
  return *this;
}

File::~File() {
  close();
}

void File::close() {
  if (fp_) {
    const int fd = ::fileno(fp_);
    const int flags = (fd >= 0) ? ::fcntl(fd, F_GETFL) : -1;
    if (flags >= 0 && ((flags & O_ACCMODE) == O_WRONLY || (flags & O_ACCMODE) == O_RDWR)) {
      std::fflush(fp_);
      (void)::fsync(fd);
    }
    std::fclose(fp_);
    fp_ = nullptr;
  }
  is_dir_ = false;
  dir_entries_.clear();
  dir_index_ = 0;
}

size_t File::size() const {
  if (!fp_) return 0;
  struct stat st {};
  if (::fstat(::fileno(fp_), &st) != 0) return 0;
  return st.st_size > 0 ? static_cast<size_t>(st.st_size) : 0;
}

size_t File::position() const {
  if (!fp_) return 0;
  const long pos = std::ftell(fp_);
  return pos > 0 ? static_cast<size_t>(pos) : 0;
}

int File::available() const {
  if (!fp_) return 0;
  const size_t sz = size();
  const size_t pos = position();
  return sz > pos ? static_cast<int>(sz - pos) : 0;
}

bool File::seek(uint32_t pos, SeekMode mode) {
  if (!fp_) return false;
  int whence = SEEK_SET;
  if (mode == SeekCur) whence = SEEK_CUR;
  else if (mode == SeekEnd) whence = SEEK_END;
  return std::fseek(fp_, static_cast<long>(pos), whence) == 0;
}

int File::read() {
  if (!fp_) return -1;
  return std::fgetc(fp_);
}

size_t File::read(uint8_t* buf, size_t len) {
  if (!fp_ || !buf || len == 0) return 0;
  return std::fread(buf, 1, len, fp_);
}

String File::readString() {
  if (!fp_) return String();
  const int avail = available();
  if (avail <= 0) return String();
  std::string out(static_cast<size_t>(avail), '\0');
  const size_t n = std::fread(out.data(), 1, out.size(), fp_);
  out.resize(n);
  return String(std::move(out));
}

String File::readStringUntil(char terminator) {
  if (!fp_) return String();
  std::string out;
  int c = 0;
  while ((c = std::fgetc(fp_)) != EOF) {
    if (static_cast<char>(c) == terminator) break;
    out.push_back(static_cast<char>(c));
  }
  return String(std::move(out));
}

size_t File::write(uint8_t b) {
  if (!fp_) return 0;
  return std::fwrite(&b, 1, 1, fp_);
}

size_t File::write(const uint8_t* buf, size_t len) {
  if (!fp_ || !buf || len == 0) return 0;
  return std::fwrite(buf, 1, len, fp_);
}

size_t File::print(const char* s) {
  if (!fp_ || !s) return 0;
  const size_t len = std::strlen(s);
  return std::fwrite(s, 1, len, fp_);
}

size_t File::println(const char* s) {
  size_t n = print(s);
  n += write('\n');
  return n;
}

void File::flush() {
  if (fp_) std::fflush(fp_);
}

File File::openNextFile(const char* mode) {
  if (!is_dir_ || dir_index_ >= dir_entries_.size()) {
    return File();
  }
  const std::string child_name = dir_entries_[dir_index_++];
  std::string child_rel = rel_path_;
  if (child_rel.empty() || child_rel.back() != '/') child_rel.push_back('/');
  child_rel += child_name;

  std::string child_full = full_path_;
  if (child_full.empty() || child_full.back() != '/') child_full.push_back('/');
  child_full += child_name;

  std::error_code ec;
  if (std::filesystem::is_directory(child_full, ec)) {
    return File(child_rel, child_full, nullptr, true);
  }
  const std::string m = std::string(mode ? mode : FILE_READ) + "b";
  FILE* f = std::fopen(child_full.c_str(), m.c_str());
  if (!f) return File();
  return File(child_rel, child_full, f, false);
}

FS::FS(std::string root_dir) : root_dir_(std::move(root_dir)) {}

void FS::setRootDir(const std::string& root_dir) {
  root_dir_ = root_dir;
}

bool FS::begin(bool) {
  if (root_dir_.empty()) return false;
  std::error_code ec;
  std::filesystem::create_directories(root_dir_, ec);
  return !ec;
}

std::string FS::resolvePath(const char* path) const {
  std::string rel = path ? path : "";
  while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
  if (rel.empty()) return root_dir_;
  return root_dir_ + "/" + rel;
}

File FS::open(const char* path, const char* mode, bool create) {
  const std::string full = resolvePath(path);
  const std::string rel = (path && path[0] == '/') ? std::string(path) : ("/" + std::string(path ? path : ""));
  const std::string mode_str = mode ? mode : FILE_READ;

  std::error_code ec;
  if (mode_str == "r" && std::filesystem::is_directory(full, ec)) {
    return File(rel, full, nullptr, true);
  }

  if (create || mode_str.find('w') != std::string::npos || mode_str.find('a') != std::string::npos) {
    const std::filesystem::path p(full);
    if (p.has_parent_path()) {
      std::filesystem::create_directories(p.parent_path(), ec);
    }
  }

  std::string stdio_mode = mode_str;
  if (stdio_mode.find('b') == std::string::npos) {
    stdio_mode.push_back('b');
  }
  FILE* fp = std::fopen(full.c_str(), stdio_mode.c_str());
  if (!fp) return File();
  return File(rel, full, fp, false);
}

bool FS::exists(const char* path) {
  std::error_code ec;
  return std::filesystem::exists(resolvePath(path), ec);
}

bool FS::remove(const char* path) {
  std::error_code ec;
  return std::filesystem::remove(resolvePath(path), ec);
}

bool FS::rename(const char* from, const char* to) {
  std::error_code ec;
  const std::string dst = resolvePath(to);
  const std::filesystem::path p(dst);
  if (p.has_parent_path()) {
    std::filesystem::create_directories(p.parent_path(), ec);
  }
  std::filesystem::rename(resolvePath(from), dst, ec);
  if (!ec) {
    fsyncParentDir(p);
  }
  return !ec;
}

bool FS::mkdir(const char* path) {
  std::error_code ec;
  return std::filesystem::create_directories(resolvePath(path), ec) ||
         std::filesystem::is_directory(resolvePath(path), ec);
}

bool FS::rmdir(const char* path) {
  std::error_code ec;
  return std::filesystem::remove(resolvePath(path), ec);
}

uint64_t FS::totalBytes() const {
  std::error_code ec;
  const auto info = std::filesystem::space(root_dir_, ec);
  return ec ? (64ULL * 1024ULL * 1024ULL) : info.capacity;
}

uint64_t FS::usedBytes() const {
  std::error_code ec;
  const auto info = std::filesystem::space(root_dir_, ec);
  return ec ? 0ULL : (info.capacity - info.available);
}

}  // namespace fs

// ============================================================================
// Preferences (Linux NVS file-backed store)
// ============================================================================

Preferences::~Preferences() {
  end();
}

void Preferences::setBaseDir(const std::string& dir) {
  g_nvs_base_dir = dir;
}

const std::string& Preferences::baseDir() {
  return g_nvs_base_dir;
}

std::string Preferences::filePath() const {
  return g_nvs_base_dir + "/" + ns_ + ".bin";
}

bool Preferences::begin(const char* name, bool readOnly, const char*) {
  end();
  if (!name || name[0] == '\0') return false;
  ns_ = name;
  read_only_ = readOnly;
  open_ = true;
  dirty_ = false;
  entries_.clear();
  loadFromDisk();
  return true;
}

void Preferences::end() {
  if (open_ && dirty_ && !read_only_) {
    flushToDisk();
  }
  open_ = false;
  dirty_ = false;
  entries_.clear();
}

bool Preferences::clear() {
  if (!open_ || read_only_) return false;
  entries_.clear();
  dirty_ = true;
  return flushToDisk();
}

bool Preferences::remove(const char* key) {
  if (!open_ || read_only_ || !key) return false;
  const bool erased = entries_.erase(key) > 0;
  if (erased) {
    dirty_ = true;
    flushToDisk();
  }
  return erased;
}

bool Preferences::isKey(const char* key) const {
  if (!open_ || !key) return false;
  return entries_.find(key) != entries_.end();
}

bool Preferences::loadFromDisk() {
  std::ifstream in(filePath(), std::ios::binary);
  if (!in.is_open()) return false;

  uint32_t magic = 0;
  uint16_t version = 0;
  uint32_t count = 0;
  in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
  in.read(reinterpret_cast<char*>(&version), sizeof(version));
  in.read(reinterpret_cast<char*>(&count), sizeof(count));
  if (!in.good() || magic != kNvsMagic || version != kNvsVersion) {
    return false;
  }

  for (uint32_t i = 0; i < count; ++i) {
    uint16_t klen = 0;
    uint32_t vlen = 0;
    in.read(reinterpret_cast<char*>(&klen), sizeof(klen));
    in.read(reinterpret_cast<char*>(&vlen), sizeof(vlen));
    if (!in.good() || klen == 0 || vlen > 65536U) return false;
    std::string key(klen, '\0');
    std::vector<uint8_t> val(vlen);
    in.read(key.data(), klen);
    if (vlen > 0) in.read(reinterpret_cast<char*>(val.data()), vlen);
    if (!in.good()) return false;
    entries_[std::move(key)] = std::move(val);
  }
  return true;
}

bool Preferences::flushToDisk() {
  if (!open_ || read_only_) return false;
  std::error_code ec;
  std::filesystem::create_directories(g_nvs_base_dir, ec);
  if (ec) return false;

  const std::string final_path = filePath();
  const std::string tmp_path = final_path + ".tmp";
  std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
  if (!out.is_open()) return false;

  const uint32_t count = static_cast<uint32_t>(entries_.size());
  out.write(reinterpret_cast<const char*>(&kNvsMagic), sizeof(kNvsMagic));
  out.write(reinterpret_cast<const char*>(&kNvsVersion), sizeof(kNvsVersion));
  out.write(reinterpret_cast<const char*>(&count), sizeof(count));
  for (const auto& kv : entries_) {
    const uint16_t klen = static_cast<uint16_t>(kv.first.size());
    const uint32_t vlen = static_cast<uint32_t>(kv.second.size());
    out.write(reinterpret_cast<const char*>(&klen), sizeof(klen));
    out.write(reinterpret_cast<const char*>(&vlen), sizeof(vlen));
    out.write(kv.first.data(), klen);
    if (vlen > 0) {
      out.write(reinterpret_cast<const char*>(kv.second.data()), vlen);
    }
  }
  out.flush();
  const bool ok = out.good();
  out.close();
  if (!ok) return false;

  fsyncFilePath(tmp_path);
  std::filesystem::rename(tmp_path, final_path, ec);
  if (ec) return false;
  fsyncParentDir(final_path);
  dirty_ = false;
  return true;
}

size_t Preferences::putBytes(const char* key, const void* value, size_t len) {
  if (!open_ || read_only_ || !key) return 0;
  std::vector<uint8_t> buf(len);
  if (len > 0 && value) {
    std::memcpy(buf.data(), value, len);
  }
  entries_[key] = std::move(buf);
  dirty_ = true;
  return len;
}

size_t Preferences::putChar(const char* key, int8_t value) { return putBytes(key, &value, sizeof(value)); }
size_t Preferences::putUChar(const char* key, uint8_t value) { return putBytes(key, &value, sizeof(value)); }
size_t Preferences::putShort(const char* key, int16_t value) { return putBytes(key, &value, sizeof(value)); }
size_t Preferences::putUShort(const char* key, uint16_t value) { return putBytes(key, &value, sizeof(value)); }
size_t Preferences::putInt(const char* key, int32_t value) { return putBytes(key, &value, sizeof(value)); }
size_t Preferences::putUInt(const char* key, uint32_t value) { return putBytes(key, &value, sizeof(value)); }
size_t Preferences::putLong64(const char* key, int64_t value) { return putBytes(key, &value, sizeof(value)); }
size_t Preferences::putULong64(const char* key, uint64_t value) { return putBytes(key, &value, sizeof(value)); }
size_t Preferences::putFloat(const char* key, float value) { return putBytes(key, &value, sizeof(value)); }
size_t Preferences::putDouble(const char* key, double value) { return putBytes(key, &value, sizeof(value)); }
size_t Preferences::putBool(const char* key, bool value) {
  const uint8_t b = value ? 1 : 0;
  return putBytes(key, &b, sizeof(b));
}
size_t Preferences::putString(const char* key, const char* value) {
  const char* s = value ? value : "";
  return putBytes(key, s, std::strlen(s));
}

size_t Preferences::getBytesLength(const char* key) const {
  if (!open_ || !key) return 0;
  const auto it = entries_.find(key);
  return it == entries_.end() ? 0 : it->second.size();
}

size_t Preferences::getBytes(const char* key, void* buf, size_t maxLen) const {
  if (!open_ || !key || !buf || maxLen == 0) return 0;
  const auto it = entries_.find(key);
  if (it == entries_.end()) return 0;
  const size_t n = std::min(maxLen, it->second.size());
  if (n > 0) std::memcpy(buf, it->second.data(), n);
  return n;
}

template <typename T>
static T getPod(const Preferences& p, const char* key, T def) {
  T out = def;
  if (p.getBytesLength(key) == sizeof(T)) {
    p.getBytes(key, &out, sizeof(T));
  }
  return out;
}

int8_t Preferences::getChar(const char* key, int8_t d) const { return getPod(*this, key, d); }
uint8_t Preferences::getUChar(const char* key, uint8_t d) const { return getPod(*this, key, d); }
int16_t Preferences::getShort(const char* key, int16_t d) const { return getPod(*this, key, d); }
uint16_t Preferences::getUShort(const char* key, uint16_t d) const { return getPod(*this, key, d); }
int32_t Preferences::getInt(const char* key, int32_t d) const { return getPod(*this, key, d); }
uint32_t Preferences::getUInt(const char* key, uint32_t d) const { return getPod(*this, key, d); }
int64_t Preferences::getLong64(const char* key, int64_t d) const { return getPod(*this, key, d); }
uint64_t Preferences::getULong64(const char* key, uint64_t d) const { return getPod(*this, key, d); }
float Preferences::getFloat(const char* key, float d) const { return getPod(*this, key, d); }
double Preferences::getDouble(const char* key, double d) const { return getPod(*this, key, d); }
bool Preferences::getBool(const char* key, bool d) const {
  if (getBytesLength(key) != 1) return d;
  uint8_t b = 0;
  getBytes(key, &b, 1);
  return b != 0;
}

size_t Preferences::getString(const char* key, char* value, size_t maxLen) const {
  if (!value || maxLen == 0) return 0;
  const auto it = entries_.find(key ? key : "");
  if (it == entries_.end()) {
    value[0] = '\0';
    return 0;
  }
  const size_t n = std::min(maxLen - 1, it->second.size());
  if (n > 0) std::memcpy(value, it->second.data(), n);
  value[n] = '\0';
  return n;
}

String Preferences::getString(const char* key, const String& defaultValue) const {
  if (!open_ || !key) return defaultValue;
  const auto it = entries_.find(key);
  if (it == entries_.end()) return defaultValue;
  return String(std::string(reinterpret_cast<const char*>(it->second.data()), it->second.size()));
}
