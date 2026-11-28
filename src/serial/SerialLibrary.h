#pragma once

#if defined(CROSSPOINT_SERIAL_READER)
#include <memory>
#include <string>
#include <vector>

#include "SerialStore.h"

class GfxRenderer;
class MappedInputManager;

namespace SerialReader {
struct SerialChapter {
  std::string id;
  std::string title;
  std::string digest;
  std::string revision;
  uint32_t ordinal = 0;
  uint32_t bytes = 0;
  uint32_t textBytes = 0;
};

struct SerialBook {
  std::string id;
  std::string key;
  std::string title;
  std::string author;
  std::string checkedAt;
  std::string directoryRevision;
  uint32_t chapterCount = 0;
  std::string nextCursor;
  std::vector<SerialChapter> chapters;
  std::vector<SerialChapter> artifacts;
};

struct SerialContext {
  SerialBook book;
  SerialChapter chapter;
  ProgressRecord progress;
  std::string resumePath;
  std::string artifactPath;
  uint32_t lastSaveMs = 0;
  bool dirty = false;
};

struct PendingShelfRemoval {
  std::string bookId;
  std::string bookKey;
  std::string operationId;
};

class SerialLibrary {
 public:
  SerialStore store;
  bool begin();
  bool loadConfig(Config& config);
  bool saveConfig(const Config& config);
  bool loadShelf(std::vector<ShelfEntry>& shelf);
  bool saveShelf(const std::vector<ShelfEntry>& shelf);
  bool loadBook(const std::string& key, SerialBook& book);
  bool saveBook(const SerialBook& book);
  bool removeBook(const std::string& key);
  bool addBook(const SerialBook& book);
  bool loadPendingRemovals(std::vector<PendingShelfRemoval>& removals);
  bool acknowledgeShelfRemoval(const std::string& operationId);
  std::unique_ptr<SerialContext> open(const std::string& key, const std::string& chapterId = {});
  bool saveProgress(SerialContext& context, bool force);
  static std::string keyFor(const std::string& id);
  static std::string markerPath(const std::string& key);
  static bool markerKey(const std::string& path, std::string& key);

 private:
  std::vector<PendingShelfRemoval> pendingRemovals;
};

SerialLibrary& serialLibrary();
void openSerialShelf(GfxRenderer& renderer, MappedInputManager& input, const std::string& bookKey = {},
                     const std::string& chapterId = {});
}  // namespace SerialReader
#endif
