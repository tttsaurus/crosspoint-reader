#pragma once
#ifndef SIMULATOR
#error "Host SHA-256 adapter must not be used by firmware"
#endif

#include <openssl/sha.h>

#include <cstddef>

// The upstream simulator's streaming hash is a placeholder. Cache IDs and
// artifact verification need the same digest as the device.
using mbedtls_sha256_context = SHA256_CTX;
inline void mbedtls_sha256_init(mbedtls_sha256_context* ctx) { *ctx = {}; }
inline int mbedtls_sha256_starts(mbedtls_sha256_context* ctx, int is224) {
  return is224 == 0 && SHA256_Init(ctx) == 1 ? 0 : -1;
}
inline int mbedtls_sha256_update(mbedtls_sha256_context* ctx, const unsigned char* bytes, size_t length) {
  return SHA256_Update(ctx, bytes, length) == 1 ? 0 : -1;
}
inline int mbedtls_sha256_finish(mbedtls_sha256_context* ctx, unsigned char out[32]) {
  return SHA256_Final(out, ctx) == 1 ? 0 : -1;
}
inline void mbedtls_sha256_free(mbedtls_sha256_context* ctx) { *ctx = {}; }
inline int mbedtls_sha256(const unsigned char* bytes, size_t length, unsigned char out[32], int is224) {
  return is224 == 0 && SHA256(bytes, length, out) != nullptr ? 0 : -1;
}
