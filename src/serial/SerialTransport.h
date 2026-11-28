#pragma once

#if defined(CROSSPOINT_SERIAL_READER)

#include <microlink.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "HalMemory.h"
#include "SerialTypes.h"

namespace SerialReader {

enum class TailnetState : uint8_t {
  Offline,
  WaitingForWifi,
  Connecting,
  Registering,
  Connected,
  Reconnecting,
  NeedsLogin,
  AuthenticationFailed,
  Failed,
  Stopping,
};

enum class TransportError : uint8_t {
  None,
  InvalidConfiguration,
  Busy,
  TailnetUnavailable,
  Cancelled,
  DeadlineExceeded,
  ConnectFailed,
  SendFailed,
  ReceiveFailed,
  HeaderTooLarge,
  InvalidResponse,
  UnsupportedTransferEncoding,
  BodyTooLarge,
  BodyLengthMismatch,
  SinkRejected,
};

enum class HttpMethod : uint8_t { Get, Post, Put, Delete };

struct CancelCheck {
  bool (*cancelled)(void* context) = nullptr;
  void* context = nullptr;
};

struct ResponseSink {
  bool (*write)(void* context, const uint8_t* bytes, size_t length) = nullptr;
  void* context = nullptr;
};

struct RequestLimits {
  uint32_t maxBodyBytes = 32 * 1024;
  uint32_t totalTimeoutMs = 10 * 1000;
  uint32_t noProgressTimeoutMs = 5 * 1000;
};

struct RequestResult {
  TransportError error = TransportError::None;
  int httpStatus = 0;
  uint32_t bodyBytes = 0;
  bool chunked = false;

  explicit operator bool() const { return error == TransportError::None; }
};

// Owns exactly one MicroLink instance. The caller owns the finite operation
// worker and Wi-Fi selection/ownership; call start only after Wi-Fi is ready.
// Every request is synchronous and belongs on that worker, never the render
// task. On a stop timeout this object must remain alive and stop() be retried.
class SerialTransport {
 public:
  SerialTransport() = default;
  SerialTransport(const SerialTransport&) = delete;
  SerialTransport& operator=(const SerialTransport&) = delete;
  ~SerialTransport() = default;

  bool start(const Config& config);
  static bool forgetTailnet();
  TailnetState poll(char* loginUrl, size_t loginUrlCapacity);
  RequestResult request(HttpMethod method, const char* path, const uint8_t* body, size_t bodyLength,
                        const RequestLimits& limits, const CancelCheck& cancel, const ResponseSink& sink,
                        const char* operationId = nullptr);

  // false means MicroLink still owns live resources; keep this instance and
  // its operation owner, reject another session, and retry after the blocker
  // (for example an internal DNS/connect call) returns.
  bool stop();
  bool isStarted() const { return microlink_ != nullptr; }

 private:
  microlink_t* microlink_ = nullptr;
  uint32_t serverIp_ = 0;
  uint16_t serverPort_ = 0;
  char token_[257]{};
  HalMemory::PsramBuffer scratch_;
  std::atomic<bool> requestActive_{false};
  std::atomic<bool> stopRequested_{false};
};

}  // namespace SerialReader

#endif
