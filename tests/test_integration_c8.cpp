// P1-C8 MVP integration acceptance (T-01..T-14 matrix evidence).
// Covers the C8 end-to-end chain, failure paths, the nine-step AI
// workflow on the fixed topics (four-legged table, cup with handle),
// T-05 stretch reference deviation, T-09 engine-side import gate,
// T-11 knowledge traceability and the T-13 performance record.
// T-08 independent parsing and T-14 crash recovery run as CTest
// process-level drivers (tools/t08_driver.py, tools/crash_recovery_check.py).
#include <catch2/catch_amalgamated.hpp>
#include "wmf/ai_access.hpp"
#include "wmf/commands.hpp"
#include "wmf/geometry.hpp"
#include "wmf/gltf_io.hpp"
#include "wmf/hash.hpp"
#include "wmf/project_io.hpp"
#include "wmf/validation.hpp"
#include "wmf/view.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace wmf;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {
CommandLayer fixed_clock_layer() {
  return CommandLayer([] { return std::string("2026-12-10T10:56:00Z"); });
}
ActorContext human() { return {"owner", ActorKind::Human, PermissionLevel::Edit, "session-1"}; }

AiTask make_task(const std::string& text) {
  auto r = AiAccess::parse_task(text);
  REQUIRE(r.ok());
  return *r.value;
}

std::string tmp_path(const std::string& name) {
  return (fs::temp_directory_path() / name).string();
}

Vec3 mesh_lo(const Mesh& m) {
  Vec3 lo = m.positions[0];
  for (auto& v : m.positions) lo = {std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z)};
  return lo;
}
Vec3 mesh_hi(const Mesh& m) {
  Vec3 hi = m.positions[0];
  for (auto& v : m.positions) hi = {std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z)};
  return hi;
}

bool proxy_covers(const CollisionProxy& c, const Mesh& m) {
  Vec3 lo = mesh_lo(m), hi = mesh_hi(m);
  const double eps = 1e-9;
  return c.center.x - c.extents.x <= lo.x + eps && c.center.x + c.extents.x >= hi.x - eps &&
         c.center.y - c.extents.y <= lo.y + eps && c.center.y + c.extents.y >= hi.y - eps &&
         c.center.z - c.extents.z <= lo.z + eps && c.center.z + c.extents.z >= hi.z - eps;
}

const char* kTableTask = R"({
  "ai_request_id": "c8-table-001", "actor_id": "ai-agent-1", "permission": "edit",
  "task_type": "build_table_asset",
  "params": {"name": "table", "top_w": 1.4, "top_d": 0.7, "top_t": 0.05, "leg_h": 0.72, "leg_t": 0.06,
             "material": {"name": "oak", "metallic": 0.0, "roughness": 0.7, "license_spdx": "CC0-1.0"}}
})";
const char* kCupTask = R"({
  "ai_request_id": "c8-cup-001", "actor_id": "ai-agent-1", "permission": "edit",
  "task_type": "build_cup_asset",
  "params": {"name": "cup", "radius": 0.09, "height": 0.22, "handle_len": 0.07,
             "material": {"name": "ceramic", "metallic": 0.0, "roughness": 0.35, "license_spdx": "CC0-1.0"}}
})";

// Execute a slice of plan steps as a command_plan AI task (stage boundary
// for human takeover between workflow stages).
AiExecutionReport run_steps(AiAccess& ai, Project& p, const AiPlan& plan, size_t begin, size_t end,
                            const std::string& req_id) {
  json steps = json::array();
  for (size_t i = begin; i < end && i < plan.steps.size(); ++i)
    steps.push_back({{"command", plan.steps[i].command}, {"params", json::parse(plan.steps[i].params_json)}});
  json task_json = {{"ai_request_id", req_id}, {"actor_id", "ai-agent-1"}, {"permission", "edit"},
                    {"task_type", "command_plan"}, {"params", {{"steps", steps}}}};
  return ai.execute(p, make_task(task_json.dump()));
}

