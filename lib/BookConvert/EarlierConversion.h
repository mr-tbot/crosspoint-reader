#pragma once

// The EPUB the earlier Murphy M3 firmware (before lib/BookConvert) converted a MOBI or PDF
// into: /.crosspoint/mobi_<hash>/book.epub or /.crosspoint/pdf_<hash>/book.epub, with
// src.bin beside it naming the source. That firmware then read book.epub as an ordinary
// EPUB, so the reading place belongs to book.epub's own path. Opening that file again
// keeps the place; converting again would start the book over.
//
// Pure functions only, so the host tests can check them against the owner's card.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

namespace bookconvert::earlier {

// std::hash<std::string> as libstdc++ computes it with a 32-bit size_t, as on the
// ESP32: _Hash_bytes, MurmurHash2 with seed 0xc70f6907, words read little-endian.
// Written out because a 64-bit host's std::hash gives other values.
inline uint32_t pathHash(const std::string_view s) {
  constexpr uint32_t m = 0x5bd1e995;
  const auto* p = reinterpret_cast<const uint8_t*>(s.data());
  size_t len = s.size();
  uint32_t hash = 0xc70f6907u ^ static_cast<uint32_t>(len);
  for (; len >= 4; p += 4, len -= 4) {
    uint32_t k = p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
    k *= m;
    k ^= k >> 24;
    k *= m;
    hash *= m;
    hash ^= k;
  }
  switch (len) {
    case 3:
      hash ^= p[2] << 16;
      [[fallthrough]];
    case 2:
      hash ^= p[1] << 8;
      [[fallthrough]];
    case 1:
      hash ^= p[0];
      hash *= m;
  }
  hash ^= hash >> 13;
  hash *= m;
  hash ^= hash >> 15;
  return hash;
}

// "/.crosspoint/mobi_a7c66239" for a MOBI-family source, "/.crosspoint/pdf_..." for a PDF.
inline std::string folder(const std::string_view sourcePath, const bool pdf) {
  char name[32];
  snprintf(name, sizeof(name), "/.crosspoint/%s_%08x", pdf ? "pdf" : "mobi",
           static_cast<unsigned>(pathHash(sourcePath)));
  return name;
}

// Whether src.bin (tag, tagLen bytes) says book.epub is what the earlier firmware made from
// the source now there (size, fingerprint as BookConvert computes them; the earlier firmware
// used the same fingerprint). Its own checks: MOBI {version 4, text length, fingerprint},
// PDF {version 2, size, fingerprint, pages}. A MOBI's text length needs the book parsed;
// the fingerprint already covers the size and samples the content.
inline bool tagMatches(const uint8_t* tag, const size_t tagLen, const bool pdf, const uint32_t size,
                       const uint32_t fingerprint) {
  uint32_t t[4] = {};
  if (tagLen != (pdf ? 16u : 12u)) return false;
  memcpy(t, tag, tagLen);
  return t[0] == (pdf ? 2u : 4u) && (!pdf || t[1] == size) && t[2] == fingerprint;
}

// Whether book.epub is to be opened instead of converting: src.bin matched and book.epub
// starts as a zip. (A conversion of this firmware's own takes precedence; the caller checks.)
inline bool useEarlier(const bool tagMatched, const uint8_t* epubHead, const size_t headLen) {
  return tagMatched && headLen >= 4 && memcmp(epubHead, "PK\x03\x04", 4) == 0;
}

// The path an earlier conversion syncs under. Every one of them is a file named book.epub, so
// by filename they would all share one document id on the sync server, and one book's place
// and bookmarks would land in another. The folder, one per source, stands in for the name:
// "/.crosspoint/mobi_a7c66239/book.epub" gives "/.crosspoint/mobi_a7c66239.epub". Empty for
// every other path.
inline std::string syncName(const std::string_view epubPath) {
  constexpr std::string_view root = "/.crosspoint/";
  constexpr std::string_view file = "/book.epub";
  if (epubPath.size() <= root.size() + file.size() || epubPath.substr(0, root.size()) != root ||
      epubPath.substr(epubPath.size() - file.size()) != file) {
    return "";
  }
  const std::string_view dir = epubPath.substr(root.size(), epubPath.size() - root.size() - file.size());
  const size_t prefix = dir.substr(0, 4) == "pdf_" ? 4 : dir.substr(0, 5) == "mobi_" ? 5 : 0;
  if (prefix == 0 || dir.size() != prefix + 8 || dir.find('/') != std::string_view::npos) return "";
  return std::string(epubPath.substr(0, epubPath.size() - file.size())) + ".epub";
}

}  // namespace bookconvert::earlier
