#include "FullScreenMessageActivity.h"

#include <GfxRenderer.h>

#include "fontIds.h"

void FullScreenMessageActivity::onEnter() {
  Activity::onEnter();

  const auto height = renderer.getLineHeight(UI_10_FONT_ID);
#if CROSSPOINT_SMALL_PANEL
  // Wrapped, so a sentence fits a narrow portrait panel (240 px on the small boards).
  constexpr int MAX_LINES = 4;
  const auto lines = renderer.wrappedText(UI_10_FONT_ID, text.c_str(), renderer.getScreenWidth() - 2 * height,
                                          MAX_LINES, style);
  int top = (renderer.getScreenHeight() - height * static_cast<int>(lines.size())) / 2;

  renderer.clearScreen();
  for (const auto& line : lines) {
    renderer.drawCenteredText(UI_10_FONT_ID, top, line.c_str(), true, style);
    top += height;
  }
#else
  const auto top = (renderer.getScreenHeight() - height) / 2;

  renderer.clearScreen();
  renderer.drawCenteredText(UI_10_FONT_ID, top, text.c_str(), true, style);
#endif
  renderer.displayBuffer(refreshMode);
}
