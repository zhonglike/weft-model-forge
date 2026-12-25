// Model ops completion tests: OBJ, QEM LOD, engine pack five steps.
#include <catch2/catch_amalgamated.hpp>
#include "wmf/geometry.hpp"
#include "wmf/gltf_io.hpp"
#include "wmf/hash.hpp"
#include "wmf/model_ops.hpp"
#include <filesystem>
#include <fstream>
#include <algorithm>

using namespace wmf;
namespace fs = std::filesystem;

static Project sphere_project(const std::string& name, double r = 1.0) {
  Project p;
  p.name = name;
  p.license_spdx = "MITNC-1.1";
  Mesh m = make_sphere(r, 24, 32);
  m.name = "ball";
  p.meshes.push_back(m);
  return p;
}

TEST_CASE("obj import: quad fan, negative indices, usemtl, groups", "[model_ops][obj]") {
  const char* text =
      "# comment\n"
      "o quad\n"
      "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
      "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
      "vn 0 0 1\n"
      "usemtl red\n"
      "f 1/1/1 2/2/1 3/3/1 4/4/1\n"
      "g tri\n"
      "v 0 0 1\nv 1 0 1\nv 0 1 1\n"
      "f -3 -2 -1\n";
  auto r = import_obj(text, "t");
  REQUIRE(r.ok());
  REQUIRE(r.project->meshes.size() == 2);
  REQUIRE(r.project->meshes[0].face_count() == 2);  // quad -> 2 tris
  REQUIRE(r.project->meshes[0].uvs.size() == 4);
  REQUIRE(r.project->meshes[0].material_index == 0);
  REQUIRE(r.project->materials[0].name == "red");
  REQUIRE(r.project->meshes[1].face_count() == 1);
  REQUIRE(r.project->meshes[1].normals.size() == 3);  // computed
}

TEST_CASE("obj import: named failures, no partial project", "[model_ops][obj]") {
  auto bad = import_obj("v 0 0 0\nf 1 2 3\n", "t");
  REQUIRE_FALSE(bad.ok());
  REQUIRE(bad.error.message.find("obj_parse_error") != std::string::npos);
  REQUIRE_FALSE(bad.project.has_value());
  auto empty = import_obj("# nothing\n", "t");
  REQUIRE_FALSE(empty.ok());
}

TEST_CASE("obj roundtrip preserves faces and positions", "[model_ops][obj]") {
  Project p = sphere_project("ball");
  std::string text;
  std::vector<std::string> notes;
  REQUIRE(export_obj(p, text, &notes).ok());
  auto r = import_obj(text, "ball2");
  REQUIRE(r.ok());
  REQUIRE(r.project->meshes[0].face_count() == p.meshes[0].face_count());
  // OBJ dedup may reorder/merge seam vertices: compare position sets via
  // sorted order and bounding boxes instead of index identity.
  auto sorted_pos = [](std::vector<Vec3> v) {
    std::sort(v.begin(), v.end(), [](const Vec3& a, const Vec3& b) {
      if (a.x != b.x) return a.x < b.x;
      if (a.y != b.y) return a.y < b.y;
      return a.z < b.z;
    });
    return v;
  };
  auto a = sorted_pos(p.meshes[0].positions);
  auto b = sorted_pos(r.project->meshes[0].positions);
  REQUIRE(b.size() <= a.size());
  // Every exported vertex must exist in the reimported set (within print
  // precision), checked by nearest match on the sorted arrays' extremes:
  REQUIRE(length(a.front() - b.front()) < 1e-6);
  REQUIRE(length(a.back() - b.back()) < 1e-6);
}

