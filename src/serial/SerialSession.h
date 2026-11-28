#pragma once

#if defined(CROSSPOINT_SERIAL_READER)
#include <I18n.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>

#include "SerialJson.h"
#include "SerialLibrary.h"
#include "SerialTransport.h"

namespace SerialReader {
enum class SerialCommand : uint8_t { Test, Import, Refresh, Prepare, Directory, SyncShelf };
enum class SessionPhase : uint8_t { Idle, Connecting, Login, Fetching, Stopping, Complete, Failed, Recovery };

struct SessionSnapshot {
  SessionPhase phase = SessionPhase::Idle;
  StrId message = StrId::STR_CONNECTING;
  unsigned downloaded = 0;
  char loginUrl[MICROLINK_AUTH_URL_MAX]{};
};

// Stable owner: no worker or MicroLink callback borrows an activity.
class SerialSession {
 public:
  bool start(SerialCommand command, const std::string& bookKey = {}, const std::string& chapterId = {},
             const std::string& cursor = {});
  bool busy() const { return running.load(std::memory_order_acquire); }
  void cancel() { cancelled.store(true, std::memory_order_release); }
  void snapshot(SessionSnapshot& out);
  const std::string& completedBookKey() const { return bookKey; }
  bool beforeTransition();

 private:
  static void trampoline(void* context);
  void run();
  void publish(SessionPhase phase, StrId message, const char* login = nullptr);
  bool work();
  bool fetchJson(HttpMethod method, const std::string& path, SerialJson& response, const std::string& body = {},
                 const char* operationId = nullptr);
  bool loadRemoteBook(SerialBook& book, const std::string& id);
  bool loadDirectory(SerialBook& book, const std::string& cursor);
  bool acquire(SerialBook& book, const std::string& chapterId);
  bool downloadDescriptors(SerialBook& book, JsonArrayConst descriptors);
  bool uploadProgress(const SerialBook& book);
  bool syncShelf();

  SerialTransport transport;
  Config config;
  SerialCommand command = SerialCommand::Test;
  std::string bookKey;
  std::string chapterId;
  std::string cursor;
  HalMemory::PsramBuffer responseBytes;
  size_t responseLength = 0;
  uint32_t postJoinStartedMs = 0;
  std::atomic<bool> running{false};
  std::atomic<bool> cancelled{false};
  portMUX_TYPE snapshotLock = portMUX_INITIALIZER_UNLOCKED;
  SessionSnapshot status;
  StrId completion = StrId::STR_SERIAL_READY;
  StrId failure = StrId::STR_DOWNLOAD_FAILED;
  TaskHandle_t worker = nullptr;
};

SerialSession& serialSession();
bool serialResourceAdmission(bool alreadyStarted = false);
}  // namespace SerialReader
#endif
