#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Pure logic of the automatic firmware update (contract v1: manifest entry,
// signed string, marker, job file, updater result). No hardware or network
// here, so all of it runs in the host tests.
namespace fwupdate {

constexpr size_t MAX_MANIFEST_BYTES = 16 * 1024;
constexpr int64_t CHECK_INTERVAL_SECONDS = 6 * 60 * 60;
constexpr uint16_t MIN_INSTALL_BATTERY_PERCENT = 30;

// Field limits (contract amendment A2). A DER P-256 signature is at most 72
// bytes, 96 in base64. The file name is derived: <app>-<board>-<build>.bin.
constexpr size_t MAX_ID = 32;
constexpr size_t MAX_VERSION = 64;
constexpr uint64_t MAX_BUILD = 4294967295ULL;
constexpr size_t MAX_FILE = MAX_ID + 1 + MAX_ID + 1 + 10 + 4;
constexpr size_t MAX_SIG_B64 = 96;

// A 429 or a cut download is retried this long after it (A4), this many times.
constexpr int64_t RETRY_SECONDS = 10 * 60;
constexpr uint8_t MAX_RETRIES = 3;

struct Entry {
  char board[MAX_ID + 1] = "";
  char app[MAX_ID + 1] = "";
  char version[MAX_VERSION + 1] = "";
  uint64_t build = 0;
  uint32_t size = 0;
  char sha256[65] = "";
  char file[MAX_FILE + 1] = "";
  char sig[MAX_SIG_B64 + 1] = "";
};

// Field checks shared by the manifest parser and the marker scanner.
// board and app: [a-z0-9-]{1,32}; version: [A-Za-z0-9._+-]{1,64}.
constexpr bool isIdChar(const char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; }
constexpr bool isVersionChar(const char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
         c == '+' || c == '-';
}
// For a static_assert on the firmware's own version string.
constexpr bool isValidVersion(const char* v) {
  size_t n = 0;
  for (; v[n] != '\0'; n++) {
    if (n >= MAX_VERSION || !isVersionChar(v[n])) return false;
  }
  return n > 0;
}
bool isValidSha256Hex(const char* hex, size_t len);
// Decimal digits only, no sign, no leading zero, value within maxValue.
bool parseDecimal(const char* text, size_t len, uint64_t maxValue, uint64_t& out);

// The bytes the release tool signs:
// "TBOTFW1\n<board>\n<app>\n<version>\n<build>\n<size>\n<sha256>\n".
std::string signedMessage(const Entry& e);

// The one name an entry's image may have: "<app>-<board>-<build>.bin" (A1).
std::string imageFileName(const Entry& e);

enum class Verdict : uint8_t {
  Install,
  NotNewer,      // build not greater than the running build
  BadSignature,  // signature does not verify with the compiled-in key
  FailedBefore,  // the updater already failed this build
  TooLarge,      // image larger than the slot it must go into
};

// The manifest parser has already matched board and app.
Verdict decide(const Entry& e, bool signatureOk, uint64_t ownBuild, uint64_t failedBuild, uint32_t slotSize);

// lastCheck == 0: never checked. now == 0: the clock is not trusted, so only
// a device that has never checked may check (the check then records 1).
bool autoCheckDue(int64_t now, int64_t lastCheck);

bool powerAllowsInstall(bool batteryKnown, uint16_t batteryPercent, bool externalPower);

// Image download: false stops it. Never more than the signed size (A4), and
// an automatic run stops as soon as "Automatic updates" is off (A6).
bool downloadMayContinue(size_t received, size_t chunk, uint32_t size, bool automatic, bool automaticOn);

// The last-check time to record after a check at `now`. A 429 or a cut
// download makes the next check due in RETRY_SECONDS, at most MAX_RETRIES
// times in a row; anything else (and the 4th retry) waits the full interval.
int64_t recordCheck(int64_t now, bool retrySoon, uint8_t& retries);

// Counts the well-formed "TBOTFW1|<board>|<app>|<version>|<build>|" markers in
// a byte stream fed in any chunk sizes, and among them those naming the board
// and app given (and the build, unless 0). Every marker is checked as it ends,
// and one that starts inside a failed partial one is still found (A3).
class MarkerScanner {
 public:
  MarkerScanner(const char* board, const char* app, uint64_t build = 0) : board(board), app(app), build(build) {}
  void feed(const uint8_t* data, size_t len);
  int count() const { return found; }
  int matching() const { return matched; }

 private:
  struct Candidate {
    bool live = false;
    bool boardOk = false;
    bool appOk = false;
    uint8_t index = 0;  // 0 board, 1 app, 2 version, 3 build
    uint8_t len = 0;
    char field[MAX_ID + 1] = "";  // board, app or build; the version is only counted
  };
  void step(Candidate& c, char ch);

  const char* board;
  const char* app;
  uint64_t build;
  // A new marker can start only where a live one's version field ends, which
  // leaves that one in its build field: two candidates are never exceeded.
  Candidate candidates[2];
  uint8_t magicMatched = 0;
  int found = 0;
  int matched = 0;
};

// True when the stream held exactly one marker and it named the scanner's
// board, app and build.
inline bool markerMatches(const MarkerScanner& scanner) { return scanner.count() == 1 && scanner.matching() == 1; }

// /update/job.json for the updater app.
std::string jobJson(const Entry& e, const char* targetLabel, const char* imagePath);

// /update/result.json written by the updater.
struct UpdaterResult {
  bool ok = false;
  // ok false: whether the next check may try this build again (A5). A result
  // without the field counts as a retry.
  bool retry = true;
  uint64_t build = 0;
  char error[33] = "";
};
bool parseUpdaterResult(const char* json, size_t len, UpdaterResult& out);

// The build never to download again after this result, or 0 (A5): a final
// refusal, or success for another build than the one now running (then the
// build that was handed over, when known).
uint64_t failedForGood(const UpdaterResult& r, uint64_t ownBuild, uint64_t handedBuild);

}  // namespace fwupdate
