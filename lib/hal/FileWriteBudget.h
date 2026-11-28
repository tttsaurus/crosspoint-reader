#pragma once
#include <cstddef>
#include <cstdint>

// A zero limit preserves ordinary file behavior. Used only by the serial build.
class FileWriteBudget {
 public:
  void set(uint32_t bytes) {
    limit = bytes;
    rejected = false;
  }
  bool admit(uint64_t position, size_t count) {
    if (limit == 0) return true;
    if (count > limit || position > limit - count) {
      rejected = true;
      return false;
    }
    return true;
  }
  bool wasRejected() const { return rejected; }

 private:
  uint32_t limit = 0;
  bool rejected = false;
};
