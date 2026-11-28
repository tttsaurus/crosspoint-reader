#include "SerialActivity.h"

#if defined(CROSSPOINT_SERIAL_READER)
#include <FontCacheManager.h>
#include <Memory.h>
#include <WiFi.h>

#include <algorithm>
#include <cstdlib>

#include "activities/network/WifiSelectionActivity.h"
#include "activities/reader/EpubReaderActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"
#include "serial/SerialLibrary.h"

using namespace SerialReader;
namespace fui = freeink::ui;

namespace SerialReader {
void openSerialShelf(GfxRenderer& renderer, MappedInputManager& input, const std::string& key,
                     const std::string& chapter) {
  auto activity = makeUniqueNoThrow<SerialActivity>(renderer, input, key, chapter);
  if (activity)
    activityManager.replaceActivity(std::move(activity));
  else
    LOG_ERR("SERIAL", "OOM: serial activity (%u bytes)", unsigned(sizeof(SerialActivity)));
}
}  // namespace SerialReader

SerialActivity::SerialActivity(GfxRenderer& renderer, MappedInputManager& input, std::string key, std::string chapter,
                               int64_t ordinal)
    : UiListActivity("SerialBooks", renderer, input),
      initialKey(std::move(key)),
      initialChapter(std::move(chapter)),
      requestedOrdinal(ordinal) {}

void SerialActivity::onEnter() {
  UiListActivity::onEnter();
  if (!serialLibrary().begin() || !serialLibrary().loadShelf(shelf)) notice = StrId::STR_SERIAL_INVALID;
  if (!initialKey.empty()) showBook(initialKey);
  if (requestedOrdinal >= 0 && book) {
    openAfterStop = true;
    beginOperation(SerialCommand::Prepare, initialChapter);
  } else if (!initialChapter.empty() && book)
    openChapter(initialChapter);
  rebuild();
}

void SerialActivity::closeOwnedWifi() {
  if (wifiOwned && !serialSession().busy()) {
    WiFi.disconnect(false);
    WiFi.mode(WIFI_OFF);
    wifiOwned = false;
  }
}

void SerialActivity::onExit() {
  if (operationOwned) serialSession().cancel();
  closeOwnedWifi();
  UiListActivity::onExit();
}

void SerialActivity::prepareForSleep() {
  if (operationOwned) serialSession().cancel();
}
bool SerialActivity::preventAutoSleep() { return operationOwned && serialSession().busy(); }

bool SerialActivity::handleHomeGesture() {
  if (!serialSession().busy()) return false;
  serialSession().cancel();
  leaveAfterStop = true;
  return true;
}

const char* SerialActivity::headerTitle() const {
  switch (view) {
    case View::Shelf:
      return tr(STR_SERIAL_BOOKS);
    case View::Book:
      return book ? book->title.c_str() : tr(STR_SERIAL_BOOKS);
    case View::Chapters:
      return tr(STR_SERIAL_CHAPTERS);
    case View::Settings:
      return tr(STR_SERIAL_CONNECTION);
    case View::Status:
      return tr(STR_SERIAL_BOOKS);
  }
  return nullptr;
}

void SerialActivity::add(StrId label, Action action, std::string subtitle, size_t value) {
  addText(I18N.get(label), action, std::move(subtitle), value);
}

void SerialActivity::addText(std::string label, Action action, std::string subtitle, size_t value) {
  if (rowCount >= MAX_ROWS) return;
  rows[rowCount++] = {std::move(label), std::move(subtitle), action, value};
}

