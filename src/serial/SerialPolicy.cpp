#include "SerialPolicy.h"

#if defined(CROSSPOINT_SERIAL_READER)
namespace SerialReader::Policy {
namespace {
constexpr size_t INTERNAL_START_FREE = 128 * 1024;
constexpr size_t INTERNAL_START_BLOCK = 48 * 1024;
constexpr size_t INTERNAL_STOP_FREE = 96 * 1024;
constexpr size_t INTERNAL_STOP_BLOCK = 32 * 1024;
constexpr size_t PSRAM_START_FREE = 2 * 1024 * 1024;
constexpr size_t PSRAM_START_BLOCK = 512 * 1024;
constexpr size_t PSRAM_STOP_FREE = 1 * 1024 * 1024;
constexpr size_t PSRAM_STOP_BLOCK = 256 * 1024;
}  // namespace

AdmissionDecision admit(const ResourceSnapshot& resources, const bool wasAdmitted) {
  const bool internalSafe =
      wasAdmitted ? resources.internalFree >= INTERNAL_STOP_FREE && resources.internalLargest >= INTERNAL_STOP_BLOCK
                  : resources.internalFree >= INTERNAL_START_FREE && resources.internalLargest >= INTERNAL_START_BLOCK;
  const bool psramSafe = wasAdmitted
                             ? resources.psramFree >= PSRAM_STOP_FREE && resources.psramLargest >= PSRAM_STOP_BLOCK
                             : resources.psramFree >= PSRAM_START_FREE && resources.psramLargest >= PSRAM_START_BLOCK;
  const bool allow = internalSafe && psramSafe;
  return {allow, allow, allow};
}

bool canFit(const uint64_t globalUsed, const uint64_t bookUsed, const uint64_t incoming, const CacheLimits& limits) {
  if (incoming > limits.globalBytes || incoming > limits.perBookBytes) return false;
  return globalUsed <= limits.globalBytes - incoming && bookUsed <= limits.perBookBytes - incoming;
}

uint64_t sdReserve(const uint64_t totalBytes, const CacheLimits& limits) {
  const uint64_t fivePercent = totalBytes / 20;
  return fivePercent > limits.minimumSdReserve ? fivePercent : limits.minimumSdReserve;
}

}  // namespace SerialReader::Policy
#endif