size_t find_step(const AiPlan& plan, const std::string& command, size_t from = 0) {
  for (size_t i = from; i < plan.steps.size(); ++i)
    if (plan.steps[i].command == command) return i;
  return plan.steps.size();
}

void require_editable_roundtrip(const Project& p, const std::string& tag) {
  std::string path = tmp_path("wmf_c8_" + tag + ".wmfproj");
  REQUIRE(project_save(p, path).ok());
  auto loaded = project_load(path);
  REQUIRE(loaded.ok());
  REQUIRE(project_content_hash(*loaded.value) == project_content_hash(p));
}
}  // namespace

TEST_CASE("C8 e2e: create, select, edit, validate, audit, view, export, reload", "[c8][e2e]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  AiAccess ai(layer);

  // Create via AI composite task.
  auto rep = ai.execute(p, make_task(kTableTask));
  REQUIRE(rep.ok());
  REQUIRE(p.meshes.size() == 5);
  REQUIRE(validate_project(p).qualified());
  std::string ai_hash = project_content_hash(p);

  // View: snapshot, selection, four modes, picking consistency.
  ViewportAdapter adapter;
  RefreshReport rr;
  REQUIRE(adapter.refresh_from_project(p, rr).ok());
  REQUIRE(adapter.has_snapshot());
  RenderStats st;
  std::vector<std::string> frame_hashes;
  for (auto mode : {ViewDisplayMode::Solid, ViewDisplayMode::Wireframe, ViewDisplayMode::Normals,
                    ViewDisplayMode::UvChecker}) {
    adapter.set_mode(mode);
    REQUIRE(adapter.render_now(st));
    REQUIRE(st.backend == "cpu_software");
    REQUIRE(st.triangles_drawn + st.triangles_culled > 0);
    std::string bytes(reinterpret_cast<const char*>(adapter.framebuffer().rgb.data()),
                      adapter.framebuffer().rgb.size());
    frame_hashes.push_back(sha256_hex(bytes));
  }
  REQUIRE(std::set<std::string>(frame_hashes.begin(), frame_hashes.end()).size() == 4);
  adapter.set_mode(ViewDisplayMode::Solid);
  REQUIRE(adapter.render_now(st));
  // Pick a covered pixel (face id buffer), not a guessed center point.
  int px = -1, py = -1;
  const Framebuffer& fb = adapter.framebuffer();
  for (int y = 0; y < fb.height && px < 0; ++y)
    for (int x = 0; x < fb.width; ++x)
      if (fb.face_index[size_t(y * fb.width + x)] >= 0) { px = x; py = y; break; }
  REQUIRE(px >= 0);
  PickResult pick = adapter.pick(px, py);
  REQUIRE(pick.hit);
  REQUIRE(int32_t(pick.mesh_index) == fb.face_mesh[size_t(py * fb.width + px)]);
  REQUIRE(int32_t(pick.face) == fb.face_index[size_t(py * fb.width + px)]);
  REQUIRE(adapter.select_face(pick.mesh_index, pick.face).ok());
  REQUIRE(adapter.selection().mesh_index == pick.mesh_index);
  REQUIRE(adapter.selection().face == pick.face);
  REQUIRE(project_content_hash(p) == ai_hash);  // view never pollutes the model

  // Human edit on the picked mesh: dirty-mesh-only refresh, stale
  // selection dropped, audit records both actors, chain verifies.
  uint32_t edited = pick.mesh_index;
  CommandRequest hr;
  hr.command = "move_vertex";
  hr.params_json = "{\"mesh\":" + std::to_string(edited) + ",\"vertex\":0,\"delta\":[0.01,0,0]}";
  hr.actor = human();
  hr.request_id = "c8-human-1";
  REQUIRE(layer.execute_request(p, hr).error.ok());
  REQUIRE(adapter.refresh_from_project(p, rr).ok());
  REQUIRE(rr.meshes_rebuilt == 1);
  // Selection survives only while its indices stay valid in the new
  // snapshot; it is never silently remapped to a different element.
  REQUIRE((adapter.selection().empty() ||
           adapter.selection().face < adapter.snapshot().meshes[edited].face_count()));
  // Explicit stale case: selection index invalidated by a smaller mesh
  // is dropped on refresh.
  REQUIRE(adapter.select_face(0, uint32_t(adapter.snapshot().meshes[0].face_count() - 1)).ok());
  Project shrunk = p;
  shrunk.meshes[0] = make_plane(1, 1);
  REQUIRE(adapter.refresh_from_project(shrunk, rr).ok());
  REQUIRE(adapter.selection().empty());
  REQUIRE(adapter.refresh_from_project(p, rr).ok());
  REQUIRE(layer.verify_audit_chain());
  bool saw_ai = false, saw_human = false;
  for (auto& r : layer.audit_log()) {
    if (r.actor_kind == "ai" && r.outcome == CommandOutcome::Succeeded) saw_ai = true;
    if (r.actor_kind == "human" && r.outcome == CommandOutcome::Succeeded) saw_human = true;
  }
  REQUIRE(saw_ai);
  REQUIRE(saw_human);
  REQUIRE(validate_project(p).qualified());

  // Export + manifest + reload structural equivalence.
  std::vector<uint8_t> bytes;
  auto ex = export_glb(p, bytes);
  REQUIRE(ex.ok());
  json man = json::parse(ex.manifest_json);
  REQUIRE(man["qualified"] == true);
  REQUIRE(man["validation_status"] != "failed");
  REQUIRE(man["collision_proxies"].size() == 5);
  REQUIRE(man["knowledge_refs"].size() > 0);
  size_t tris = 0;
  for (auto& m : p.meshes) tris += m.face_count();
  REQUIRE(man["triangle_count"] == tris);
  auto im = import_glb(bytes, "c8_table");
  REQUIRE(im.ok());
  REQUIRE(compare_projects(p, *im.project).passed());
  require_editable_roundtrip(p, "e2e");
}

