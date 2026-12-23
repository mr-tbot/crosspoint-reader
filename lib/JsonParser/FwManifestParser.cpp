#include "FwManifestParser.h"

#include <cstring>

namespace {

constexpr uint64_t MAX_SIZE = 0x7FFFFFFF;
constexpr uint16_t ALL_FIELDS = 0xFF;  // the eight entry fields, one bit each

bool keyIs(const char* key, size_t len, const char* name) { return len == strlen(name) && memcmp(key, name, len) == 0; }

bool copyChecked(char* dst, size_t cap, const char* src, size_t len, size_t maxLen, bool (*valid)(char)) {
  if (len == 0 || len > maxLen || len >= cap) return false;
  for (size_t i = 0; i < len; i++) {
    if (!valid(src[i])) return false;
  }
  memcpy(dst, src, len);
  dst[len] = '\0';
  return true;
}

bool isBase64Char(const char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=';
}

// Every field is checked again here: StreamingJsonParser drops a value longer
// than its token buffer without an error, so a callback may never have run.
// The image name is derived from the signed fields, never taken from `file`.
bool entryComplete(const fwupdate::Entry& e) {
  return e.board[0] && e.app[0] && e.version[0] && e.build > 0 && e.size > 0 && strlen(e.sha256) == 64 && e.sig[0] &&
         fwupdate::imageFileName(e) == e.file;
}

}  // namespace

FwManifestParser::FwManifestParser(const char* board, const char* app)
    : parser(JsonCallbacks{this, sOnKey, sOnString, sOnNumber, sOnBool, sOnOther, sOnObjectStart, sOnObjectEnd,
                           sOnArrayStart, sOnArrayEnd}),
      board(board),
      app(app) {}

void FwManifestParser::feed(const char* data, const size_t len) { parser.feed(data, len); }

FwManifestParser::Result FwManifestParser::finish(fwupdate::Entry& out) const {
  if (parser.hasError() || bad || !closed || !versionOk || matches > 1) return Result::Malformed;
  if (matches == 0) return Result::NoEntry;
  if (!selectedValid) return Result::Malformed;
  out = selected;
  return Result::Found;
}

void FwManifestParser::open(const bool isArray) {
  if (closed) bad = true;  // a second top-level value
  if (depth == 1 && isArray && key == Key::Entries) {
    inEntries = true;
  } else if (depth == 2 && inEntries) {
    if (isArray) {
      bad = true;
    } else {
      current = fwupdate::Entry{};
      fieldsSeen = 0;
      currentBad = false;
    }
  } else if (depth == 3 && inEntries && key != Key::None) {
    currentBad = true;  // an entry field holding an object or array
  }
  if (depth == 0 && isArray) bad = true;
  if (depth < 255) depth++;
  key = Key::None;
}

void FwManifestParser::close() {
  if (depth == 0) return;
  depth--;
  if (depth == 2 && inEntries) commitEntry();
  if (depth == 1) inEntries = false;
  if (depth == 0) closed = true;
  key = Key::None;
}

void FwManifestParser::commitEntry() {
  const bool ours = strcmp(current.board, board) == 0 && strcmp(current.app, app) == 0;
  if (!ours) return;
  if (++matches == 1) {
    selected = current;
    selectedValid = !currentBad && fieldsSeen == ALL_FIELDS && entryComplete(current);
  }
}

void FwManifestParser::sOnKey(void* ctx, const char* key, const size_t len) {
  auto* self = static_cast<FwManifestParser*>(ctx);
  self->key = Key::None;
  if (self->depth == 1) {
    if (keyIs(key, len, "v")) self->key = Key::V;
    if (keyIs(key, len, "entries")) self->key = Key::Entries;
    return;
  }
  if (self->depth != 3 || !self->inEntries) return;
  static constexpr struct {
    const char* name;
    Key key;
  } FIELDS[] = {{"board", Key::Board}, {"app", Key::App},       {"version", Key::Version}, {"build", Key::Build},
                {"size", Key::Size},   {"sha256", Key::Sha256}, {"file", Key::File},       {"sig", Key::Sig}};
  for (size_t i = 0; i < sizeof(FIELDS) / sizeof(FIELDS[0]); i++) {
    if (!keyIs(key, len, FIELDS[i].name)) continue;
    const uint16_t bit = 1u << i;
    if (self->fieldsSeen & bit) self->currentBad = true;  // duplicate key
    self->fieldsSeen |= bit;
    self->key = FIELDS[i].key;
    return;
  }
}

