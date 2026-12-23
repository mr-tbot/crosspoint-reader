#pragma once

#include <cstdint>

// Settings files written by the earlier Murphy M3 firmware (a CrossPoint fork; its
// files carry the key "murphyReaderDefaultsV2"). Pure, so host tests run the
// loader's own rule.
namespace murphy_legacy {

// The firmware's "lineSpacing" 0..2 (Tight, Normal, Wide) multiplied the font's
// own line height, about 1.36 em for Noto, by 0.90 / 0.95 / 1.00 for Noto Sans and
// 0.95 / 1.00 / 1.10 for Noto Serif. Today's spacing multiplies the point size
// (LINE_SPACING_MULTIPLIERS: 1.0, 1.1, 1.2, 1.3, 1.45, ...). Returns the index whose
// line pitch is nearest, so pages keep their density: 7 pt Tight is 18 px before
// (line height 20 x 0.90) and after (14.6 px x 1.2). -1 for any other value.
constexpr int lineSpacingIndex(const uint8_t legacy, const bool serif) {
  constexpr int8_t SANS[] = {2, 3, 3};
  constexpr int8_t SERIF[] = {3, 3, 4};
  return legacy <= 2 ? (serif ? SERIF[legacy] : SANS[legacy]) : -1;
}

// The firmware had no light on/off setting: the light came on at boot at the saved
// "frontlightBrightness", and 0 was off. Today "frontlightOn" decides, and a file
// without it would leave the light off. Returns the value for a file without
// "frontlightOn" (-1: keep what the file says).
//
// A second kind of file needs the same answer: one the newer firmware saved again
// before it knew this rule. That save wrote "frontlightOn": 0 and dropped the earlier
// firmware's keys, so the file no longer says where it came from. What gives it away
// is "audioVolume": the earlier firmware wrote it and so does this build, and only the
// build in between left it out. Such a file with the light off and a brightness above
// 0 gets its light back, once (the save that follows writes "audioVolume").
constexpr int frontlightOn(const bool hasOnKey, const bool murphyFile, const bool hasVolumeKey, const uint8_t on,
                           const uint8_t brightness) {
  if (!hasOnKey) return murphyFile ? (brightness > 0 ? 1 : 0) : -1;
  return !hasVolumeKey && on == 0 && brightness > 0 ? 1 : -1;
}

}  // namespace murphy_legacy
