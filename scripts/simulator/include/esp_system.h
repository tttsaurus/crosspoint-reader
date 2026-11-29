#pragma once
#ifndef SIMULATOR
#error "Host system adapter must not be used by firmware"
#endif
#include_next <esp_system.h>
#include <openssl/rand.h>

inline uint32_t esp_random() {
  uint32_t value = 0;
  RAND_bytes(reinterpret_cast<unsigned char*>(&value), sizeof(value));
  return value;
}
