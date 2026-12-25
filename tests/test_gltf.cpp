// P1-C4 glTF import/export tests (T-08 round-trip + failure paths).
#include <catch2/catch_amalgamated.hpp>
#include "wmf/geometry.hpp"
#include "wmf/gltf_io.hpp"
#include "wmf/project_io.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

using namespace wmf;
using nlohmann::json;
namespace fs = std::filesystem;

static Project make_sample() {
  Project p;
  p.name = "c4_sample";
  Mesh box = make_box(2.0, 1.0, 1.0);
  box.name = "crate";
  box.material_index = 0;
  compute_tangents(box);
  p.meshes.push_back(box);

  // Skinned quad strip: 2 bones, smooth weights.
  Mesh skin;
  skin.name = "skinned_quad";
  skin.material_index = 0;
  for (int i = 0; i <= 4; ++i) {
    double x = i * 0.25;
    skin.positions.push_back({x, 0, 0});
    skin.positions.push_back({x, 1, 0});
    skin.normals.push_back({0, 0, 1});
    skin.normals.push_back({0, 0, 1});
    skin.uvs.push_back({x, 0});
    skin.uvs.push_back({x, 1});
    double w1 = i / 4.0;
    skin.joints.push_back({0, 1, 0, 0});
    skin.joints.push_back({0, 1, 0, 0});
    skin.weights.push_back({1 - w1, w1, 0, 0});
    skin.weights.push_back({1 - w1, w1, 0, 0});
  }
  for (int i = 0; i < 4; ++i) {
    uint32_t a = i * 2, b = i * 2 + 1, c = i * 2 + 2, d = i * 2 + 3;
    skin.indices.insert(skin.indices.end(), {a, c, b, b, c, d});
  }
  compute_tangents(skin);
  p.meshes.push_back(skin);

  Material m;
  m.name = "paint";
  m.base_color_factor = {0.8, 0.2, 0.1, 1.0};
  m.metallic = 0.25;
  m.roughness = 0.6;
  m.base_color_texture = "crate_albedo.png";
  m.normal_texture = "crate_normal.png";
  m.color_space_marked = true;
  m.license_spdx = "CC0-1.0";
  p.materials.push_back(m);

  p.skeleton.push_back({"root", -1, {0, 0, 0}});
  p.skeleton.push_back({"tip", 0, {1.0, 0, 0}});
  return p;
}

// Build a minimal GLB by hand for failure-path samples.
static std::vector<uint8_t> hand_glb(const json& root, const std::vector<uint8_t>& bin) {
  std::string jt = root.dump();
  std::vector<uint8_t> jc(jt.begin(), jt.end());
  while (jc.size() % 4) jc.push_back(0x20);
  std::vector<uint8_t> bc = bin;
  while (bc.size() % 4) bc.push_back(0);
  std::vector<uint8_t> out;
  auto u32 = [&](uint32_t v) { uint8_t t[4]; std::memcpy(t, &v, 4); out.insert(out.end(), t, t + 4); };
  u32(0x46546C67); u32(2);
  u32(uint32_t(12 + 8 + jc.size() + 8 + bc.size()));
  u32(uint32_t(jc.size())); u32(0x4E4F534A);
  out.insert(out.end(), jc.begin(), jc.end());
  u32(uint32_t(bc.size())); u32(0x004E4942);
  out.insert(out.end(), bc.begin(), bc.end());
  return out;
}

static std::vector<uint8_t> tri_bin(const std::vector<float>& pos, const std::vector<uint32_t>& idx) {
  std::vector<uint8_t> bin;
  auto add = [&](const void* d, size_t n) { const uint8_t* p = (const uint8_t*)d; bin.insert(bin.end(), p, p + n); };
  add(pos.data(), pos.size() * 4);
  while (bin.size() % 4) bin.push_back(0);
  add(idx.data(), idx.size() * 4);
  return bin;
}

