#pragma once

#include "activities/HomeMenuItem.h"

// Home menu rows below the recent books, as indexes. Pure, so host tests run it.
// Default: Browse Files, Library, the slot (Plugins or OPDS, when shown), File Transfer, Settings.
// Murphy M3 list home, as the earlier Murphy firmware had it: Browse Files, Recent Books, the slot,
// Audio (CROSSPOINT_AUDIO_PLAYER builds), File Transfer, Settings. Library opens from Recent Books.
// murphyRows is false for the cover grid home, whose tabs keep the default order.
namespace home_menu {

#if FREEINK_DEVICE_MURPHY && CROSSPOINT_AUDIO_PLAYER
constexpr int MURPHY_AUDIO_ROWS = 1;
#else
constexpr int MURPHY_AUDIO_ROWS = 0;
#endif

constexpr int rowCount(const HomeMenuItem slot, const bool murphyRows) {
  (void)murphyRows;
  int count = 4;  // Browse Files, Library (or Recent Books), File Transfer, Settings
#if FREEINK_DEVICE_MURPHY
  if (murphyRows) count += MURPHY_AUDIO_ROWS;
#endif
  return slot != HomeMenuItem::NONE ? count + 1 : count;
}

constexpr int itemToIndex(const HomeMenuItem item, const HomeMenuItem slot, const bool murphyRows) {
  (void)murphyRows;
  int i = 0;
  if (item == HomeMenuItem::FILE_BROWSER) return i;
  ++i;
#if FREEINK_DEVICE_MURPHY
  if (murphyRows && (item == HomeMenuItem::RECENTS || item == HomeMenuItem::LIBRARY)) return i;
#endif
  if (item == HomeMenuItem::LIBRARY) return i;
  ++i;
  if (slot != HomeMenuItem::NONE && item == slot) return i;
  if (item == HomeMenuItem::PLUGINS) return 0;
  if (slot != HomeMenuItem::NONE) ++i;
#if FREEINK_DEVICE_MURPHY
  if (murphyRows && MURPHY_AUDIO_ROWS) {
    if (item == HomeMenuItem::AUDIO) return i;
    ++i;
  }
#endif
  // File Transfer also opens the OPDS browser, so it returns there without its slot.
  if (item == HomeMenuItem::FILE_TRANSFER || item == HomeMenuItem::OPDS_BROWSER) return i;
  ++i;
  if (item == HomeMenuItem::SETTINGS_MENU) return i;
  return 0;
}

constexpr HomeMenuItem indexToItem(const int idx, const HomeMenuItem slot, const bool murphyRows) {
  (void)murphyRows;
  int i = 0;
  if (idx == i++) return HomeMenuItem::FILE_BROWSER;
#if FREEINK_DEVICE_MURPHY
  if (murphyRows) {
    if (idx == i++) return HomeMenuItem::RECENTS;
    if (slot != HomeMenuItem::NONE && idx == i++) return slot;
    if (MURPHY_AUDIO_ROWS && idx == i++) return HomeMenuItem::AUDIO;
    if (idx == i++) return HomeMenuItem::FILE_TRANSFER;
    if (idx == i) return HomeMenuItem::SETTINGS_MENU;
    return HomeMenuItem::NONE;
  }
#endif
  if (idx == i++) return HomeMenuItem::LIBRARY;
  if (slot != HomeMenuItem::NONE && idx == i++) return slot;
  if (idx == i++) return HomeMenuItem::FILE_TRANSFER;
  if (idx == i) return HomeMenuItem::SETTINGS_MENU;
  return HomeMenuItem::NONE;
}

}  // namespace home_menu
