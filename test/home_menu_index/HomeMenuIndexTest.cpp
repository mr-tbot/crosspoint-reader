#include <gtest/gtest.h>

#include <vector>

#include "activities/home/HomeMenuIndex.h"

namespace {

using Item = HomeMenuItem;

std::vector<Item> rows(const Item slot, const bool murphyRows) {
  std::vector<Item> out;
  for (int i = 0; i < home_menu::rowCount(slot, murphyRows); ++i)
    out.push_back(home_menu::indexToItem(i, slot, murphyRows));
  return out;
}

// Every row maps back to its own index.
void expectRoundTrip(const Item slot, const bool murphyRows) {
  const auto items = rows(slot, murphyRows);
  for (int i = 0; i < static_cast<int>(items.size()); ++i) {
    EXPECT_EQ(home_menu::itemToIndex(items[i], slot, murphyRows), i);
  }
  EXPECT_EQ(home_menu::indexToItem(static_cast<int>(items.size()), slot, murphyRows), Item::NONE);
}

}  // namespace

// Other boards, and the cover grid home on every board: unchanged.
TEST(HomeMenuIndex, DefaultRows) {
  const std::vector<Item> plain{Item::FILE_BROWSER, Item::LIBRARY, Item::FILE_TRANSFER, Item::SETTINGS_MENU};
  EXPECT_EQ(rows(Item::NONE, false), plain);
  const std::vector<Item> opds{Item::FILE_BROWSER, Item::LIBRARY, Item::OPDS_BROWSER, Item::FILE_TRANSFER,
                               Item::SETTINGS_MENU};
  EXPECT_EQ(rows(Item::OPDS_BROWSER, false), opds);
  for (const Item slot : {Item::NONE, Item::OPDS_BROWSER, Item::PLUGINS}) expectRoundTrip(slot, false);
  // OPDS without its row returns to File Transfer, which also opens it; Plugins without its row to the top.
  EXPECT_EQ(home_menu::itemToIndex(Item::OPDS_BROWSER, Item::NONE, false), 2);
  EXPECT_EQ(home_menu::itemToIndex(Item::PLUGINS, Item::OPDS_BROWSER, false), 0);
}

#if CROSSPOINT_OWNER_LOOK && CROSSPOINT_AUDIO_PLAYER
// The owner's look on the Murphy M3: the earlier Murphy firmware's list home, Audio row included.
TEST(HomeMenuIndex, MurphyRows) {
  const std::vector<Item> plain{Item::FILE_BROWSER, Item::RECENTS, Item::AUDIO, Item::FILE_TRANSFER,
                                Item::SETTINGS_MENU};
  EXPECT_EQ(rows(Item::NONE, true), plain);
  const std::vector<Item> opds{Item::FILE_BROWSER, Item::RECENTS,       Item::OPDS_BROWSER,
                               Item::AUDIO,        Item::FILE_TRANSFER, Item::SETTINGS_MENU};
  EXPECT_EQ(rows(Item::OPDS_BROWSER, true), opds);
  for (const Item slot : {Item::NONE, Item::OPDS_BROWSER, Item::PLUGINS}) expectRoundTrip(slot, true);
  // Library opens from Recent Books, so coming back from it lands there.
  EXPECT_EQ(home_menu::itemToIndex(Item::LIBRARY, Item::NONE, true), 1);
  EXPECT_EQ(home_menu::itemToIndex(Item::OPDS_BROWSER, Item::NONE, true), 3);
  EXPECT_EQ(home_menu::itemToIndex(Item::AUDIO, Item::PLUGINS, true), 3);
}
#elif CROSSPOINT_OWNER_LOOK
// The owner's look on the T5 S3 and the T-Deck Pro: the same rows without Audio.
TEST(HomeMenuIndex, OwnerRowsWithoutAudio) {
  const std::vector<Item> plain{Item::FILE_BROWSER, Item::RECENTS, Item::FILE_TRANSFER, Item::SETTINGS_MENU};
  EXPECT_EQ(rows(Item::NONE, true), plain);
  const std::vector<Item> opds{Item::FILE_BROWSER, Item::RECENTS, Item::OPDS_BROWSER, Item::FILE_TRANSFER,
                               Item::SETTINGS_MENU};
  EXPECT_EQ(rows(Item::OPDS_BROWSER, true), opds);
  const std::vector<Item> plugins{Item::FILE_BROWSER, Item::RECENTS, Item::PLUGINS, Item::FILE_TRANSFER,
                                  Item::SETTINGS_MENU};
  EXPECT_EQ(rows(Item::PLUGINS, true), plugins);
  for (const Item slot : {Item::NONE, Item::OPDS_BROWSER, Item::PLUGINS}) expectRoundTrip(slot, true);
  EXPECT_EQ(home_menu::itemToIndex(Item::LIBRARY, Item::NONE, true), 1);
  EXPECT_EQ(home_menu::itemToIndex(Item::RECENTS, Item::PLUGINS, true), 1);
  // OPDS without its row returns to File Transfer, which also opens it.
  EXPECT_EQ(home_menu::itemToIndex(Item::OPDS_BROWSER, Item::NONE, true), 2);
  EXPECT_EQ(home_menu::itemToIndex(Item::SETTINGS_MENU, Item::PLUGINS, true), 4);
  // Audio has no row on these boards: coming back from it lands on the top row.
  EXPECT_EQ(home_menu::itemToIndex(Item::AUDIO, Item::NONE, true), 0);
  EXPECT_EQ(home_menu::indexToItem(4, Item::NONE, true), Item::NONE);
}
#endif
