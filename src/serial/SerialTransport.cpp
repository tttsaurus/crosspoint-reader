#include "SerialTransport.h"

#if defined(CROSSPOINT_SERIAL_READER)

#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace SerialReader {
namespace {

std::atomic<bool> sSessionOwned{false};

constexpr uint32_t MAX_TOKEN_BYTES = 256;
constexpr uint32_t MAX_PATH_BYTES = 512;
constexpr uint32_t MAX_REQUEST_BODY_BYTES = 8 * 1024;
constexpr uint32_t MAX_RESPONSE_HEADER_BYTES = 8 * 1024;
constexpr uint32_t MAX_HEADER_LINE_BYTES = 1024;
constexpr size_t IO_CHUNK_BYTES = 1024;
constexpr size_t REQUEST_HEAD_BYTES = 1536;
constexpr size_t HEADER_LINE_BYTES = MAX_HEADER_LINE_BYTES + 1;
constexpr size_t REQUEST_SCRATCH_BYTES = REQUEST_HEAD_BYTES + HEADER_LINE_BYTES + IO_CHUNK_BYTES;

uint64_t nowMs() { return static_cast<uint64_t>(esp_timer_get_time() / 1000); }

bool isCancelled(const CancelCheck& cancel) { return cancel.cancelled != nullptr && cancel.cancelled(cancel.context); }

struct OperationCancel {
  const CancelCheck* caller = nullptr;
  const std::atomic<bool>* stopRequested = nullptr;
};

bool cancelOperation(void* context) {
  const auto* operation = static_cast<const OperationCancel*>(context);
  return operation->stopRequested->load() || isCancelled(*operation->caller);
}

bool parseIpv4(const std::string& text, uint32_t& hostOrder) {
  if (text.empty()) return false;
  uint32_t value = 0;
  unsigned int octet = 0;
  uint8_t count = 0;
  bool haveDigit = false;
  for (const char c : text) {
    if (c >= '0' && c <= '9') {
      haveDigit = true;
      octet = octet * 10 + static_cast<unsigned int>(c - '0');
      if (octet > 255) return false;
    } else if (c == '.' && haveDigit && count < 3) {
      value = (value << 8) | octet;
      octet = 0;
      haveDigit = false;
      ++count;
    } else {
      return false;
    }
  }
  if (!haveDigit || count != 3) return false;
  hostOrder = (value << 8) | octet;
  // The owner config is specifically a Tailscale IPv4. Refuse any address
  // outside 100.64.0.0/10 so a bad setting cannot become a LAN/public fallback.
  return (hostOrder & 0xffc00000U) == 0x64400000U;
}

bool validPath(const char* path) {
  if (path == nullptr || path[0] != '/') return false;
  size_t length = 0;
  for (; path[length] != '\0'; ++length) {
    const unsigned char c = static_cast<unsigned char>(path[length]);
    if (length >= MAX_PATH_BYTES || c < 0x21 || c == 0x7f || c == '\r' || c == '\n') return false;
  }
  return length > 0;
}

bool validOperationId(const char* operationId) {
  if (operationId == nullptr) return true;
  size_t length = 0;
  for (; operationId[length] != '\0'; ++length) {
    if (length >= 64) return false;
    const char c = operationId[length];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
          c == '.' || c == ':'))
      return false;
  }
  return length > 0;
}

const char* methodName(HttpMethod method) {
  switch (method) {
    case HttpMethod::Get:
      return "GET";
    case HttpMethod::Post:
      return "POST";
    case HttpMethod::Put:
      return "PUT";
    case HttpMethod::Delete:
      return "DELETE";
  }
  return nullptr;
}

struct Reader {
  microlink_tcp_socket_t* socket = nullptr;
  uint64_t deadlineMs = 0;
  uint32_t noProgressMs = 0;
  uint64_t lastProgressMs = 0;
  CancelCheck cancel{};
  TransportError error = TransportError::None;

  bool ready() {
    if (isCancelled(cancel)) {
      error = TransportError::Cancelled;
      return false;
    }
    const uint64_t now = nowMs();
    if (now >= deadlineMs || now - lastProgressMs >= noProgressMs) {
      error = TransportError::DeadlineExceeded;
      return false;
    }
    return true;
  }

  int receive(uint8_t* buffer, size_t capacity) {
    while (ready()) {
      const uint64_t remaining = deadlineMs - nowMs();
      const uint64_t stalled = noProgressMs - (nowMs() - lastProgressMs);
      const uint32_t waitMs = static_cast<uint32_t>(std::min<uint64_t>({remaining, stalled, 250}));
      const int received = microlink_tcp_recv(socket, buffer, capacity, waitMs);
      if (received > 0) {
        lastProgressMs = nowMs();
        return received;
      }
      if (received < 0) {
        error = TransportError::ReceiveFailed;
        return -1;
      }
    }
    return -1;
  }

