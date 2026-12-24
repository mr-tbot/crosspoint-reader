#pragma once

#include "activities/HomeMenuItem.h"

// Home menu rows below the recent books, as indexes. Pure, so host tests run it.
// Default: Browse Files, Library, the slot (Plugins or OPDS, when shown), File Transfer, Settings.
// The owner's look (CROSSPOINT_OWNER_LOOK: Murphy M3, LilyGo T5 S3, T-Deck Pro), the list home of the
// earlier Murphy firmware: Browse Files, Recent Books, the slot, Audio (CROSSPOINT_AUDIO_PLAYER builds),
// File Transfer, Settings. Library opens from Recent Books.
// ownerRows is false for the cover grid home, whose tabs keep the default order.
namespace home_menu {

#if CROSSPOINT_OWNER_LOOK && CROSSPOINT_AUDIO_PLAYER
constexpr int OWNER_AUDIO_ROWS = 1;
#else
constexpr int OWNER_AUDIO_ROWS = 0;
#endif

constexpr int rowCount(const HomeMenuItem slot, const bool ownerRows) {
  (void)ownerRows;
  int count = 4;  // Browse Files, Library (or Recent Books), File Transfer, Settings
#if CROSSPOINT_OWNER_LOOK
  if (ownerRows) count += OWNER_AUDIO_ROWS;
#endif
  return slot != HomeMenuItem::NONE ? count + 1 : count;
}

constexpr int itemToIndex(const HomeMenuItem item, const HomeMenuItem slot, const bool ownerRows) {
  (void)ownerRows;
  int i = 0;
  if (item == HomeMenuItem::FILE_BROWSER) return i;
  ++i;
#if CROSSPOINT_OWNER_LOOK
  if (ownerRows && (item == HomeMenuItem::RECENTS || item == HomeMenuItem::LIBRARY)) return i;
#endif
  if (item == HomeMenuItem::LIBRARY) return i;
  ++i;
  if (slot != HomeMenuItem::NONE && item == slot) return i;
  if (item == HomeMenuItem::PLUGINS) return 0;
  if (slot != HomeMenuItem::NONE) ++i;
#if CROSSPOINT_OWNER_LOOK
  if (ownerRows && OWNER_AUDIO_ROWS) {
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

constexpr HomeMenuItem indexToItem(const int idx, const HomeMenuItem slot, const bool ownerRows) {
  (void)ownerRows;
  int i = 0;
  if (idx == i++) return HomeMenuItem::FILE_BROWSER;
#if CROSSPOINT_OWNER_LOOK
  if (ownerRows) {
    if (idx == i++) return HomeMenuItem::RECENTS;
    if (slot != HomeMenuItem::NONE && idx == i++) return slot;
    if (OWNER_AUDIO_ROWS && idx == i++) return HomeMenuItem::AUDIO;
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