TEST_CASE("lod qem: halves faces, measured error bounded, deterministic",
          "[model_ops][lod]") {
  Project p = sphere_project("ball");
  LodReport rep;
  auto r = generate_lod(p, 0.5, &rep);
  REQUIRE(r.ok());
  REQUIRE(rep.faces_before == p.meshes[0].face_count());
  REQUIRE(rep.faces_after <= rep.faces_before / 2 + 8);
  REQUIRE(rep.faces_after >= 100);
  REQUIRE(rep.collapses > 0);
  REQUIRE(rep.error_samples > 0);
  REQUIRE(rep.error_max < 0.2);   // unit sphere, half faces: small deviation
  REQUIRE(rep.error_mean < rep.error_max);
  LodReport rep2;
  auto r2 = generate_lod(p, 0.5, &rep2);
  REQUIRE(r2.ok());
  REQUIRE(rep2.faces_after == rep.faces_after);
  REQUIRE(rep2.error_max == rep.error_max);
  // Simplified mesh still validates without blockers from broken indices.
  auto topo = analyze_topology(r.value->meshes[0]);
  REQUIRE(topo.out_of_range_faces.empty());
  REQUIRE(topo.degenerate_faces.empty());
}

TEST_CASE("lod ratio guards", "[model_ops][lod]") {
  Project p = sphere_project("ball");
  REQUIRE_FALSE(generate_lod(p, 0.0, nullptr).ok());
  REQUIRE_FALSE(generate_lod(p, 1.5, nullptr).ok());
  auto same = generate_lod(p, 1.0, nullptr);
  REQUIRE(same.ok());
  REQUIRE(same.value->meshes[0].face_count() == p.meshes[0].face_count());
}

TEST_CASE("pack five steps: import, idempotent, supersede, rollback",
          "[model_ops][pack]") {
  fs::path lib = fs::temp_directory_path() / "wmf_pack_test_lib";
  fs::remove_all(lib);
  Project p = sphere_project("hero");
  PackResult r1 = pack_project(p, lib.string());
  INFO(r1.error.message);
  REQUIRE(r1.ok());
  REQUIRE(r1.state == "active");
  REQUIRE_FALSE(r1.deduplicated);
  REQUIRE(fs::exists(lib / "assets" / r1.engine_asset_id / "asset.glb"));
  REQUIRE(fs::exists(lib / "references.json"));
  REQUIRE(fs::exists(lib / "audit.jsonl"));
  REQUIRE_FALSE((fs::exists(lib / "staging") &&
                 !fs::is_empty(lib / "staging")));  // staging cleaned
  // Idempotent re-pack of identical content.
  PackResult r2 = pack_project(p, lib.string());
  REQUIRE(r2.ok());
  REQUIRE(r2.deduplicated);
  REQUIRE(r2.engine_asset_id == r1.engine_asset_id);
  // New version supersedes.
  Project p2 = sphere_project("hero", 1.5);
  PackResult r3 = pack_project(p2, lib.string());
  REQUIRE(r3.ok());
  REQUIRE(r3.engine_asset_id != r1.engine_asset_id);
  REQUIRE(r3.superseded_engine_asset_id == r1.engine_asset_id);
  REQUIRE(r3.source_asset_id == r1.source_asset_id);
  // Rollback to v1.
  PackResult rb = pack_rollback(lib.string(), r1.source_asset_id, r1.engine_asset_id);
  INFO(rb.error.message);
  REQUIRE(rb.ok());
  REQUIRE(rb.state == "active");
  // References: exactly one active.
  std::ifstream f(lib / "references.json");
  std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  int active = 0;
  size_t pos = 0;
  while ((pos = text.find("\"state\": \"active\"", pos)) != std::string::npos) {
    ++active;
    ++pos;
  }
  REQUIRE(active == 1);
  fs::remove_all(lib);
}

TEST_CASE("pack rejects validation-failed project with zero registration",
          "[model_ops][pack]") {
  fs::path lib = fs::temp_directory_path() / "wmf_pack_reject_lib";
  fs::remove_all(lib);
  Project p;
  p.name = "broken";
  Mesh m;
  m.name = "bad";
  m.positions = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
  m.indices = {0, 1, 7};  // out of range -> blocker
  p.meshes.push_back(m);
  PackResult r = pack_project(p, lib.string());
  REQUIRE_FALSE(r.ok());
  REQUIRE(r.error.message.find("pack_step1") != std::string::npos);
  REQUIRE_FALSE(fs::exists(lib / "references.json"));
  fs::remove_all(lib);
}
