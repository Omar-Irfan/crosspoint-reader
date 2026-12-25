#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#if defined(ESP_PLATFORM) && !defined(SIMULATOR)
#include <mbedtls/sha256.h>
#endif

// On the reader this is the chip's own SHA-256, several times faster. Elsewhere an own copy, on purpose: the phone and
// Kindle builds have only a stand-in for mbedtls/sha256.h that does not compute SHA-256, and book sync needs the same
// answer on every device.
#if defined(ESP_PLATFORM) && !defined(SIMULATOR)
class Sha256 {
 public:
  Sha256();
  ~Sha256();
  Sha256(const Sha256&) = delete;
  Sha256& operator=(const Sha256&) = delete;
  void update(const uint8_t* data, size_t len);
  std::string hex();  // finishes; call once

 private:
  mbedtls_sha256_context ctx;
};
#else
class Sha256 {
 public:
  void update(const uint8_t* data, size_t len);
  std::string hex();  // finishes; call once

 private:
  void block(const uint8_t* p);
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  uint8_t buffer[64] = {};
  size_t used = 0;
  uint64_t total = 0;
};
#endif
