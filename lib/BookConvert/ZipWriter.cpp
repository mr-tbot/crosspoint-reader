#include "ZipWriter.h"

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <MinizConfig.h>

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
  out = makeUniqueNoThrow<HalFile>();
  if (!out || !Storage.openFileForWrite("ZIPW", path, *out)) {
    LOG_ERR("ZIPW", "open for write failed: %s", path);
    out.reset();
    return false;
  }
  offset = 0;
  entries = GrowArray<Entry>();
  failed = false;
  oom = false;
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

bool ZipWriter::addFile(const char* name, const uint8_t* data, size_t len) {
  if (!out || failed) return false;
  Entry entry{};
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
  const uint32_t crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, data, len);
  const uint32_t headerOffset = offset;
  if (!writeLocalHeader(name, crc, (uint32_t)len) || (len && out->write(data, len) != len)) {
    LOG_ERR("ZIPW", "write failed: %s", name);
    failed = true;
    return false;
  }
  offset += 30 + strlen(name) + (uint32_t)len;
  strcpy(entry.name, name);
  entry.crc = crc;
  entry.size = (uint32_t)len;
  entry.offset = headerOffset;
  if (!entries.push(entry)) {
    LOG_ERR("ZIPW", "OOM: entry %u", (unsigned)entries.size());
    failed = true;
    oom = true;
    return false;
  }
  return true;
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

bool ZipWriter::finish() {
  if (!out || failed) return false;
  if (entries.size() > UINT16_MAX) {
    LOG_ERR("ZIPW", "too many entries for a ZIP without ZIP64: %u", (unsigned)entries.size());
    return false;
  }
  const uint32_t cdStart = offset;
  for (size_t i = 0; i < entries.size(); i++) {
    const Entry& e = entries[i];
    const size_t nameLen = strlen(e.name);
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