static json tri_root(size_t pos_count, size_t idx_count, size_t idx_offset) {
  json r;
  r["asset"] = {{"version", "2.0"}};
  r["buffers"] = {{{"byteLength", 1024}}};
  r["bufferViews"] = {{{"buffer", 0}, {"byteOffset", 0}, {"byteLength", pos_count * 12}},
                      {{"buffer", 0}, {"byteOffset", idx_offset}, {"byteLength", idx_count * 4}}};
  r["accessors"] = {{{"bufferView", 0}, {"componentType", 5126}, {"count", pos_count}, {"type", "VEC3"}},
                    {{"bufferView", 1}, {"componentType", 5125}, {"count", idx_count}, {"type", "SCALAR"}}};
  r["meshes"] = {{{"name", "tri"}, {"primitives", {{{"attributes", {{"POSITION", 0}}}, {"indices", 1}}}}}};
  r["nodes"] = {{{"mesh", 0}}};
  r["scenes"] = {{{"nodes", {0}}}};
  r["scene"] = 0;
  return r;
}

TEST_CASE("C4-B/C/D: round-trip normal sample within tolerance", "[gltf][roundtrip]") {
  Project p = make_sample();
  auto before = validate_project(p);
  REQUIRE(before.qualified());
  std::vector<uint8_t> bytes;
  auto ex = export_glb(p, bytes);
  REQUIRE(ex.ok());
  REQUIRE(ex.validation.qualified());
  auto man = json::parse(ex.manifest_json);
  REQUIRE(man["validation_status"] == before.status());  // open skinned quad -> passed_with_warnings
  REQUIRE(man["qualified"] == true);
  REQUIRE(man["tolerance_version"] == kToleranceVersion);
  REQUIRE(man["content_hash"] == ex.content_hash);

  auto im = import_glb(bytes, "c4_sample");
  REQUIRE(im.ok());
  auto cmp = compare_projects(p, *im.project);
  INFO(cmp.to_json());
  REQUIRE(cmp.passed());
  REQUIRE(validate_project(*im.project).status() == before.status());
}

TEST_CASE("C4-D: tolerance boundary samples", "[gltf][roundtrip]") {
  Project p = make_sample();
  Project inside = p, outside = p, wfail = p;
  // Perturb a welded-unique vertex of the skinned quad (box corners are
  // split per face; moving one copy would break the position weld).
  inside.meshes[1].positions[4].x += 0.9 * tolerances().position_abs;
  outside.meshes[1].positions[4].x += 1.1 * tolerances().position_abs;
  wfail.meshes[1].weights[0].x -= 1e-3;
  wfail.meshes[1].weights[0].y += 1e-3;
  REQUIRE(compare_projects(p, inside).passed());
  auto co = compare_projects(p, outside);
  REQUIRE_FALSE(co.passed());
  bool pos_failed = false;
  for (auto& f : co.fields) if (f.field == "mesh[1].position") pos_failed = !f.passed;
  REQUIRE(pos_failed);
  REQUIRE_FALSE(compare_projects(p, wfail).passed());
}

TEST_CASE("C4-E: unknown required extension rejected and named", "[gltf][failure]") {
  auto bin = tri_bin({0,0,0, 1,0,0, 0,1,0}, {0,1,2});
  json r = tri_root(3, 3, 36);
  r["extensionsUsed"] = {"KHR_draco_mesh_compression"};
  r["extensionsRequired"] = {"KHR_draco_mesh_compression"};
  auto im = import_glb(hand_glb(r, bin), "draco");
  REQUIRE_FALSE(im.ok());
  REQUIRE(im.report.kind == ImportErrorKind::UnsupportedExtension);
  REQUIRE(im.report.rejected_extensions.size() == 1);
  REQUIRE(im.report.rejected_extensions[0] == "KHR_draco_mesh_compression");
  REQUIRE_FALSE(im.project.has_value());
}

TEST_CASE("C4-E: non-required extension ignored and recorded", "[gltf][failure]") {
  auto bin = tri_bin({0,0,0, 1,0,0, 0,1,0}, {0,1,2});
  json r = tri_root(3, 3, 36);
  r["extensionsUsed"] = {"KHR_materials_unlit"};
  auto im = import_glb(hand_glb(r, bin), "unlit");
  REQUIRE(im.ok());
  REQUIRE(im.report.ignored_extensions.size() == 1);
}

