#pragma once

// Minimal ZIP writer with stored entries only, for the converters' EPUBs.
// begin() -> addEpubSkeleton() -> addFile() or beginEntry()/writeEntry()/endEntry()... ->
// finish(). Destroying it closes the file; without finish() there is no central directory.
// A failed write is sticky: every later call, finish() included, fails too, so a damaged
// archive is never completed.

#include <cstddef>
#include <cstdint>
#include <memory>

#include "ChunkList.h"
#include "ConvertResult.h"

class HalFile;

class ZipWriter {
 public:
  ZipWriter();
  ~ZipWriter();

  bool begin(const char* path);
  bool addFile(const char* name, const uint8_t* data, size_t len);
  // An entry written in pieces, for data not held whole. The local header goes out with the
  // CRC and size zero and endEntry() writes them into it, so the archive is byte for byte the
  // one addFile() makes from the same data (no data descriptor).
  bool beginEntry(const char* name);
  bool writeEntry(const uint8_t* data, size_t len);
  bool endEntry();
  // "mimetype" (first, stored, as EPUB requires) and META-INF/container.xml
  // pointing at OEBPS/content.opf.
  bool addEpubSkeleton();
  // Writes the central directory, reporting progress at `percent` every PROGRESS_IO_BYTES.
  bool finish(const ConvertProgress& progress = ConvertProgress{}, int percent = 99);
  // Whether the failure was memory (file handle, entry list) rather than the card.
  bool outOfMemory() const { return oom; }
  // Whether finish() stopped because the progress callback asked to.
  bool cancelled() const { return stopped; }

 private:
  struct Entry {
    uint32_t crc;
    uint32_t size;
    uint32_t offset;
    char name[40];  // the converters' names are under 32 characters
  };
  static constexpr size_t ENTRY_FIXED = 12;  // crc, size and offset

  bool writeLocalHeader(const char* name, uint32_t crc, uint32_t size);
  bool startEntry(const char* name, size_t len, Entry& entry);
  bool pushEntry(const Entry& entry);

  std::unique_ptr<HalFile> out;
  ChunkList entries;  // Entry records without their name padding, in archive order
  Entry pending{};    // the entry between beginEntry() and endEntry()
  uint32_t offset = 0;
  // A short write moves the file position past `offset`; nothing written after it would be
  // where the central directory says.
  bool failed = false;
  bool oom = false;
  bool stopped = false;
};
