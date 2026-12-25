#pragma once
#include "wmf/types.hpp"
#include <string>

namespace wmf {

// Canonical JSON serialization of a project (deterministic key order via
// sorted insertion; floats serialized round-trip exact by nlohmann).
std::string project_to_json(const Project& p);
Result<Project> project_from_json(const std::string& text);

// .wmfproj: ZIP container with project.json + manifest.json.
// Save is atomic: write temp file in same directory, fsync, rename over
// target, keep previous file as <path>.bak for corruption recovery.
Error project_save(const Project& p, const std::string& path);
Result<Project> project_load(const std::string& path);
// Load with recovery: on corruption of the main file, fall back to .bak and
// report recovered=true. Never silently substitutes data.
Result<Project> project_load_recover(const std::string& path, bool& recovered);

// Schema validation of a project JSON document; returns error list (empty = valid).
std::vector<std::string> validate_project_schema(const std::string& json_text);

}  // namespace wmf