  bool exact(uint8_t* buffer, size_t length) {
    size_t offset = 0;
    while (offset < length) {
      const int count = receive(buffer + offset, length - offset);
      if (count <= 0) return false;
      offset += static_cast<size_t>(count);
    }
    return true;
  }

  bool line(char* buffer, size_t capacity, uint32_t* aggregateBytes) {
    size_t length = 0;
    bool sawCr = false;
    while (ready()) {
      uint8_t c = 0;
      if (!exact(&c, 1)) return false;
      if (aggregateBytes != nullptr) {
        if (++*aggregateBytes > MAX_RESPONSE_HEADER_BYTES) {
          error = TransportError::HeaderTooLarge;
          return false;
        }
      }
      if (sawCr) {
        if (c != '\n') {
          error = TransportError::InvalidResponse;
          return false;
        }
        buffer[length] = '\0';
        return true;
      }
      if (c == '\r') {
        sawCr = true;
        continue;
      }
      if (c < 0x20 && c != '\t') {
        error = TransportError::InvalidResponse;
        return false;
      }
      if (c == '\n' || length + 1 >= capacity || length >= MAX_HEADER_LINE_BYTES) {
        error = TransportError::HeaderTooLarge;
        return false;
      }
      buffer[length++] = static_cast<char>(c);
    }
    return false;
  }
};

bool sendAll(microlink_tcp_socket_t* socket, const uint8_t* data, size_t length, uint64_t deadline,
             uint32_t noProgressTimeoutMs, uint64_t& lastProgressMs, const CancelCheck& cancel) {
  size_t offset = 0;
  while (offset < length) {
    const uint64_t before = nowMs();
    if (isCancelled(cancel) || before >= deadline || before - lastProgressMs >= noProgressTimeoutMs) return false;
    const size_t count = std::min(IO_CHUNK_BYTES, length - offset);
    const uint64_t now = nowMs();
    const uint64_t sendDeadline = std::min<uint64_t>(deadline, lastProgressMs + noProgressTimeoutMs);
    if (now >= sendDeadline ||
        microlink_tcp_send_bounded(socket, data + offset, count, static_cast<uint32_t>(sendDeadline - now),
                                   cancel.cancelled, cancel.context) != ESP_OK)
      return false;
    offset += count;
    lastProgressMs = nowMs();
  }
  return true;
}

bool parseStatusLine(const char* line, int& status) {
  if (std::strlen(line) < 12) return false;
  if (std::strncmp(line, "HTTP/1.1 ", 9) != 0 && std::strncmp(line, "HTTP/1.0 ", 9) != 0) return false;
  if (line[9] < '0' || line[9] > '9' || line[10] < '0' || line[10] > '9' || line[11] < '0' || line[11] > '9' ||
      (line[12] != '\0' && line[12] != ' '))
    return false;
  status = (line[9] - '0') * 100 + (line[10] - '0') * 10 + (line[11] - '0');
  return status >= 100 && status <= 599;
}

bool parseDecimal(const char* value, uint32_t& output) {
  if (*value == '\0') return false;
  uint64_t parsed = 0;
  for (const char* p = value; *p; ++p) {
    if (*p < '0' || *p > '9') return false;
    parsed = parsed * 10 + static_cast<uint32_t>(*p - '0');
    if (parsed > UINT32_MAX) return false;
  }
  output = static_cast<uint32_t>(parsed);
  return true;
}

bool parseHex(const char* value, uint32_t& output) {
  if (*value == '\0') return false;
  uint64_t parsed = 0;
  for (const char* p = value; *p; ++p) {
    uint32_t digit = 0;
    if (*p >= '0' && *p <= '9')
      digit = static_cast<uint32_t>(*p - '0');
    else if (*p >= 'a' && *p <= 'f')
      digit = static_cast<uint32_t>(*p - 'a' + 10);
    else if (*p >= 'A' && *p <= 'F')
      digit = static_cast<uint32_t>(*p - 'A' + 10);
    else
      return false;
    parsed = (parsed << 4) | digit;
    if (parsed > UINT32_MAX) return false;
  }
  output = static_cast<uint32_t>(parsed);
  return true;
}

bool equalIgnoreCase(const char* a, const char* b) {
  while (*a && *b) {
    char ca = *a++;
    char cb = *b++;
    if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca + ('a' - 'A'));
    if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb + ('a' - 'A'));
    if (ca != cb) return false;
  }
  return *a == '\0' && *b == '\0';
}

}  // namespace

