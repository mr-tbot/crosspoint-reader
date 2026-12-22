#include "BookConvert.h"

#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <MinizConfig.h>

#include <cstring>

#include "mobi/MobiToEpub.h"
#include "pdf/PdfToEpub.h"

namespace {
constexpr uint32_t TAG_MAGIC = 0x56435043;  // "CPCV"
constexpr char TAG_FILE[] = "/converted.tag";
constexpr char PROGRESS_FILE[] = "/progress.bin";

struct Tag {
  uint32_t magic;
  uint32_t converter;  // format letter << 24 | converter version
  uint32_t size;
  uint32_t fingerprint;
};

bool readTag(const std::string& path, Tag& tag) {
  HalFile f;
  return Storage.openFileForRead("CONV", path, f) && f.read(&tag, sizeof(tag)) == static_cast<int>(sizeof(tag));
}

// Clears everything derived from an older conversion (metadata, CSS, sections, covers)
// but keeps the reading position. A converter change can move text between chapters,
// so the restored position is approximate until the reader settles on a page.
bool resetCacheDir(const std::string& cacheDir) {
  // Moved beside the folder while it is cleared, so a power cut cannot lose it; a copy
  // left there by an interrupted reset is picked up on the next one.
  const std::string progressPath = cacheDir + PROGRESS_FILE;
  const std::string keptPath = cacheDir + ".progress";
  if (Storage.exists(progressPath.c_str())) {
    Storage.remove(keptPath.c_str());
    if (!Storage.rename(progressPath.c_str(), keptPath.c_str()))
      LOG_ERR("CONV", "Could not keep %s", progressPath.c_str());
  }
  if (Storage.exists(cacheDir.c_str()) && !Storage.removeDir(cacheDir.c_str())) {
    LOG_ERR("CONV", "Could not clear %s", cacheDir.c_str());
    return false;
  }
  if (!Storage.mkdir(cacheDir.c_str())) {
    LOG_ERR("CONV", "Could not create %s", cacheDir.c_str());
    return false;
  }
  if (Storage.exists(keptPath.c_str()) && !Storage.rename(keptPath.c_str(), progressPath.c_str())) {
    LOG_ERR("CONV", "Could not restore %s", progressPath.c_str());
  }
  return true;
}

// CRC-32 of the size and 32 evenly spaced 8 KB windows of the file: constant cost
// (at most 256 KB read) however large the book. Files under 256 KB are covered end
// to end; in larger ones a change confined to unsampled bytes is missed, so it
// complements the cache key (path, size, modification time) rather than replacing it.
uint32_t sourceFingerprint(HalFile& file, const uint32_t size) {
  constexpr uint32_t WINDOWS = 32;
  constexpr uint32_t WINDOW_BYTES = 8192;
  uint8_t buf[256];
  uint32_t crc = static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const uint8_t*>(&size), sizeof(size)));
  const uint32_t stride = size > WINDOWS * WINDOW_BYTES ? size / WINDOWS : WINDOW_BYTES;
  for (uint32_t w = 0; w < WINDOWS; w++) {
    const uint64_t start = static_cast<uint64_t>(w) * stride;
    if (start >= size) break;
    uint32_t remaining = size - start < WINDOW_BYTES ? static_cast<uint32_t>(size - start) : WINDOW_BYTES;
    if (!file.seek(static_cast<size_t>(start))) break;
    while (remaining > 0) {
      const int got = file.read(buf, remaining < sizeof(buf) ? remaining : sizeof(buf));
      if (got <= 0) break;
      crc = static_cast<uint32_t>(mz_crc32(crc, buf, static_cast<size_t>(got)));
      remaining -= static_cast<uint32_t>(got);
    }
  }
  return crc;
}
}  // namespace

namespace bookconvert {

ConvertResult ensure(const std::string& sourcePath, const std::string& cacheDir, const std::string& epubPath,
                     const ConvertProgress& progress) {
  const bool pdf = FsHelpers::hasPdfExtension(sourcePath);
  Tag current{TAG_MAGIC, pdf ? ('P' << 24 | PdfToEpub::VERSION) : ('M' << 24 | MobiToEpub::VERSION), 0, 0};
  {
    HalFile source;
    if (!Storage.openFileForRead("CONV", sourcePath, source)) return ConvertResult::Unsupported;
    const uint64_t size = source.fileSize64();
    if (size == 0 || size > UINT32_MAX) {
      LOG_ERR("CONV", "Unsupported book size %llu: %s", static_cast<unsigned long long>(size), sourcePath.c_str());
      return ConvertResult::Unsupported;
    }
    current.size = static_cast<uint32_t>(size);
    current.fingerprint = sourceFingerprint(source, current.size);
  }

  const std::string tagPath = cacheDir + TAG_FILE;
  Tag cached{};
  if (readTag(tagPath, cached) && memcmp(&cached, &current, sizeof(current)) == 0 && Storage.exists(epubPath.c_str())) {
    return ConvertResult::Ok;
  }

  LOG_INF("CONV", "Converting %s", sourcePath.c_str());
  if (!progress.report(0)) return ConvertResult::Cancelled;
  if (!resetCacheDir(cacheDir)) return ConvertResult::WriteFailed;

  // Written under a temporary name so an interrupted conversion never looks finished.
  const std::string tmpPath = epubPath + ".tmp";
  ConvertResult result = pdf ? PdfToEpub::convert(sourcePath, tmpPath, current.fingerprint, progress)
                             : MobiToEpub::convert(sourcePath, tmpPath, current.fingerprint, progress);
  if (result == ConvertResult::Ok && !Storage.rename(tmpPath.c_str(), epubPath.c_str())) {
    LOG_ERR("CONV", "Could not rename %s", tmpPath.c_str());
    result = ConvertResult::WriteFailed;
  }
  if (result != ConvertResult::Ok) {
    Storage.remove(tmpPath.c_str());
    return result;
  }

  HalFile tag;
  if (!Storage.openFileForWrite("CONV", tagPath, tag) ||
      tag.write(reinterpret_cast<const uint8_t*>(&current), sizeof(current)) != sizeof(current)) {
    // The book opens now; the next open converts it again.
    LOG_ERR("CONV", "Could not write %s", tagPath.c_str());
  }
  progress.report(100);
  return ConvertResult::Ok;
}

}  // namespace bookconvert