void SerialActivity::rebuild() {
  RenderLock lock(*this);
  rowCount = 0;
  switch (view) {
    case View::Shelf:
      for (size_t i = shelfOffset; i < shelf.size() && i < shelfOffset + 32; ++i)
        addText(shelf[i].title, Action::OpenBook, shelf[i].author, i);
      if (shelfOffset + 32 < shelf.size()) add(StrId::STR_SERIAL_NEXT_PAGE, Action::ShelfNext);
      if (shelfOffset) add(StrId::STR_SERIAL_FIRST_PAGE, Action::ShelfFirst);
      add(StrId::STR_SERIAL_IMPORT, Action::Import);
      add(StrId::STR_SERIAL_SYNC_SHELF, Action::SyncShelf);
      add(StrId::STR_SERIAL_CONNECTION, Action::Settings);
      break;
    case View::Book:
      if (!book) break;
      add(StrId::STR_CONTINUE_READING, Action::Continue,
          book->checkedAt.empty() ? tr(STR_SERIAL_OFFLINE) : book->checkedAt);
      add(StrId::STR_SERIAL_CHAPTERS, Action::Chapters);
      add(StrId::STR_SERIAL_REFRESH, Action::Refresh);
      add(StrId::STR_SERIAL_DOWNLOAD_NEXT, Action::Download);
      add(StrId::STR_SERIAL_SYNC_SHELF, Action::SyncShelf);
      add(StrId::STR_SERIAL_REMOVE, Action::Remove);
      break;
    case View::Chapters:
      if (!book) break;
      for (size_t i = 0; i < book->chapters.size(); ++i) {
        const auto& chapter = book->chapters[i];
        const bool cached = std::any_of(book->artifacts.begin(), book->artifacts.end(), [&](const SerialChapter& item) {
          return item.id == chapter.id && Storage.exists(SerialStore::artifactPath(item.digest.c_str()).c_str());
        });
        addText(chapter.title, Action::Chapter, cached ? tr(STR_SERIAL_CACHED) : tr(STR_SERIAL_NOT_CACHED), i);
      }
      if (!book->nextCursor.empty()) add(StrId::STR_SERIAL_NEXT_PAGE, Action::NextPage);
      add(StrId::STR_SERIAL_FIRST_PAGE, Action::FirstPage);
      break;
    case View::Settings:
      serialLibrary().loadConfig(config);
      add(StrId::STR_SERIAL_HOST, Action::Host, config.serverHost);
      add(StrId::STR_SERIAL_PORT, Action::Port, config.serverPort ? std::to_string(config.serverPort) : "8765");
      add(StrId::STR_SERIAL_TOKEN, Action::Token, config.deviceToken.empty() ? tr(STR_NO_CREDENTIALS_MSG) : "********");
      add(StrId::STR_SERIAL_TEST, Action::Test);
      add(StrId::STR_SERIAL_FORGET, Action::Forget);
      break;
    case View::Status:
      add(notice, serialSession().busy() ? Action::Cancel : Action::Back, session.loginUrl);
      if (session.downloaded) {
        char count[64];
        snprintf(count, sizeof(count), tr(STR_SERIAL_DOWNLOADS_READY), session.downloaded);
        addText(count, serialSession().busy() ? Action::Cancel : Action::Back);
      }
      add(serialSession().busy() ? StrId::STR_CANCEL : StrId::STR_OK_BUTTON,
          serialSession().busy() ? Action::Cancel : Action::Back);
      break;
  }
  for (size_t i = 0; i < rowCount; ++i) {
    items[i] = {};
    items[i].label = rows[i].label.c_str();
    items[i].subtitle = rows[i].subtitle.empty() ? nullptr : rows[i].subtitle.c_str();
    items[i].actionValue = static_cast<int16_t>(i);
  }
  nav.requestSelection(std::clamp(nav.selected.load(), 0, std::max(0, static_cast<int>(rowCount) - 1)));
  requestUpdate();
}

void SerialActivity::showBook(const std::string& key) {
  auto loaded = makeUniqueNoThrow<SerialBook>();
  if (!loaded || !serialLibrary().loadBook(key, *loaded)) {
    notice = StrId::STR_SERIAL_INVALID;
    return;
  }
  RenderLock lock(*this);
  book = std::move(loaded);
  view = View::Book;
}

void SerialActivity::openChapter(const std::string& id) {
  if (!book) return;
  auto context = serialLibrary().open(book->key, id);
  if (context) {
    auto reader = EpubReaderActivity::createSerial(renderer, mappedInput, std::move(context));
    if (reader) activityManager.replaceActivity(std::move(reader));
    return;
  }
  std::string target = id;
  if (target.empty()) {
    ProgressRecord progress;
    if (serialLibrary().store.readProgress(book->key.c_str(), progress) == StoreResult::Ok)
      target = progress.chapterId;
    else if (!book->chapters.empty())
      target = book->chapters.front().id;
  }
  openAfterStop = true;
  initialChapter = target;
  beginOperation(SerialCommand::Prepare, target);
}

