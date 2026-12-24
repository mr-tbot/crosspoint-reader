#include "BookConvert.h"

#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <MinizConfig.h>

#include <algorithm>
#include <cstring>

#include "EarlierConversion.h"
#include "mobi/MobiToEpub.h"
#include "pdf/PdfToEpub.h"

namespace {
constexpr uint32_t TAG_MAGIC = 0x56435043;  // "CPCV"
constexpr char TAG_FILE[] = "/converted.tag";
constexpr char PROGRESS_FILE[] = "/progress.bin";
// Beside the cache folder, not in it: the reading position and the identity of the book it
// belongs to wait here while the folder is cleared.
constexpr char KEPT_PROGRESS_SUFFIX[] = ".progress";
// progress.bin is 10 bytes (EpubReaderUtils::saveProgress).
constexpr size_t MAX_PROGRESS_BYTES = 64;

struct Tag {
  uint32_t magic;
  uint32_t converter;  // format letter << 24 | converter version
  uint32_t size;
  uint32_t fingerprint;
  uint32_t chapters;  // spine items of the EPUB progress.bin refers to; not part of the identity
};

bool readTag(const std::string& path, Tag& tag) {
  HalFile f;
  return Storage.openFileForRead("CONV", path, f) && f.read(&tag, sizeof(tag)) == static_cast<int>(sizeof(tag)) &&
         tag.magic == TAG_MAGIC;
}

bool writeFile(const std::string& path, const void* a, const size_t aLen, const void* b = nullptr,
               const size_t bLen = 0) {
  HalFile f;
  if (!Storage.openFileForWrite("CONV", path, f)) return false;
  const bool ok = f.write(static_cast<const uint8_t*>(a), aLen) == aLen &&
                  (bLen == 0 || f.write(static_cast<const uint8_t*>(b), bLen) == bLen);
  return f.close() && ok;
}

// A reading position with the identity of the source it belongs to and the chapter count of
// the EPUB it was taken in.
struct Kept {
  Tag tag{};
  uint8_t data[MAX_PROGRESS_BYTES] = {};
  size_t len = 0;
};

enum class KeptKind : uint8_t { None, Tagged, Untagged };

// Untagged: the bare progress.bin an earlier firmware kept here, with no identity.
KeptKind readKept(const std::string& path, Kept& kept) {
  HalFile f;
  if (!Storage.openFileForRead("CONV", path, f)) return KeptKind::None;
  uint8_t raw[sizeof(Tag) + MAX_PROGRESS_BYTES];
  const int got = f.read(raw, sizeof(raw));
  const size_t len = got > 0 ? static_cast<size_t>(got) : 0;
  memcpy(&kept.tag, raw, std::min(len, sizeof(kept.tag)));
  const bool tagged = len >= sizeof(Tag) && kept.tag.magic == TAG_MAGIC;
  const size_t skip = tagged ? sizeof(Tag) : 0;
  kept.len = len - skip;
  memcpy(kept.data, raw + skip, kept.len);
  if (kept.len < 2 || kept.len > MAX_PROGRESS_BYTES) return KeptKind::None;  // at least the chapter
  return tagged ? KeptKind::Tagged : KeptKind::Untagged;
}

bool readProgress(const std::string& path, Kept& kept) {
  HalFile f;
  if (!Storage.openFileForRead("CONV", path, f)) return false;
  const int got = f.read(kept.data, sizeof(kept.data));
  kept.len = got > 0 ? static_cast<size_t>(got) : 0;
  return kept.len >= 2;
}

// Clears everything derived from an older conversion (metadata, CSS, sections, covers). With a
// `position` to keep (the same source, only the converter changed), it is written beside the
// folder first, with its identity, and stays there until the new conversion has finished
// (BookConvert::ensure removes it): a reset or conversion that is cancelled, fails or loses
// power is redone on the next open with the position still known.
bool resetCacheDir(const std::string& cacheDir, const Kept* position) {
  const std::string keptPath = cacheDir + KEPT_PROGRESS_SUFFIX;
  if (!position || !writeFile(keptPath, &position->tag, sizeof(position->tag), position->data, position->len)) {
    if (position) LOG_ERR("CONV", "Could not keep the position of %s", cacheDir.c_str());
    Storage.remove(keptPath.c_str());
  }
  if (Storage.exists(cacheDir.c_str()) && !Storage.removeDir(cacheDir.c_str())) {
    LOG_ERR("CONV", "Could not clear %s", cacheDir.c_str());
    return false;
  }
  if (!Storage.mkdir(cacheDir.c_str())) {
    LOG_ERR("CONV", "Could not create %s", cacheDir.c_str());
    return false;
  }
  if (position && !writeFile(cacheDir + PROGRESS_FILE, position->data, position->len)) {
    LOG_ERR("CONV", "Could not restore the position of %s", cacheDir.c_str());
  }
  return true;
}

// A new converter can split the book into a different number of chapters. A position
// in the old split keeps its relative place: its chapter is scaled to the new count and
// it starts at that chapter's first page (page and text offset belong to the old layout).
// The end of the book (chapter == count) stays the end.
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
  uint32_t scaled = newChapters;
  if (spine < oldChapters) {
    scaled = static_cast<uint32_t>(static_cast<uint64_t>(spine) * newChapters / oldChapters);
    if (scaled >= newChapters) scaled = newChapters - 1;
  }
  data[0] = scaled & 0xFF;
  data[1] = (scaled >> 8) & 0xFF;
  data[2] = data[3] = 0;
  if (!writeFile(progressPath, data, sizeof(data))) {
    LOG_ERR("CONV", "Could not rescale %s", progressPath.c_str());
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

  // Which source the folder, and the reading position in it, belong to. A position waiting
  // beside the folder means the last reset or conversion did not finish: its own tag says,
  // and the folder is not to be trusted.
  const std::string tagPath = cacheDir + TAG_FILE;
  const std::string keptPath = cacheDir + KEPT_PROGRESS_SUFFIX;
  Kept position;
  const KeptKind keptKind = readKept(keptPath, position);
  const bool interrupted = keptKind != KeptKind::None;
  if (!interrupted) Storage.remove(keptPath.c_str());  // unreadable: nothing to keep
  Tag cached{};
  bool known = true;
  if (keptKind == KeptKind::Tagged) {
    cached = position.tag;
  } else {
    known = readTag(tagPath, cached);
  }
  const bool epubThere = Storage.exists(epubPath.c_str());
  bool sameSource = known && cached.size == current.size && cached.fingerprint == current.fingerprint;
  if (!known && epubThere) {
    // Converted, but the tag could not be written. The folder name already pins the path,
    // size and date of the source: keep the position, with no chapter count to rescale from.
    sameSource = true;
    cached.chapters = 0;
  }
  if (!interrupted && sameSource && cached.converter == current.converter && epubThere) {
    return ConvertResult::Ok;
  }

  LOG_INF("CONV", "Converting %s", sourcePath.c_str());
  if (!progress.report(0)) return ConvertResult::Cancelled;
  const bool keep = sameSource && (interrupted || readProgress(cacheDir + PROGRESS_FILE, position));
  position.tag = {TAG_MAGIC, cached.converter, current.size, current.fingerprint, cached.chapters};
  if (!resetCacheDir(cacheDir, keep ? &position : nullptr)) return ConvertResult::WriteFailed;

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
  if (keep) rescaleProgress(cacheDir, cached.chapters, current.chapters);
  if (!writeFile(tagPath, &current, sizeof(current))) {
    // The book opens now. The next open converts it again and keeps the position (see above).
    LOG_ERR("CONV", "Could not write %s", tagPath.c_str());
    Storage.remove(tagPath.c_str());
  }
  Storage.remove(keptPath.c_str());
  progress.report(100);
  return ConvertResult::Ok;
}

#if FREEINK_DEVICE_MURPHY
// Murphy only: a second caller of sourceFingerprint() changes how ensure() compiles, and with
// it the images of the other boards.
std::string earlierConversion(const std::string& sourcePath, const std::string& ownEpubPath) {
  const bool pdf = FsHelpers::hasPdfExtension(sourcePath);
  const std::string dir = earlier::folder(sourcePath, pdf);
  const std::string epubPath = dir + "/book.epub";
  // A conversion of this firmware's own, and the place kept in it, take precedence.
  if (Storage.exists(ownEpubPath.c_str()) || !Storage.exists(epubPath.c_str())) return "";

  uint8_t tag[17] = {};
  int tagLen = 0;
  {
    HalFile f;
    if (Storage.openFileForRead("CONV", dir + "/src.bin", f)) tagLen = f.read(tag, sizeof(tag));
  }
  uint32_t size = 0;
  uint32_t fingerprint = 0;
  {
    HalFile source;
    if (!Storage.openFileForRead("CONV", sourcePath, source)) return "";
    const uint64_t size64 = source.fileSize64();
    if (size64 == 0 || size64 > UINT32_MAX) return "";
    size = static_cast<uint32_t>(size64);
    if (!sourceFingerprint(source, size, fingerprint)) return "";
  }
  uint8_t head[4] = {};
  int headLen = 0;
  {
    HalFile f;
    if (Storage.openFileForRead("CONV", epubPath, f)) headLen = f.read(head, sizeof(head));
  }
  const bool tagMatched = tagLen > 0 && earlier::tagMatches(tag, static_cast<size_t>(tagLen), pdf, size, fingerprint);
  if (!earlier::useEarlier(tagMatched, head, headLen > 0 ? static_cast<size_t>(headLen) : 0)) {
    LOG_INF("CONV", "Earlier conversion %s does not match %s", epubPath.c_str(), sourcePath.c_str());
    return "";
  }
  LOG_INF("CONV", "Opening the earlier conversion %s for %s", epubPath.c_str(), sourcePath.c_str());
  return epubPath;
}
#endif

}  // namespace bookconvert