TEST_CASE("C4-E: truncated GLB rejected", "[gltf][failure]") {
  Project p = make_sample();
  std::vector<uint8_t> bytes;
  REQUIRE(export_glb(p, bytes).ok());
  bytes.resize(bytes.size() - 40);
  auto im = import_glb(bytes, "trunc");
  REQUIRE_FALSE(im.ok());
  REQUIRE(im.report.kind == ImportErrorKind::CorruptData);
}

TEST_CASE("C4-E: index out of range rejected", "[gltf][failure]") {
  auto bin = tri_bin({0,0,0, 1,0,0, 0,1,0}, {0,1,7});
  auto im = import_glb(hand_glb(tri_root(3, 3, 36), bin), "badidx");
  REQUIRE_FALSE(im.ok());
  REQUIRE(im.report.kind == ImportErrorKind::InvalidIndex);
}

TEST_CASE("C4-E: NaN position rejected", "[gltf][failure]") {
  float nan = std::nanf("");
  auto bin = tri_bin({0,0,0, nan,0,0, 0,1,0}, {0,1,2});
  auto im = import_glb(hand_glb(tri_root(3, 3, 36), bin), "nan");
  REQUIRE_FALSE(im.ok());
  REQUIRE(im.report.kind == ImportErrorKind::NonFiniteData);
}

TEST_CASE("C4-E: missing POSITION rejected", "[gltf][failure]") {
  auto bin = tri_bin({0,0,0, 1,0,0, 0,1,0}, {0,1,2});
  json r = tri_root(3, 3, 36);
  r["meshes"][0]["primitives"][0]["attributes"] = json::object();
  auto im = import_glb(hand_glb(r, bin), "nopos");
  REQUIRE_FALSE(im.ok());
  REQUIRE(im.report.kind == ImportErrorKind::MissingAttribute);
}

TEST_CASE("C4-C: export gate marks failed validation, no bypass", "[gltf][export]") {
  Project p = make_sample();
  p.meshes[0].indices[0] = p.meshes[0].indices[1];  // degenerate face -> blocker
  std::vector<uint8_t> bytes;
  auto ex = export_glb(p, bytes);
  REQUIRE(ex.ok());  // file is written, but manifest must say failed/unqualified
  auto man = json::parse(ex.manifest_json);
  REQUIRE(man["validation_status"] == "failed");
  REQUIRE(man["qualified"] == false);
  auto ex2 = export_glb(make_sample(), bytes, true);  // test export
  REQUIRE(json::parse(ex2.manifest_json)["qualified"] == false);
  REQUIRE(json::parse(ex2.manifest_json)["export_settings"]["test_export"] == true);
}

TEST_CASE("C4: validation report carries rule coverage", "[gltf][governance]") {
  auto rep = validate_project(make_sample());
  REQUIRE(rep.deferred_rules.size() == 2);
  REQUIRE(std::find(rep.deferred_rules.begin(), rep.deferred_rules.end(), "V-TOPO-05") != rep.deferred_rules.end());
  REQUIRE(std::find(rep.deferred_rules.begin(), rep.deferred_rules.end(), "V-LOD-01") != rep.deferred_rules.end());
  REQUIRE_FALSE(rep.executed_rules.empty());
  auto j = json::parse(rep.to_json());
  REQUIRE(j["rule_coverage"]["rule_set"] == "vrules-1.0.0");
  REQUIRE(j["rule_coverage"]["deferred"].size() == 2);
  // Deferred rules never appear as executed.
  for (auto& e : rep.executed_rules) REQUIRE(e != "V-TOPO-05");
  for (auto& e : rep.executed_rules) REQUIRE(e != "V-LOD-01");
}

