#include "SerialJson.h"

#if defined(CROSSPOINT_SERIAL_READER)
#include <Logging.h>

#include <cstddef>
#include <cstring>

namespace SerialReader {
SerialJson::Arena::Arena() : bytes(HalMemory::allocatePsram(CAPACITY)) {
  if (!bytes) LOG_ERR("SERIAL", "OOM: JSON PSRAM arena (%u bytes)", static_cast<unsigned>(CAPACITY));
}

void* SerialJson::Arena::allocate(size_t size) {
  constexpr size_t ALIGNMENT = alignof(std::max_align_t);
  constexpr size_t HEADER = ALIGNMENT;
  if (!bytes || size > CAPACITY - HEADER) return nullptr;
  const size_t count = (size + HEADER + ALIGNMENT - 1) & ~(ALIGNMENT - 1);
  if (count > CAPACITY - used) return nullptr;
  uint8_t* block = bytes.get() + used;
  memcpy(block, &size, sizeof(size));
  used += count;
  return block + HEADER;
}

void* SerialJson::Arena::reallocate(void* pointer, size_t size) {
  if (!pointer) return allocate(size);
  if (!size) return nullptr;
  size_t previous = 0;
  memcpy(&previous, static_cast<uint8_t*>(pointer) - alignof(std::max_align_t), sizeof(previous));
  if (size <= previous) return pointer;
  void* next = allocate(size);
  if (next) memcpy(next, pointer, previous);
  return next;
}

SerialJson::SerialJson() : document(&arena) {}

bool SerialJson::parse(const std::string& text) { return parse(text.data(), text.size()); }

bool SerialJson::parse(const char* text, size_t length) {
  return valid() && length <= 32 * 1024 && !deserializeJson(document, text, length) && !document.overflowed();
}
}  // namespace SerialReader
#endif
