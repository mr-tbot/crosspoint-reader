"""Run with python3 test/test_book_conversion_integration.py (requires a host C++ compiler).

Firmware glue around MOBI/PDF conversion, compiled from the real sources with small stand-ins:
- HomeActivity::loadGridCover leaves a not-yet-converted book alone instead of marking its cover
  failed for the rest of the boot.
- The conversion progress callback cancels on a sleep press of Power; on Paper Mono (built a second
  time with FREEINK_DEVICE_PAPERMONO) also on the one-tick Power click, handed on to the main loop.
- clearBookCache removes every cache a book path has had, so a replaced MOBI/PDF leaves no
  converted EPUB behind under its old size and date.
"""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def body(path, signature, end="\n}\n"):
    source = (ROOT / path).read_text()
    return signature + source.split(signature, 1)[1].split(end, 1)[0] + end


home = body("src/activities/home/HomeActivity.cpp",
            "void HomeActivity::loadGridCover(RecentBook& book, int height, bool& showingLoading, Rect& popupRect) {")
home = home.replace("void HomeActivity::loadGridCover", "void loadGridCover")
progress = body("src/activities/reader/EpubReaderActivity.cpp", "bool onConversionProgress(void* ctx, const int percent) {")
cache_utils = (ROOT / "src/util/BookCacheUtils.cpp").read_text()
remove_named = body("src/util/BookCacheUtils.cpp", "void removeCachesNamed(const char* dir, const std::string& name) {")
clear = body("src/util/BookCacheUtils.cpp", "void clearBookCache(const std::string& path) {")