TEST_CASE("C4-B: external-style GLB (interleaved, normalized weights, node transform)", "[gltf][import]") {
  // One triangle, interleaved POSITION+NORMAL (stride 24), node translated +10x.
  std::vector<float> inter = {0,0,0, 0,0,1,  1,0,0, 0,0,1,  0,1,0, 0,0,1};
  std::vector<uint16_t> idx = {0, 1, 2};
  std::vector<uint8_t> bin;
  auto add = [&](const void* d, size_t n) { const uint8_t* p = (const uint8_t*)d; bin.insert(bin.end(), p, p + n); };
  add(inter.data(), inter.size() * 4);
  size_t idx_off = bin.size();
  add(idx.data(), idx.size() * 2);
  json r;
  r["asset"] = {{"version", "2.0"}, {"generator", "external-tool"}};
  r["buffers"] = {{{"byteLength", bin.size()}}};
  r["bufferViews"] = {{{"buffer", 0}, {"byteOffset", 0}, {"byteLength", inter.size() * 4}, {"byteStride", 24}},
                      {{"buffer", 0}, {"byteOffset", idx_off}, {"byteLength", idx.size() * 2}}};
  r["accessors"] = {{{"bufferView", 0}, {"componentType", 5126}, {"count", 3}, {"type", "VEC3"}},
                    {{"bufferView", 0}, {"byteOffset", 12}, {"componentType", 5126}, {"count", 3}, {"type", "VEC3"}},
                    {{"bufferView", 1}, {"componentType", 5123}, {"count", 3}, {"type", "SCALAR"}}};
  r["meshes"] = {{{"name", "ext_tri"}, {"primitives", {{{"attributes", {{"POSITION", 0}, {"NORMAL", 1}}}, {"indices", 2}}}}}};
  r["nodes"] = {{{"mesh", 0}, {"translation", {10.0, 0.0, 0.0}}}};
  r["scenes"] = {{{"nodes", {0}}}};
  r["scene"] = 0;
  auto im = import_glb(hand_glb(r, bin), "external");
  REQUIRE(im.ok());
  REQUIRE(im.project->meshes.size() == 1);
  REQUIRE(im.project->meshes[0].positions[0].x == Catch::Approx(10.0));  // transform baked
  REQUIRE(im.project->meshes[0].positions[1].x == Catch::Approx(11.0));
  REQUIRE(im.project->meshes[0].normals.size() == 3);
  // External asset: license unverified -> validation must block (honest gate).
  REQUIRE(im.project->license_commercial_use == "unverified");
  REQUIRE_FALSE(validate_project(*im.project).qualified());
}

TEST_CASE("C4-F: large model export/import performance record", "[gltf][perf]") {
  const int N = 200;  // 201x201 grid ~40k verts, 80k tris
  Project p;
  p.name = "grid200";
  Mesh g;
  g.name = "grid";
  for (int y = 0; y <= N; ++y)
    for (int x = 0; x <= N; ++x) {
      g.positions.push_back({x * 0.05, y * 0.05, 0});
      g.normals.push_back({0, 0, 1});
      g.uvs.push_back({x / double(N), y / double(N)});
    }
  for (int y = 0; y < N; ++y)
    for (int x = 0; x < N; ++x) {
      uint32_t a = y * (N + 1) + x, b = a + 1, c = a + N + 1, d = c + 1;
      g.indices.insert(g.indices.end(), {a, c, b, b, c, d});
    }
  p.meshes.push_back(g);
  auto t0 = std::chrono::steady_clock::now();
  std::vector<uint8_t> bytes;
  auto ex = export_glb(p, bytes);
  auto t1 = std::chrono::steady_clock::now();
  REQUIRE(ex.ok());
  auto im = import_glb(bytes, "grid200");
  auto t2 = std::chrono::steady_clock::now();
  REQUIRE(im.ok());
  auto cmp = compare_projects(p, *im.project);
  INFO(cmp.to_json());
  REQUIRE(cmp.passed());
  double export_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  double import_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
  WARN("grid200 verts=" << g.positions.size() << " tris=" << g.face_count()
       << " glb_bytes=" << bytes.size() << " export_ms=" << export_ms << " import_ms=" << import_ms);
}