TEST_CASE("C8 failure paths preserve project state and files", "[c8][failure]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  REQUIRE(layer.execute(p, "create_primitive", "{\"kind\":\"box\"}").ok());
  std::string good_hash = project_content_hash(p);

  // Invalid (unregistered) command rejected, state unchanged.
  CommandRequest bad;
  bad.command = "definitely_not_registered";
  bad.params_json = "{}";
  bad.actor = human();
  auto br = layer.execute_request(p, bad);
  REQUIRE(br.outcome == CommandOutcome::Rejected);
  REQUIRE(project_content_hash(p) == good_hash);

  // Validation-failing command rolls back without pollution: textured
  // material on a UV-less mesh trips V-UV-01 at the gate.
  Project q = p;
  q.meshes[0].uvs.clear();
  std::string q_hash = project_content_hash(q);
  auto vr = layer.execute_request(q, [] {
    CommandRequest r;
    r.command = "set_material";
    r.params_json = "{\"mesh\":0,\"name\":\"tex\",\"base_color_texture\":\"albedo.png\",\"license_spdx\":\"CC0-1.0\"}";
    r.actor = human();
    return r;
  }());
  REQUIRE(vr.outcome == CommandOutcome::Rejected);
  REQUIRE(project_content_hash(q) == q_hash);

  // CorruptData: snapshot build fails with a named error, no partial
  // snapshot, and the saved project file is untouched.
  std::string path = tmp_path("wmf_c8_failure.wmfproj");
  REQUIRE(project_save(p, path).ok());
  Project corrupt = p;
  corrupt.meshes[0].indices[0] = 999999;
  ViewportAdapter adapter;
  RefreshReport rr;
  Error e = adapter.refresh_from_project(corrupt, rr);
  REQUIRE(!e.ok());
  REQUIRE(e.code == ErrorCode::CorruptData);
  REQUIRE(!adapter.has_snapshot());
  auto loaded = project_load(path);
  REQUIRE(loaded.ok());
  REQUIRE(project_content_hash(*loaded.value) == good_hash);

  // Export failure does not damage the source project file.
  auto exf = export_glb_file(p, tmp_path("wmf_c8_no_such_dir/out.glb"), "", false);
  REQUIRE(!exf.ok());
  loaded = project_load(path);
  REQUIRE(loaded.ok());
  REQUIRE(project_content_hash(*loaded.value) == good_hash);

  // Lock contention + abnormal-exit recovery are covered by the C7 lock
  // suite ([c7][lock]); the audit chain must still verify here.
  REQUIRE(layer.verify_audit_chain());
}

