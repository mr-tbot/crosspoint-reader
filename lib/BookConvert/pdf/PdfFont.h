#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "PdfDoc.h"
#include "PdfObject.h"

// One decoded font resource: maps show-string bytes to UTF-8. Primary path is
// the /ToUnicode CMap; simple fonts (Type1/TrueType/Type3) fall back to
// /Encoding (WinAnsi/MacRoman/Standard) plus /Differences via a glyph-name
// table. CID (Type0) fonts without ToUnicode cannot be mapped at all.
class PdfFont {
 public:
  // False when memory ran out (the font is then unusable).
  bool build(PdfDoc& doc, const PdfObj& fontDict);

  // Decode show-string bytes, appending UTF-8 until out holds maxOut bytes. False when
  // this font cannot map anything (CID without ToUnicode) — caller counts the loss.
  bool decode(const uint8_t* s, size_t len, std::string& out, size_t maxOut) const;

  size_t codeWidth() const { return codeBytes; }
  // Heap bytes held, for the cache budget.
  size_t heapBytes() const { return cmapCap * sizeof(MapEntry) + dstPool.capacity(); }

  uint64_t key = 0;       // cache key (PdfFontCache)
  uint32_t lastPage = 0;  // last page that used it (PdfFontCache)

 private:
  // Codes are at most two bytes, so 16 bits hold every code.
  struct MapEntry {
    uint16_t lo = 0;
    uint16_t hi = 0;
    uint16_t base = 0;    // first code of the CMap entry this piece comes from
    uint16_t dstLen = 0;  // UTF-16 code units; last unit += (code - base)
    uint32_t dstOfs = 0;  // into dstPool, in UTF-16 code units
  };

  void parseToUnicode(const uint8_t* d, size_t len);
  bool addEntry(uint32_t lo, uint32_t hi, const std::string& dstBytes);
  void sortMap();
  void splitOverlaps();
  bool mapCode(uint32_t code, std::string& out) const;

  // Sorted by lo and non-overlapping once build() returns. Nothrow storage: a CMap can
  // hold MAX_CMAP_ENTRIES entries.
  std::unique_ptr<MapEntry[]> cmap;
  size_t cmapCount = 0;
  size_t cmapCap = 0;
  ByteBuf dstPool;  // UTF-16BE code units
  bool outOfMemory = false;
  uint16_t simple[256] = {};  // simple-font byte -> Unicode
  bool hasToUnicode = false;
  bool isCID = false;
  uint8_t codeBytes = 1;
};

// Document-lifetime font cache, so fonts shared across pages are built (ToUnicode
// parsed) once. Keyed on the font object number, or for a direct font dict on a hash of
// its contents (equal dicts build equal fonts). A font used on the current page is never
// dropped (the interpreter holds pointers to it). Room for a new font is made by dropping
// the fonts least recently used on earlier pages; when the fonts of the current page alone
// fill MAX_FONTS or MAX_BYTES, a font not yet cached is refused for the rest of the page.
class PdfFontCache {
 public:
  // Fonts held, and their heap. A full two-byte ToUnicode map is about 1 MB.
  static constexpr size_t MAX_FONTS = 64;
  static constexpr size_t MAX_BYTES = 2u * 1024 * 1024;

  // fontRef: the value from a resources /Font dict (Ref or inline dict). Null when the
  // font is unusable or refused; the text then decodes as Latin-1.
  const PdfFont* get(PdfDoc& doc, const PdfObj* fontRef);
  // Call before each page. Fonts of earlier pages may be dropped from here on, which
  // invalidates pointers to them.
  void startPage() { page++; }

 private:
  // Drops fonts of earlier pages, least recently used first, until `fits` holds.
  template <typename Fits>
  void evictUntil(Fits fits);

  std::vector<std::unique_ptr<PdfFont>> fonts;
  size_t bytes = 0;
  uint32_t page = 1;
};
