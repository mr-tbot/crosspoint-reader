#pragma once

enum class HomeMenuItem {
  NONE,
  FILE_BROWSER,
  LIBRARY,
  PLUGINS,
  OPDS_BROWSER,
  FILE_TRANSFER,
  SETTINGS_MENU,
#if CROSSPOINT_OWNER_LOOK
  // The owner's list home rows, from the earlier Murphy firmware (HomeMenuIndex.h).
  RECENTS,
  AUDIO,
#endif
};
