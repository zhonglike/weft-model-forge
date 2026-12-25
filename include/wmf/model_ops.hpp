#pragma once
// WEFT MODEL FORGE — model operations completion layer (2026-12-25).
// OBJ import/export, QEM LOD decimation with measured error, and the
// engine-integration pack/import five-step transaction from contract
// wfm-engine-integration-contract-1.0.0 (manifest check -> hash check ->
// staging -> validate_and_register -> reference persist + atomic switch),
// implemented against a local asset-library directory. No mock: every
// step performs real file I/O, hashing and validation; failures are
// named and leave zero registration change.
#include "wmf/types.hpp"
#include "wmf/validation.hpp"
#include <string>
#include <vector>

namespace wmf {

// ---- OBJ (Wavefront) import/export ----
// Import: v/vt/vn/f (polygons fan-triangulated, negative indices),
// o/g mesh split, usemtl material names. Named errors with line numbers;
// no partial project on failure.
struct ObjResult {
  std::optional<Project> project;
  Error error;
  std::vector<std::string> notes;
  bool ok() const { return error.ok() && project.has_value(); }
};
ObjResult import_obj(const std::string& text, const std::string& project_name);
ObjResult import_obj_file(const std::string& path);
// Export: positions/normals/uvs/faces per mesh, usemtl names. Skinning,
// tangents and material PBR factors are not representable in OBJ and are
// reported in notes, never silently dropped.
Error export_obj(const Project& p, std::string& out_text, std::vector<std::string>* notes);
Error export_obj_file(const Project& p, const std::string& path, std::vector<std::string>* notes);

// ---- LOD decimation (quadric error metric edge collapse) ----
struct LodReport {
  size_t faces_before = 0;
  size_t faces_after = 0;
  size_t vertices_before = 0;
  size_t vertices_after = 0;
  size_t collapses = 0;
  double target_ratio = 1.0;
  // Measured geometric error: distance from sampled original vertices to
  // the simplified surface (point-to-triangle), world units.
  double error_mean = 0;
  double error_max = 0;
  size_t error_samples = 0;
  std::string to_json() const;
};
// ratio in (0,1]: target face count = max(4, round(faces*ratio)) per mesh.
// ratio>=1 returns an unchanged copy. Normals recomputed; UVs interpolated
// at collapse points; joints/weights follow the surviving vertex.
Result<Project> generate_lod(const Project& p, double ratio, LodReport* report);

// ---- Engine pack / import (contract five steps, local library) ----
struct PackOptions {
  std::string kind = "model";
  std::string cook_version = "1";
  std::string actor_id = "local_user";
  bool allow_warnings = true;  // passed_with_warnings accepted per contract
};
struct PackResult {
  Error error;
  std::string engine_asset_id;   // sha256(content_hash|kind|cook_version)
  std::string source_asset_id;   // stable per project identity
  std::string content_hash;
  std::string manifest_ref;      // library-relative manifest path
  std::string state;             // active | (unchanged on failure)
  bool deduplicated = false;     // idempotent hit: same version already active
  std::string superseded_engine_asset_id;
  ValidationReport validation;
  std::string to_json() const;
  bool ok() const { return error.ok(); }
};
// Exports the project to GLB+manifest, then runs the five steps into
// <library_dir>: staging/<txn>/ -> assets/<engine_asset_id>/ +
// references.json (atomic rename switch) + audit.jsonl append.
// validation_status=failed is rejected at step 1 with zero change.
PackResult pack_project(const Project& p, const std::string& library_dir,
                        const PackOptions& opts = {});
// Rollback: atomic switch back to a superseded record of the same asset.
PackResult pack_rollback(const std::string& library_dir, const std::string& source_asset_id,
                         const std::string& engine_asset_id);

}  // namespace wmf