TEST_CASE("C8 T-03: extrude/weld/flip chain, undo restores initial hash", "[c8][t03]") {
  // Two triangles sharing an edge through duplicated vertices offset by
  // 1e-7 (inside weld tolerance), no UVs/material: welding must merge
  // them and keep topology/normal rules green.
  Project p;
  Mesh m;
  m.name = "quad";
  // Quad split on the 0-2 diagonal; second triangle uses duplicated
  // diagonal vertices offset by 1e-7 (inside weld tolerance).
  m.positions = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0.0000001, 0, 0}, {1.0000001, 1, 0}, {0, 1, 0}};
  m.indices = {0, 1, 2, 3, 4, 5};  // both triangles +Z winding
  p.meshes.push_back(m);
  CommandLayer layer = fixed_clock_layer();
  std::string initial = project_content_hash(p);

  // Normals first (missing normals are a blocker; weld is RepairProgress
  // and must strictly reduce blockers to commit).
  REQUIRE(layer.execute(p, "recompute_normals", "{\"mesh\":0}").ok());
  Error weld_err = layer.execute(p, "weld_vertices", "{\"mesh\":0,\"tolerance\":0.000001}");
  INFO("weld error: " << weld_err.message);
  REQUIRE(weld_err.ok());
  auto topo = analyze_topology(p.meshes[0]);
  REQUIRE(topo.nonmanifold_edges.empty());
  REQUIRE(topo.boundary_edges.size() == 4);  // one quad ring after welding
  REQUIRE(layer.execute(p, "recompute_normals", "{\"mesh\":0}").ok());
  REQUIRE(layer.execute(p, "flip_normals", "{\"mesh\":0}").ok());
  REQUIRE(layer.execute(p, "extrude_face", "{\"mesh\":0,\"face\":0,\"distance\":0.2}").ok());
  REQUIRE(validate_project(p).blocker_count() == 0);
  REQUIRE(project_content_hash(p) != initial);
  int undos = 0;
  while (project_content_hash(p) != initial && undos < 8) {
    REQUIRE(layer.undo(p).ok());
    undos++;
  }
  REQUIRE(undos >= 3);
  REQUIRE(project_content_hash(p) == initial);
  REQUIRE(layer.verify_audit_chain());
}