void SerialActivity::beginOperation(SerialCommand command, const std::string& chapter, const std::string& cursor) {
  if (serialSession().busy() || WiFi.getMode() != WIFI_MODE_NULL) {
    notice = StrId::STR_SERIAL_FINISHING;
    return;
  }
  if (!serialLibrary().loadConfig(config) || config.serverHost.empty() || !config.serverPort ||
      config.deviceToken.empty()) {
    view = View::Settings;
    notice = StrId::STR_NO_CREDENTIALS_MSG;
    return;
  }
  {
    RenderLock lock(*this);
    if (auto* cache = renderer.getFontCacheManager()) cache->releaseSdFontCaches();
  }
  if (!serialResourceAdmission()) {
    notice = StrId::STR_SERIAL_RESOURCE_LOW;
    view = View::Status;
    return;
  }
  auto wifi = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput);
  if (!wifi) {
    notice = StrId::STR_MEMORY_ERROR;
    view = View::Status;
    return;
  }
  returnView = view.load();
  wifiOwned = true;
  const std::string key = book ? book->key : std::string();
  startActivityForResult(std::move(wifi), [this, command, chapter, cursor, key](const ActivityResult& result) {
    if (result.isCancelled || WiFi.status() != WL_CONNECTED) {
      closeOwnedWifi();
      openAfterStop = false;
      notice = StrId::STR_SERIAL_CANCELLED;
    } else {
      operationOwned = serialSession().start(command, key, chapter, cursor);
      if (!operationOwned) {
        closeOwnedWifi();
        openAfterStop = false;
        notice = StrId::STR_SERIAL_RESOURCE_LOW;
      } else
        notice = StrId::STR_CONNECTING;
    }
    view = View::Status;
    lastPhase = SessionPhase::Idle;
    rebuild();
  });
}

void SerialActivity::editSetting(Action action) {
  const bool token = action == Action::Token;
  const StrId label = token                    ? StrId::STR_SERIAL_TOKEN
                      : action == Action::Port ? StrId::STR_SERIAL_PORT
                                               : StrId::STR_SERIAL_HOST;
  const std::string initial = token                    ? config.deviceToken
                              : action == Action::Port ? std::to_string(config.serverPort ? config.serverPort : 8765)
                                                       : config.serverHost;
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(
      renderer, mappedInput, I18N.get(label), initial, token ? 256 : 64, token ? InputType::Password : InputType::Text);
  if (!keyboard) return;
  startActivityForResult(std::move(keyboard), [this, action](const ActivityResult& result) {
    if (result.isCancelled) return;
    const auto* input = std::get_if<KeyboardResult>(&result.data);
    if (!input) return;
    if (action == Action::Host)
      config.serverHost = input->text;
    else if (action == Action::Token)
      config.deviceToken = input->text;
    else {
      char* end = nullptr;
      const unsigned long port = strtoul(input->text.c_str(), &end, 10);
      if (!end || *end || !port || port > 65535) {
        notice = StrId::STR_SERIAL_INVALID;
        rebuild();
        return;
      }
      config.serverPort = static_cast<uint16_t>(port);
    }
    // Save incomplete setup too; connection admission validates all fields.
    if (!config.serverPort) config.serverPort = 8765;
    if (!serialLibrary().saveConfig(config)) notice = StrId::STR_SERIAL_INVALID;
    rebuild();
  });
}

void SerialActivity::importBook() {
  auto keyboard =
      makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_SERIAL_BOOK_ID), "", 256, InputType::Url);
  if (!keyboard) return;
  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    if (result.isCancelled) return;
    const auto* input = std::get_if<KeyboardResult>(&result.data);
    if (input && !input->text.empty()) {
      beginOperation(SerialCommand::Import, input->text);
      rebuild();
    }
  });
}

