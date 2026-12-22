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
// Beside the cache folder, not in it: progress.bin waits here while the folder is cleared.
constexpr char KEPT_PROGRESS_SUFFIX[] = ".progress";

struct Tag {
  uint32_t magic;
  uint32_t converter;  // format letter << 24 | converter version
  uint32_t size;
  uint32_t fingerprint;
  uint32_t chapters;  // spine items of the EPUB; not part of the identity
};

bool readTag(const std::string& path, Tag& tag) {
  HalFile f;
  return Storage.openFileForRead("CONV", path, f) && f.read(&tag, sizeof(tag)) == static_cast<int>(sizeof(tag)) &&
         tag.magic == TAG_MAGIC;
}

// A position kept beside the folder by a reset that did not finish goes back in, unless
// the folder already has one.
void restoreKeptProgress(const std::string& cacheDir) {
  const std::string keptPath = cacheDir + KEPT_PROGRESS_SUFFIX;
  if (!Storage.exists(keptPath.c_str()) || !Storage.exists(cacheDir.c_str())) return;
  const std::string progressPath = cacheDir + PROGRESS_FILE;
  if (Storage.exists(progressPath.c_str()) || !Storage.rename(keptPath.c_str(), progressPath.c_str())) {
    Storage.remove(keptPath.c_str());
  }
}

// Clears everything derived from an older conversion (metadata, CSS, sections, covers).
// The reading position stays only when the source is the same file and just the
// converter changed (keepProgress); a different book at the same path starts over.
bool resetCacheDir(const std::string& cacheDir, const bool keepProgress) {
  // Moved beside the folder while it is cleared, so a power cut cannot lose it; a copy
  // left there by an interrupted reset is picked up on the next one.
  const std::string progressPath = cacheDir + PROGRESS_FILE;
  const std::string keptPath = cacheDir + KEPT_PROGRESS_SUFFIX;
  if (!keepProgress) {
    Storage.remove(keptPath.c_str());
  } else if (Storage.exists(progressPath.c_str())) {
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

// A new converter can split the book into a different number of chapters. A position
// in the old split keeps its relative place: its chapter is scaled to the new count and
// it starts at that chapter's first page (page and text offset belong to the old layout).
void rescaleProgress(const std::string& cacheDir, const uint32_t oldChapters, const uint32_t newChapters) {
  if (oldChapters == newChapters || oldChapters == 0 || newChapters == 0) return;
  const std::string progressPath = cacheDir + PROGRESS_FILE;
  uint8_t data[4] = {};
  {
    HalFile f;
    if (!Storage.openFileForRead("CONV", progressPath, f)) return;
    if (f.read(data, 2) != 2) {
      f.close();
      Storage.remove(progressPath.c_str());
      return;
    }
  }
  const uint32_t spine = data[0] | (data[1] << 8);
  uint32_t scaled = static_cast<uint32_t>(static_cast<uint64_t>(spine) * newChapters / oldChapters);
  if (scaled >= newChapters) scaled = newChapters - 1;
  data[0] = scaled & 0xFF;
  data[1] = (scaled >> 8) & 0xFF;
  data[2] = data[3] = 0;
  HalFile f;
  if (!Storage.openFileForWrite("CONV", progressPath, f) || f.write(data, sizeof(data)) != sizeof(data)) {
    LOG_ERR("CONV", "Could not rescale %s", progressPath.c_str());
    f.close();
    Storage.remove(progressPath.c_str());
  }
}

// CRC-32 of the size and 32 evenly spaced 8 KB windows of the file: constant cost
// (at most 256 KB read) however large the book. Files under 256 KB are covered end
// to end; in larger ones a change confined to unsampled bytes is missed, so it
// complements the cache key (path, size, modification time) rather than replacing it.
// False on a read error: a wrong fingerprint would become the converted book's id.
bool sourceFingerprint(HalFile& file, const uint32_t size, uint32_t& crc) {
  constexpr uint32_t WINDOWS = 32;
  constexpr uint32_t WINDOW_BYTES = 8192;
  uint8_t buf[256];
  crc = static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const uint8_t*>(&size), sizeof(size)));
  const uint32_t stride = size > WINDOWS * WINDOW_BYTES ? size / WINDOWS : WINDOW_BYTES;
  for (uint32_t w = 0; w < WINDOWS; w++) {
    const uint64_t start = static_cast<uint64_t>(w) * stride;
    if (start >= size) break;
    uint32_t remaining = size - start < WINDOW_BYTES ? static_cast<uint32_t>(size - start) : WINDOW_BYTES;
    if (!file.seek(static_cast<size_t>(start))) return false;
    while (remaining > 0) {
      const uint32_t want = remaining < sizeof(buf) ? remaining : sizeof(buf);
      if (file.read(buf, want) != static_cast<int>(want)) return false;
      crc = static_cast<uint32_t>(mz_crc32(crc, buf, want));
      remaining -= want;
    }
  }
  return true;
}
}  // namespace

namespace bookconvert {

ConvertResult ensure(const std::string& sourcePath, const std::string& cacheDir, const std::string& epubPath,
                     const ConvertProgress& progress) {
  restoreKeptProgress(cacheDir);
  const bool pdf = FsHelpers::hasPdfExtension(sourcePath);
  Tag current{TAG_MAGIC, pdf ? ('P' << 24 | PdfToEpub::VERSION) : ('M' << 24 | MobiToEpub::VERSION), 0, 0, 0};
  {
    HalFile source;
    if (!Storage.openFileForRead("CONV", sourcePath, source)) return ConvertResult::Unsupported;
    const uint64_t size = source.fileSize64();
    if (size == 0 || size > UINT32_MAX) {
      LOG_ERR("CONV", "Unsupported book size %llu: %s", static_cast<unsigned long long>(size), sourcePath.c_str());
      return ConvertResult::Unsupported;
    }
    current.size = static_cast<uint32_t>(size);
    if (!sourceFingerprint(source, current.size, current.fingerprint)) {
      LOG_ERR("CONV", "Could not read %s", sourcePath.c_str());
      return ConvertResult::ReadFailed;
    }
  }

  const std::string tagPath = cacheDir + TAG_FILE;
  Tag cached{};
  const bool tagged = readTag(tagPath, cached);
  const bool sameSource = tagged && cached.size == current.size && cached.fingerprint == current.fingerprint;
  if (sameSource && cached.converter == current.converter && Storage.exists(epubPath.c_str())) {
    return ConvertResult::Ok;
  }

  LOG_INF("CONV", "Converting %s", sourcePath.c_str());
  if (!progress.report(0)) return ConvertResult::Cancelled;
  if (!resetCacheDir(cacheDir, sameSource)) return ConvertResult::WriteFailed;

  // Written under a temporary name so an interrupted conversion never looks finished.
  const std::string tmpPath = epubPath + ".tmp";
  ConvertResult result =
      pdf ? PdfToEpub::convert(sourcePath, tmpPath, current.fingerprint, progress, current.chapters)
          : MobiToEpub::convert(sourcePath, tmpPath, current.fingerprint, progress, current.chapters);
  if (result == ConvertResult::Ok && !Storage.rename(tmpPath.c_str(), epubPath.c_str())) {
    LOG_ERR("CONV", "Could not rename %s", tmpPath.c_str());
    result = ConvertResult::WriteFailed;
  }
  if (result != ConvertResult::Ok) {
    Storage.remove(tmpPath.c_str());
    return result;
  }
  if (sameSource) rescaleProgress(cacheDir, cached.chapters, current.chapters);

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
