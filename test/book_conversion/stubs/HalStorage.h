#pragma once

// Host stand-in for the firmware HAL: HalFile/HalStorage backed by the real
// filesystem, so converted EPUBs land on disk where a standard zip reader can open them.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

class Print {
 public:
  virtual ~Print() = default;
  virtual size_t write(uint8_t data) = 0;
  virtual size_t write(const uint8_t* data, size_t size) = 0;
};

class HalFile : public Print {
  friend class HalStorage;

 public:
  HalFile() = default;
  ~HalFile() override { close(); }
  HalFile(HalFile&& other) noexcept : fp(other.fp) { other.fp = nullptr; }
  HalFile& operator=(HalFile&& other) noexcept {
    if (this != &other) {
      close();
      fp = other.fp;
      other.fp = nullptr;
    }
    return *this;
  }
  HalFile(const HalFile&) = delete;
  HalFile& operator=(const HalFile&) = delete;

  int read(void* dst, size_t len) {
    if (!fp) return -1;
    // Optional fault injection: read call number failReadAt fails as a card error would.
    if (++readCalls == failReadAt) return -1;
    const size_t got = std::fread(dst, 1, len, fp);
    readBytes += static_cast<int64_t>(got);
    return static_cast<int>(got);
  }
  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t* data, size_t len) override {
    if (!fp) return 0;
    // Optional fault injection: write call number failWriteAt fails after writing half its
    // bytes (SdFat moves the position for the sectors it wrote, then returns 0).
    if (++writeCalls == failWriteAt) {
      std::fwrite(data, 1, len / 2, fp);
      return 0;
    }
    // Optional fault injection: a card that fills up after writeBudget more bytes.
    if (writeBudget >= 0) {
      if (static_cast<int64_t>(len) > writeBudget) len = static_cast<size_t>(writeBudget);
      writeBudget -= static_cast<int64_t>(len);
    }
    const size_t written = std::fwrite(data, 1, len, fp);
    writeBytes += static_cast<int64_t>(written);
    return written;
  }
  static inline int64_t writeBudget = -1;
  static inline int64_t readCalls = 0;
  static inline int64_t readBytes = 0;
  static inline int64_t writeCalls = 0;
  static inline int64_t writeBytes = 0;
  static inline int64_t failReadAt = -1;
  static inline int64_t failWriteAt = -1;
  size_t write(const void* data, size_t len) { return write(static_cast<const uint8_t*>(data), len); }
  bool seek(size_t pos) { return fp && std::fseek(fp, static_cast<long>(pos), SEEK_SET) == 0; }
  bool seekSet(size_t pos) { return seek(pos); }
  bool seekCur(int64_t off) { return fp && std::fseek(fp, static_cast<long>(off), SEEK_CUR) == 0; }
  size_t position() const { return fp ? static_cast<size_t>(std::ftell(fp)) : 0; }
  uint64_t fileSize64() {
    if (!fp) return 0;
    const long here = std::ftell(fp);
    std::fseek(fp, 0, SEEK_END);
    const long end = std::ftell(fp);
    std::fseek(fp, here, SEEK_SET);
    return static_cast<uint64_t>(end);
  }
  size_t fileSize() { return static_cast<size_t>(fileSize64()); }
  size_t size() { return fileSize(); }
  int available() { return fp ? static_cast<int>(fileSize64() - position()) : 0; }
  void flush() {
    if (fp) std::fflush(fp);
  }
  bool close() {
    if (!fp) return true;
    const bool ok = std::fclose(fp) == 0;
    fp = nullptr;
    return ok;
  }
  bool isOpen() const { return fp != nullptr; }
  explicit operator bool() const { return isOpen(); }

 private:
  std::FILE* fp = nullptr;
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }

  bool openFileForRead(const char*, const std::string& path, HalFile& file) { return openAs(path, "rb", file); }
  bool openFileForRead(const char* m, const char* path, HalFile& file) {
    return openFileForRead(m, std::string(path), file);
  }
  bool openFileForWrite(const char*, const std::string& path, HalFile& file) {
    // Optional fault injection: every write-open of a path containing this text fails.
    if (!failWritesContaining.empty() && path.find(failWritesContaining) != std::string::npos) return false;
    return openAs(path, "wb", file);
  }
  bool openFileForWrite(const char* m, const char* path, HalFile& file) {
    return openFileForWrite(m, std::string(path), file);
  }
  bool exists(const char* path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
  }
  bool remove(const char* path) {
    std::error_code ec;
    return std::filesystem::remove(path, ec);
  }
  bool removeDir(const char* path) {
    std::error_code ec;
    return std::filesystem::remove_all(path, ec) != static_cast<std::uintmax_t>(-1) && !ec;
  }
  bool mkdir(const char* path, bool = true) {
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    return !ec;
  }
  bool rename(const char* from, const char* to) {
    // Optional fault injection: every rename to a path containing this text fails.
    if (!failRenameContaining.empty() && std::string(to).find(failRenameContaining) != std::string::npos) return false;
    std::error_code ec;
    std::filesystem::rename(from, to, ec);
    return !ec;
  }

  std::string failWritesContaining;
  std::string failRenameContaining;

 private:
  static bool openAs(const std::string& path, const char* mode, HalFile& file) {
    file.close();
    file.fp = std::fopen(path.c_str(), mode);
    return file.fp != nullptr;
  }
};

#define Storage HalStorage::getInstance()