harness = r"""
#include <algorithm>
#include <cassert>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <new>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
#define LOG_ERR(...) ((void)0)
#define LOG_DBG(...) ((void)0)
template <typename T, typename... A> std::unique_ptr<T> makeUniqueNoThrow(A&&... a) {
  return std::unique_ptr<T>(new (std::nothrow) T(std::forward<A>(a)...));
}
fs::path root;

// Storage on a temporary folder.
struct HalFile {
  fs::path path;
  std::vector<fs::directory_entry> entries;
  size_t next = 0;
  explicit operator bool() const { return !path.empty(); }
  bool isDirectory() const { return fs::is_directory(path); }
  HalFile openNextFile() {
    if (entries.empty() && next == 0) {
      for (const auto& e : fs::directory_iterator(path)) entries.push_back(e);
      std::sort(entries.begin(), entries.end());
    }
    if (next >= entries.size()) return HalFile{};
    return HalFile{entries[next++].path()};
  }
  size_t getName(char* out, size_t len) {
    std::snprintf(out, len, "%s", path.filename().c_str());
    return std::strlen(out);
  }
  void close() {}
};
struct {
  bool exists(const char* p) { return fs::exists(root / (p + 1)); }
  HalFile open(const char* p) { return fs::exists(root / (p + 1)) ? HalFile{root / (p + 1)} : HalFile{}; }
  bool remove(const char* p) { return fs::remove(root / (p + 1)); }
  bool removeDir(const char* p) { return fs::remove_all(root / (p + 1)) > 0; }
} Storage;

namespace FsHelpers {
bool ends(const std::string& s, const char* e) { return s.size() >= std::strlen(e) && s.compare(s.size() - std::strlen(e), std::string::npos, e) == 0; }
bool hasReflowableBookExtension(const std::string& p) { return ends(p, ".epub") || ends(p, ".mobi") || ends(p, ".pdf"); }
bool hasXtcExtension(const std::string& p) { return ends(p, ".xtc"); }
}  // namespace FsHelpers

// --- Home cover grid
struct Rect {};
struct RecentBook { std::string path, coverBmpPath; };
int popups = 0, thumbsGenerated = 0;
struct { Rect drawPopup(int, const char*) { popups++; return {}; } void fillPopupProgress(int, Rect, int) {} } GUI;
int renderer = 0;
const char* tr(int) { return ""; }
#define STR_LOADING_POPUP 0
struct Epub {
  std::string path;
  Epub(std::string p, const char*) : path(std::move(p)) {}
  std::string getThumbBmpPath() const { return "/.crosspoint/thumb_" + fs::path(path).stem().string(); }
  std::string getThumbBmpPath(int) const { return getThumbBmpPath() + ".bmp"; }
  const std::string& getArchivePath() const {
    static std::string archive;
    archive = FsHelpers::ends(path, ".epub") ? path : "/.crosspoint/conv_" + fs::path(path).stem().string() + ".epub";
    return archive;
  }
  void setupCacheDir() {}
  bool generateThumbBmpFromSource(int) {
    if (!Storage.exists(getArchivePath().c_str())) return false;
    thumbsGenerated++;
    std::ofstream(root / (getThumbBmpPath(0).c_str() + 1)) << "bmp";
    return true;
  }
  static std::string pathOnlyCachePath(const std::string& p, const std::string& dir) {
    return dir + "/epub_" + std::to_string(std::hash<std::string>{}(p));
  }
};
struct Xtc { Xtc(std::string, const char*) {} std::string getThumbBmpPath() const { return ""; }
  std::string getThumbBmpPath(int) const { return ""; } bool load() { return false; } bool generateThumbBmp(int) { return false; }
  std::string getCachePath() const { return ""; } };
struct Txt {
  static bool isTxtOrMd(const std::string&) { return false; }
  static std::string findCompanionCoverImage(const std::string&) { return ""; }
};
struct CoverToBmpConverter { static bool coverFileToBmpFile(const std::string&, const std::string&, int) { return false; } };
static std::vector<std::string> gridCoverFailures;
static bool gridCoverFailed(const std::string& path) {
  return std::find(gridCoverFailures.begin(), gridCoverFailures.end(), path) != gridCoverFailures.end();
}
struct UITheme { static std::string getCoverThumbPath(const std::string& p, int) { return p + ".bmp"; } };
struct HomeActivity {
  int renderer = 0;
""" + home + r"""
};

// --- Conversion progress callback
struct GfxRenderer {};
struct CrossPointSettings {
  enum SHORT_PWRBTN { IGNORE = 0, SLEEP = 1, PAGE_TURN = 2 };
  int shortPwrBtn = IGNORE;
};
CrossPointSettings SETTINGS;
struct MappedInputManager {
  enum class Button { Back };
  bool sleepHold = false, sleepClick = false, singleClick = false, back = false;
  mutable bool deferredSleep = false;
  void update(bool) const {}
  bool powerSleepRequested() const { return sleepHold; }
  bool powerSleepClick() const { return sleepClick; }
  bool wasPowerSingleClick() const { return singleClick; }
  void deferPowerSleep() const { deferredSleep = true; }
  bool isPressed(Button) const { return back; }
  bool wasReleased(Button) const { return false; }
  bool wasHomeGesture() const { return false; }
};
void vTaskDelay(int) {}
int pdMS_TO_TICKS(int ms) { return ms; }
void resetTaskWatchdogIfSubscribed() {}
#define STR_CONVERTING 0
struct ConversionUi {
  const GfxRenderer& renderer;
  MappedInputManager& input;
  Rect popup{};
  bool shown = false;
  int drawnPercent = -5;
};
""" + progress.replace("GUI.drawPopup(ui.renderer,", "GUI.drawPopup(0,").replace("GUI.fillPopupProgress(ui.renderer,", "GUI.fillPopupProgress(0,") + r"""

// --- Book caches
constexpr char CACHE_DIR[] = "/.crosspoint";
std::string getBookCachePath(const std::string&) { return ""; }
""" + remove_named + clear + r"""

void touch(const fs::path& p) { fs::create_directories(p.parent_path()); std::ofstream(p) << "x"; }

int main() {
  root = fs::temp_directory_path() / "book_conversion_integration";
  fs::remove_all(root);
  fs::create_directories(root / ".crosspoint");

  {  // An unconverted MOBI: no popup, no failure recorded; once converted, its cover is made.
    HomeActivity home;
    RecentBook book{"/Books/novel.mobi", ""};
    bool loading = false;
    Rect rect;
    home.loadGridCover(book, 100, loading, rect);
    assert(popups == 0 && !loading && gridCoverFailures.empty() && book.coverBmpPath.empty());
    touch(root / ".crosspoint/conv_novel.epub");
    home.loadGridCover(book, 100, loading, rect);
    assert(thumbsGenerated == 1 && gridCoverFailures.empty() && !book.coverBmpPath.empty());
    // An EPUB whose cover cannot be made is still recorded once.
    RecentBook broken{"/Books/broken.epub", ""};
    home.loadGridCover(broken, 100, loading, rect);
    assert(gridCoverFailures.size() == 1);
  }

  {  // A sleep hold or a sleep click of Power cancels the conversion; nothing else does.
    GfxRenderer gfx;
    MappedInputManager input;
    ConversionUi ui{gfx, input};
    assert(onConversionProgress(&ui, 10));
    input.sleepHold = true;
    assert(!onConversionProgress(&ui, 20));
    input.sleepHold = false;
    input.sleepClick = true;
    assert(!onConversionProgress(&ui, 30));
    input.sleepClick = false;
    assert(onConversionProgress(&ui, 40));
    // A plain Power click: on Paper Mono it is the sleep key (with Sleep or the default
    // Ignore), so it cancels and the main loop still sleeps; elsewhere it does nothing here.
    input.singleClick = true;
#if FREEINK_DEVICE_PAPERMONO
    for (const int action : {CrossPointSettings::IGNORE, CrossPointSettings::SLEEP}) {
      SETTINGS.shortPwrBtn = action;
      input.deferredSleep = false;
      assert(!onConversionProgress(&ui, 50) && input.deferredSleep);
    }
    SETTINGS.shortPwrBtn = CrossPointSettings::PAGE_TURN;
    input.deferredSleep = false;
    assert(onConversionProgress(&ui, 60) && !input.deferredSleep);
#else
    assert(onConversionProgress(&ui, 50) && !input.deferredSleep);
#endif
  }

  {  // Replacing a book: every cache of its path goes, other books' stay.
    const std::string key = Epub::pathOnlyCachePath("/Books/a.pdf", "").substr(1);
    const std::string other = Epub::pathOnlyCachePath("/Books/b.pdf", "").substr(1);
    touch(root / ".crosspoint" / (key + "_100_5") / "converted.epub");
    touch(root / ".crosspoint" / (key + "_200_9") / "converted.epub");
    touch(root / ".crosspoint" / (key + "_100_5.progress"));
    touch(root / ".crosspoint" / key / "book.bin");
    touch(root / ".crosspoint" / (key + "9_1_1") / "book.bin");  // another hash with the same digits
    touch(root / ".crosspoint" / (other + "_1_1") / "book.bin");
    clearBookCache("/Books/a.pdf");
    std::set<std::string> left;
    for (const auto& e : fs::directory_iterator(root / ".crosspoint")) left.insert(e.path().filename().string());
    assert(!left.count(key + "_100_5") && !left.count(key + "_200_9") && !left.count(key + "_100_5.progress"));
    assert(!left.count(key) && left.count(key + "9_1_1") && left.count(other + "_1_1"));
  }
  fs::remove_all(root);
  return 0;
}
"""

with tempfile.TemporaryDirectory() as tmp:
    cpp = Path(tmp) / "integration.cpp"
    cpp.write_text(harness)
    for device in ("-DFREEINK_DEVICE_PAPERMONO=0", "-DFREEINK_DEVICE_PAPERMONO=1"):
        exe = Path(tmp) / "integration"
        subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
                        "-Wno-unused-function", "-Wno-missing-field-initializers", device,
                        str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

print("Book conversion integration checks passed")