void SerialActivity::activateIndex(int index) {
  if (index < 0 || size_t(index) >= rowCount) return;
  app.clearTapFlash();
  const auto action = rows[index].action;
  const size_t value = rows[index].value;
  switch (action) {
    case Action::OpenBook:
      if (value < shelf.size()) showBook(shelf[value].bookKey);
      break;
    case Action::Continue:
      openChapter();
      break;
    case Action::Import:
      importBook();
      break;
    case Action::Refresh:
      beginOperation(SerialCommand::Refresh);
      break;
    case Action::Chapters:
      view = View::Chapters;
      break;
    case Action::Download: {
      std::string id = initialChapter;
      if (book && id.empty()) {
        ProgressRecord progress;
        if (serialLibrary().store.readProgress(book->key.c_str(), progress) == StoreResult::Ok)
          id = progress.chapterId;
        else if (!book->chapters.empty())
          id = book->chapters.front().id;
      }
      beginOperation(SerialCommand::Prepare, id);
      break;
    }
    case Action::Remove:
      if (book && serialLibrary().removeBook(book->key)) {
        {
          RenderLock lock(*this);
          book.reset();
          view = View::Shelf;
        }
        serialLibrary().loadShelf(shelf);
      }
      break;
    case Action::Settings:
      view = View::Settings;
      break;
    case Action::Host:
    case Action::Port:
    case Action::Token:
      editSetting(action);
      break;
    case Action::Test:
      beginOperation(SerialCommand::Test);
      break;
    case Action::Forget:
      notice = SerialTransport::forgetTailnet() ? StrId::STR_SERIAL_READY : StrId::STR_SERIAL_FINISHING;
      returnView = View::Settings;
      view = View::Status;
      break;
    case Action::NextPage:
      if (book) beginOperation(SerialCommand::Directory, {}, book->nextCursor);
      break;
    case Action::FirstPage:
      beginOperation(SerialCommand::Directory);
      break;
    case Action::ShelfNext:
      shelfOffset += 32;
      nav.reset();
      break;
    case Action::ShelfFirst:
      shelfOffset = 0;
      nav.reset();
      break;
    case Action::SyncShelf:
      beginOperation(SerialCommand::SyncShelf);
      break;
    case Action::Chapter:
      if (book && value < book->chapters.size()) openChapter(book->chapters[value].id);
      break;
    case Action::Cancel:
      serialSession().cancel();
      openAfterStop = false;
      break;
    case Action::Back:
      onBackButton();
      return;
  }
  rebuild();
}

bool SerialActivity::handleCustomInput() {
  if (!operationOwned) return false;
  serialSession().snapshot(session);
  if (session.phase != lastPhase || session.downloaded != lastDownloaded) {
    notice = session.message;
    lastPhase = session.phase;
    lastDownloaded = session.downloaded;
    rebuild();
  }
  if (serialSession().busy()) return false;
  if (session.phase == SessionPhase::Recovery) {
    serialSession().beforeTransition();
    return true;
  }
  operationOwned = false;
  wifiOwned = false;
  serialLibrary().loadShelf(shelf);
  const std::string key = serialSession().completedBookKey();
  if (!key.empty()) showBook(key);
  if (leaveAfterStop) {
    activityManager.goHome();
    return true;
  }
  if (openAfterStop && session.phase == SessionPhase::Complete && book) {
    openAfterStop = false;
    if (requestedOrdinal >= 0) {
      const auto found = std::find_if(book->artifacts.begin(), book->artifacts.end(), [&](const SerialChapter& item) {
        return item.ordinal == static_cast<uint32_t>(requestedOrdinal);
      });
      if (found != book->artifacts.end())
        initialChapter = found->id;
      else {
        notice = StrId::STR_SERIAL_LAST_SAVED;
        requestedOrdinal = -1;
        view = View::Status;
        rebuild();
        return true;
      }
      requestedOrdinal = -1;
    }
    auto context = serialLibrary().open(book->key, initialChapter);
    if (context) {
      auto reader = EpubReaderActivity::createSerial(renderer, mappedInput, std::move(context));
      if (reader) activityManager.replaceActivity(std::move(reader));
      return true;
    }
  }
  openAfterStop = false;
  view = View::Status;
  rebuild();
  return false;
}

void SerialActivity::onBackButton() {
  if (serialSession().busy()) {
    serialSession().cancel();
    openAfterStop = false;
    return;
  }
  switch (view) {
    case View::Shelf:
      activityManager.goHome();
      return;
    case View::Book: {
      RenderLock lock(*this);
      book.reset();
      view = View::Shelf;
      break;
    }
    case View::Chapters:
      view = View::Book;
      break;
    case View::Settings:
      view = View::Shelf;
      break;
    case View::Status:
      view = book ? View::Book : returnView;
      break;
  }
  nav.reset();
  rebuild();
}

void SerialActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(
      fui::Insets{int16_t(metrics.topPadding + metrics.headerHeight), 0, int16_t(metrics.buttonHintsHeight), 0});
  fui::ListProps props;
  props.items = items.data();
  props.count = static_cast<uint16_t>(rowCount);
  props.action = ACTION_ROW;
  props.subtitleText = screen.theme().smallText;
  props.subtitleText.maxLines = view == View::Status ? 8 : 2;
  syncListViewport(screen, props);
  screen.list(props);
}
#endif
