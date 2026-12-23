

#pragma once

#include "components/themes/lyra/LyraTheme.h"

class GfxRenderer;

namespace Lyra3CoversMetrics {
constexpr ThemeMetrics values = [] {
  ThemeMetrics v = LyraMetrics::values;
#if CROSSPOINT_SMALL_PANEL
  // LyraMetrics::values is already scaled; the small panels' cap applies again.
  const int tile = scaledDim(300) < homeTileCap(v) ? scaledDim(300) : homeTileCap(v);
  v.homeCoverHeight += tile - v.homeCoverTileHeight;
  v.homeCoverTileHeight = tile;
#else
  v.homeCoverTileHeight = 300;
#endif
  v.homeRecentBooksCount = 3;
  return v;
}();
}  // namespace Lyra3CoversMetrics

class Lyra3CoversTheme : public LyraTheme {
 public:
  void drawRecentBookCover(GfxRenderer& renderer, Rect rect, const std::vector<RecentBook>& recentBooks,
                           const int selectorIndex, bool& coverRendered, bool& coverBufferStored, bool& bufferRestored,
                           std::function<bool()> storeCoverBuffer, int) const override;
  int homeCoverThumbHeight(const GfxRenderer& renderer) const override;
};
