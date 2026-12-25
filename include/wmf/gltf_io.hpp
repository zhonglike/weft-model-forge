#pragma once
// WEFT MODEL FORGE — glTF 2.0 binary (.glb) import/export (P1-C4).
// Self-developed reader/writer on top of nlohmann/json (registered dep);
// no third-party glTF structures enter the core model (ADR-0001/0002).
#include "wmf/types.hpp"
#include "wmf/validation.hpp"
#include <string>
#include <vector>

namespace wmf {

// Round-trip tolerance standard version. The numeric set below is the
// formally frozen standard (WFM P1-C4 verdict, 2026-12-10; see
// docs/design/GLTF_ROUNDTRIP_TOLERANCE.md). Any substantive change to a
// tolerance value or decision semantics requires a new version and a C4-D rerun.
inline constexpr const char* kToleranceVersion = "glTF-roundtrip-tolerance-1.0.0";
inline constexpr const char* kToleranceStatus = "frozen";

struct ToleranceSet {
  double position_abs = 1e-6;     // per-component absolute (float32 storage)
  double normal_abs = 1e-5;       // per-component after normalization
  double normal_angle_deg = 0.1;  // angle between normalized normals
  double tangent_abs = 1e-5;      // xyz per-component; w sign exact
  double uv_abs = 1e-6;
  double weight_abs = 1e-6;       // per-component; sum stays 1 within 1e-4
  double material_abs = 1e-6;     // metallic/roughness/baseColorFactor
  double bone_translation_abs = 1e-6;
};
inline const ToleranceSet& tolerances() {
  static const ToleranceSet t;
  return t;
}

enum class ImportErrorKind {
  None,
  UnsupportedExtension,  // unknown extensionsRequired entry (classified, named)
  CorruptData,           // truncated / bad magic / chunk layout
  InvalidIndex,          // index or accessor reference out of range
  MissingAttribute,      // required attribute absent (e.g. POSITION)
  NonFiniteData,         // NaN/Inf in float data
  UnsupportedFeature,    // valid glTF outside approved Phase 1 scope
};

struct ImportReport {
  ImportErrorKind kind = ImportErrorKind::None;
  std::string message;
  std::vector<std::string> rejected_extensions;
  std::vector<std::string> ignored_extensions;  // extensionsUsed, non-required
  std::vector<std::string> notes;
  bool ok() const { return kind == ImportErrorKind::None; }
};

struct ImportResult {
  std::optional<Project> project;
  ImportReport report;
  bool ok() const { return report.ok() && project.has_value(); }
};

// Import .glb bytes. On any failure no partial project is produced.
ImportResult import_glb(const std::vector<uint8_t>& bytes, const std::string& project_name);
ImportResult import_glb_file(const std::string& path);

struct ExportResult {
  Error error;
  ValidationReport validation;
  std::string manifest_json;   // asset manifest (schemas/asset-manifest.schema.json)
  std::string content_hash;    // sha256 of the .glb bytes
  bool ok() const { return error.ok(); }
};

// Export .glb bytes. Always runs the Validation Engine first (ADR-0003):
// blockers produce validation_status=failed / qualified=false in the
// manifest; there is no test bypass. `test_export` marks the manifest
// export_settings.test_export=true and qualified=false regardless.
ExportResult export_glb(const Project& p, std::vector<uint8_t>& out_bytes, bool test_export = false);
ExportResult export_glb_file(const Project& p, const std::string& glb_path,
                             const std::string& manifest_path, bool test_export = false);

// Semantic round-trip comparison (tolerance-aware; byte equality is NOT
// required — glTF permits equivalent layouts).
struct CompareFieldResult {
  std::string field;
  bool exact_required = false;
  bool passed = false;
  double max_error = 0.0;
  double tolerance = 0.0;
  std::string detail;
};
struct CompareReport {
  std::string tolerance_version = kToleranceVersion;
  std::vector<CompareFieldResult> fields;
  bool passed() const {
    for (auto& f : fields) if (!f.passed) return false;
    return true;
  }
  std::string to_json() const;
};
CompareReport compare_projects(const Project& a, const Project& b);

}  // namespace wmf
