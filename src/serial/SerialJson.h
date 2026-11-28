#pragma once

#if defined(CROSSPOINT_SERIAL_READER)
#include <ArduinoJson.h>
#include <HalMemory.h>

namespace SerialReader {

// One cold-path document; its arena never falls back to internal RAM.
class SerialJson {
  class Arena final : public ArduinoJson::Allocator {
    HalMemory::PsramBuffer bytes;
    size_t used = 0;

   public:
    static constexpr size_t CAPACITY = 128 * 1024;
    Arena();
    bool valid() const { return bytes != nullptr; }
    void* allocate(size_t size) override;
    void deallocate(void*) override {}
    void* reallocate(void* pointer, size_t size) override;
  } arena;

 public:
  JsonDocument document;
  SerialJson();
  bool valid() const { return arena.valid(); }
  bool parse(const std::string& text);
  bool parse(const char* text, size_t length);
};

}  // namespace SerialReader
#endif