void FwManifestParser::sOnString(void* ctx, const char* value, const size_t len) {
  auto* self = static_cast<FwManifestParser*>(ctx);
  const Key key = self->key;
  self->key = Key::None;
  if (self->depth == 1 && key == Key::V) {
    self->bad = true;  // "v" must be the number 1
    return;
  }
  if (self->depth != 3 || !self->inEntries || key == Key::None) return;
  fwupdate::Entry& e = self->current;
  bool ok = false;
  switch (key) {
    case Key::Board:
      ok = copyChecked(e.board, sizeof(e.board), value, len, fwupdate::MAX_ID, fwupdate::isIdChar);
      break;
    case Key::App:
      ok = copyChecked(e.app, sizeof(e.app), value, len, fwupdate::MAX_ID, fwupdate::isIdChar);
      break;
    case Key::Version:
      ok = copyChecked(e.version, sizeof(e.version), value, len, fwupdate::MAX_VERSION, fwupdate::isVersionChar);
      break;
    case Key::Sha256:
      ok = fwupdate::isValidSha256Hex(value, len) &&
           copyChecked(e.sha256, sizeof(e.sha256), value, len, 64, fwupdate::isIdChar);
      break;
    case Key::File:
      ok = copyChecked(e.file, sizeof(e.file), value, len, fwupdate::MAX_FILE, fwupdate::isVersionChar);
      break;
    case Key::Sig:
      ok = copyChecked(e.sig, sizeof(e.sig), value, len, fwupdate::MAX_SIG_B64, isBase64Char);
      break;
    default:
      break;  // build or size given as a string
  }
  if (!ok) self->currentBad = true;
}

void FwManifestParser::sOnNumber(void* ctx, const char* value, const size_t len) {
  auto* self = static_cast<FwManifestParser*>(ctx);
  const Key key = self->key;
  self->key = Key::None;
  if (self->depth == 1 && key == Key::V) {
    self->versionOk = len == 1 && value[0] == '1';
    if (!self->versionOk) self->bad = true;
    return;
  }
  if (self->depth != 3 || !self->inEntries || key == Key::None) return;
  uint64_t n = 0;
  if (key == Key::Build && fwupdate::parseDecimal(value, len, fwupdate::MAX_BUILD, n) && n > 0) {
    self->current.build = n;
  } else if (key == Key::Size && fwupdate::parseDecimal(value, len, MAX_SIZE, n) && n > 0) {
    self->current.size = static_cast<uint32_t>(n);
  } else {
    self->currentBad = true;
  }
}

void FwManifestParser::sOnOther(void* ctx) {
  auto* self = static_cast<FwManifestParser*>(ctx);
  if (self->depth == 1 && self->key == Key::V) self->bad = true;
  if (self->depth == 3 && self->inEntries && self->key != Key::None) self->currentBad = true;
  self->key = Key::None;
}

void FwManifestParser::sOnBool(void* ctx, bool /*value*/) { sOnOther(ctx); }
void FwManifestParser::sOnObjectStart(void* ctx) { static_cast<FwManifestParser*>(ctx)->open(false); }
void FwManifestParser::sOnObjectEnd(void* ctx) { static_cast<FwManifestParser*>(ctx)->close(); }
void FwManifestParser::sOnArrayStart(void* ctx) { static_cast<FwManifestParser*>(ctx)->open(true); }
void FwManifestParser::sOnArrayEnd(void* ctx) { static_cast<FwManifestParser*>(ctx)->close(); }
