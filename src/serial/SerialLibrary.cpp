#include "SerialLibrary.h"

#if defined(CROSSPOINT_SERIAL_READER)
#include <Arduino.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_system.h>

#include <algorithm>
#include <ctime>

#include "SerialJson.h"

namespace SerialReader {
namespace {
bool boundedText(JsonVariantConst value, std::string& out, size_t cap, bool required = false) {
  if (value.isNull()) {
    out.clear();
    return !required;
  }
  if (!value.is<const char*>()) return false;
  const JsonString jsonText = value.as<JsonString>();
  const char* text = jsonText.c_str();
  if (jsonText.size() != strlen(text) || jsonText.size() > cap || (required && !*text)) return false;
  out = text;
  return true;
}

bool encode(SerialJson& json, std::string& out, size_t cap = 32 * 1024) {
  if (!json.valid() || json.document.overflowed() || measureJson(json.document) > cap) return false;
  out.reserve(measureJson(json.document) + 1);
  return serializeJson(json.document, out) > 0;
}

std::string newRemovalOperationId(const std::string& bookKey) {
  char suffix[9];
  snprintf(suffix, sizeof(suffix), "%08lx", static_cast<unsigned long>(esp_random()));
  return "rm-" + bookKey.substr(0, 16) + "-" + suffix;
}

void encodeChapter(JsonObject item, const SerialChapter& chapter) {
  item["chapter_id"] = chapter.id;
  item["title"] = chapter.title;
  item["ordinal"] = chapter.ordinal;
  if (!chapter.digest.empty()) {
    item["artifact_sha256"] = chapter.digest;
    item["content_revision"] = chapter.revision;
    item["artifact_bytes"] = chapter.bytes;
    item["text_bytes"] = chapter.textBytes;
  }
}

bool decodeChapters(JsonArrayConst items, std::vector<SerialChapter>& out, size_t cap, bool artifacts) {
  if (items.isNull() || items.size() > cap) return false;
  out.clear();
  out.reserve(cap);
  for (JsonObjectConst item : items) {
    SerialChapter chapter;
    if (!boundedText(item["chapter_id"], chapter.id, 64, true) || !isOpaqueId(chapter.id.c_str()) ||
        !boundedText(item["title"], chapter.title, 256) || !item["ordinal"].is<uint32_t>())
      return false;
    chapter.ordinal = item["ordinal"].as<uint32_t>();
    if (artifacts) {
      if (!boundedText(item["artifact_sha256"], chapter.digest, 64, true) || !isDigest(chapter.digest.c_str()) ||
          !boundedText(item["content_revision"], chapter.revision, 128, true) ||
          !item["artifact_bytes"].is<uint32_t>() || !item["text_bytes"].is<uint32_t>())
        return false;
      chapter.bytes = item["artifact_bytes"].as<uint32_t>();
      chapter.textBytes = item["text_bytes"].as<uint32_t>();
      if (!chapter.bytes || chapter.bytes > 512 * 1024 || chapter.textBytes > 256 * 1024) return false;
    }
    out.push_back(std::move(chapter));
  }
  return true;
}
}  // namespace

SerialLibrary& serialLibrary() {
  static SerialLibrary library;
  return library;
}

bool SerialLibrary::begin() { return store.recover() == StoreResult::Ok; }

std::string SerialLibrary::keyFor(const std::string& id) { return SerialStore::bookKeyForId(id.c_str()); }

std::string SerialLibrary::markerPath(const std::string& key) {
  return isDigest(key.c_str()) ? "/.crosspoint/serial/books/" + key + "/book.serial" : std::string();
}

bool SerialLibrary::markerKey(const std::string& path, std::string& key) {
  constexpr const char* PREFIX = "/.crosspoint/serial/books/";
  constexpr size_t PREFIX_BYTES = sizeof("/.crosspoint/serial/books/") - 1;
  if (path.compare(0, PREFIX_BYTES, PREFIX) != 0 || path.size() != PREFIX_BYTES + 64 + 12 ||
      path.compare(path.size() - 12, 12, "/book.serial") != 0)
    return false;
  key = path.substr(PREFIX_BYTES, 64);
  return isDigest(key.c_str());
}

bool SerialLibrary::loadConfig(Config& config) {
  std::string text;
  SerialJson json;
  config = {};
  const auto read = store.readConfig(text);
  if (read == StoreResult::NotFound) return true;
  if (read != StoreResult::Ok || !json.parse(text) || !boundedText(json.document["host"], config.serverHost, 64) ||
      !boundedText(json.document["token"], config.deviceToken, 256))
    return false;
  if (json.document["port"].is<uint32_t>()) {
    const uint32_t port = json.document["port"].as<uint32_t>();
    if (port > UINT16_MAX) return false;
    config.serverPort = static_cast<uint16_t>(port);
  } else if (!json.document["port"].isNull()) {
    return false;
  }
  return true;
}

bool SerialLibrary::saveConfig(const Config& config) {
  if (config.serverHost.size() > 64 || config.deviceToken.size() > 256) return false;
  SerialJson json;
  if (!json.valid()) return false;
  json.document["host"] = config.serverHost;
  json.document["port"] = config.serverPort;
  json.document["token"] = config.deviceToken;
  std::string text;
  return encode(json, text, STATE_MAX_BYTES) &&
         store.writeConfig(reinterpret_cast<const uint8_t*>(text.data()), text.size()) == StoreResult::Ok;
}

bool SerialLibrary::loadShelf(std::vector<ShelfEntry>& shelf) {
  std::string text;
  const auto result = store.readShelf(text);
  if (result == StoreResult::NotFound) {
    shelf.clear();
    pendingRemovals.clear();
    return true;
  }
  SerialJson json;
  if (result != StoreResult::Ok || !json.parse(text)) return false;
  JsonArrayConst items = json.document["items"].as<JsonArrayConst>();
  JsonArrayConst removals = json.document["removals"].as<JsonArrayConst>();
  if (items.isNull() || items.size() > 100 || removals.size() > 100) return false;
  shelf.clear();
  shelf.reserve(100);
  pendingRemovals.clear();
  pendingRemovals.reserve(removals.size());
  for (JsonObjectConst item : items) {
    ShelfEntry entry;
    if (!boundedText(item["book_id"], entry.bookId, 64, true) || !isOpaqueId(entry.bookId.c_str()) ||
        !boundedText(item["key"], entry.bookKey, 64, true) || entry.bookKey != keyFor(entry.bookId) ||
        !boundedText(item["title"], entry.title, 256, true) || !boundedText(item["author"], entry.author, 256))
      return false;
    shelf.push_back(std::move(entry));
  }
  for (JsonObjectConst item : removals) {
    PendingShelfRemoval removal;
    if (!boundedText(item["book_id"], removal.bookId, 64, true) || !isOpaqueId(removal.bookId.c_str()) ||
        !boundedText(item["key"], removal.bookKey, 64, true) || removal.bookKey != keyFor(removal.bookId) ||
        !boundedText(item["operation_id"], removal.operationId, 64, true) || !isOpaqueId(removal.operationId.c_str()))
      return false;
    pendingRemovals.push_back(std::move(removal));
  }
  return true;
}

bool SerialLibrary::saveShelf(const std::vector<ShelfEntry>& shelf) {
  if (shelf.size() > 100 || pendingRemovals.size() > 100) return false;
  for (const auto& entry : shelf) {
    if (!isOpaqueId(entry.bookId.c_str()) || entry.bookKey != keyFor(entry.bookId) || entry.title.size() > 256 ||
        entry.author.size() > 256)
      return false;
  }
  for (const auto& removal : pendingRemovals) {
    if (!isOpaqueId(removal.bookId.c_str()) || removal.bookKey != keyFor(removal.bookId) ||
        !isOpaqueId(removal.operationId.c_str()))
      return false;
  }
  SerialJson json;
  if (!json.valid()) return false;
  JsonArray items = json.document["items"].to<JsonArray>();
  for (const auto& entry : shelf) {
    JsonObject item = items.add<JsonObject>();
    item["book_id"] = entry.bookId;
    item["key"] = entry.bookKey;
    item["title"] = entry.title;
    item["author"] = entry.author;
  }
  JsonArray removals = json.document["removals"].to<JsonArray>();
  for (const auto& removal : pendingRemovals) {
    JsonObject item = removals.add<JsonObject>();
    item["book_id"] = removal.bookId;
    item["key"] = removal.bookKey;
    item["operation_id"] = removal.operationId;
  }
  std::string text;
  return encode(json, text) &&
         store.writeShelf(reinterpret_cast<const uint8_t*>(text.data()), text.size()) == StoreResult::Ok;
}

bool SerialLibrary::loadBook(const std::string& key, SerialBook& book) {
  std::string text;
  SerialJson json;
  if (!isDigest(key.c_str()) || store.readMetadata(key.c_str(), text) != StoreResult::Ok || !json.parse(text))
    return false;
  auto& doc = json.document;
  if (!boundedText(doc["book_id"], book.id, 64, true) || !isOpaqueId(book.id.c_str()) || keyFor(book.id) != key ||
      !boundedText(doc["title"], book.title, 256, true) || !boundedText(doc["author"], book.author, 256) ||
      !boundedText(doc["checked_at"], book.checkedAt, 64) ||
      !boundedText(doc["directory_revision"], book.directoryRevision, 128) ||
      !boundedText(doc["next_cursor"], book.nextCursor, 256))
    return false;
  const bool hasChapterCount = doc["chapter_count"].is<uint32_t>();
  if (hasChapterCount)
    book.chapterCount = doc["chapter_count"].as<uint32_t>();
  else if (!doc["chapter_count"].isNull())
    return false;
  if (book.chapterCount > 100000) return false;
  book.key = key;
  if (!decodeChapters(doc["chapters"], book.chapters, 32, false) ||
      !decodeChapters(doc["artifacts"], book.artifacts, 32, true))
    return false;
  if (!hasChapterCount) {
    for (const auto& chapter : book.chapters) book.chapterCount = std::max(book.chapterCount, chapter.ordinal);
    for (const auto& chapter : book.artifacts) book.chapterCount = std::max(book.chapterCount, chapter.ordinal);
  }
  return true;
}

bool SerialLibrary::saveBook(const SerialBook& book) {
  if (!isOpaqueId(book.id.c_str()) || book.key != keyFor(book.id) || book.title.empty() || book.title.size() > 256 ||
      book.author.size() > 256 || book.chapterCount > 100000 || book.chapters.size() > 32 || book.artifacts.size() > 32)
    return false;
  SerialJson json;
  if (!json.valid()) return false;
  auto& doc = json.document;
  doc["book_id"] = book.id;
  doc["title"] = book.title;
  doc["author"] = book.author;
  doc["checked_at"] = book.checkedAt;
  doc["directory_revision"] = book.directoryRevision;
  doc["chapter_count"] = book.chapterCount;
  doc["next_cursor"] = book.nextCursor;
  JsonArray chapters = doc["chapters"].to<JsonArray>();
  for (const auto& chapter : book.chapters) encodeChapter(chapters.add<JsonObject>(), chapter);
  JsonArray artifacts = doc["artifacts"].to<JsonArray>();
  for (const auto& chapter : book.artifacts) encodeChapter(artifacts.add<JsonObject>(), chapter);
  std::string text;
  if (!encode(json, text) || store.writeMetadata(book.key.c_str(), reinterpret_cast<const uint8_t*>(text.data()),
                                                 text.size()) != StoreResult::Ok)
    return false;
  const std::string marker = markerPath(book.key);
  if (!Storage.exists(marker.c_str())) {
    HalFile file;
    if (!Storage.ensureDirectoryExists(("/.crosspoint/serial/books/" + book.key).c_str()) ||
        !Storage.openFileForWrite("SERIAL", marker, file) || file.write("SERIAL1", 7) != 7 || !file.close())
      return false;
  }
  return true;
}

bool SerialLibrary::addBook(const SerialBook& book) {
  std::vector<ShelfEntry> shelf;
  if (!loadShelf(shelf) || !saveBook(book)) return false;
  pendingRemovals.erase(std::remove_if(pendingRemovals.begin(), pendingRemovals.end(),
                                       [&](const auto& item) { return item.bookKey == book.key; }),
                        pendingRemovals.end());
  auto it =
      std::find_if(shelf.begin(), shelf.end(), [&](const ShelfEntry& entry) { return entry.bookKey == book.key; });
  if (it != shelf.end()) {
    it->title = book.title;
    it->author = book.author;
  } else {
    if (shelf.size() >= 100) return false;
    shelf.push_back({book.id, book.key, book.title, book.author, 0});
  }
  return saveShelf(shelf);
}

bool SerialLibrary::removeBook(const std::string& key) {
  std::vector<ShelfEntry> shelf;
  if (!isDigest(key.c_str()) || !loadShelf(shelf)) return false;
  const auto entry =
      std::find_if(shelf.begin(), shelf.end(), [&](const ShelfEntry& item) { return item.bookKey == key; });
  if (entry == shelf.end()) return true;
  const std::string bookId = entry->bookId;
  shelf.erase(std::remove_if(shelf.begin(), shelf.end(), [&](const ShelfEntry& entry) { return entry.bookKey == key; }),
              shelf.end());
  const auto pending = std::find_if(pendingRemovals.begin(), pendingRemovals.end(),
                                    [&](const auto& item) { return item.bookKey == key; });
  if (pending == pendingRemovals.end()) pendingRemovals.push_back({bookId, key, newRemovalOperationId(key)});
  return saveShelf(shelf);
}

bool SerialLibrary::loadPendingRemovals(std::vector<PendingShelfRemoval>& removals) {
  std::vector<ShelfEntry> ignored;
  if (!loadShelf(ignored)) return false;
  removals = pendingRemovals;
  return true;
}

bool SerialLibrary::acknowledgeShelfRemoval(const std::string& operationId) {
  std::vector<ShelfEntry> shelf;
  if (!loadShelf(shelf)) return false;
  const auto oldSize = pendingRemovals.size();
  pendingRemovals.erase(std::remove_if(pendingRemovals.begin(), pendingRemovals.end(),
                                       [&](const auto& item) { return item.operationId == operationId; }),
                        pendingRemovals.end());
  return pendingRemovals.size() == oldSize || saveShelf(shelf);
}

std::unique_ptr<SerialContext> SerialLibrary::open(const std::string& key, const std::string& chapterId) {
  auto context = makeUniqueNoThrow<SerialContext>();
  if (!context) {
    LOG_ERR("SERIAL", "OOM: reading context (%u bytes)", unsigned(sizeof(SerialContext)));
    return nullptr;
  }
  if (!loadBook(key, context->book)) return nullptr;
  const auto result = store.readProgress(key.c_str(), context->progress);
  if (result != StoreResult::Ok && result != StoreResult::NotFound) return nullptr;
  const std::string wanted = !chapterId.empty() ? chapterId : context->progress.chapterId;
  auto it = context->book.artifacts.end();
  if (!wanted.empty() && context->progress.chapterId == wanted && !context->progress.contentRevision.empty()) {
    it =
        std::find_if(context->book.artifacts.begin(), context->book.artifacts.end(), [&](const SerialChapter& chapter) {
          return chapter.id == wanted && chapter.revision == context->progress.contentRevision;
        });
    if (it == context->book.artifacts.end()) {
      LOG_ERR("SERIAL", "Progress revision is not cached; refusing to open a different chapter revision");
      return nullptr;
    }
  } else {
    it = std::find_if(context->book.artifacts.begin(), context->book.artifacts.end(),
                      [&](const SerialChapter& chapter) { return wanted.empty() || chapter.id == wanted; });
  }
  if (it == context->book.artifacts.end()) return nullptr;
  context->chapter = *it;
  context->artifactPath = SerialStore::artifactPath(it->digest.c_str());
  HalFile file;
  if (store.openArtifact(it->digest.c_str(), file) != StoreResult::Ok || file.fileSize64() != it->bytes) return nullptr;
  context->resumePath = markerPath(key);
  if (context->progress.chapterId != it->id) {
    context->progress.bookId = context->book.id;
    context->progress.chapterId = it->id;
    context->progress.contentRevision = it->revision;
    context->progress.textOffset = 0;
    context->progress.pageHint = 0;
    context->progress.chapterFraction = 0;
  }
  return context;
}

bool SerialLibrary::saveProgress(SerialContext& context, bool force) {
  if (!context.dirty) return true;
  if (!force && millis() - context.lastSaveMs < 15000) return true;
  if (context.progress.sequence == UINT64_MAX) return false;
  const std::time_t now = std::time(nullptr);
  context.progress.updatedAt = now >= 946684800 ? static_cast<uint64_t>(now) : 0;
  ++context.progress.sequence;
  if (store.writeProgress(context.book.key.c_str(), context.progress) != StoreResult::Ok) {
    --context.progress.sequence;
    LOG_ERR("SERIAL", "Unable to commit reading progress");
    return false;
  }
  context.dirty = false;
  context.lastSaveMs = millis();
  return true;
}
}  // namespace SerialReader
#endif
