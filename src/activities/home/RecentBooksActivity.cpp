#if FREEINK_DEVICE_MURPHY

#include "RecentBooksActivity.h"

#include <I18n.h>
#include <Memory.h>

#include "MappedInputManager.h"
#include "activities/util/ConfirmationActivity.h"
#include "components/UITheme.h"
#include "components/UiAppHelpers.h"

namespace fui = freeink::ui;

void RecentBooksActivity::onEnter() {
  UiListActivity::onEnter();
  // Files deleted since the last visit leave the list here (the store also prunes in addBook).
  if (RECENT_BOOKS.pruneMissing()) RECENT_BOOKS.saveToFile();
  loadBooks();
}

void RecentBooksActivity::onExit() {
  UiListActivity::onExit();
  rows.clear();
  books.clear();
}

// rows point into books, so both change together, under the render lock once the screen is up.
void RecentBooksActivity::loadBooks() {
  books = RECENT_BOOKS.getBooks();
  rows.clear();
  rows.reserve(books.size() + 1);
  for (size_t i = 0; i < books.size(); ++i) {
    fui::ListItem item;
    item.label = books[i].title.empty() ? books[i].path.c_str() : books[i].title.c_str();
    if (!books[i].author.empty()) item.subtitle = books[i].author.c_str();
    item.icon = listIconFor(UITheme::getFileIcon(books[i].path), 32);
    item.actionValue = static_cast<int16_t>(i);
    rows.push_back(item);
  }
  fui::ListItem library;
  library.label = tr(STR_LIBRARY);
  library.icon = listIconFor(UIIcon::Library, 32);
  library.actionValue = static_cast<int16_t>(books.size());
  rows.push_back(library);
}

const char* RecentBooksActivity::headerTitle() const { return tr(STR_MENU_RECENT_BOOKS); }

void RecentBooksActivity::buildScreen(UiScreen& screen) {
  screen.setContentMarginFromScreen(safeAreaContentMargin(renderer));
  fui::ListProps props = makeListProps();
  props.items = rows.data();
  props.count = static_cast<uint16_t>(rows.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  syncListViewport(screen, props);
  screen.list(props);
}

void RecentBooksActivity::activateIndex(const int index) {
  if (index < 0 || index >= listCount()) return;
  app.clearTapFlash();
  if (index == static_cast<int>(books.size())) {
    activityManager.goToLibrary();
    return;
  }
  onSelectBook(books[index].path);
}

void RecentBooksActivity::promptRemove(const int index) {
  if (index < 0 || index >= static_cast<int>(books.size())) return;
  app.clearTapFlash();
  const std::string path = books[index].path;
  auto confirm = makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_REMOVE_FROM_RECENTS),
                                                         books[index].title);
  if (!confirm) return;
  startActivityForResult(std::move(confirm), [this, path](const ActivityResult& result) {
    if (result.isCancelled || !RECENT_BOOKS.removeByPath(path)) return;
    {
      RenderLock lock(*this);
      loadBooks();
      if (nav.selected >= listCount()) nav.selected = listCount() - 1;
      nav.follow(listCount());
    }
    requestUpdate(true);
  });
}

void RecentBooksActivity::drawFooter() {
  const auto labels = mappedInput.mapLabels(tr(STR_HOME), tr(STR_OPEN), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

#endif  // FREEINK_DEVICE_MURPHY
