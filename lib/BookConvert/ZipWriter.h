#pragma once

// Minimal ZIP writer with stored entries only, for the converters' EPUBs.
// begin() -> addEpubSkeleton() -> addFile()... -> finish(). Destroying it closes the
// file; without finish() there is no central directory. A failed write is sticky: every
// later call, finish() included, fails too, so a damaged archive is never completed.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class HalFile;

class ZipWriter {
 public:
  ZipWriter();
  ~ZipWriter();

  bool begin(const char* path);
  bool addFile(const char* name, const uint8_t* data, size_t len);
  // "mimetype" (first, stored, as EPUB requires) and META-INF/container.xml
  // pointing at OEBPS/content.opf.
  bool addEpubSkeleton();
  bool finish();

 private:
  struct Entry {
    std::string name;
    uint32_t crc;
    uint32_t size;
    uint32_t offset;
  };

  bool writeLocalHeader(const char* name, uint32_t crc, uint32_t size);

  std::unique_ptr<HalFile> out;
  std::vector<Entry> entries;
  uint32_t offset = 0;
  // A short write moves the file position past `offset`; nothing written after it would be
  // where the central directory says.
  bool failed = false;
};
