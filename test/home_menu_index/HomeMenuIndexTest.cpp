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

#if FREEINK_DEVICE_MURPHY
// The earlier Murphy firmware's list home.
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
#endif