bool SerialTransport::start(const Config& config) {
  if (microlink_ != nullptr || requestActive_.load() || config.deviceToken.empty() ||
      config.deviceToken.size() > MAX_TOKEN_BYTES || config.serverPort == 0 || !parseIpv4(config.serverHost, serverIp_))
    return false;
  for (const unsigned char c : config.deviceToken) {
    if (c <= 0x20 || c == 0x7f || c == '\r' || c == '\n') return false;
  }
  bool unowned = false;
  if (!sSessionOwned.compare_exchange_strong(unowned, true)) return false;
  stopRequested_.store(false);
  scratch_ = HalMemory::allocatePsram(REQUEST_SCRATCH_BYTES);
  if (!scratch_) {
    sSessionOwned.store(false);
    return false;
  }
  std::memcpy(token_, config.deviceToken.data(), config.deviceToken.size());
  token_[config.deviceToken.size()] = '\0';
  serverPort_ = config.serverPort;

  microlink_config_t mlConfig{};
  mlConfig.auth_key = nullptr;  // interactive enrollment; no reusable image key
  mlConfig.device_name = "crosspoint-x4c";
  mlConfig.enable_derp = true;
  mlConfig.enable_stun = true;
  mlConfig.enable_disco = true;
  mlConfig.max_peers = 4;
  microlink_ = microlink_init(&mlConfig);
  if (microlink_ == nullptr) {
    scratch_.reset();
    std::memset(token_, 0, sizeof(token_));
    sSessionOwned.store(false);
    return false;
  }
  if (microlink_start(microlink_) != ESP_OK) {
    stopRequested_.store(true);
    if (microlink_stop(microlink_) == ESP_OK) {
      microlink_destroy(microlink_);
      microlink_ = nullptr;
      scratch_.reset();
      std::memset(token_, 0, sizeof(token_));
      stopRequested_.store(false);
      sSessionOwned.store(false);
    }
    return false;
  }
  return true;
}

TailnetState SerialTransport::poll(char* loginUrl, size_t loginUrlCapacity) {
  if (loginUrl != nullptr && loginUrlCapacity > 0) loginUrl[0] = '\0';
  if (microlink_ == nullptr) return TailnetState::Offline;
  const microlink_state_t state = microlink_get_state(microlink_);
  switch (state) {
    case ML_STATE_IDLE:
      return TailnetState::Offline;
    case ML_STATE_WIFI_WAIT:
      return TailnetState::WaitingForWifi;
    case ML_STATE_CONNECTING:
      return TailnetState::Connecting;
    case ML_STATE_REGISTERING:
      return TailnetState::Registering;
    case ML_STATE_CONNECTED:
      return TailnetState::Connected;
    case ML_STATE_RECONNECTING:
      return TailnetState::Reconnecting;
    case ML_STATE_ERROR:
      return TailnetState::Failed;
    case ML_STATE_AUTH_FAILED:
      return TailnetState::AuthenticationFailed;
    case ML_STATE_NEEDS_LOGIN:
      if (loginUrl != nullptr && loginUrlCapacity > 0) {
        (void)microlink_get_auth_url(microlink_, loginUrl, loginUrlCapacity);
      }
      return TailnetState::NeedsLogin;
  }
  return TailnetState::Failed;
}

