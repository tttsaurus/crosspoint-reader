#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
using esp_err_t = int;
constexpr esp_err_t ESP_OK = 0;
constexpr size_t MICROLINK_AUTH_URL_MAX = 256;
struct microlink_t {};
struct microlink_tcp_socket_t {};
struct microlink_config_t {
  const char* auth_key;
  const char* device_name;
  bool enable_derp, enable_stun, enable_disco;
  int max_peers;
};
enum microlink_state_t {
  ML_STATE_IDLE,
  ML_STATE_WIFI_WAIT,
  ML_STATE_CONNECTING,
  ML_STATE_REGISTERING,
  ML_STATE_CONNECTED,
  ML_STATE_RECONNECTING,
  ML_STATE_ERROR,
  ML_STATE_AUTH_FAILED,
  ML_STATE_NEEDS_LOGIN
};
namespace FakeLink {
inline microlink_t link;
inline microlink_tcp_socket_t socket;
inline std::string response, request;
inline size_t position = 0;
inline int starts = 0, receives = 0;
inline bool stopFail = false, stall = false;
inline int64_t clock = 0;
inline void reset(std::string input = {}) {
  response = std::move(input);
  request.clear();
  position = 0;
  starts = receives = 0;
  stopFail = stall = false;
  clock = 0;
}
}  // namespace FakeLink
inline microlink_t* microlink_init(const microlink_config_t*) {
  ++FakeLink::starts;
  return &FakeLink::link;
}
inline esp_err_t microlink_start(microlink_t*) { return ESP_OK; }
inline esp_err_t microlink_stop(microlink_t*) { return FakeLink::stopFail ? -1 : ESP_OK; }
inline void microlink_destroy(microlink_t*) {}
inline esp_err_t microlink_factory_reset() { return ESP_OK; }
inline microlink_state_t microlink_get_state(microlink_t*) { return ML_STATE_CONNECTED; }
inline esp_err_t microlink_get_auth_url(microlink_t*, char*, size_t) { return ESP_OK; }
inline void microlink_ip_to_str(uint32_t ip, char* out) {
  std::snprintf(out, 16, "%u.%u.%u.%u", (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}
inline microlink_tcp_socket_t* microlink_tcp_connect_bounded(microlink_t*, uint32_t, uint16_t, uint32_t,
                                                             bool (*cancel)(void*), void* ctx) {
  return cancel && cancel(ctx) ? nullptr : &FakeLink::socket;
}
inline esp_err_t microlink_tcp_send_bounded(microlink_tcp_socket_t*, const uint8_t* data, size_t size, uint32_t,
                                            bool (*cancel)(void*), void* ctx) {
  if (cancel && cancel(ctx)) return -1;
  FakeLink::request.append(reinterpret_cast<const char*>(data), size);
  return ESP_OK;
}
inline int microlink_tcp_recv(microlink_tcp_socket_t*, uint8_t* out, size_t size, uint32_t) {
  ++FakeLink::receives;
  FakeLink::clock += 1000;
  if (FakeLink::stall) return 0;
  if (FakeLink::position >= FakeLink::response.size()) return -1;
  size = std::min(size, FakeLink::response.size() - FakeLink::position);
  std::memcpy(out, FakeLink::response.data() + FakeLink::position, size);
  FakeLink::position += size;
  return int(size);
}
inline void microlink_tcp_close(microlink_tcp_socket_t*) {}
