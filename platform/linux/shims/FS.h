#pragma once

#include <Arduino.h>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#ifndef FILE_READ
#define FILE_READ "r"
#endif
#ifndef FILE_WRITE
#define FILE_WRITE "w"
#endif
#ifndef FILE_APPEND
#define FILE_APPEND "a"
#endif

namespace fs {

enum SeekMode {
  SeekSet = 0,
  SeekCur = 1,
  SeekEnd = 2,
};

class File {
 public:
  File() = default;
  File(std::string rel_path, std::string full_path, FILE* fp, bool is_dir);
  File(File&& other) noexcept;
  File& operator=(File&& other) noexcept;
  File(const File&) = delete;
  File& operator=(const File&) = delete;
  ~File();

  explicit operator bool() const { return is_dir_ || fp_ != nullptr; }

  void close();
  bool isDirectory() const { return is_dir_; }
  const char* name() const { return name_.c_str(); }
  const char* path() const { return rel_path_.c_str(); }

  size_t size() const;
  size_t position() const;
  int available() const;
  bool seek(uint32_t pos, SeekMode mode = SeekSet);

  int read();
  size_t read(uint8_t* buf, size_t len);
  size_t readBytes(char* buf, size_t len) {
    return read(reinterpret_cast<uint8_t*>(buf), len);
  }
  String readString();
  String readStringUntil(char terminator);

  size_t write(uint8_t b);
  size_t write(const uint8_t* buf, size_t len);
  size_t print(const char* s);
  size_t print(const String& s) { return print(s.c_str()); }
  size_t println(const char* s);
  size_t println(const String& s) { return println(s.c_str()); }
  void flush();

  File openNextFile(const char* mode = FILE_READ);

 private:
  std::string rel_path_;
  std::string name_;
  std::string full_path_;
  FILE* fp_ = nullptr;
  bool is_dir_ = false;
  std::vector<std::string> dir_entries_;
  size_t dir_index_ = 0;
};

class FS {
 public:
  explicit FS(std::string root_dir = "");

  void setRootDir(const std::string& root_dir);
  const std::string& rootDir() const { return root_dir_; }

  bool begin(bool format_if_failed = false);
  File open(const char* path, const char* mode = FILE_READ, bool create = false);
  File open(const String& path, const char* mode = FILE_READ, bool create = false) {
    return open(path.c_str(), mode, create);
  }
  bool exists(const char* path);
  bool exists(const String& path) { return exists(path.c_str()); }
  bool remove(const char* path);
  bool remove(const String& path) { return remove(path.c_str()); }
  bool rename(const char* from, const char* to);
  bool rename(const String& from, const String& to) { return rename(from.c_str(), to.c_str()); }
  bool mkdir(const char* path);
  bool mkdir(const String& path) { return mkdir(path.c_str()); }
  bool rmdir(const char* path);
  bool rmdir(const String& path) { return rmdir(path.c_str()); }

  uint64_t totalBytes() const;
  uint64_t usedBytes() const;

 private:
  std::string resolvePath(const char* path) const;
  std::string root_dir_;
};

}  // namespace fs

using fs::File;
using fs::FS;