TEST_CASE("C8 T-05: UV stretch metric within 5% of analytic reference", "[c8][t05]") {
  // Independent reference: shoelace areas computed here from raw arrays.
  auto ref_ratio = [](const Mesh& m, size_t f) {
    Vec3 a = m.positions[m.indices[f * 3]], b = m.positions[m.indices[f * 3 + 1]],
         c = m.positions[m.indices[f * 3 + 2]];
    double a3 = length(cross(b - a, c - a)) / 2;
    Vec2 ua = m.uvs[m.indices[f * 3]], ub = m.uvs[m.indices[f * 3 + 1]], uc = m.uvs[m.indices[f * 3 + 2]];
    double auv = std::abs((ub.x - ua.x) * (uc.y - ua.y) - (ub.y - ua.y) * (uc.x - ua.x)) / 2;
    return a3 / auv;
  };

  Mesh quad;
  quad.name = "quad2x1";
  quad.positions = {{0, 0, 0}, {2, 0, 0}, {2, 1, 0}, {0, 1, 0}};
  quad.uvs = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
  quad.indices = {0, 1, 2, 0, 2, 3};
  UvMetrics uvm = uv_metrics(quad);
  double ref_mean = (ref_ratio(quad, 0) + ref_ratio(quad, 1)) / 2;
  REQUIRE(uvm.measured_faces == 2);
  REQUIRE(std::abs(uvm.mean_area_ratio - ref_mean) / ref_mean <= 0.05);
  REQUIRE(std::abs(uvm.variance_ratio - 1.0) <= 0.05);
  double ref_td = std::sqrt(1.0 / ref_mean) * 1024.0;
  REQUIRE(std::abs(uvm.mean_texel_density - ref_td) / ref_td <= 0.05);

  // Non-uniform: second triangle UV-compressed 2x -> variance ratio 2.
  Mesh skew = quad;
  skew.uvs = {{0, 0}, {1, 0}, {0.5, 1}, {0, 1}};
  UvMetrics sm = uv_metrics(skew);
  double r0 = ref_ratio(skew, 0), r1 = ref_ratio(skew, 1);
  double ref_var = std::max(r0, r1) / std::min(r0, r1);
  REQUIRE(std::abs(sm.variance_ratio - ref_var) / ref_var <= 0.05);

  // Texel-density report generation (T-05 artifact shape).
  json report = {{"mesh", quad.name},
                 {"overlap_pairs", uvm.overlap_pairs},
                 {"mean_area_ratio", uvm.mean_area_ratio},
                 {"variance_ratio", uvm.variance_ratio},
                 {"texel_density", {{"min", uvm.min_texel_density},
                                    {"max", uvm.max_texel_density},
                                    {"mean", uvm.mean_texel_density},
                                    {"reference_texture_px", 1024}}}};
  REQUIRE(report["texel_density"]["mean"].get<double>() > 0);
  WARN("T-05 texel density report: " << report.dump());
}

TEST_CASE("C8 T-09: failed asset rejected by engine-side import gate", "[c8][t09]") {
  // Engine-side protocol consumer (Asset Exchange Protocol): formal import
  // is allowed only for qualified, non-failed manifests.
  auto engine_import_allowed = [](const json& man) {
    return man.value("qualified", false) && man.value("validation_status", "") != "failed" &&
           !man.value("export_settings", json::object()).value("test_export", false);
  };

  Project bad;
  bad.meshes.push_back(make_box(1, 1, 1));
  bad.meshes[0].indices[0] = bad.meshes[0].indices[1];  // degenerate face blocker
  std::vector<uint8_t> bytes;
  auto ex = export_glb(bad, bytes, true);  // draft/test export
  REQUIRE(ex.ok());
  json man = json::parse(ex.manifest_json);
  REQUIRE(man["validation_status"] == "failed");
  REQUIRE(man["qualified"] == false);
  REQUIRE(!engine_import_allowed(man));
  // The validation report next to the manifest carries the failure reason.
  REQUIRE(ex.validation.blocker_count() > 0);

  Project good;
  good.meshes.push_back(make_box(1, 1, 1));
  auto ex2 = export_glb(good, bytes, false);
  REQUIRE(ex2.ok());
  json man2 = json::parse(ex2.manifest_json);
  REQUIRE(man2["qualified"] == true);
  REQUIRE(engine_import_allowed(man2));
}

