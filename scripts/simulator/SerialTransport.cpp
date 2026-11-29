#if !defined(SIMULATOR) || !defined(CROSSPOINT_SERIAL_READER)
#error "This adapter is only for the desktop serial-reader simulator"
#endif

#include "serial/SerialTransport.h"

#include <Logging.h>

namespace SerialReader {
bool SerialTransport::start(const Config&) {
  LOG_ERR("SIM", "MicroLink is unavailable in the desktop simulator; serial reading is offline only");
  return false;
}
bool SerialTransport::forgetTailnet() { return false; }
TailnetState SerialTransport::poll(char*, size_t) { return TailnetState::Offline; }
RequestResult SerialTransport::request(HttpMethod, const char*, const uint8_t*, size_t, const RequestLimits&,
                                       const CancelCheck&, const ResponseSink&, const char*) {
  return {TransportError::TailnetUnavailable};
}
bool SerialTransport::stop() { return true; }
}  // namespace SerialReader
