#pragma once

#if defined(CROSSPOINT_SERIAL_READER)
#include <array>

#include "activities/UiListActivity.h"
#include "serial/SerialSession.h"

class SerialActivity final : public UiListActivity {
 public:
  SerialActivity(GfxRenderer& renderer, MappedInputManager& input, std::string bookKey, std::string chapterId,
                 int64_t requestedOrdinal = -1);
  void onEnter() override;
  void onExit() override;
  void prepareForSleep() override;
  bool preventAutoSleep() override;
  bool handleHomeGesture() override;

 private:
  enum class View : uint8_t { Shelf, Book, Chapters, Settings, Status };
  enum class Action : uint8_t {
    OpenBook,
    Continue,
    Import,
    Refresh,
    Chapters,
    Download,
    Remove,
    Settings,
    Host,
    Port,
    Token,
    Test,
    Forget,
    NextPage,
    FirstPage,
    ShelfNext,
    ShelfFirst,
    SyncShelf,
    Chapter,
    Cancel,
    Back
  };
  struct Row {
    std::string label;
    std::string subtitle;
    Action action = Action::Back;
    size_t value = 0;
  };
  static constexpr size_t MAX_ROWS = 40;
  std::array<Row, MAX_ROWS> rows;
  std::array<freeink::ui::ListItem, MAX_ROWS> items;
  size_t rowCount = 0;
  size_t shelfOffset = 0;
  std::vector<SerialReader::ShelfEntry> shelf;
  std::unique_ptr<SerialReader::SerialBook> book;
  SerialReader::Config config;
  SerialReader::SessionSnapshot session;
  std::atomic<View> view{View::Shelf};
  View returnView = View::Shelf;
  StrId notice = StrId::STR_SERIAL_OFFLINE;
  std::string initialKey;
  std::string initialChapter;
  int64_t requestedOrdinal = -1;
  bool operationOwned = false;
  bool wifiOwned = false;
  bool leaveAfterStop = false;
  bool openAfterStop = false;
  unsigned lastDownloaded = 0;
  SerialReader::SessionPhase lastPhase = SerialReader::SessionPhase::Idle;

  int listCount() const override { return static_cast<int>(rowCount); }
  const char* headerTitle() const override;
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleCustomInput() override;
  void onBackButton() override;
  void rebuild();
  void add(StrId label, Action action, std::string subtitle = {}, size_t value = 0);
  void addText(std::string label, Action action, std::string subtitle = {}, size_t value = 0);
  void showBook(const std::string& key);
  void openChapter(const std::string& id = {});
  void beginOperation(SerialReader::SerialCommand command, const std::string& chapter = {},
                      const std::string& cursor = {});
  void editSetting(Action action);
  void importBook();
  void closeOwnedWifi();
};
#endif
