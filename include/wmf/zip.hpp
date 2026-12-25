#pragma once
#include "wmf/types.hpp"
#include <map>
#include <string>
#include <vector>

namespace wmf {

// Self-developed minimal ZIP (stored entries, no compression) for .wmfproj.
// Deterministic: fixed timestamps, entries sorted by name.
Error zip_write(const std::string& path, const std::map<std::string, std::vector<uint8_t>>& entries);
Result<std::map<std::string, std::vector<uint8_t>>> zip_read(const std::string& path);

}  // namespace wmf
