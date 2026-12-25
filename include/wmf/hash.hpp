#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace wmf {

// Self-developed SHA-256 (FIPS 180-4) and CRC32 (IEEE) — no third-party code.
std::string sha256_hex(const uint8_t* data, size_t size);
std::string sha256_hex(const std::vector<uint8_t>& data);
std::string sha256_hex(const std::string& data);
uint32_t crc32(const uint8_t* data, size_t size);

}  // namespace wmf
