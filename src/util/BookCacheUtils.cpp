#include "BookCacheUtils.h"

#include <Epub.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Xtc.h>
#include <strings.h>

#include <cstring>
#include <utility>
#include <vector>

#include "ClippingStore.h"

namespace {
constexpr char CACHE_DIR[] = "/.crosspoint";

std::string getBookCachePath(const std::string& path) {
  if (FsHelpers::hasReflowableBookExtension(path)) {
    return Epub::findCachePath(path, CACHE_DIR);
  }
  if (FsHelpers::hasXtcExtension(path)) {
    return Xtc(path, CACHE_DIR).getCachePath();
  }
  return "";
}

// Removes every entry of dir named `name`, or `name` followed by '_' or '.': all the caches a
// book path has had (one per size and modification time), and a position kept beside one.
void removeCachesNamed(const char* dir, const std::string& name) {
  auto folder = Storage.open(dir);
  if (!folder || !folder.isDirectory()) return;
  char entryName[96];
  std::vector<std::pair<std::string, bool>> matches;  // path, is a folder
  for (auto entry = folder.openNextFile(); entry; entry = folder.openNextFile()) {
    entryName[0] = '\0';
    entry.getName(entryName, sizeof(entryName));
    const bool isFolder = entry.isDirectory();
    entry.close();
    if (strncmp(entryName, name.c_str(), name.size()) != 0) continue;
    const char next = entryName[name.size()];
    if (next == '\0' || next == '_' || next == '.') matches.emplace_back(std::string(dir) + "/" + entryName, isFolder);
  }
  folder.close();
  for (const auto& [match, isFolder] : matches) {
    if (!(isFolder ? Storage.removeDir(match.c_str()) : Storage.remove(match.c_str()))) {
      LOG_ERR("BookCache", "Failed to clear cache: %s", match.c_str());
    }
  }
}
}  // namespace

bool isBookCacheDirectoryName(const char* name) {
  if (!name) {
    return false;
  }

  constexpr char EPUB_PREFIX[] = "epub_";
  constexpr char TXT_PREFIX[] = "txt_";
  constexpr char XTC_PREFIX[] = "xtc_";

  return strncmp(name, EPUB_PREFIX, std::size(EPUB_PREFIX) - 1) == 0 ||
         strncmp(name, TXT_PREFIX, std::size(TXT_PREFIX) - 1) == 0 ||
         strncmp(name, XTC_PREFIX, std::size(XTC_PREFIX) - 1) == 0;
}

void clearBookCache(const std::string& path) {
  if (FsHelpers::hasReflowableBookExtension(path)) {
    // Callers run after the file changed, so its current key is not the one its old cache
    // has: every key of the path goes (for a MOBI or PDF, each holds a converted EPUB).
    removeCachesNamed(CACHE_DIR, Epub::pathOnlyCachePath(path, "").substr(1));
  } else {
    const std::string cachePath = getBookCachePath(path);
    if (!cachePath.empty() && Storage.exists(cachePath.c_str()) && !Storage.removeDir(cachePath.c_str())) {
      LOG_ERR("BookCache", "Failed to clear cache: %s", cachePath.c_str());
    }
  }
  LOG_DBG("BookCache", "Done checking metadata cache for: %s", path.c_str());
}

void sleepImageChanged(const char* path) {
  while (path[0] == '/' && path[1] == '/') ++path;
  // FAT names are case-insensitive.
  if (strcasecmp(path, "/sleep.bmp") != 0 && strncasecmp(path, "/sleep/", 7) != 0 &&
      strncasecmp(path, "/.sleep/", 8) != 0) {
    return;
  }
  auto dir = Storage.open("/.crosspoint");
  if (!dir || !dir.isDirectory()) return;
  char cachePath[64] = "/.crosspoint/";
  constexpr size_t DIR_LEN = 13;
  char* const name = cachePath + DIR_LEN;
  for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    name[0] = '\0';
    entry.getName(name, sizeof(cachePath) - DIR_LEN);
    entry.close();
    // Only sleep_<key>.bmp: sleep_frame.bin must stay.
    const size_t len = strlen(name);
    if (len > 4 && strncmp(name, "sleep_", 6) == 0 && strcmp(name + len - 4, ".bmp") == 0) Storage.remove(cachePath);
  }
}

bool removeBookFile(const std::string& path) {
  const std::string cachePath = getBookCachePath(path);
  if (!Storage.remove(path.c_str())) return false;
  sleepImageChanged(path.c_str());
  if (!cachePath.empty() && Storage.exists(cachePath.c_str()) && !Storage.removeDir(cachePath.c_str())) {
    LOG_ERR("BookCache", "Failed to clear cache after deleting book: %s", cachePath.c_str());
  }
  return ClippingStore::deleteForFilePath(path, "epub");
}
