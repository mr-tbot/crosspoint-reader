#include "ZipWriter.h"

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <MinizConfig.h>

#include <cstddef>
#include <cstring>
#include <memory>

namespace {
void le16(uint8_t* p, uint16_t v) {
  p[0] = v & 0xFF;
  p[1] = (v >> 8) & 0xFF;
}
void le32(uint8_t* p, uint32_t v) {
  p[0] = v & 0xFF;
  p[1] = (v >> 8) & 0xFF;
  p[2] = (v >> 16) & 0xFF;
  p[3] = (v >> 24) & 0xFF;
}
// Fixed DOS timestamp (2026-01-01 00:00) — SD has no reliable clock and EPUB
// consumers ignore it.
constexpr uint16_t DOS_TIME = 0;
constexpr uint16_t DOS_DATE = ((2026 - 1980) << 9) | (1 << 5) | 1;
}  // namespace

ZipWriter::ZipWriter() = default;
ZipWriter::~ZipWriter() = default;

bool ZipWriter::begin(const char* path) {
  offset = 0;
  entries.clear();
  failed = false;
  oom = false;
  stopped = false;
  out = makeUniqueNoThrow<HalFile>();
  if (!out) {
    LOG_ERR("ZIPW", "OOM: file handle");
    oom = true;
    return false;
  }
  if (!Storage.openFileForWrite("ZIPW", path, *out)) {
    LOG_ERR("ZIPW", "open for write failed: %s", path);
    out.reset();
    return false;
  }
  return true;
}

bool ZipWriter::writeLocalHeader(const char* name, uint32_t crc, uint32_t size) {
  const size_t nameLen = strlen(name);
  uint8_t h[30];
  le32(h + 0, 0x04034b50);
  le16(h + 4, 20);  // version needed
  le16(h + 6, 0);   // flags
  le16(h + 8, 0);   // method: stored
  le16(h + 10, DOS_TIME);
  le16(h + 12, DOS_DATE);
  le32(h + 14, crc);
  le32(h + 18, size);  // compressed
  le32(h + 22, size);  // uncompressed
  le16(h + 26, (uint16_t)nameLen);
  le16(h + 28, 0);  // extra len
  if (out->write(h, sizeof(h)) != sizeof(h)) return false;
  if (out->write(name, nameLen) != nameLen) return false;
  return true;
}

// Checks the name and the 4 GB limit for an entry of len bytes and fills in its name and offset.
bool ZipWriter::startEntry(const char* name, const size_t len, Entry& entry) {
  if (!out || failed) return false;
  entry = Entry{};
  if (strlen(name) >= sizeof(entry.name)) {
    LOG_ERR("ZIPW", "entry name too long: %s", name);
    failed = true;
    return false;
  }
  // 32-bit sizes and offsets: no ZIP64 (FAT32 caps files at 4 GB anyway).
  if (static_cast<uint64_t>(offset) + len + 30 + strlen(name) > UINT32_MAX) {
    LOG_ERR("ZIPW", "archive would exceed 4 GB: %s", name);
    failed = true;
    return false;
  }
  strcpy(entry.name, name);
  entry.offset = offset;
  return true;
}

// Stored as the three numbers, then the name with its NUL: names are mostly far shorter than
// Entry::name.
bool ZipWriter::pushEntry(const Entry& entry) {
  uint8_t record[ENTRY_FIXED + sizeof(entry.name)];
  static_assert(offsetof(Entry, name) == ENTRY_FIXED);
  memcpy(record, &entry, ENTRY_FIXED);
  const size_t nameBytes = strlen(entry.name) + 1;
  memcpy(record + ENTRY_FIXED, entry.name, nameBytes);
  if (!entries.append(record, ENTRY_FIXED + nameBytes)) {
    LOG_ERR("ZIPW", "OOM: entry %u", (unsigned)entries.size());
    failed = true;
    oom = true;
    return false;
  }
  return true;
}

bool ZipWriter::addFile(const char* name, const uint8_t* data, size_t len) {
  Entry entry;
  if (!startEntry(name, len, entry)) return false;
  entry.crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, data, len);
  entry.size = (uint32_t)len;
  if (!writeLocalHeader(name, entry.crc, entry.size) || (len && out->write(data, len) != len)) {
    LOG_ERR("ZIPW", "write failed: %s", name);
    failed = true;
    return false;
  }
  offset += 30 + strlen(name) + (uint32_t)len;
  return pushEntry(entry);
}

bool ZipWriter::beginEntry(const char* name) {
  if (!startEntry(name, 0, pending)) return false;
  pending.crc = MZ_CRC32_INIT;
  if (!writeLocalHeader(name, 0, 0)) {
    LOG_ERR("ZIPW", "write failed: %s", name);
    failed = true;
    return false;
  }
  offset += 30 + strlen(name);
  return true;
}

