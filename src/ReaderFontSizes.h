#pragma once

#include <SdCardFontRegistry.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <vector>

#include "fontIds.h"

// Reader font size is stored as an actual point size (see CrossPointSettings::
// fontPointSize), not an abstract Small/Medium/Large slot. The selectable sizes
// therefore come from whichever family is active: the built-in or vector set
// below, or the .cpfont files a user installed for an SD family.

// The built-in Noto Sans family is compiled in at exactly these
// point sizes (see the global font objects in main.cpp). Small panels (about
// 130 PPI against 220-260 on the others) get smaller cuts.
#if CROSSPOINT_SMALL_PANEL
inline constexpr uint8_t BUILTIN_READER_POINT_SIZES[] = {5, 6, 7, 8, 9, 10};
#define BUILTIN_READER_FONT_IDS                                                                                  \
  {NOTOSANS_5_FONT_ID, NOTOSANS_6_FONT_ID, NOTOSANS_7_FONT_ID, NOTOSANS_8_FONT_ID, NOTOSANS_9_FONT_ID, \
   NOTOSANS_10_FONT_ID}
// The largest built-in reader size, for big readouts (go-to-percent, sliders).
#define BUILTIN_READER_LARGEST_FONT_ID NOTOSANS_10_FONT_ID
#else
inline constexpr uint8_t BUILTIN_READER_POINT_SIZES[] = {12, 14, 16, 18};
#define BUILTIN_READER_FONT_IDS {NOTOSANS_12_FONT_ID, NOTOSANS_14_FONT_ID, NOTOSANS_16_FONT_ID, NOTOSANS_18_FONT_ID}
#define BUILTIN_READER_LARGEST_FONT_ID NOTOSANS_18_FONT_ID
#endif

// Selects a built-in size without loading it; returns 0 for other font families.
inline int builtinReaderFontVariant(const int fontId, const float scale) {
  static constexpr int FAMILIES[][std::size(BUILTIN_READER_POINT_SIZES)] = {
      BUILTIN_READER_FONT_IDS,
  };
  for (const int* family : FAMILIES) {
    const int* end = family + std::size(BUILTIN_READER_POINT_SIZES);
    const int* base = std::find(family, end, fontId);
    if (base == end) continue;
    const float target = BUILTIN_READER_POINT_SIZES[base - family] * scale;
    size_t pick = scale < 1.0f ? 0 : static_cast<size_t>(base - family);
    for (size_t i = 0; i < std::size(BUILTIN_READER_POINT_SIZES); ++i) {
      const float points = BUILTIN_READER_POINT_SIZES[i];
      // Shrinking rounds down; growing takes the nearest available size.
      if (scale < 1.0f ? points <= target
                       : std::fabs(points - target) < std::fabs(BUILTIN_READER_POINT_SIZES[pick] - target)) {
        pick = i;
      }
    }
    return family[pick];
  }
  return 0;
}

// Vector (.ttf/.otf) fonts offer every whole point size from 8 through 22, and
// on the small panels (about 130 PPI) from 5 through 16, the range their
// built-in cuts start from.
#if CROSSPOINT_SMALL_PANEL
inline constexpr uint8_t VECTOR_READER_POINT_SIZES[] = {5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
#else
inline constexpr uint8_t VECTOR_READER_POINT_SIZES[] = {8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22};
#endif

// Point sizes selectable for the active reader font, ascending: the vector set
// or installed .cpfont sizes for a known SD family, otherwise the built-in set.
// Never returns empty.
std::vector<uint8_t> readerFontPointSizes(const SdCardFontRegistry* registry, const char* sdFamilyName);

// Closest entry in `sizes` (ascending, `count` > 0) to `pt`; ties resolve to the
// smaller size. Takes a raw range rather than a vector because getReaderFontId()
// runs inside the page render loop and must not allocate.
uint8_t snapToNearestPointSize(const uint8_t* sizes, size_t count, uint8_t pt);

inline uint8_t snapToNearestPointSize(const std::vector<uint8_t>& sizes, const uint8_t pt) {
  return sizes.empty() ? pt : snapToNearestPointSize(sizes.data(), sizes.size(), pt);
}

// The built-in reader font at the built-in size nearest pointSize. Does not
// allocate: the reader calls it in the page render loop.
inline int builtinReaderFontId(const uint8_t pointSize) {
  static constexpr int FONT_IDS[] = BUILTIN_READER_FONT_IDS;
  static_assert(std::size(FONT_IDS) == std::size(BUILTIN_READER_POINT_SIZES));
  const uint8_t pt =
      snapToNearestPointSize(BUILTIN_READER_POINT_SIZES, std::size(BUILTIN_READER_POINT_SIZES), pointSize);
  const auto* size = std::find(std::begin(BUILTIN_READER_POINT_SIZES), std::end(BUILTIN_READER_POINT_SIZES), pt);
  return FONT_IDS[size - std::begin(BUILTIN_READER_POINT_SIZES)];
}