TEST_CASE("C8 T-10: nine-step AI workflow, four-legged table, human takeover", "[c8][t10]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  AiAccess ai(layer);

  // Step 1: parts list. Human edits the parts parameters, then replans.
  AiPlan draft = ai.plan(p, make_task(R"({
    "ai_request_id": "c8-t10-s1", "actor_id": "ai-agent-1", "permission": "edit",
    "task_type": "build_table_asset", "params": {"name": "table", "top_w": 1.2}})"));
  REQUIRE(draft.valid);
  AiPlan plan = ai.plan(p, make_task(kTableTask));  // human-edited top_w 1.2 -> 1.4
  REQUIRE(plan.valid);
  size_t creates = 0;
  for (auto& s : plan.steps) if (s.command == "create_primitive") creates++;
  REQUIRE(creates == 5);  // parts list: top + 4 legs

  // Step 2: base geometry (create + translate slices of the plan).
  size_t mat_begin = find_step(plan, "set_material");
  REQUIRE(mat_begin < plan.steps.size());
  auto r2 = run_steps(ai, p, plan, 0, mat_begin, "c8-t10-s2");
  REQUIRE(r2.ok());
  REQUIRE(p.meshes.size() == 5);
  for (auto& m : p.meshes) REQUIRE(analyze_topology(m).watertight());
  require_editable_roundtrip(p, "t10_s2");

  // Human takeover after step 2: nudge a leg, then continue the workflow.
  CommandRequest hr;
  hr.command = "move_vertex";
  hr.params_json = "{\"mesh\":1,\"vertex\":0,\"delta\":[0.005,0,0]}";
  hr.actor = human();
  hr.request_id = "c8-t10-human";
  REQUIRE(layer.execute_request(p, hr).error.ok());
  REQUIRE(validate_project(p).qualified());

  // Steps 3-4: topology/normals already in the geometry slice; materials
  // + UV report next.
  size_t coll_begin = find_step(plan, "generate_collision_proxies");
  auto r4 = run_steps(ai, p, plan, mat_begin, coll_begin, "c8-t10-s4");
  REQUIRE(r4.ok());
  for (auto& m : p.meshes) {
    UvMetrics uvm = uv_metrics(m);
    REQUIRE(uvm.overlap_pairs == 0);
    REQUIRE(uvm.measured_faces > 0);
    REQUIRE(m.material_index >= 0);
  }
  require_editable_roundtrip(p, "t10_s4");

  // Step 5: rigid prop — no skeleton/deformation structure (recorded N/A;
  // weight rules are covered by T-07 on skinned samples).
  REQUIRE(p.skeleton.empty());

  // Step 6: collision proxies.
  auto r6 = run_steps(ai, p, plan, coll_begin, plan.steps.size(), "c8-t10-s6");
  REQUIRE(r6.ok());
  REQUIRE(p.collision_proxies.size() == 5);
  for (auto& c : p.collision_proxies) REQUIRE(proxy_covers(c, p.meshes[size_t(c.mesh_index)]));

  // Step 7: triangle budget report (LOD generation DEFERRED per V-LOD-01).
  size_t tris = 0;
  for (auto& m : p.meshes) tris += m.face_count();
  REQUIRE(tris <= 100000);

  // Step 8: export package + manifest.
  std::vector<uint8_t> bytes;
  auto ex = export_glb(p, bytes);
  REQUIRE(ex.ok());
  json man = json::parse(ex.manifest_json);
  REQUIRE(man["triangle_budget"]["total_triangles"] == tris);
  REQUIRE(man["collision_proxies"].size() == 5);
  auto im = import_glb(bytes, "t10_table");
  REQUIRE(im.ok());
  REQUIRE(compare_projects(p, *im.project).passed());

  // Step 9: quality check — PASS or PASS WITH WARNINGS, findings carry
  // fix suggestions; the asset stays editable afterwards.
  ValidationReport rep = validate_project(p);
  REQUIRE(rep.status() != "failed");
  for (auto& f : rep.findings) REQUIRE(!f.fix_suggestion.empty());
  CommandRequest hr2;
  hr2.command = "extrude_face";
  hr2.params_json = "{\"mesh\":0,\"face\":8,\"distance\":0.02}";
  hr2.actor = human();
  hr2.request_id = "c8-t10-editable";
  REQUIRE(layer.execute_request(p, hr2).error.ok());
  REQUIRE(layer.verify_audit_chain());
}