RequestResult SerialTransport::request(HttpMethod method, const char* path, const uint8_t* body, size_t bodyLength,
                                       const RequestLimits& limits, const CancelCheck& cancel, const ResponseSink& sink,
                                       const char* operationId) {
  RequestResult result{};
  const char* methodText = methodName(method);
  if (methodText == nullptr || !validPath(path) || bodyLength > MAX_REQUEST_BODY_BYTES ||
      (bodyLength > 0 && body == nullptr) || sink.write == nullptr || limits.maxBodyBytes == 0 ||
      limits.totalTimeoutMs == 0 || limits.noProgressTimeoutMs == 0 || !validOperationId(operationId)) {
    result.error = TransportError::InvalidConfiguration;
    return result;
  }
  bool expectedInactive = false;
  if (!requestActive_.compare_exchange_strong(expectedInactive, true)) {
    result.error = TransportError::Busy;
    return result;
  }
  if (stopRequested_.load()) {
    result.error = TransportError::Cancelled;
    requestActive_.store(false);
    return result;
  }
  if (microlink_ == nullptr || serverIp_ == 0 || serverPort_ == 0 || poll(nullptr, 0) != TailnetState::Connected) {
    result.error = TransportError::TailnetUnavailable;
    requestActive_.store(false);
    return result;
  }
  if (!scratch_) {
    result.error = TransportError::InvalidConfiguration;
    requestActive_.store(false);
    return result;
  }
  OperationCancel operationCancel{&cancel, &stopRequested_};
  const CancelCheck effectiveCancel{cancelOperation, &operationCancel};
  const uint64_t deadline = nowMs() + limits.totalTimeoutMs;
  uint64_t lastProgress = nowMs();
  if (isCancelled(effectiveCancel)) {
    result.error = TransportError::Cancelled;
    requestActive_.store(false);
    return result;
  }

  microlink_tcp_socket_t* socket = microlink_tcp_connect_bounded(microlink_, serverIp_, serverPort_,
                                                                 std::min<uint32_t>(limits.totalTimeoutMs, 10000),
                                                                 effectiveCancel.cancelled, effectiveCancel.context);
  if (socket == nullptr) {
    result.error = isCancelled(effectiveCancel) ? TransportError::Cancelled
                   : nowMs() >= deadline        ? TransportError::DeadlineExceeded
                                                : TransportError::ConnectFailed;
    requestActive_.store(false);
    return result;
  }

  char ipv4[16];
  microlink_ip_to_str(serverIp_, ipv4);
  auto* scratch = scratch_.get();
  char* requestHead = reinterpret_cast<char*>(scratch);
  char* line = requestHead + REQUEST_HEAD_BYTES;
  uint8_t* buffer = scratch + REQUEST_HEAD_BYTES + HEADER_LINE_BYTES;
  const int headLength =
      std::snprintf(requestHead, REQUEST_HEAD_BYTES,
                    "%s %s HTTP/1.1\r\nHost: %s:%u\r\nAuthorization: Bearer %s\r\n"
                    "Accept: application/json, application/epub+zip\r\n"
                    "Accept-Encoding: identity\r\nConnection: close\r\nContent-Length: %lu\r\n%s%s%s\r\n",
                    methodText, path, ipv4, static_cast<unsigned>(serverPort_), token_,
                    static_cast<unsigned long>(bodyLength), operationId != nullptr ? "X-Operation-ID: " : "",
                    operationId != nullptr ? operationId : "", operationId != nullptr ? "\r\n" : "");
  if (headLength < 0 || static_cast<size_t>(headLength) >= REQUEST_HEAD_BYTES) {
    result.error = TransportError::InvalidConfiguration;
    microlink_tcp_close(socket);
    requestActive_.store(false);
    return result;
  }
  if (!sendAll(socket, reinterpret_cast<const uint8_t*>(requestHead), static_cast<size_t>(headLength), deadline,
               limits.noProgressTimeoutMs, lastProgress, effectiveCancel) ||
      (bodyLength > 0 &&
       !sendAll(socket, body, bodyLength, deadline, limits.noProgressTimeoutMs, lastProgress, effectiveCancel))) {
    result.error = isCancelled(effectiveCancel) ? TransportError::Cancelled
                   : (nowMs() >= deadline || nowMs() - lastProgress >= limits.noProgressTimeoutMs)
                       ? TransportError::DeadlineExceeded
                       : TransportError::SendFailed;
    microlink_tcp_close(socket);
    requestActive_.store(false);
    return result;
  }

  Reader reader{socket, deadline, limits.noProgressTimeoutMs, nowMs(), effectiveCancel};
  uint32_t headerBytes = 0;
  if (!reader.line(line, HEADER_LINE_BYTES, &headerBytes) || !parseStatusLine(line, result.httpStatus)) {
    result.error = reader.error == TransportError::None ? TransportError::InvalidResponse : reader.error;
    microlink_tcp_close(socket);
    requestActive_.store(false);
    return result;
  }

  bool hasLength = false;
  uint32_t expectedLength = 0;
  bool hasTransferEncoding = false;
  while (reader.line(line, HEADER_LINE_BYTES, &headerBytes)) {
    if (line[0] == '\0') break;
    char* colon = std::strchr(line, ':');
    if (colon == nullptr) {
      reader.error = TransportError::InvalidResponse;
      break;
    }
    *colon++ = '\0';
    while (*colon == ' ' || *colon == '\t') ++colon;
    char* end = colon + std::strlen(colon);
    while (end > colon && (end[-1] == ' ' || end[-1] == '\t')) *--end = '\0';
    if (equalIgnoreCase(line, "content-length")) {
      uint32_t parsed = 0;
      if (!parseDecimal(colon, parsed) || (hasLength && parsed != expectedLength)) {
        reader.error = TransportError::InvalidResponse;
        break;
      }
      hasLength = true;
      expectedLength = parsed;
    } else if (equalIgnoreCase(line, "transfer-encoding")) {
      if (hasTransferEncoding || !equalIgnoreCase(colon, "chunked")) {
        reader.error = TransportError::UnsupportedTransferEncoding;
        break;
      }
      hasTransferEncoding = true;
      result.chunked = true;
    } else if (equalIgnoreCase(line, "content-encoding") && !equalIgnoreCase(colon, "identity")) {
      reader.error = TransportError::InvalidResponse;
      break;
    } else if (equalIgnoreCase(line, "location") && result.httpStatus >= 300 && result.httpStatus < 400) {
      reader.error = TransportError::InvalidResponse;  // never follow redirects with credentials
      break;
    }
  }
  if (reader.error == TransportError::None && (hasLength == hasTransferEncoding)) {
    reader.error = TransportError::InvalidResponse;
  }
  if (reader.error == TransportError::None && hasLength && expectedLength > limits.maxBodyBytes) {
    reader.error = TransportError::BodyTooLarge;
  }

  auto deliver = [&](size_t count) {
    if (count == 0) return true;
    if (count > limits.maxBodyBytes - result.bodyBytes) {
      reader.error = TransportError::BodyTooLarge;
      return false;
    }
    if (!sink.write(sink.context, buffer, count)) {
      reader.error = TransportError::SinkRejected;
      return false;
    }
    result.bodyBytes += static_cast<uint32_t>(count);
    return true;
  };

  if (reader.error == TransportError::None && hasLength) {
    uint32_t remaining = expectedLength;
    while (remaining > 0 && reader.ready()) {
      const size_t take = std::min<size_t>(remaining, sizeof(buffer));
      const int count = reader.receive(buffer, take);
      if (count <= 0 || !deliver(static_cast<size_t>(count))) break;
      remaining -= static_cast<uint32_t>(count);
    }
    if (reader.error == TransportError::None && remaining != 0) reader.error = TransportError::BodyLengthMismatch;
  } else if (reader.error == TransportError::None) {
    for (;;) {
      if (!reader.line(line, HEADER_LINE_BYTES, nullptr)) break;
      char* extension = std::strchr(line, ';');
      if (extension != nullptr) *extension = '\0';
      uint32_t chunkLength = 0;
      if (!parseHex(line, chunkLength)) {
        reader.error = TransportError::InvalidResponse;
        break;
      }
      if (chunkLength == 0) {
        uint32_t trailerBytes = 0;
        do {
          if (!reader.line(line, HEADER_LINE_BYTES, &trailerBytes)) break;
        } while (line[0] != '\0');
        break;
      }
      if (chunkLength > limits.maxBodyBytes - result.bodyBytes) {
        reader.error = TransportError::BodyTooLarge;
        break;
      }
      uint32_t remaining = chunkLength;
      while (remaining > 0 && reader.ready()) {
        const size_t take = std::min<size_t>(remaining, sizeof(buffer));
        const int count = reader.receive(buffer, take);
        if (count <= 0 || !deliver(static_cast<size_t>(count))) break;
        remaining -= static_cast<uint32_t>(count);
      }
      if (reader.error != TransportError::None || remaining != 0) break;
      uint8_t crlf[2];
      if (!reader.exact(crlf, sizeof(crlf)) || crlf[0] != '\r' || crlf[1] != '\n') {
        if (reader.error == TransportError::None) reader.error = TransportError::InvalidResponse;
        break;
      }
    }
  }

  result.error = reader.error;
  if (result.error == TransportError::None && hasLength && result.bodyBytes != expectedLength) {
    result.error = TransportError::BodyLengthMismatch;
  }
  microlink_tcp_close(socket);
  requestActive_.store(false);
  return result;
}

bool SerialTransport::stop() {
  if (microlink_ == nullptr) return true;
  stopRequested_.store(true);
  if (requestActive_.load()) return false;
  if (microlink_stop(microlink_) != ESP_OK) return false;
  microlink_destroy(microlink_);
  microlink_ = nullptr;
  scratch_.reset();
  std::memset(token_, 0, sizeof(token_));
  serverIp_ = 0;
  serverPort_ = 0;
  stopRequested_.store(false);
  sSessionOwned.store(false);
  return true;
}

bool SerialTransport::forgetTailnet() {
  bool unowned = false;
  if (!sSessionOwned.compare_exchange_strong(unowned, true)) return false;
  const esp_err_t error = microlink_factory_reset();
  sSessionOwned.store(false);
  return error == ESP_OK;
}

}  // namespace SerialReader

#endif
