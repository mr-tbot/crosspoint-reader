#pragma once

// UI density. ThemeMetrics and the FreeInkUI touch sizes are tuned for the 480x800
// class at 220-260 PPI. The small panels (CROSSPOINT_SMALL_PANEL: Murphy M3
// 240x416, T-Deck Pro 240x320 in portrait) are about 130 PPI on half the
// canvas, so their pixel metrics scale down at compile time. 1.0 elsewhere,
// where every helper below returns its argument unchanged.
#ifndef CROSSPOINT_SMALL_PANEL
#define CROSSPOINT_SMALL_PANEL 0
#endif

// The owner's look (platformio.ini [owner_look]): set on the Murphy M3, LilyGo T5 S3
// and T-Deck Pro builds only.
#ifndef CROSSPOINT_OWNER_LOOK
#define CROSSPOINT_OWNER_LOOK 0
#endif

#if CROSSPOINT_SMALL_PANEL
#define CROSSPOINT_UI_DENSITY 0.6f
#else
#define CROSSPOINT_UI_DENSITY 1.0f
#endif

// Rounds half away from zero, so negative offsets scale symmetrically.
constexpr int scaledDim(const int v) {
  const float scaled = static_cast<float>(v) * CROSSPOINT_UI_DENSITY;
  return static_cast<int>(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
}

// Touch targets keep at least 28 px (5.5 mm at 130 PPI).
constexpr int MIN_SCALED_TOUCH_PX = 28;
constexpr int scaledTouchDim(const int v) {
  return (v >= MIN_SCALED_TOUCH_PX && scaledDim(v) < MIN_SCALED_TOUCH_PX) ? MIN_SCALED_TOUCH_PX : scaledDim(v);
}

static_assert(CROSSPOINT_UI_DENSITY != 1.0f || (scaledDim(-13) == -13 && scaledTouchDim(44) == 44),
              "density 1.0 must leave metrics unchanged");
