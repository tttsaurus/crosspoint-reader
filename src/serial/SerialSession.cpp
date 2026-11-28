#include "SerialSession.h"

#if defined(CROSSPOINT_SERIAL_READER)
#include <HalPowerManager.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>
#include <mbedtls/sha256.h>

#include <algorithm>
#include <cstring>
#include <ctime>

#include "SerialPolicy.h"
#include "SilentRestart.h"

namespace SerialReader {
namespace {
constexpr uint32_t BATCH_MS = 90000;

bool field(JsonVariantConst value, std::string& out, size_t cap, bool required = true) {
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

StrId errorMessage(JsonVariantConst error) {
  const char* code = error["code"] | "";
  if (!strcmp(code, "DEVICE_UNAUTHORIZED")) return StrId::STR_SERIAL_AUTH;
  if (!strncmp(code, "PROVIDER_", 9)) return StrId::STR_SERIAL_PROVIDER_DOWN;
  if (!strcmp(code, "STORAGE_FULL")) return StrId::STR_SERIAL_CACHE_FULL;
  return StrId::STR_SERIAL_INVALID;
}

std::string quote(const std::string& value) {
  SerialJson json;
  if (!json.valid()) return {};
  json.document.set(value);
  std::string result;
  result.reserve(value.size() * 2 + 2);
  serializeJson(json.document, result);
  return result;
}

std::string deviceIdentifier(const std::string& token) {
  uint8_t digest[32];
  if (mbedtls_sha256(reinterpret_cast<const unsigned char*>(token.data()), token.size(), digest, 0) != 0) return {};
  static constexpr char HEX_DIGITS[] = "0123456789abcdef";
  char identifier[40] = "serial-";
  for (size_t i = 0; i < 16; ++i) {
    identifier[7 + i * 2] = HEX_DIGITS[digest[i] >> 4];
    identifier[8 + i * 2] = HEX_DIGITS[digest[i] & 0x0f];
  }
  identifier[39] = '\0';
  return identifier;
}
}  // namespace

bool serialResourceAdmission(bool alreadyStarted) {
  const auto internal = HalMemory::getInternalHeap();
  const auto psram = HalMemory::getPsramHeap();
  return Policy::admit({internal.freeBytes, internal.largestBlockBytes, psram.freeBytes, psram.largestBlockBytes},
                       alreadyStarted)
      .allowRequested;
}

SerialSession& serialSession() {
  static SerialSession session;
  return session;
}

void SerialSession::publish(SessionPhase phase, StrId message, const char* login) {
  portENTER_CRITICAL(&snapshotLock);
  status.phase = phase;
  status.message = message;
  if (login) snprintf(status.loginUrl, sizeof(status.loginUrl), "%s", login);
  portEXIT_CRITICAL(&snapshotLock);
}

void SerialSession::snapshot(SessionSnapshot& out) {
  portENTER_CRITICAL(&snapshotLock);
  out = status;
  portEXIT_CRITICAL(&snapshotLock);
}

bool SerialSession::start(SerialCommand next, const std::string& key, const std::string& chapter,
                          const std::string& nextCursor) {
  if (busy() || transport.isStarted() || !serialLibrary().loadConfig(config) || config.serverHost.empty() ||
      config.serverPort == 0 || config.deviceToken.empty() || !serialResourceAdmission())
    return false;
  command = next;
  bookKey = key;
  chapterId = chapter;
  cursor = nextCursor;
  failure = StrId::STR_DOWNLOAD_FAILED;
  completion = StrId::STR_SERIAL_READY;
  cancelled.store(false);
  portENTER_CRITICAL(&snapshotLock);
  status = {};
  status.phase = SessionPhase::Connecting;
  portEXIT_CRITICAL(&snapshotLock);
  running.store(true, std::memory_order_release);
  if (xTaskCreate(trampoline, "SerialAcquire", 8192, this, 1, &worker) != pdPASS) {
    running.store(false, std::memory_order_release);
    publish(SessionPhase::Failed, StrId::STR_MEMORY_ERROR);
    LOG_ERR("SERIAL", "OOM: acquisition task (8192 stack bytes)");
    return false;
  }
  return true;
}

void SerialSession::trampoline(void* context) {
  static_cast<SerialSession*>(context)->run();
  vTaskDelete(nullptr);
}

void SerialSession::run() {
  HalPowerManager::Lock power;
  responseBytes = HalMemory::allocatePsram(32 * 1024 + 1);
  bool success = false;
  if (!responseBytes) {
    LOG_ERR("SERIAL", "OOM: response buffer (32769 PSRAM bytes)");
    failure = StrId::STR_MEMORY_ERROR;
  } else if (transport.start(config)) {
    const uint32_t started = millis();
    const auto login = makeUniqueNoThrow<char[]>(MICROLINK_AUTH_URL_MAX);
    bool connected = false;
    while (login && !cancelled.load() && millis() - started < 120000) {
      const auto state = transport.poll(login.get(), MICROLINK_AUTH_URL_MAX);
      if (state == TailnetState::Connected) {
        connected = true;
        break;
      }
      if (state == TailnetState::NeedsLogin)
        publish(SessionPhase::Login, StrId::STR_SERIAL_WAIT_LOGIN, login.get());
      else if (state == TailnetState::AuthenticationFailed) {
        failure = StrId::STR_SERIAL_AUTH;
        break;
      } else if (state == TailnetState::Failed) {
        failure = StrId::STR_SERIAL_SERVER_DOWN;
        break;
      } else if (millis() - started > 30000) {
        failure = StrId::STR_SERIAL_SERVER_DOWN;
        break;
      }
      vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (connected && !cancelled.load()) {
      postJoinStartedMs = millis();
      publish(SessionPhase::Fetching, StrId::STR_DOWNLOADING);
      success = work();
    }
  } else {
    failure = StrId::STR_SERIAL_CONNECTION;
  }
  serialLibrary().store.abortArtifact();
  publish(SessionPhase::Stopping, StrId::STR_SERIAL_FINISHING);
  const uint32_t stopStarted = millis();
  bool stopped = transport.stop();
  while (!stopped && millis() - stopStarted < 15000) {
    vTaskDelay(pdMS_TO_TICKS(100));
    stopped = transport.stop();
  }
  responseBytes.reset();
  std::fill(config.deviceToken.begin(), config.deviceToken.end(), '\0');
  config.deviceToken.clear();
  if (stopped) {
    WiFi.disconnect(false);
    WiFi.mode(WIFI_OFF);
    if (cancelled.load())
      publish(SessionPhase::Failed, StrId::STR_SERIAL_CANCELLED);
    else if (success)
      publish(SessionPhase::Complete, completion);
    else
      publish(SessionPhase::Failed, failure);
  } else {
    LOG_ERR("SERIAL", "Tailnet stop timed out; controlled restart required");
    publish(SessionPhase::Recovery, StrId::STR_SERIAL_FINISHING);
  }
  worker = nullptr;
  running.store(false, std::memory_order_release);
}

bool SerialSession::beforeTransition() {
  if (busy()) {
    cancel();
    return false;
  }
  if (transport.isStarted()) {
    LOG_ERR("SERIAL", "Restarting after incomplete tailnet shutdown");
    silentRestart();
    return false;
  }
  return true;
}

bool SerialSession::fetchJson(HttpMethod method, const std::string& path, SerialJson& response, const std::string& body,
                              const char* operationId) {
  if (cancelled.load()) return false;
  uint32_t timeout = 10000;
  if (postJoinStartedMs != 0) {
    const uint32_t elapsed = millis() - postJoinStartedMs;
    if (elapsed >= BATCH_MS) {
      failure = StrId::STR_SERIAL_PREPARING;
      return false;
    }
    timeout = std::min<uint32_t>(timeout, BATCH_MS - elapsed);
  }
  responseLength = 0;
  const CancelCheck cancelCheck{[](void* self) { return static_cast<SerialSession*>(self)->cancelled.load(); }, this};
  const ResponseSink sink{[](void* self, const uint8_t* data, size_t length) {
                            auto& session = *static_cast<SerialSession*>(self);
                            if (length > 32 * 1024 - session.responseLength) return false;
                            memcpy(session.responseBytes.get() + session.responseLength, data, length);
                            session.responseLength += length;
                            return true;
                          },
                          this};
  const RequestLimits limits{32 * 1024, timeout, std::min<uint32_t>(5000, timeout)};
  const auto result = transport.request(method, path.c_str(), reinterpret_cast<const uint8_t*>(body.data()),
                                        body.size(), limits, cancelCheck, sink, operationId);
  if (!result) {
    failure = StrId::STR_SERIAL_SERVER_DOWN;
    return false;
  }
  if (!response.parse(reinterpret_cast<const char*>(responseBytes.get()), responseLength)) {
    failure = StrId::STR_SERIAL_PROTOCOL;
    return false;
  }
  if (result.httpStatus < 200 || result.httpStatus >= 300) {
    failure = errorMessage(response.document["error"]);
    return false;
  }
  return true;
}

bool SerialSession::loadRemoteBook(SerialBook& book, const std::string& id) {
  if (!isOpaqueId(id.c_str())) return false;
  SerialJson response;
  if (!fetchJson(HttpMethod::Get, "/v1/books/" + id, response)) return false;
  auto& doc = response.document;
  if ((doc["schema"] | 0) != 1 || !field(doc["book_id"], book.id, 64) || book.id != id ||
      !field(doc["title"], book.title, 256) || !field(doc["author"], book.author, 256, false) ||
      !field(doc["checked_at"], book.checkedAt, 64) || !field(doc["directory_revision"], book.directoryRevision, 128) ||
      !doc["chapter_count"].is<uint32_t>() || doc["chapter_count"].as<uint32_t>() > 100000) {
    failure = StrId::STR_SERIAL_PROTOCOL;
    return false;
  }
  book.chapterCount = doc["chapter_count"].as<uint32_t>();
  book.key = SerialLibrary::keyFor(book.id);
  return true;
}

bool SerialSession::loadDirectory(SerialBook& book, const std::string& nextCursor) {
  SerialJson response;
  std::string path = "/v1/books/" + book.id + "/chapters?limit=32&revision=" + book.directoryRevision;
  if (!nextCursor.empty()) path += "&cursor=" + nextCursor;
  if (!fetchJson(HttpMethod::Get, path, response)) return false;
  JsonArrayConst items = response.document["items"].as<JsonArrayConst>();
  const char* revision = response.document["revision"] | "";
  const char* remoteBookId = response.document["book_id"] | "";
  if ((response.document["schema"] | 0) != 1 || strcmp(remoteBookId, book.id.c_str()) != 0 || items.isNull() ||
      items.size() > 32 || book.directoryRevision != revision) {
    failure = StrId::STR_SERIAL_PROTOCOL;
    return false;
  }
  book.chapters.clear();
  book.chapters.reserve(32);
  uint32_t previousOrdinal = 0;
  for (JsonObjectConst item : items) {
    SerialChapter chapter;
    if (!field(item["chapter_id"], chapter.id, 64) || !isOpaqueId(chapter.id.c_str()) ||
        !field(item["title"], chapter.title, 256) || !item["ordinal"].is<uint32_t>())
      return false;
    chapter.ordinal = item["ordinal"].as<uint32_t>();
    if (chapter.ordinal == 0 || chapter.ordinal > book.chapterCount ||
        (!book.chapters.empty() && chapter.ordinal != previousOrdinal + 1)) {
      failure = StrId::STR_SERIAL_PROTOCOL;
      return false;
    }
    previousOrdinal = chapter.ordinal;
    book.chapters.push_back(std::move(chapter));
  }
  book.nextCursor.clear();
  if (!field(response.document["next_cursor"], book.nextCursor, 256, false)) return false;
  return serialLibrary().saveBook(book);
}

bool SerialSession::downloadDescriptors(SerialBook& book, JsonArrayConst descriptors) {
  if (descriptors.isNull() || descriptors.size() > 9) return false;
  book.artifacts.reserve(32);
  for (int pass = 0; pass < 2; ++pass)
    for (JsonObjectConst descriptor : descriptors) {
      const char* id = descriptor["chapter_id"] | "";
      if ((chapterId == id) != (pass == 0)) continue;
      if (cancelled.load()) return false;
      SerialChapter chapter;
      const char* owner = descriptor["book_id"] | "";
      const bool required = id == chapterId;
      if (book.id != owner || !field(descriptor["chapter_id"], chapter.id, 64) || !isOpaqueId(chapter.id.c_str()) ||
          !field(descriptor["artifact_sha256"], chapter.digest, 64) || !isDigest(chapter.digest.c_str()) ||
          !field(descriptor["content_revision"], chapter.revision, 128) || !isDigest(chapter.revision.c_str()) ||
          !descriptor["artifact_bytes"].is<uint32_t>() || !descriptor["text_bytes"].is<uint32_t>() ||
          !descriptor["ordinal"].is<uint32_t>() || !field(descriptor["title"], chapter.title, 256)) {
        if (required) {
          failure = StrId::STR_SERIAL_PROTOCOL;
          return false;
        }
        continue;
      }
      chapter.bytes = descriptor["artifact_bytes"].as<uint32_t>();
      chapter.textBytes = descriptor["text_bytes"].as<uint32_t>();
      chapter.ordinal = descriptor["ordinal"].as<uint32_t>();
      if (chapter.ordinal == 0 || chapter.ordinal > book.chapterCount) {
        if (required) {
          failure = StrId::STR_SERIAL_PROTOCOL;
          return false;
        }
        continue;
      }
      const std::string path = "/v1/artifacts/" + chapter.digest + ".epub";
      if (!chapter.bytes || chapter.bytes > 512 * 1024 || chapter.textBytes > 256 * 1024 ||
          path != (descriptor["path"] | "")) {
        if (required) {
          failure = StrId::STR_SERIAL_PROTOCOL;
          return false;
        }
        continue;
      }
      const auto known = std::find_if(book.artifacts.begin(), book.artifacts.end(),
                                      [&](const SerialChapter& item) { return item.digest == chapter.digest; });
      HalFile existing;
      bool registered = false;
      if (serialLibrary().store.openArtifact(chapter.digest.c_str(), existing) != StoreResult::Ok ||
          existing.fileSize64() != chapter.bytes) {
        existing.close();
        if (!serialResourceAdmission(true)) {
          failure = StrId::STR_SERIAL_RESOURCE_LOW;
          return pass != 0;
        }
        ProgressRecord progress;
        const char* protectedDigest = nullptr;
        std::string protectedDigestStorage;
        if (serialLibrary().store.readProgress(book.key.c_str(), progress) == StoreResult::Ok &&
            !progress.chapterId.empty() && !progress.contentRevision.empty()) {
          const auto protectedArtifact =
              std::find_if(book.artifacts.begin(), book.artifacts.end(), [&](const SerialChapter& cached) {
                return cached.id == progress.chapterId && cached.revision == progress.contentRevision;
              });
          if (protectedArtifact != book.artifacts.end()) {
            protectedDigestStorage = protectedArtifact->digest;
            protectedDigest = protectedDigestStorage.c_str();
          }
        }
        const auto admitted = serialLibrary().store.beginArtifact(book.key.c_str(), chapter.digest.c_str(),
                                                                  chapter.bytes, protectedDigest);
        if (admitted != StoreResult::Ok) {
          failure =
              admitted == StoreResult::ResourceLow ? StrId::STR_SERIAL_RESOURCE_LOW : StrId::STR_SERIAL_CACHE_FULL;
          return pass != 0;
        }
        const ResponseSink sink{[](void*, const uint8_t* data, size_t count) {
                                  return serialLibrary().store.writeArtifact(data, count) == StoreResult::Ok;
                                },
                                nullptr};
        const CancelCheck check{[](void* self) { return static_cast<SerialSession*>(self)->cancelled.load(); }, this};
        const uint32_t elapsed = postJoinStartedMs == 0 ? BATCH_MS : millis() - postJoinStartedMs;
        if (elapsed >= BATCH_MS) {
          failure = StrId::STR_SERIAL_PREPARING;
          return pass != 0;
        }
        const uint32_t remaining = BATCH_MS - elapsed;
        const uint32_t requestTimeout = std::min<uint32_t>(30000, remaining);
        const auto result =
            transport.request(HttpMethod::Get, path.c_str(), nullptr, 0,
                              {chapter.bytes, requestTimeout, std::min<uint32_t>(5000, requestTimeout)}, check, sink);
        if (!result || result.httpStatus != 200 ||
            serialLibrary().store.commitArtifact(chapter.digest.c_str(), chapter.bytes) != StoreResult::Ok) {
          serialLibrary().store.abortArtifact();
          failure = StrId::STR_SERIAL_SERVER_DOWN;
          return pass != 0;
        }
        registered = true;
        portENTER_CRITICAL(&snapshotLock);
        ++status.downloaded;
        portEXIT_CRITICAL(&snapshotLock);
      }
      if (known == book.artifacts.end()) {
        existing.close();
        if (!registered) {
          const auto claimed = serialLibrary().store.pinArtifact(book.key.c_str(), chapter.digest.c_str());
          if (claimed != StoreResult::Ok) {
            failure = claimed == StoreResult::QuotaExceeded ? StrId::STR_SERIAL_CACHE_FULL : StrId::STR_SERIAL_INVALID;
            return !required;
          }
          serialLibrary().store.unpinArtifact(chapter.digest.c_str());
        }
        if (book.artifacts.size() >= 32) {
          ProgressRecord progress;
          const bool hasProgress = serialLibrary().store.readProgress(book.key.c_str(), progress) == StoreResult::Ok;
          book.artifacts.erase(
              std::remove_if(book.artifacts.begin(), book.artifacts.end(),
                             [&](const SerialChapter& cached) {
                               const bool protectedProgress = hasProgress && cached.id == progress.chapterId &&
                                                              cached.revision == progress.contentRevision;
                               const bool protectedRequest = cached.id == chapterId;
                               return !protectedProgress && !protectedRequest &&
                                      !Storage.exists(SerialStore::artifactPath(cached.digest.c_str()).c_str());
                             }),
              book.artifacts.end());
        }
        if (book.artifacts.size() >= 32) {
          ProgressRecord progress;
          const bool hasProgress = serialLibrary().store.readProgress(book.key.c_str(), progress) == StoreResult::Ok;
          const auto replace =
              std::find_if(book.artifacts.begin(), book.artifacts.end(), [&](const SerialChapter& cached) {
                const bool protectedProgress =
                    hasProgress && cached.id == progress.chapterId && cached.revision == progress.contentRevision;
                return !protectedProgress && cached.id != chapterId;
              });
          if (replace != book.artifacts.end()) book.artifacts.erase(replace);
        }
        if (book.artifacts.size() >= 32) {
          failure = StrId::STR_SERIAL_CACHE_FULL;
          return false;
        }
        book.artifacts.push_back(std::move(chapter));
        if (!serialLibrary().saveBook(book)) return false;
      }
    }
  return true;
}

bool SerialSession::acquire(SerialBook& book, const std::string& requested) {
  chapterId = requested;
  const uint32_t started = millis();
  std::string job;
  {
    SerialJson response;
    if (!fetchJson(HttpMethod::Post, "/v1/books/" + book.id + "/prepare", response,
                   "{\"chapter_id\":" + quote(requested) + "}"))
      return false;
    if ((response.document["schema"] | 0) != 1) return false;
    if (response.document["artifacts"].is<JsonArrayConst>() &&
        !downloadDescriptors(book, response.document["artifacts"]))
      return false;
    if (!field(response.document["job_id"], job, 64, false)) return false;
    if (job.empty()) return true;
  }
  const uint32_t waitStarted = millis();
  while (!cancelled.load() && millis() - waitStarted < 15000 && millis() - started < BATCH_MS) {
    SerialJson response;
    if (!fetchJson(HttpMethod::Get, "/v1/jobs/" + job, response)) return false;
    if ((response.document["schema"] | 0) != 1 || strcmp(response.document["job_id"] | "", job.c_str()) != 0) {
      failure = StrId::STR_SERIAL_PROTOCOL;
      return false;
    }
    if (response.document["result"].is<JsonArrayConst>() && !downloadDescriptors(book, response.document["result"]))
      return false;
    const char* state = response.document["state"] | "";
    if (!strcmp(state, "succeeded")) {
      const bool ready = std::any_of(book.artifacts.begin(), book.artifacts.end(), [&](const SerialChapter& item) {
        return item.id == requested && Storage.exists(SerialStore::artifactPath(item.digest.c_str()).c_str());
      });
      if (!ready) failure = StrId::STR_SERIAL_PROTOCOL;
      return ready;
    }
    if (!strcmp(state, "failed") || !strcmp(state, "retryable")) {
      failure = errorMessage(response.document["error"]);
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(500));
  }
  failure = StrId::STR_SERIAL_PREPARING;
  return std::any_of(book.artifacts.begin(), book.artifacts.end(), [&](const SerialChapter& item) {
    return item.id == requested && Storage.exists(SerialStore::artifactPath(item.digest.c_str()).c_str());
  });
}

bool SerialSession::uploadProgress(const SerialBook& book) {
  ProgressRecord progress;
  const auto read = serialLibrary().store.readProgress(book.key.c_str(), progress);
  if (read == StoreResult::NotFound) return true;
  if (read != StoreResult::Ok || progress.bookId != book.id || progress.chapterId.empty() ||
      progress.contentRevision.empty() || progress.sequence == 0 || progress.updatedAt < 946684800)
    return true;
  const std::time_t stamp = static_cast<std::time_t>(progress.updatedAt);
  std::tm utc{};
  if (!gmtime_r(&stamp, &utc)) return true;
  char updatedAt[25];
  if (strftime(updatedAt, sizeof(updatedAt), "%Y-%m-%dT%H:%M:%SZ", &utc) == 0) return true;
  const std::string deviceId = deviceIdentifier(config.deviceToken);
  if (deviceId.empty()) return false;
  const std::string body =
      "{\"schema\":1,\"device_id\":" + quote(deviceId) + ",\"sequence\":" + std::to_string(progress.sequence) +
      ",\"book_id\":" + quote(progress.bookId) + ",\"chapter_id\":" + quote(progress.chapterId) +
      ",\"content_revision\":" + quote(progress.contentRevision) +
      ",\"anchor_unit\":\"unicode_scalar\",\"text_offset\":" + std::to_string(progress.textOffset) +
      ",\"chapter_fraction\":" + std::to_string(static_cast<double>(progress.chapterFraction) / 10000.0) +
      ",\"layout_fingerprint\":" + quote(std::to_string(progress.layoutFingerprint)) +
      ",\"page_hint\":" + std::to_string(progress.pageHint) + ",\"updated_at\":" + quote(updatedAt) + "}";
  SerialJson response;
  if (!fetchJson(HttpMethod::Put, "/v1/progress/" + book.id, response, body) ||
      (response.document["schema"] | 0) != 1 || !response.document["accepted_sequence"].is<uint64_t>())
    return false;
  const uint64_t acknowledged = response.document["accepted_sequence"].as<uint64_t>();
  if (acknowledged > INT64_MAX || acknowledged < progress.sequence) return false;
  if (acknowledged > progress.sequence) {
    progress.sequence = acknowledged;
    return serialLibrary().store.writeProgress(book.key.c_str(), progress) == StoreResult::Ok;
  }
  return true;
}

bool SerialSession::syncShelf() {
  std::vector<PendingShelfRemoval> removals;
  if (!serialLibrary().loadPendingRemovals(removals)) return false;
  for (const auto& removal : removals) {
    SerialJson response;
    if (!fetchJson(HttpMethod::Delete, "/v1/shelf/items/" + removal.bookId, response, {}, removal.operationId.c_str()))
      return false;
    if (!serialLibrary().acknowledgeShelfRemoval(removal.operationId)) return false;
  }

  std::vector<ShelfEntry> remoteShelf;
  remoteShelf.reserve(32);
  std::string nextCursor;
  std::vector<PendingShelfRemoval> stillPending;
  if (!serialLibrary().loadPendingRemovals(stillPending)) return false;
  do {
    std::string path = "/v1/shelf?limit=32";
    if (!nextCursor.empty()) path += "&cursor=" + nextCursor;
    SerialJson response;
    if (!fetchJson(HttpMethod::Get, path, response)) return false;
    JsonArrayConst items = response.document["items"].as<JsonArrayConst>();
    if ((response.document["schema"] | 0) != 1 || items.isNull() || items.size() > 32 ||
        remoteShelf.size() + items.size() > 100)
      return false;
    for (JsonObjectConst item : items) {
      std::string id, title, author;
      if (!field(item["book_id"], id, 64) || !isOpaqueId(id.c_str()) || !field(item["title"], title, 256) ||
          !field(item["author"], author, 256, false) || !item["chapter_count"].is<uint32_t>() ||
          item["chapter_count"].as<uint32_t>() > 100000)
        return false;
      const std::string key = SerialLibrary::keyFor(id);
      const bool removed = std::any_of(stillPending.begin(), stillPending.end(),
                                       [&](const auto& pending) { return pending.bookKey == key; });
      if (removed) continue;
      SerialBook book;
      if (!serialLibrary().loadBook(key, book)) {
        if (!loadRemoteBook(book, id)) return false;
      }
      book.chapterCount = item["chapter_count"].as<uint32_t>();
      if (!serialLibrary().saveBook(book)) return false;
      remoteShelf.push_back({book.id, book.key, std::move(title), std::move(author), 0});
    }
    nextCursor.clear();
    if (!field(response.document["next_cursor"], nextCursor, 256, false)) return false;
  } while (!nextCursor.empty());
  if (!serialLibrary().saveShelf(remoteShelf)) return false;

  if (!bookKey.empty()) {
    SerialBook current;
    if (serialLibrary().loadBook(bookKey, current) && !uploadProgress(current))
      completion = StrId::STR_SERIAL_PROGRESS_PENDING;
  }
  return true;
}

bool SerialSession::work() {
  {
    SerialJson capabilities;
    if (!fetchJson(HttpMethod::Get, "/v1/capabilities", capabilities)) return false;
    if ((capabilities.document["schema"] | 0) != 1 || (capabilities.document["api_major"] | 0) != 1 ||
        (capabilities.document["artifact_version"] | 0) != 1 ||
        !capabilities.document["limits"]["array_page"].is<uint32_t>() ||
        (capabilities.document["limits"]["array_page"] | 0) == 0 ||
        (capabilities.document["limits"]["array_page"] | 0) > 32 ||
        !capabilities.document["limits"]["json_bytes"].is<uint32_t>() ||
        (capabilities.document["limits"]["json_bytes"] | 0) == 0 ||
        (capabilities.document["limits"]["json_bytes"] | 0) > 32 * 1024) {
      failure = StrId::STR_SERIAL_PROTOCOL;
      return false;
    }
  }
  if (command == SerialCommand::Test) return true;
  if (command == SerialCommand::SyncShelf) return syncShelf();
  auto book = makeUniqueNoThrow<SerialBook>();
  if (!book) {
    failure = StrId::STR_MEMORY_ERROR;
    return false;
  }
  if (command == SerialCommand::Import) {
    std::string id;
    {
      SerialJson response;
      if (!fetchJson(HttpMethod::Post, "/v1/imports", response, "{\"provider_ref\":" + quote(chapterId) + "}") ||
          !field(response.document["book_id"], id, 64))
        return false;
    }
    if (!loadRemoteBook(*book, id) || !loadDirectory(*book, {}) || !serialLibrary().addBook(*book)) return false;
    bookKey = book->key;
    return book->chapters.empty() || acquire(*book, book->chapters.front().id);
  }
  if (!serialLibrary().loadBook(bookKey, *book)) return false;
  if (command == SerialCommand::Refresh) {
    SerialJson response;
    if (!fetchJson(HttpMethod::Post, "/v1/books/" + book->id + "/refresh", response, "{}")) return false;
    std::string job;
    if (!field(response.document["job_id"], job, 64, false)) return false;
    const uint32_t started = millis();
    while (!job.empty() && millis() - started < 15000 && !cancelled.load()) {
      SerialJson result;
      if (!fetchJson(HttpMethod::Get, "/v1/jobs/" + job, result)) return false;
      if ((result.document["schema"] | 0) != 1 || strcmp(result.document["job_id"] | "", job.c_str()) != 0) {
        failure = StrId::STR_SERIAL_PROTOCOL;
        return false;
      }
      const char* state = result.document["state"] | "";
      if (!strcmp(state, "succeeded")) {
        job.clear();
        break;
      }
      if (!strcmp(state, "failed") || !strcmp(state, "retryable")) {
        failure = errorMessage(result.document["error"]);
        return false;
      }
      vTaskDelay(pdMS_TO_TICKS(500));
    }
    if (!job.empty()) {
      failure = StrId::STR_SERIAL_PREPARING;
      return false;
    }
    if (!loadRemoteBook(*book, book->id)) return false;
  }
  if (command == SerialCommand::Directory) return loadDirectory(*book, cursor);
  if (command == SerialCommand::Refresh) {
    if (!loadDirectory(*book, cursor)) return false;
    if (!uploadProgress(*book)) completion = StrId::STR_SERIAL_PROGRESS_PENDING;
    return true;
  }
  if (command == SerialCommand::Prepare) {
    if (chapterId.empty()) {
      ProgressRecord progress;
      if (serialLibrary().store.readProgress(bookKey.c_str(), progress) == StoreResult::Ok &&
          progress.bookId == book->id && !progress.chapterId.empty()) {
        chapterId = progress.chapterId;
      } else if (!book->chapters.empty()) {
        chapterId = book->chapters.front().id;
      } else {
        if (!loadDirectory(*book, {})) return false;
        if (book->chapters.empty()) return book->chapterCount == 0;
        chapterId = book->chapters.front().id;
      }
    }
    if (!acquire(*book, chapterId)) return false;
    if (!uploadProgress(*book)) completion = StrId::STR_SERIAL_PROGRESS_PENDING;
    return true;
  }
  return false;
}
}  // namespace SerialReader
#endif
