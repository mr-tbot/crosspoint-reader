// The settings file the owner's Murphy M3 wrote under the earlier Murphy firmware
// (murphy-m3-settings.json, copied as is), read with the rules
// CrossPointSettings::fromJson() applies on a Murphy build. fromJson() itself pulls
// in the settings UI and the HAL, so this runs the pure pieces it calls.
#include <ArduinoJson.h>
#include <gtest/gtest.h>

#include <cmath>
#include <fstream>
#include <iterator>
#include <sstream>

#include "ReaderFontSizes.h"
#include "fontIds.h"
#include "util/MurphyLegacySettings.h"

namespace {

JsonDocument loadMurphyFile() {
  std::ifstream in(MURPHY_SETTINGS_FILE);
  std::stringstream text;
  text << in.rdbuf();
  JsonDocument doc;
  EXPECT_FALSE(deserializeJson(doc, text.str()));
  return doc;
}

// GfxRenderer::getLineHeight(font, compression): point size at 150 DPI times the
// multiplier, rounded (EpdFontFamily::getSizeInPixels, FONT_RASTER_DPI).
int linePitch(const int pointSize, const float multiplier) {
  return static_cast<int>(pointSize * 150 / 72.0f * multiplier + 0.5f);
}

constexpr float LINE_SPACING_MULTIPLIERS[] = {1.0f, 1.1f, 1.2f, 1.3f, 1.45f, 1.6f, 1.75f};  // ReaderLineSpacing.h

}  // namespace

TEST(SmallPanelSettings, BuiltInSizesAreTheSmallCuts) {
  const uint8_t expected[] = {5, 6, 7, 8, 9, 10};
  ASSERT_EQ(std::size(BUILTIN_READER_POINT_SIZES), std::size(expected));
  for (size_t i = 0; i < std::size(expected); ++i) EXPECT_EQ(BUILTIN_READER_POINT_SIZES[i], expected[i]);
  EXPECT_EQ(builtinReaderFontId(5), NOTOSANS_5_FONT_ID);
  EXPECT_EQ(builtinReaderFontId(10), NOTOSANS_10_FONT_ID);
  // Sizes from other boards or SD families snap to the nearest small cut.
  EXPECT_EQ(builtinReaderFontId(14), NOTOSANS_10_FONT_ID);
  EXPECT_EQ(builtinReaderFontId(4), NOTOSANS_5_FONT_ID);
}

TEST(SmallPanelSettings, MurphyFileKeepsSevenPoint) {
  const JsonDocument doc = loadMurphyFile();
  // fromJson(): "fontSize" above 3 is a point size; the reader resolves it with
  // getReaderFontId() -> builtinReaderFontId() since the file names no SD family.
  const uint8_t fontSize = doc["fontSize"] | 0;
  ASSERT_EQ(fontSize, 7);
  EXPECT_TRUE(doc["sdFontFamilyName"].isNull());
  EXPECT_EQ(builtinReaderFontId(fontSize), NOTOSANS_7_FONT_ID);
  EXPECT_EQ(snapToNearestPointSize(BUILTIN_READER_POINT_SIZES, std::size(BUILTIN_READER_POINT_SIZES), fontSize), 7);
  // "fontFamily" 1 is the stored id of Noto Sans, the only built-in family.
  EXPECT_EQ(doc["fontFamily"] | 0, 1);
}

TEST(SmallPanelSettings, MurphyFileKeepsTightLinePitch) {
  const JsonDocument doc = loadMurphyFile();
  ASSERT_FALSE(doc["murphyReaderDefaultsV2"].isNull());
  ASSERT_TRUE(doc["lineHeight"].isNull());  // the pre-1.0 "lineSpacing" key, so fromJson() migrates it
  const uint8_t legacy = doc["lineSpacing"] | 9;
  ASSERT_EQ(legacy, 0);  // Tight
  const int index = murphy_legacy::lineSpacingIndex(legacy, (doc["fontFamily"] | 1) == 0);
  ASSERT_EQ(index, 2);
  // The earlier firmware: the 7 pt Noto Sans face's own line height (20 px, its
  // notosans_7_regular advanceY) times 0.90 for Tight.
  const int before = static_cast<int>(20 * 0.90f + 0.5f);
  EXPECT_EQ(linePitch(7, LINE_SPACING_MULTIPLIERS[index]), before);
  EXPECT_EQ(before, 18);
  // The generic rule (old Tight -> +10 %) would have been 2 px tighter.
  EXPECT_EQ(linePitch(7, LINE_SPACING_MULTIPLIERS[legacy + 1]), 16);
}

TEST(SmallPanelSettings, MurphyFileKeepsTheLightOn) {
  const JsonDocument doc = loadMurphyFile();
  ASSERT_TRUE(doc["frontlightOn"].isNull());
  const uint8_t brightness = doc["frontlightBrightness"] | 0;
  ASSERT_EQ(brightness, 20);
  // fromJson(): the light comes on at boot at the saved 20 %, as it did before.
  EXPECT_EQ(murphy_legacy::frontlightOn(false, !doc["murphyReaderDefaultsV2"].isNull(), !doc["audioVolume"].isNull(), 0,
                                        brightness),
            1);
  // Brightness 0 was off; a file from elsewhere without the key keeps the default.
  EXPECT_EQ(murphy_legacy::frontlightOn(false, true, true, 0, 0), 0);
  EXPECT_EQ(murphy_legacy::frontlightOn(false, false, false, 0, 20), -1);
}

// The card as it is after the newer firmware saved the file again: "frontlightOn": 0 written,
// the earlier firmware's keys gone, "audioVolume" among them.
TEST(SmallPanelSettings, MurphyFileSavedAgainGetsItsLightBack) {
  EXPECT_EQ(murphy_legacy::frontlightOn(true, false, false, 0, 20), 1);
  // Once this build has saved (it writes "audioVolume"), the stored choice stands: off stays off.
  EXPECT_EQ(murphy_legacy::frontlightOn(true, false, true, 0, 20), -1);
  EXPECT_EQ(murphy_legacy::frontlightOn(true, false, true, 1, 20), -1);
  // Brightness 0 has nothing to restore, and a light that is on is left alone.
  EXPECT_EQ(murphy_legacy::frontlightOn(true, false, false, 0, 0), -1);
  EXPECT_EQ(murphy_legacy::frontlightOn(true, false, false, 1, 20), -1);
}

TEST(SmallPanelSettings, MurphyLegacySpacingTable) {
  EXPECT_EQ(murphy_legacy::lineSpacingIndex(1, false), 3);
  EXPECT_EQ(murphy_legacy::lineSpacingIndex(2, false), 3);
  EXPECT_EQ(murphy_legacy::lineSpacingIndex(0, true), 3);
  EXPECT_EQ(murphy_legacy::lineSpacingIndex(2, true), 4);
  EXPECT_EQ(murphy_legacy::lineSpacingIndex(3, false), -1);
}

TEST(SmallPanelSettings, VectorSizesReachTheSmallCuts) {
  // SD TrueType fonts offer the built-in range too, so a 7 pt setting keeps 7 pt
  // when the reader switches to one.
  EXPECT_EQ(VECTOR_READER_POINT_SIZES[0], 5);
  EXPECT_EQ(VECTOR_READER_POINT_SIZES[std::size(VECTOR_READER_POINT_SIZES) - 1], 16);
  for (const uint8_t pt : BUILTIN_READER_POINT_SIZES) {
    EXPECT_EQ(snapToNearestPointSize(VECTOR_READER_POINT_SIZES, std::size(VECTOR_READER_POINT_SIZES), pt), pt);
  }
}
