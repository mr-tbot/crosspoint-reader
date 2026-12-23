#pragma once

enum class HomeMenuItem {
  NONE,
  FILE_BROWSER,
  LIBRARY,
  PLUGINS,
  OPDS_BROWSER,
  FILE_TRANSFER,
  SETTINGS_MENU,
#if FREEINK_DEVICE_MURPHY
  // The Murphy list home's rows from the earlier Murphy firmware (HomeMenuIndex.h).
  RECENTS,
  AUDIO,
#endif
};
