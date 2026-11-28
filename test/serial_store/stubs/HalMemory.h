#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
class HalMemory {
 public:
  struct HeapStats {
    size_t freeBytes, totalBytes, minFreeBytes, largestBlockBytes;
  };
  using PsramBuffer = std::unique_ptr<uint8_t[]>;
  static inline bool fail = false;
  static PsramBuffer allocatePsram(size_t count) {
    return fail ? nullptr : PsramBuffer(new (std::nothrow) uint8_t[count]);
  }
  static HeapStats getInternalHeap() { return {256 * 1024, 320 * 1024, 256 * 1024, 128 * 1024}; }
  static HeapStats getPsramHeap() { return {8 * 1024 * 1024, 8 * 1024 * 1024, 8 * 1024 * 1024, 4 * 1024 * 1024}; }
};
