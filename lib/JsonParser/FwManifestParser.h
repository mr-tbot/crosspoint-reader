#pragma once

#include <FwUpdate.h>
#include <StreamingJsonParser.h>

#include <cstddef>
#include <cstdint>

// Streams a firmware manifest ({"v":1,"entries":[...]}, contract v1) and keeps
// the one entry for this board and app. Other entries are skipped unchecked.
class FwManifestParser {
 public:
  FwManifestParser(const char* board, const char* app);

  FwManifestParser(const FwManifestParser&) = delete;
  FwManifestParser& operator=(const FwManifestParser&) = delete;

  void feed(const char* data, size_t len);

  enum class Result : uint8_t {
    Found,
    NoEntry,    // well-formed manifest without an entry for this board and app
    Malformed,  // bad JSON, wrong "v", truncated body, two entries for us, or a bad field in ours
  };
  // Call after the whole body was fed; fills `out` on Found.
  Result finish(fwupdate::Entry& out) const;

 private:
  enum class Key : uint8_t { None, V, Entries, Board, App, Version, Build, Size, Sha256, File, Sig };

  static void sOnKey(void* ctx, const char* key, size_t len);
  static void sOnString(void* ctx, const char* value, size_t len);
  static void sOnNumber(void* ctx, const char* value, size_t len);
  static void sOnOther(void* ctx);
  static void sOnBool(void* ctx, bool value);
  static void sOnObjectStart(void* ctx);
  static void sOnObjectEnd(void* ctx);
  static void sOnArrayStart(void* ctx);
  static void sOnArrayEnd(void* ctx);

  void open(bool isArray);
  void close();
  void commitEntry();

  StreamingJsonParser parser;
  const char* board;
  const char* app;

  fwupdate::Entry current;
  fwupdate::Entry selected;
  uint16_t fieldsSeen = 0;
  uint8_t depth = 0;
  Key key = Key::None;
  bool inEntries = false;
  bool currentBad = false;
  bool versionOk = false;
  bool closed = false;
  bool bad = false;
  uint8_t matches = 0;
  bool selectedValid = false;
};
