#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#if defined(CROSSPOINT_SERIAL_READER)
namespace SerialReader {

inline constexpr size_t ID_MAX_BYTES = 64;
inline constexpr size_t DIGEST_HEX_BYTES = 64;
inline constexpr size_t STATE_MAX_BYTES = 4096;
inline constexpr size_t METADATA_MAX_BYTES = 32 * 1024;
inline constexpr size_t SHELF_MAX_BYTES = 32 * 1024;
inline constexpr uint32_t STATE_SCHEMA = 1;

enum class StoreResult : uint8_t {
  Ok,
  NotFound,
  InvalidArgument,
  TooLarge,
  IoError,
  Corrupt,
  QuotaExceeded,
  ProtectedData,
  ResourceLow,
};

struct Digest {
  std::array<char, DIGEST_HEX_BYTES + 1> hex{};
};

struct Config {
  std::string serverHost;
  uint16_t serverPort = 0;
  std::string deviceToken;
};

struct ShelfEntry {
  std::string bookId;
  std::string bookKey;
  std::string title;
  std::string author;
  uint64_t lastChecked = 0;
};

struct ChapterMeta {
  std::string chapterId;
  std::string contentRevision;
  Digest artifactDigest;
  uint32_t ordinal = 0;
  uint32_t artifactBytes = 0;
  uint32_t textBytes = 0;
};

enum class AnchorUnit : uint8_t { UnicodeScalar = 1 };

struct ProgressRecord {
  uint32_t schema = STATE_SCHEMA;
  std::string bookId;
  std::string chapterId;
  std::string contentRevision;
  AnchorUnit anchorUnit = AnchorUnit::UnicodeScalar;
  uint32_t textOffset = 0;
  uint32_t chapterFraction = 0;
  uint32_t layoutFingerprint = 0;
  uint32_t pageHint = 0;
  uint64_t sequence = 0;
  uint64_t updatedAt = 0;
};

struct CacheLimits {
  uint64_t globalBytes = 32ULL * 1024 * 1024;
  uint64_t perBookBytes = 8ULL * 1024 * 1024;
  uint64_t protectedStateBytes = 1ULL * 1024 * 1024;
  uint32_t maxShelfEntries = 100;
  uint32_t maxStagingObjects = 1;
  uint64_t minimumSdReserve = 64ULL * 1024 * 1024;
};

struct ResourceSnapshot {
  size_t internalFree = 0;
  size_t internalLargest = 0;
  size_t psramFree = 0;
  size_t psramLargest = 0;
};

struct AdmissionDecision {
  bool allowRequested = false;
  bool allowPrefetch = false;
  bool allowCacheExpansion = false;
};

bool isOpaqueId(const char* value);
bool isDigest(const char* value);

}  // namespace SerialReader
#endif
