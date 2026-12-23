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

// Field limits. A DER P-256 signature is at most 72 bytes, 96 in base64.
constexpr size_t MAX_ID = 32;
constexpr size_t MAX_VERSION = 64;
constexpr size_t MAX_FILE = 80;
constexpr size_t MAX_SIG_B64 = 96;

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
bool isIdChar(char c);
bool isVersionChar(char c);
bool isValidFileName(const char* name, size_t len);
bool isValidSha256Hex(const char* hex, size_t len);
// Decimal digits only, no sign, no leading zero, value within maxValue.
bool parseDecimal(const char* text, size_t len, uint64_t maxValue, uint64_t& out);

// The bytes the release tool signs:
// "TBOTFW1\n<board>\n<app>\n<version>\n<build>\n<size>\n<sha256>\n".
std::string signedMessage(const Entry& e);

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

// One "TBOTFW1|<board>|<app>|<version>|<build>|" marker.
struct Marker {
  char board[MAX_ID + 1] = "";
  char app[MAX_ID + 1] = "";
  char version[MAX_VERSION + 1] = "";
  uint64_t build = 0;
};

// Finds well-formed markers in a byte stream fed in any chunk sizes. A partial
// or malformed occurrence (the magic alone, a format string) is skipped.
class MarkerScanner {
 public:
  void feed(const uint8_t* data, size_t len);
  int count() const { return found; }
  // The first well-formed marker; valid when count() > 0.
  const Marker& first() const { return firstMarker; }

 private:
  void feedByte(char c);
  void restartWith(char c);
  bool finishField();

  Marker current;
  Marker firstMarker;
  char field[MAX_VERSION + 1] = "";
  size_t fieldLen = 0;
  uint8_t fieldIndex = 0;  // 0 board, 1 app, 2 version, 3 build
  uint8_t magicMatched = 0;
  bool capturing = false;
  int found = 0;
};

// True when the stream holds exactly one marker and it names this board, app
// and build.
bool markerMatches(const MarkerScanner& scanner, const char* board, const char* app, uint64_t build);

// /update/job.json for the updater app.
std::string jobJson(const Entry& e, const char* targetLabel, const char* imagePath);

// /update/result.json written by the updater.
struct UpdaterResult {
  bool ok = false;
  uint64_t build = 0;
  char error[33] = "";
};
bool parseUpdaterResult(const char* json, size_t len, UpdaterResult& out);

}  // namespace fwupdate
