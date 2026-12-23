#include "FwUpdate.h"

#include <Memory.h>
#include <StreamingJsonParser.h>

#include <cstdio>
#include <cstring>

namespace fwupdate {

namespace {
constexpr char MAGIC[] = "TBOTFW1|";
constexpr uint8_t MAGIC_LEN = sizeof(MAGIC) - 1;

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

std::string imageFileName(const Entry& e) {
  char build[24];
  snprintf(build, sizeof(build), "-%llu.bin", static_cast<unsigned long long>(e.build));
  return std::string(e.app) + "-" + e.board + build;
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

bool downloadMayContinue(const size_t received, const size_t chunk, const uint32_t size, const bool automatic,
                         const bool automaticOn) {
  if (automatic && !automaticOn) return false;
  return received <= size && chunk <= size - received;
}

int64_t recordCheck(const int64_t now, const bool retrySoon, uint8_t& retries) {
  if (now <= 0) {
    retries = 0;
    return 1;  // see autoCheckDue: checked once without a clock
  }
  if (retrySoon && retries < MAX_RETRIES) {
    retries++;
    return now - CHECK_INTERVAL_SECONDS + RETRY_SECONDS;
  }
  retries = 0;
  return now;
}

// --- MarkerScanner ---------------------------------------------------------

namespace {
// Longest prefix of MAGIC that ends the stream after `c`, given that the
// stream ended with the first `matched` bytes of MAGIC before it.
uint8_t advanceMagic(const uint8_t matched, const char c) {
  if (c == MAGIC[matched]) return matched + 1;
  for (uint8_t k = matched; k > 0; k--) {
    if (MAGIC[k - 1] == c && memcmp(MAGIC + matched - k + 1, MAGIC, k - 1) == 0) return k;
  }
  return 0;
}
}  // namespace

void MarkerScanner::feed(const uint8_t* data, const size_t len) {
  for (size_t i = 0; i < len; i++) {
    const char c = static_cast<char>(data[i]);
    for (Candidate& cand : candidates) {
      if (cand.live) step(cand, c);
    }
    magicMatched = advanceMagic(magicMatched, c);
    if (magicMatched == MAGIC_LEN) {
      magicMatched = 0;  // '|' cannot begin the magic again
      Candidate* slot = candidates[0].live ? &candidates[1] : &candidates[0];
      *slot = Candidate{};
      slot->live = true;
    }
  }
}

void MarkerScanner::step(Candidate& cand, const char c) {
  if (c == '|') {
    if (cand.len == 0) {
      cand.live = false;
      return;
    }
    // The version is only counted, up to MAX_VERSION: its length is no index into `field`.
    if (cand.index != 2) cand.field[cand.len] = '\0';
    switch (cand.index) {
      case 0:
        cand.boardOk = strcmp(cand.field, board) == 0;
        break;
      case 1:
        cand.appOk = strcmp(cand.field, app) == 0;
        break;
      case 2:
        break;
      default: {
        uint64_t value = 0;
        cand.live = false;
        if (!parseDecimal(cand.field, cand.len, MAX_BUILD, value) || value == 0) return;
        found++;
        if (cand.boardOk && cand.appOk && (build == 0 || value == build)) matched++;
        return;
      }
    }
    cand.index++;
    cand.len = 0;
    return;
  }
  const size_t maxLen = cand.index == 2 ? MAX_VERSION : cand.index == 3 ? 10 : MAX_ID;
  const bool ok = cand.index == 2 ? isVersionChar(c) : cand.index == 3 ? (c >= '0' && c <= '9') : isIdChar(c);
  if (!ok || cand.len >= maxLen) {
    cand.live = false;
    return;
  }
  if (cand.index != 2) cand.field[cand.len] = c;
  cand.len++;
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
  enum class Key : uint8_t { None, Ok, Build, Error, Retry } key = Key::None;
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
  if (len == 5 && memcmp(key, "retry", 5) == 0) s->key = ResultState::Key::Retry;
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
  if (s->depth == 1 && s->key == ResultState::Key::Retry) s->out->retry = value;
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

uint64_t failedForGood(const UpdaterResult& r, const uint64_t ownBuild, const uint64_t handedBuild) {
  if (r.ok) return r.build == ownBuild ? 0 : handedBuild ? handedBuild : r.build;
  return r.retry ? 0 : r.build;
}

}  // namespace fwupdate