TEST_CASE("C8 T-10: nine-step AI workflow, cup with handle", "[c8][t10]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  AiAccess ai(layer);
  auto rep = ai.execute(p, make_task(kCupTask));
  REQUIRE(rep.ok());
  REQUIRE(p.meshes.size() == 4);  // body + 3 handle parts
  REQUIRE(validate_project(p).status() != "failed");

  // Handle geometry: grip extends beyond the body radius.
  Vec3 body_hi = mesh_hi(p.meshes[0]);
  Vec3 grip_hi = mesh_hi(p.meshes[2]);
  REQUIRE(grip_hi.x > body_hi.x + 0.03);
  REQUIRE(p.collision_proxies.size() == 4);
  for (auto& c : p.collision_proxies) REQUIRE(proxy_covers(c, p.meshes[size_t(c.mesh_index)]));

  // Human takeover: shift the grip, revalidate, export round-trip.
  CommandRequest hr;
  hr.command = "translate_mesh";
  hr.params_json = "{\"mesh\":2,\"delta\":[0.002,0,0]}";
  hr.actor = human();
  hr.request_id = "c8-cup-human";
  REQUIRE(layer.execute_request(p, hr).error.ok());
  REQUIRE(validate_project(p).qualified());
  std::vector<uint8_t> bytes;
  auto ex = export_glb(p, bytes);
  REQUIRE(ex.ok());
  auto im = import_glb(bytes, "t10_cup");
  REQUIRE(im.ok());
  REQUIRE(compare_projects(p, *im.project).passed());
  require_editable_roundtrip(p, "t10_cup");
}

TEST_CASE("C8 T-11: manifest knowledge refs resolve in the knowledge base", "[c8][t11]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  AiAccess ai(layer);
  REQUIRE(ai.execute(p, make_task(kTableTask)).ok());
  std::vector<uint8_t> bytes;
  auto ex = export_glb(p, bytes);
  REQUIRE(ex.ok());
  json man = json::parse(ex.manifest_json);
  REQUIRE(man["knowledge_refs"].size() > 0);

  // Resolve every ref id against the knowledge tree text (source register
  // completeness: each KB id must be locatable in knowledge/).
  fs::path kroot = fs::path(WMF_SOURCE_DIR) / "knowledge";
  std::string corpus;
  for (auto& entry : fs::recursive_directory_iterator(kroot)) {
    if (entry.path().extension() != ".md") continue;
    std::ifstream f(entry.path());
    std::stringstream ss;
    ss << f.rdbuf();
    corpus += ss.str();
  }
  REQUIRE(!corpus.empty());
  for (auto& k : man["knowledge_refs"]) {
    std::string id = k["id"].get<std::string>();
    INFO("knowledge ref " << id);
    REQUIRE(corpus.find(id) != std::string::npos);
    REQUIRE(k["version"] == kKnowledgeVersion);
  }
}

TEST_CASE("C8 T-13: 100k-triangle open/edit/validate performance record", "[c8][t13]") {
  const int N = 224;  // 100,364 triangles
  Project p;
  p.name = "grid224";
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
      g.indices.insert(g.indices.end(), {a, b, c, b, d, c});  // +Z winding, matches vertex normals
    }
  REQUIRE(g.face_count() >= 100000);
  p.meshes.push_back(g);

  std::string path = tmp_path("wmf_c8_t13.wmfproj");
  auto t0 = std::chrono::steady_clock::now();
  REQUIRE(project_save(p, path).ok());
  auto loaded = project_load(path);
  auto t1 = std::chrono::steady_clock::now();
  REQUIRE(loaded.ok());
  REQUIRE(project_content_hash(*loaded.value) == project_content_hash(p));

  CommandLayer layer = fixed_clock_layer();
  Project work = *loaded.value;
  auto t2 = std::chrono::steady_clock::now();
  Error edit_err = layer.execute(work, "move_vertex", "{\"mesh\":0,\"vertex\":1000,\"delta\":[0,0,0.01]}");
  INFO("move_vertex error: " << edit_err.message);
  REQUIRE(edit_err.ok());
  auto t3 = std::chrono::steady_clock::now();
  ValidationReport rep = validate_project(work);
  auto t4 = std::chrono::steady_clock::now();
  REQUIRE(rep.qualified());

  double open_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  double edit_ms = std::chrono::duration<double, std::milli>(t3 - t2).count();
  double validate_ms = std::chrono::duration<double, std::milli>(t4 - t3).count();
  json record = {{"triangles", g.face_count()},
                 {"vertices", g.positions.size()},
                 {"open_save_load_ms", open_ms},
                 {"edit_move_vertex_ms", edit_ms},
                 {"validate_ms", validate_ms},
                 {"note", "baseline record only; no pass threshold (T-13)"}};
  WARN("T-13 performance record: " << record.dump());
}
