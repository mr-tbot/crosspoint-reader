#pragma once

#if FREEINK_DEVICE_MURPHY

#include <vector>

#include "RecentBooksStore.h"
#include "activities/UiListActivity.h"

// Murphy M3: the "Recent Books" home row of the earlier Murphy firmware. The
// recently opened books, newest first; a hold on one offers to remove it from
// the list (a touch hold: on this board a held OK key is Back or sleep). The last
// row opens the Library, which the Murphy home has no row for.
class RecentBooksActivity final : public UiListActivity {
  std::vector<RecentBook> books;
  std::vector<freeink::ui::ListItem> rows;  // books, then Library

  void loadBooks();
  void promptRemove(int index);

  int listCount() const override { return static_cast<int>(rows.size()); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void onRowLongPress(int index) override { promptRemove(index); }
  void onBackButton() override { onGoHome(); }
  const char* headerTitle() const override;
  void drawFooter() override;

 public:
  RecentBooksActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : UiListActivity("RecentBooks", renderer, mappedInput, /*wantsTouchLongPress=*/true) {}
  void onEnter() override;
  void onExit() override;
};

#endif  // FREEINK_DEVICE_MURPHY
