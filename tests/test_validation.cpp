#include <catch2/catch_amalgamated.hpp>
#include "wmf/geometry.hpp"
#include "wmf/validation.hpp"

using namespace wmf;

static bool has_rule(const ValidationReport& r, const std::string& rule) {
  for (auto& f : r.findings) if (f.rule_id == rule) return true;
  return false;
}
static bool has_blocker(const ValidationReport& r, const std::string& rule) {
  for (auto& f : r.findings) if (f.rule_id == rule && f.severity == Severity::Blocker) return true;
  return false;
}

TEST_CASE("clean box project passes validation", "[c3]") {
  Project p;
  p.meshes.push_back(make_box(1, 1, 1));
  auto rep = validate_project(p);
  REQUIRE(rep.qualified());
  REQUIRE(rep.status() == "passed");
  REQUIRE(rep.validation_rules_version == std::string(kValidationRulesVersion));
}

TEST_CASE("T-04 non-manifold sample FAILs with location", "[c3][t04]") {
  Project p;
  Mesh m = make_box(1, 1, 1);
  uint32_t extra = uint32_t(m.positions.size());
  m.positions.push_back({0, 0, 2});
  m.normals.push_back({0, 0, 1});
  m.uvs.push_back({0.5, 0.5});
  m.indices.insert(m.indices.end(), {m.indices[0], m.indices[1], extra});
  p.meshes.push_back(m);
  auto rep = validate_project(p);
  REQUIRE(has_blocker(rep, "V-TOPO-01"));
  REQUIRE(rep.status() == "failed");
  REQUIRE(!rep.qualified());
  for (auto& f : rep.findings)
    if (f.rule_id == "V-TOPO-01") REQUIRE(f.location.find("edge(") != std::string::npos);
}

TEST_CASE("degenerate and out-of-range faces are blockers", "[c3]") {
  Project p;
  Mesh m = make_plane(1, 1);
  m.indices[1] = m.indices[0];  // degenerate
  m.indices.push_back(9999); m.indices.push_back(0); m.indices.push_back(1);
  p.meshes.push_back(m);
  auto rep = validate_project(p);
  REQUIRE(has_blocker(rep, "V-MESH-02"));
  REQUIRE(has_blocker(rep, "V-MESH-01"));
}

TEST_CASE("missing normals blocker; contradicted normals blocker", "[c3]") {
  Project p;
  Mesh m = make_box(1, 1, 1);
  m.normals.clear();
  p.meshes.push_back(m);
  REQUIRE(has_blocker(validate_project(p), "V-NORM-01"));
  Mesh m2 = make_box(1, 1, 1);
  for (auto& n : m2.normals) n = n * -1.0;  // contradict winding
  p.meshes[0] = m2;
  REQUIRE(has_blocker(validate_project(p), "V-NORM-01"));
}

TEST_CASE("T-05 UV overlap detected; clean UV passes", "[c3][t05]") {
  Project p;
  Mesh m = make_plane(1, 1, 2, 1);  // two quads side by side, disjoint UVs
  p.meshes.push_back(m);
  REQUIRE(count_uv_overlaps(m) == 0);
  // Force overlap: pull the right column UVs into the left quad's interior.
  Mesh bad = m;
  bad.uvs[2].x = 0.25;
  bad.uvs[5].x = 0.25;
  REQUIRE(count_uv_overlaps(bad) > 0);
  p.meshes[0] = bad;
  REQUIRE(has_blocker(validate_project(p), "V-UV-02"));
  // UV area analytic check
  Mesh single = make_plane(1, 1);
  REQUIRE(uv_triangle_area(single, 0) == Catch::Approx(0.5).margin(1e-9));
}

TEST_CASE("T-07 skin weight checks", "[c3][t07]") {
  Project p;
  p.skeleton.push_back({"root", -1, {0, 0, 0}});
  Mesh m = make_plane(1, 1);
  m.joints.assign(m.positions.size(), {0, 0, 0, 0});
  m.weights.assign(m.positions.size(), {0.5, 0.5, 0, 0});  // sums to 1 but joint 0 twice is fine
  m.weights[0] = {2.0, 0, 0, 0};  // not normalized
  m.weights[1] = {0, 0, 0, 0};    // unbound
  m.weights[2] = {1.0, 0, 0, 0};
  m.joints[2] = {7, 0, 0, 0};     // out of skeleton range
  p.meshes.push_back(m);
  auto rep = validate_project(p);
  REQUIRE(has_blocker(rep, "V-SKIN-01"));
  REQUIRE(has_blocker(rep, "V-SKIN-03"));
  // normalize fixes V-SKIN-01 where sum > 0
  REQUIRE(normalize_weights(p.meshes[0]).ok() == false);  // zero-sum vertex blocks
  p.meshes[0].weights[1] = {1, 0, 0, 0};
  p.meshes[0].joints[2] = {0, 0, 0, 0};
  REQUIRE(normalize_weights(p.meshes[0]).ok());
  auto rep2 = validate_project(p);
  REQUIRE(!has_rule(rep2, "V-SKIN-01"));
  REQUIRE(!has_rule(rep2, "V-SKIN-03"));
}

TEST_CASE("T-06 material checks", "[c3][t06]") {
  Project p;
  Material mat;
  mat.name = "bad";
  mat.roughness = 1.5;                       // V-MAT-03
  mat.base_color_texture = "tex.png";        // no license, no color space mark
  p.materials.push_back(mat);
  Mesh m = make_box(1, 1, 1);
  m.material_index = 0;
  p.meshes.push_back(m);
  auto rep = validate_project(p);
  REQUIRE(has_blocker(rep, "V-MAT-03"));
  REQUIRE(has_blocker(rep, "V-LIC-01"));
  bool warn = false;
  for (auto& f : rep.findings) if (f.rule_id == "V-MAT-02" && f.severity == Severity::Warning) warn = true;
  REQUIRE(warn);
}

TEST_CASE("T-12 unreviewed asset blocks via license gate", "[c3][t12]") {
  Project p;
  p.meshes.push_back(make_box(1, 1, 1));
  p.unreviewed_assets.push_back("vendor/mystery_mesh.glb");
  auto rep = validate_project(p);
  REQUIRE(has_blocker(rep, "V-LIC-01"));
  REQUIRE(!rep.qualified());
}

TEST_CASE("open mesh warning vs closed-use blocker", "[c3]") {
  Project p;
  p.meshes.push_back(make_plane(1, 1));
  auto rep = validate_project(p);
  REQUIRE(has_rule(rep, "V-TOPO-03"));
  REQUIRE(rep.qualified());  // warning only
  p.meshes[0].closed_use = true;
  auto rep2 = validate_project(p);
  REQUIRE(has_blocker(rep2, "V-TOPO-03"));
}

TEST_CASE("report JSON carries versions and status", "[c3]") {
  Project p;
  p.meshes.push_back(make_box(1, 1, 1));
  auto rep = validate_project(p);
  std::string j = rep.to_json();
  REQUIRE(j.find("vrules-1.0.0") != std::string::npos);
  REQUIRE(j.find("\"qualified\": true") != std::string::npos);
}