bool ZipWriter::writeEntry(const uint8_t* data, const size_t len) {
  if (!out || failed) return false;
  if (static_cast<uint64_t>(offset) + len > UINT32_MAX) {
    LOG_ERR("ZIPW", "archive would exceed 4 GB: %s", pending.name);
    failed = true;
    return false;
  }
  if (len && out->write(data, len) != len) {
    LOG_ERR("ZIPW", "write failed: %s", pending.name);
    failed = true;
    return false;
  }
  pending.crc = (uint32_t)mz_crc32(pending.crc, data, len);
  pending.size += (uint32_t)len;
  offset += (uint32_t)len;
  return true;
}

bool ZipWriter::endEntry() {
  if (!out || failed) return false;
  // CRC, compressed and uncompressed size sit at offset 14 of the local header.
  uint8_t sizes[12];
  le32(sizes, pending.crc);
  le32(sizes + 4, pending.size);
  le32(sizes + 8, pending.size);
  if (!out->seek(pending.offset + 14) || out->write(sizes, sizeof(sizes)) != sizeof(sizes) || !out->seek(offset)) {
    LOG_ERR("ZIPW", "write failed: %s", pending.name);
    failed = true;
    return false;
  }
  return pushEntry(pending);
}

bool ZipWriter::addEpubSkeleton() {
  static constexpr char MIMETYPE[] = "application/epub+zip";
  static constexpr char CONTAINER[] =
      "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
      "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
      "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/>"
      "</rootfiles>\n</container>\n";
  return addFile("mimetype", reinterpret_cast<const uint8_t*>(MIMETYPE), sizeof(MIMETYPE) - 1) &&
         addFile("META-INF/container.xml", reinterpret_cast<const uint8_t*>(CONTAINER), sizeof(CONTAINER) - 1);
}

bool ZipWriter::finish(const ConvertProgress& progress, const int percent) {
  if (!out || failed) return false;
  if (entries.size() > UINT16_MAX) {
    LOG_ERR("ZIPW", "too many entries for a ZIP without ZIP64: %u", (unsigned)entries.size());
    return false;
  }
  const uint32_t cdStart = offset;
  uint32_t reportedAt = offset;
  ChunkList::Reader reader(entries);
  for (const uint8_t* rec; (rec = reader.peek()) != nullptr;) {
    Entry e;
    memcpy(&e, rec, ENTRY_FIXED);
    const size_t nameLen = strlen(reinterpret_cast<const char*>(rec + ENTRY_FIXED));
    memcpy(e.name, rec + ENTRY_FIXED, nameLen + 1);
    reader.skip(ENTRY_FIXED + nameLen + 1);
    uint8_t h[46];
    le32(h + 0, 0x02014b50);
    le16(h + 4, 20);  // version made by
    le16(h + 6, 20);  // version needed
    le16(h + 8, 0);   // flags
    le16(h + 10, 0);  // method
    le16(h + 12, DOS_TIME);
    le16(h + 14, DOS_DATE);
    le32(h + 16, e.crc);
    le32(h + 20, e.size);
    le32(h + 24, e.size);
    le16(h + 28, (uint16_t)nameLen);
    le16(h + 30, 0);  // extra
    le16(h + 32, 0);  // comment
    le16(h + 34, 0);  // disk
    le16(h + 36, 0);  // internal attrs
    le32(h + 38, 0);  // external attrs
    le32(h + 42, e.offset);
    if (out->write(h, sizeof(h)) != sizeof(h)) return false;
    if (out->write(e.name, nameLen) != nameLen) return false;
    offset += 46 + (uint32_t)nameLen;
    // Thousands of chapters make a directory of a megabyte.
    if (offset - reportedAt >= PROGRESS_IO_BYTES) {
      reportedAt = offset;
      if (!progress.report(percent)) {
        stopped = true;
        failed = true;
        return false;
      }
    }
  }
  uint8_t eocd[22];
  le32(eocd + 0, 0x06054b50);
  le16(eocd + 4, 0);
  le16(eocd + 6, 0);
  le16(eocd + 8, (uint16_t)entries.size());
  le16(eocd + 10, (uint16_t)entries.size());
  le32(eocd + 12, offset - cdStart);
  le32(eocd + 16, cdStart);
  le16(eocd + 20, 0);
  if (out->write(eocd, sizeof(eocd)) != sizeof(eocd)) return false;
  out->flush();
  const bool closed = out->close();
  out.reset();
  return closed;
}
