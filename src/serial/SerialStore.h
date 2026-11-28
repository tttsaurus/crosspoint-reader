#pragma once

#include "SerialTypes.h"

#if defined(CROSSPOINT_SERIAL_READER)
#include <HalMemory.h>
#include <HalStorage.h>
#include <mbedtls/sha256.h>

#include <array>
#include <cstdint>
#include <string>

namespace SerialReader {

class SerialStore {
 public:
  explicit SerialStore(CacheLimits limits = {});

  StoreResult recover();
  StoreResult readConfig(std::string& bytes) const;
  StoreResult writeConfig(const uint8_t* bytes, size_t length);
  StoreResult readShelf(std::string& bytes) const;
  StoreResult writeShelf(const uint8_t* bytes, size_t length);
  StoreResult readProgress(const char* bookKey, ProgressRecord& progress) const;
  StoreResult writeProgress(const char* bookKey, const ProgressRecord& progress);
  StoreResult readMetadata(const char* bookKey, std::string& bytes) const;
  StoreResult writeMetadata(const char* bookKey, const uint8_t* bytes, size_t length);

  static std::string bookKeyForId(const char* bookId);
  static std::string artifactPath(const char* digest);
  static std::string derivedCacheRoot(const char* digest);
  StoreResult pinArtifact(const char* bookKey, const char* digest);
  void unpinArtifact(const char* digest);
  StoreResult refreshLayoutAccounting(const char* bookKey, const char* digest);
  StoreResult beginArtifact(const char* bookKey, const char* digest, uint32_t expectedBytes,
                            const char* protectedDigest = nullptr);
  StoreResult beginArtifact(const char* digest, uint32_t expectedBytes);
  StoreResult writeArtifact(const uint8_t* bytes, size_t length);
  StoreResult commitArtifact(const char* digest, uint32_t expectedBytes);
  void abortArtifact();
  StoreResult openArtifact(const char* digest, HalFile& file) const;

  StoreResult evictToBudget(uint64_t bytesNeeded, const char* protectedDigest = nullptr, const char* bookKey = nullptr,
                            const char* incomingDigest = nullptr);
  const CacheLimits& limits() const { return _limits; }

 private:
  enum class RecordKind : uint8_t { Config, Shelf, Progress, Metadata };
  StoreResult readRecord(const std::string& basePath, uint8_t* out, size_t capacity, size_t& length) const;
  StoreResult writeRecord(const std::string& basePath, const uint8_t* bytes, size_t length, size_t cap);
  std::string stateBasePath(RecordKind kind, const char* key = nullptr) const;
  std::string objectPath(const char* digest) const;
  StoreResult scanUsage(uint64_t& total, uint64_t& bookTotal, const char* bookKey) const;
  StoreResult loadIndex(uint8_t* bytes, size_t capacity, size_t& length) const;
  StoreResult saveIndex(const uint8_t* bytes, size_t length);
  StoreResult addIndexOwner(const char* bookKey, const char* digest, uint32_t objectBytes);
  StoreResult protectedStateUsage(uint64_t& bytes) const;

  struct __attribute__((packed)) IndexHeader {
    uint8_t magic[4];
    uint16_t version;
    uint16_t count;
    uint32_t clock;
  };
  struct __attribute__((packed)) IndexEntry {
    uint8_t digest[32];
    uint8_t bookKey[32];
    uint32_t objectBytes;
    uint32_t layoutBytes;
    uint32_t lastUse;
  };
  static constexpr size_t MAX_INDEX_ENTRIES = 256;
  static constexpr size_t INDEX_CAPACITY = sizeof(IndexHeader) + MAX_INDEX_ENTRIES * sizeof(IndexEntry);

  CacheLimits _limits;
  HalFile _staging;
  mbedtls_sha256_context _hashContext{};
  mutable std::array<uint8_t, 1024> _ioBuffer{};
  HalMemory::PsramBuffer _indexBuffer;
  HalMemory::PsramBuffer _stateBuffer;
  uint32_t _stagedBytes = 0;
  bool _stageOpen = false;
  bool _admitted = false;
  std::array<char, 65> _pendingBookKey{};
  std::array<char, 65> _pinnedDigest{};
};

}  // namespace SerialReader
#endif
