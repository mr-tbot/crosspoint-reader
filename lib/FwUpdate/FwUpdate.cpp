#include "FwUpdate.h"

#include <Memory.h>
#include <StreamingJsonParser.h>

#include <cstdio>
#include <cstring>

namespace fwupdate {

namespace {
constexpr char MAGIC[] = "TBOTFW1|";
constexpr size_t MAGIC_LEN = sizeof(MAGIC) - 1;
constexpr uint64_t MAX_BUILD = 0xFFFFFFFFFFFFULL;

void copyField(char* dst, size_t cap, const char* src, size_t len) {
  const size_t n = len < cap - 1 ? len : cap - 1;
  memcpy(dst, src, n);
  dst[n] = '\0';
}

void appendJsonString(std::string& out, const char* s) {
  out += '"';
  for (; *s; s++) {
    if (*s == '"' || *s == '\\') out += '\\';
    out += *s;
  }
  out += '"';
}
}  // namespace

bool isIdChar(const char c) {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
}

bool isVersionChar(const char c) { return c >= 0x20 && c <= 0x7E && c != '|'; }

bool isValidFileName(const char* name, const size_t len) {
  // A leading dot is refused as well, so "." and ".." can never name a path.
  if (len == 0 || len > MAX_FILE || name[0] == '.') return false;
  for (size_t i = 0; i < len; i++) {
    if (!isIdChar(name[i])) return false;
  }
  return true;
}

bool isValidSha256Hex(const char* hex, const size_t len) {
  if (len != 64) return false;
  for (size_t i = 0; i < len; i++) {
    const char c = hex[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

bool parseDecimal(const char* text, const size_t len, const uint64_t maxValue, uint64_t& out) {
  if (len == 0 || len > 20 || (len > 1 && text[0] == '0')) return false;
  uint64_t value = 0;
  for (size_t i = 0; i < len; i++) {
    if (text[i] < '0' || text[i] > '9') return false;
    const uint64_t digit = static_cast<uint64_t>(text[i] - '0');
    if (value > (maxValue - digit) / 10) return false;
    value = value * 10 + digit;
  }
  out = value;
  return true;
}

std::string signedMessage(const Entry& e) {
  char numbers[48];
  snprintf(numbers, sizeof(numbers), "%llu\n%lu\n", static_cast<unsigned long long>(e.build),
           static_cast<unsigned long>(e.size));
  std::string msg = "TBOTFW1\n";
  msg.reserve(200);
  msg += e.board;
  msg += '\n';
  msg += e.app;
  msg += '\n';
  msg += e.version;
  msg += '\n';
  msg += numbers;
  msg += e.sha256;
  msg += '\n';
  return msg;
}

Verdict decide(const Entry& e, const bool signatureOk, const uint64_t ownBuild, const uint64_t failedBuild,
               const uint32_t slotSize) {
  if (!signatureOk) return Verdict::BadSignature;
  if (e.build <= ownBuild) return Verdict::NotNewer;
  if (e.build == failedBuild) return Verdict::FailedBefore;
  if (e.size > slotSize) return Verdict::TooLarge;
  return Verdict::Install;
}

bool autoCheckDue(const int64_t now, const int64_t lastCheck) {
  if (lastCheck == 0) return true;
  if (now <= 0) return false;
  // A clock that went backwards (or a check recorded without a clock) counts as due.
  return now < lastCheck || now - lastCheck >= CHECK_INTERVAL_SECONDS;
}

bool powerAllowsInstall(const bool batteryKnown, const uint16_t batteryPercent, const bool externalPower) {
  return externalPower || (batteryKnown && batteryPercent >= MIN_INSTALL_BATTERY_PERCENT);
}

// --- MarkerScanner ---------------------------------------------------------

void MarkerScanner::feed(const uint8_t* data, const size_t len) {
  for (size_t i = 0; i < len; i++) feedByte(static_cast<char>(data[i]));
}

void MarkerScanner::restartWith(const char c) {
  capturing = false;
  // The magic repeats its first letter ("TBOT..."), so fall back to the longest
  // prefix of the magic that ends with this byte rather than to zero.
  char window[MAGIC_LEN + 1];
  size_t n = 0;
  for (size_t i = 0; i < magicMatched && i < MAGIC_LEN; i++) window[n++] = MAGIC[i];
  window[n++] = c;
  magicMatched = 0;
  for (size_t start = 0; start < n; start++) {
    const size_t len = n - start;
    if (len <= MAGIC_LEN && memcmp(window + start, MAGIC, len) == 0) {
      magicMatched = static_cast<uint8_t>(len);
      break;
    }
  }
  if (magicMatched == MAGIC_LEN) {
    magicMatched = 0;
    capturing = true;
    fieldIndex = 0;
    fieldLen = 0;
  }
}

bool MarkerScanner::finishField() {
  if (fieldLen == 0) return false;
  switch (fieldIndex) {
    case 0:
      copyField(current.board, sizeof(current.board), field, fieldLen);
      return true;
    case 1:
      copyField(current.app, sizeof(current.app), field, fieldLen);
      return true;
    case 2:
      copyField(current.version, sizeof(current.version), field, fieldLen);
      return true;
    default:
      return parseDecimal(field, fieldLen, MAX_BUILD, current.build);
  }
}

void MarkerScanner::feedByte(const char c) {
  if (!capturing) {
    if (magicMatched < MAGIC_LEN && c == MAGIC[magicMatched]) {
      if (++magicMatched == MAGIC_LEN) {
        magicMatched = 0;
        capturing = true;
        fieldIndex = 0;
        fieldLen = 0;
      }
    } else {
      restartWith(c);
    }
    return;
  }
  if (c == '|') {
    if (!finishField()) {
      restartWith(c);
      return;
    }
    fieldLen = 0;
    if (++fieldIndex == 4) {
      if (found++ == 0) firstMarker = current;
      capturing = false;
    }
    return;
  }
  const size_t maxLen = fieldIndex == 2 ? MAX_VERSION : fieldIndex == 3 ? 20 : MAX_ID;
  const bool ok = fieldIndex == 2 ? isVersionChar(c) : fieldIndex == 3 ? (c >= '0' && c <= '9') : isIdChar(c);
  if (!ok || fieldLen >= maxLen) {
    restartWith(c);
    return;
  }
  field[fieldLen++] = c;
}

bool markerMatches(const MarkerScanner& scanner, const char* board, const char* app, const uint64_t build) {
  if (scanner.count() != 1) return false;
  const Marker& m = scanner.first();
  return strcmp(m.board, board) == 0 && strcmp(m.app, app) == 0 && m.build == build;
}

// --- job and result files ----------------------------------------------------

std::string jobJson(const Entry& e, const char* targetLabel, const char* imagePath) {
  char numbers[64];
  std::string out = "{\"v\":1,\"target\":";
  out.reserve(512);
  appendJsonString(out, targetLabel);
  out += ",\"file\":";
  appendJsonString(out, imagePath);
  out += ",\"board\":";
  appendJsonString(out, e.board);
  out += ",\"app\":";
  appendJsonString(out, e.app);
  out += ",\"version\":";
  appendJsonString(out, e.version);
  snprintf(numbers, sizeof(numbers),
           ",\"build\":%llu,\"size\":%lu,\"sha256\":", static_cast<unsigned long long>(e.build),
           static_cast<unsigned long>(e.size));
  out += numbers;
  appendJsonString(out, e.sha256);
  out += ",\"sig\":";
  appendJsonString(out, e.sig);
  out += "}\n";
  return out;
}

namespace {
struct ResultState {
  UpdaterResult* out;
  int depth = 0;
  enum class Key : uint8_t { None, Ok, Build, Error } key = Key::None;
  bool haveOk = false;
  bool haveBuild = false;
  bool closed = false;
  bool bad = false;
};

void rKey(void* ctx, const char* key, size_t len) {
  auto* s = static_cast<ResultState*>(ctx);
  s->key = ResultState::Key::None;
  if (s->depth != 1) return;
  if (len == 2 && memcmp(key, "ok", 2) == 0) s->key = ResultState::Key::Ok;
  if (len == 5 && memcmp(key, "build", 5) == 0) s->key = ResultState::Key::Build;
  if (len == 5 && memcmp(key, "error", 5) == 0) s->key = ResultState::Key::Error;
}
void rString(void* ctx, const char* value, size_t len) {
  auto* s = static_cast<ResultState*>(ctx);
  if (s->depth == 1 && s->key == ResultState::Key::Error) {
    copyField(s->out->error, sizeof(s->out->error), value, len);
  }
  s->key = ResultState::Key::None;
}
void rNumber(void* ctx, const char* value, size_t len) {
  auto* s = static_cast<ResultState*>(ctx);
  if (s->depth == 1 && s->key == ResultState::Key::Build) {
    if (parseDecimal(value, len, MAX_BUILD, s->out->build)) {
      s->haveBuild = true;
    } else {
      s->bad = true;
    }
  }
  s->key = ResultState::Key::None;
}
void rBool(void* ctx, bool value) {
  auto* s = static_cast<ResultState*>(ctx);
  if (s->depth == 1 && s->key == ResultState::Key::Ok) {
    s->out->ok = value;
    s->haveOk = true;
  }
  s->key = ResultState::Key::None;
}
void rNull(void* ctx) { static_cast<ResultState*>(ctx)->key = ResultState::Key::None; }
void rOpen(void* ctx) {
  auto* s = static_cast<ResultState*>(ctx);
  if (s->closed) s->bad = true;
  s->depth++;
  s->key = ResultState::Key::None;
}
void rClose(void* ctx) {
  auto* s = static_cast<ResultState*>(ctx);
  if (--s->depth == 0) s->closed = true;
}
}  // namespace

bool parseUpdaterResult(const char* json, const size_t len, UpdaterResult& out) {
  out = UpdaterResult{};
  ResultState state;
  state.out = &out;
  // The parser holds a 2 KB token buffer: keep it off the stack.
  auto parser = makeUniqueNoThrow<StreamingJsonParser>(
      JsonCallbacks{&state, rKey, rString, rNumber, rBool, rNull, rOpen, rClose, rOpen, rClose});
  if (!parser) return false;
  parser->feed(json, len);
  return !parser->hasError() && state.closed && !state.bad && state.haveOk && state.haveBuild;
}

}  // namespace fwupdate
