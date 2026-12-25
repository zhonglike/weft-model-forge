// P2-02 three-entry unification — basic self-tests (implementation batch).
//
// EVIDENCE LABEL: PREPARATORY / mock_engine (WF-LAB-001 P2-03B freeze).
// Adapters here are in-process entry doubles
// (CLI/Skill/MCP entry kinds over real ProtocolServers); no real WEFTFORGE
// engine integration is claimed. These cases cover the implementation
// batch's core semantics; the full E1-E11 acceptance matrix runs in the
// acceptance batch on top of these.
#include "wmf/entry_adapter.hpp"
#include "wmf/project_io.hpp"
#include "wmf/protocol.hpp"
#include <catch2/catch_amalgamated.hpp>
#include <nlohmann/json.hpp>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace wmf;
using namespace wmf::entry;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

std::string temp_dir(const std::string& tag) {
  static int counter = 0;
  fs::path dir = fs::temp_directory_path() / ("wmf-p202-" + tag + "-" + std::to_string(++counter));
  fs::remove_all(dir);
  fs::create_directories(dir);
  return dir.generic_string();
}

EntryConfig cfg_for(EntryKind kind, const std::string& actor, const std::string& ceiling = "admin") {
  EntryConfig cfg;
  cfg.entry = kind;
  cfg.actor_id = actor;
  cfg.actor_kind = kind == EntryKind::Cli ? "human" : "ai";
  cfg.permission_ceiling = ceiling;
  return cfg;
}

json result_of(const NormalizedResult& r) {
  json j = json::parse(r.result_json, nullptr, false);
  return j.is_discarded() ? json::object() : j;
}

std::string box_ai_task(const std::string& name = "crate") {
  return json{{"ai_request_id", "ai-req-p202"},
              {"actor_id", "p202-agent"},
              {"permission", "edit"},
              {"task_type", "create_primitive_asset"},
              {"params",
               {{"kind", "box"},
                {"name", name},
                {"material", {{"name", "painted_metal"}, {"metallic", 0.1}, {"roughness", 0.4}, {"license_spdx", "CC0-1.0"}}}}}}
      .dump();
}

}  // namespace

TEST_CASE("adapter normalized result shape and command flow", "[p202][basic]") {
  std::string dir = temp_dir("shape");
  std::string path = dir + "/a.wmfproj";
  UnifiedEntryAdapter cli(cfg_for(EntryKind::Cli, "local_user"));
  NormalizedResult created = cli.create_project(path, "untitled", "create-1");
  REQUIRE(created.ok);
  REQUIRE(!created.deduplicated);
  REQUIRE(!created.project_hash_after.empty());

  NormalizedResult r = cli.execute_command("create_primitive", R"({"kind":"box"})", "cmd-1");
  REQUIRE(r.ok);
  REQUIRE(r.method == "command.execute");
  REQUIRE(r.has_audit_seq);
  REQUIRE(r.audit_seq >= 1);
  REQUIRE(!r.audit_chain_head.empty());
  REQUIRE(r.project_hash_after != created.project_hash_after);

  json n = json::parse(r.normalized_json());
  REQUIRE(n["ok"] == true);
  REQUIRE(n["error"].is_null());
  REQUIRE(n["meta"]["entry"] == "cli");
  REQUIRE(n["meta"]["method"] == "command.execute");
  REQUIRE(n["meta"]["deduplicated"] == false);
  REQUIRE(n["result"]["outcome"] == "succeeded");

  NormalizedResult info = cli.call("project.info");
  REQUIRE(info.ok);
  REQUIRE(result_of(info).value("mesh_count", 0) == 1);
  REQUIRE(result_of(info).value("skeleton_count", 99) == 0);
}

TEST_CASE("cross-entry idempotency: sequential adapters deduplicate and conflict", "[p202][basic]") {
  std::string dir = temp_dir("idem");
  std::string path = dir + "/a.wmfproj";
  std::string hash_after_first;
  {
    UnifiedEntryAdapter cli(cfg_for(EntryKind::Cli, "shared-actor"));
    REQUIRE(cli.create_project(path, "untitled", "create-1").ok);
    NormalizedResult r = cli.execute_command("create_primitive", R"({"kind":"box"})", "shared-key");
    REQUIRE(r.ok);
    hash_after_first = r.project_hash_after;
    cli.shutdown();
  }
  {
    // A different entry (Skill) with the same actor scope + key + content
    // replays the original result without re-executing.
    UnifiedEntryAdapter skill(cfg_for(EntryKind::Skill, "shared-actor"));
    REQUIRE(skill.open_project(path, true).ok);
    NormalizedResult replay = skill.execute_command("create_primitive", R"({"kind":"box"})", "shared-key");
    REQUIRE(replay.ok);
    REQUIRE(replay.deduplicated);
    REQUIRE(replay.project_hash_after == hash_after_first);
    NormalizedResult info = skill.call("project.info");
    REQUIRE(result_of(info).value("mesh_count", 0) == 1);

    // Same key, different content: conflict, original record preserved.
    NormalizedResult conflict = skill.execute_command("create_primitive", R"({"kind":"sphere"})", "shared-key");
    REQUIRE(!conflict.ok);
    REQUIRE(conflict.error_code == "idempotency_conflict");
    REQUIRE(result_of(skill.call("project.info")).value("mesh_count", 0) == 1);
  }
}

TEST_CASE("read-only ceiling rejects mutations and audits the rejection", "[p202][basic]") {
  std::string dir = temp_dir("readonly");
  std::string path = dir + "/a.wmfproj";
  {
    UnifiedEntryAdapter cli(cfg_for(EntryKind::Cli, "local_user"));
    REQUIRE(cli.create_project(path, "untitled", "create-1").ok);
    cli.shutdown();
  }
  UnifiedEntryAdapter ro(cfg_for(EntryKind::Mcp, "reader", "read_only"));
  REQUIRE(ro.open_project(path, false).ok);
  std::string hash_before = result_of(ro.call("project.info")).value("content_hash", "");
  NormalizedResult r = ro.execute_command("create_primitive", R"({"kind":"box"})", "ro-1");
  REQUIRE(!r.ok);
  REQUIRE(r.error_code == "permission_denied");
  REQUIRE(result_of(ro.call("project.info")).value("content_hash", "") == hash_before);
  NormalizedResult audit = ro.call("audit.query", R"({"scope":"project","limit":100})");
  REQUIRE(audit.ok);
  bool saw_rejection = false;
  for (const auto& rec : result_of(audit).value("records", json::array()))
    if (rec.value("error_code", "") == "permission_denied") saw_rejection = true;
  REQUIRE(saw_rejection);
}

TEST_CASE("unnegotiated capability is rejected without execution", "[p202][basic]") {
  std::string dir = temp_dir("capability");
  std::string path = dir + "/a.wmfproj";
  {
    UnifiedEntryAdapter cli(cfg_for(EntryKind::Cli, "local_user"));
    REQUIRE(cli.create_project(path, "untitled", "create-1").ok);
    cli.shutdown();
  }
  EntryConfig cfg = cfg_for(EntryKind::Skill, "limited");
  cfg.capabilities = {"lab.capabilities@1", "project.lifecycle@1", "project.query@1", "audit.query@1"};
  UnifiedEntryAdapter limited(cfg);
  REQUIRE(limited.open_project(path, true).ok);
  std::string hash_before = result_of(limited.call("project.info")).value("content_hash", "");
  NormalizedResult r = limited.execute_command("create_primitive", R"({"kind":"box"})", "cap-1");
  REQUIRE(!r.ok);
  REQUIRE(r.error_code == "capability_not_negotiated");
  REQUIRE(result_of(limited.call("project.info")).value("content_hash", "") == hash_before);
}

TEST_CASE("single-writer lock is global across entry adapters; reads proceed", "[p202][basic]") {
  std::string dir = temp_dir("lock");
  std::string path = dir + "/a.wmfproj";
  UnifiedEntryAdapter a(cfg_for(EntryKind::Cli, "writer-a"));
  REQUIRE(a.create_project(path, "untitled", "create-1").ok);  // holds write binding
  UnifiedEntryAdapter b(cfg_for(EntryKind::Mcp, "writer-b"));
  NormalizedResult locked = b.open_project(path, true);
  REQUIRE(!locked.ok);
  REQUIRE(locked.error_code == "project_locked");
  REQUIRE(locked.retryable);
  NormalizedResult read = b.open_project(path, false);
  REQUIRE(read.ok);
  REQUIRE(b.call("project.info").ok);
  a.shutdown();
  NormalizedResult write = b.open_project(path, true);
  REQUIRE(write.ok);
  REQUIRE(b.execute_command("create_primitive", R"({"kind":"box"})", "b-1").ok);
}

TEST_CASE("create state machine: replay, conflict, existing, PARTIAL, orphan reset", "[p202][basic]") {
  std::string dir = temp_dir("create");
  std::string path = dir + "/a.wmfproj";
  {
    UnifiedEntryAdapter cli(cfg_for(EntryKind::Cli, "creator"));
    NormalizedResult first = cli.create_project(path, "untitled", "ck-1");
    REQUIRE(first.ok);
    REQUIRE(!result_of(first).value("recovered", true));
    cli.shutdown();
  }
  {
    UnifiedEntryAdapter skill(cfg_for(EntryKind::Skill, "creator"));
    NormalizedResult replay = skill.create_project(path, "untitled", "ck-1");
    REQUIRE(replay.ok);
    REQUIRE(replay.deduplicated);
    NormalizedResult conflict = skill.create_project(path, "other-name", "ck-1");
    REQUIRE(!conflict.ok);
    REQUIRE(conflict.error_code == "idempotency_conflict");
    skill.shutdown();
  }
  {
    UnifiedEntryAdapter mcp(cfg_for(EntryKind::Mcp, "someone-else"));
    NormalizedResult existing = mcp.create_project(path, "untitled", "ck-2");
    REQUIRE(!existing.ok);
    REQUIRE(existing.error_code == "precondition_failed");
    json details = json::parse(existing.details_json);
    REQUIRE(!details.value("existing_project_hash", "").empty());
    mcp.shutdown();
  }
  // PARTIAL: fresh project file landed, no audit genesis / protocol state.
  std::string partial_path = dir + "/partial.wmfproj";
  Project fresh;
  fresh.name = "partialproj";
  REQUIRE(project_save(fresh, partial_path).ok());
  {
    UnifiedEntryAdapter cli(cfg_for(EntryKind::Cli, "creator"));
    NormalizedResult recovered = cli.create_project(partial_path, "partialproj", "ck-p");
    REQUIRE(recovered.ok);
    REQUIRE(result_of(recovered).value("recovered", false));
    REQUIRE(result_of(recovered).value("content_hash", "") == project_content_hash(fresh));
    REQUIRE(cli.execute_command("create_primitive", R"({"kind":"box"})", "p-1").ok);
    cli.shutdown();
  }
  // Orphan reset: project file + audit deleted, protocol state remains.
  fs::remove(path);
  fs::remove(path + ".audit.json");
  {
    UnifiedEntryAdapter cli(cfg_for(EntryKind::Cli, "creator"));
    NormalizedResult recreated = cli.create_project(path, "untitled", "ck-1");
    REQUIRE(recreated.ok);
    REQUIRE(!recreated.deduplicated);
    REQUIRE(!result_of(recreated).value("recovered", true));
    REQUIRE(result_of(cli.call("project.info")).value("mesh_count", 99) == 0);
  }
}

TEST_CASE("ai task flow through the adapter matches simulation and deduplicates", "[p202][basic]") {
  std::string dir = temp_dir("aitask");
  std::string path = dir + "/a.wmfproj";
  UnifiedEntryAdapter mcp(cfg_for(EntryKind::Mcp, "p202-agent", "edit"));
  REQUIRE(mcp.create_project(path, "untitled", "create-1").ok);
  NormalizedResult plan = mcp.call_ai_task("task.plan", box_ai_task());
  REQUIRE(plan.ok);
  REQUIRE(result_of(plan).value("plan", json::object()).value("valid", false));
  NormalizedResult dry = mcp.call_ai_task("task.dry_run", box_ai_task());
  REQUIRE(dry.ok);
  std::string simulated = result_of(dry).value("simulated_final_hash", "");
  REQUIRE(result_of(dry).value("project_hash_before", "") == result_of(dry).value("project_hash_after", ""));
  NormalizedResult exec = mcp.call_ai_task("task.execute", box_ai_task(), "exec-1");
  REQUIRE(exec.ok);
  REQUIRE(result_of(exec).value("state", "") == "succeeded");
  REQUIRE(exec.project_hash_after == simulated);
  NormalizedResult replay = mcp.call_ai_task("task.execute", box_ai_task(), "exec-1");
  REQUIRE(replay.ok);
  REQUIRE(replay.deduplicated);
  REQUIRE(replay.task_id == exec.task_id);
}

TEST_CASE("method schemas are the single source for entries and the Skill file", "[p202][basic]") {
  std::string generated = protocol::method_schemas_json();
  json doc = json::parse(generated);
  REQUIRE(doc.value("format", "") == "wmf.method_schemas.v1");
  bool saw_dry_run = false, saw_create = false;
  for (const auto& m : doc.value("methods", json::array())) {
    if (m.value("method", "") == "command.execute")
      saw_dry_run = m["params_schema"]["properties"].contains("dry_run");
    if (m.value("method", "") == "project.create") saw_create = m.value("requires_idempotency", false);
  }
  REQUIRE(saw_dry_run);
  REQUIRE(saw_create);
  REQUIRE(doc.contains("ai_task_schema"));
  REQUIRE(doc["commands"].value("format", "") == "wmf.command_registry.v1");

  std::ifstream f(std::string(WMF_SOURCE_DIR) + "/skills/weft-model-forge-ai/method_schemas.json",
                  std::ios::binary);
  REQUIRE(f.good());
  std::string committed((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  REQUIRE(committed == generated);
}

// ---------------------------------------------------------------------------
// P2-02 acceptance matrix (E1-E8, E10 in-process; E9 process driver and E11
// Windows run separately). EVIDENCE LABEL: mock_engine.
// ---------------------------------------------------------------------------

namespace {

// Audit event projection compared across entries (E1): command, outcome,
// params hash and before/after project hashes, in sequence order. Actor
// kind, timestamps and transaction ids legitimately differ per entry/run
// and are excluded by the design matrix wording.
std::vector<std::string> audit_projection(UnifiedEntryAdapter& a) {
  NormalizedResult audit = a.call("audit.query", R"({"scope":"project","limit":1000})");
  REQUIRE(audit.ok);
  std::vector<std::string> out;
  for (const auto& rec : result_of(audit).value("records", json::array())) {
    out.push_back(rec.value("command", "") + "|" + rec.value("outcome", "") + "|" +
                  rec.value("params_sha256", "") + "|" + rec.value("project_hash_before", "") + "|" +
                  rec.value("project_hash_after", ""));
  }
  return out;
}

std::string error_shape(const NormalizedResult& r) {
  json n = json::parse(r.normalized_json());
  REQUIRE(n["ok"] == false);
  REQUIRE(n["error"].is_object());
  REQUIRE(n["error"].contains("code"));
  REQUIRE(n["error"].contains("message"));
  REQUIRE(n["error"].contains("retryable"));
  REQUIRE(n["error"]["details"].is_object());
  return n["error"].value("code", "") + "|" + std::string(n["error"].value("retryable", false) ? "1" : "0");
}

}  // namespace

TEST_CASE("E1 same command sequence via three entries: hash, audit, error structure agree", "[p202][e1]") {
  std::vector<std::string> final_hashes;
  std::vector<std::vector<std::string>> projections;
  std::vector<std::string> error_shapes;
  for (EntryKind kind : {EntryKind::Cli, EntryKind::Mcp, EntryKind::Skill}) {
    std::string dir = temp_dir("e1");
    std::string path = dir + "/a.wmfproj";
    UnifiedEntryAdapter a(cfg_for(kind, "e1-actor"));
    REQUIRE(a.create_project(path, "e1proj", "e1-create").ok);
    REQUIRE(a.execute_command("create_primitive", R"({"kind":"box"})", "e1-c1").ok);
    REQUIRE(a.execute_command("create_primitive", R"({"kind":"sphere"})", "e1-c2").ok);
    NormalizedResult bad = a.execute_command("create_primitive", R"({"kind":"bogus"})", "e1-c3");
    REQUIRE(!bad.ok);
    error_shapes.push_back(error_shape(bad));
    NormalizedResult info = a.call("project.info");
    REQUIRE(info.ok);
    REQUIRE(result_of(info).value("mesh_count", 0) == 2);
    final_hashes.push_back(result_of(info).value("content_hash", ""));
    projections.push_back(audit_projection(a));
    a.shutdown();
  }
  REQUIRE(final_hashes[0] == final_hashes[1]);
  REQUIRE(final_hashes[1] == final_hashes[2]);
  REQUIRE(projections[0] == projections[1]);
  REQUIRE(projections[1] == projections[2]);
  REQUIRE(projections[0].size() >= 3);
  REQUIRE(error_shapes[0] == error_shapes[1]);
  REQUIRE(error_shapes[1] == error_shapes[2]);
}

TEST_CASE("E2 idempotency holds across all three entries for commands and tasks", "[p202][e2]") {
  std::string dir = temp_dir("e2");
  std::string path = dir + "/a.wmfproj";
  std::string task_id;
  {
    UnifiedEntryAdapter cli(cfg_for(EntryKind::Cli, "e2-actor"));
    REQUIRE(cli.create_project(path, "untitled", "e2-create").ok);
    NormalizedResult exec = cli.call_ai_task("task.execute", box_ai_task(), "e2-task");
    REQUIRE(exec.ok);
    task_id = exec.task_id;
    REQUIRE(!task_id.empty());
    cli.shutdown();
  }
  for (EntryKind kind : {EntryKind::Mcp, EntryKind::Skill, EntryKind::Cli}) {
    UnifiedEntryAdapter a(cfg_for(kind, "e2-actor"));
    REQUIRE(a.open_project(path, true).ok);
    NormalizedResult replay = a.call_ai_task("task.execute", box_ai_task(), "e2-task");
    REQUIRE(replay.ok);
    REQUIRE(replay.deduplicated);
    REQUIRE(replay.task_id == task_id);
    REQUIRE(result_of(a.call("project.info")).value("mesh_count", 0) == 1);
    NormalizedResult conflict = a.call_ai_task("task.execute", box_ai_task("other"), "e2-task");
    REQUIRE(!conflict.ok);
    REQUIRE(conflict.error_code == "idempotency_conflict");
    REQUIRE(result_of(a.call("project.info")).value("mesh_count", 0) == 1);
    a.shutdown();
  }
}

TEST_CASE("E3 unauthorized requests are rejected and audited at every entry", "[p202][e3]") {
  std::string dir = temp_dir("e3");
  std::string path = dir + "/a.wmfproj";
  std::string hash0;
  {
    UnifiedEntryAdapter cli(cfg_for(EntryKind::Cli, "owner"));
    REQUIRE(cli.create_project(path, "untitled", "e3-create").ok);
    hash0 = result_of(cli.call("project.info")).value("content_hash", "");
    cli.shutdown();
  }
  int expected_rejections = 0;
  for (EntryKind kind : {EntryKind::Cli, EntryKind::Mcp, EntryKind::Skill}) {
    UnifiedEntryAdapter ro(cfg_for(kind, "reader-" + std::to_string(expected_rejections), "read_only"));
    REQUIRE(ro.open_project(path, false).ok);
    NormalizedResult r =
        ro.execute_command("create_primitive", R"({"kind":"box"})", "e3-ro-" + std::to_string(expected_rejections));
    REQUIRE(!r.ok);
    REQUIRE(r.error_code == "permission_denied");
    REQUIRE(result_of(ro.call("project.info")).value("content_hash", "") == hash0);
    ++expected_rejections;
    ro.shutdown();
  }
  // Edit ceiling running an admin command is likewise denied at each entry.
  // Distinct idempotency keys per entry: a same-key retry would be an
  // idempotent replay of the original rejection (one execution, one audit
  // record), not a fresh attempt.
  for (EntryKind kind : {EntryKind::Cli, EntryKind::Mcp, EntryKind::Skill}) {
    UnifiedEntryAdapter ed(cfg_for(kind, "editor", "edit"));
    REQUIRE(ed.open_project(path, true).ok);
    NormalizedResult r = ed.execute_command(
        "set_project_license", R"({"license_spdx":"CC0-1.0","commercial_use":"allowed","evidence_ref":"e3"})",
        "e3-adm-" + std::to_string(expected_rejections), "admin", true);
    REQUIRE(!r.ok);
    REQUIRE(r.error_code == "permission_denied");
    REQUIRE(result_of(ed.call("project.info")).value("content_hash", "") == hash0);
    ++expected_rejections;
    ed.shutdown();
  }
  UnifiedEntryAdapter check(cfg_for(EntryKind::Cli, "owner"));
  REQUIRE(check.open_project(path, false).ok);
  NormalizedResult audit = check.call("audit.query", R"({"scope":"project","limit":1000})");
  REQUIRE(audit.ok);
  int rejections = 0;
  for (const auto& rec : result_of(audit).value("records", json::array()))
    if (rec.value("error_code", "") == "permission_denied") ++rejections;
  REQUIRE(rejections == expected_rejections);
}

TEST_CASE("E4 unnegotiated capability rejected at every entry with zero execution", "[p202][e4]") {
  std::string dir = temp_dir("e4");
  std::string path = dir + "/a.wmfproj";
  std::string hash0;
  {
    UnifiedEntryAdapter cli(cfg_for(EntryKind::Cli, "owner"));
    REQUIRE(cli.create_project(path, "untitled", "e4-create").ok);
    hash0 = result_of(cli.call("project.info")).value("content_hash", "");
    cli.shutdown();
  }
  for (EntryKind kind : {EntryKind::Cli, EntryKind::Mcp, EntryKind::Skill}) {
    EntryConfig cfg = cfg_for(kind, "limited");
    cfg.capabilities = {"lab.capabilities@1", "project.lifecycle@1", "project.query@1", "audit.query@1"};
    UnifiedEntryAdapter a(cfg);
    REQUIRE(a.open_project(path, true).ok);
    NormalizedResult r = a.execute_command("create_primitive", R"({"kind":"box"})", "e4-c1");
    REQUIRE(!r.ok);
    REQUIRE(r.error_code == "capability_not_negotiated");
    NormalizedResult t = a.call_ai_task("task.execute", box_ai_task(), "e4-t1");
    REQUIRE(!t.ok);
    REQUIRE(t.error_code == "capability_not_negotiated");
    REQUIRE(result_of(a.call("project.info")).value("content_hash", "") == hash0);
    REQUIRE(result_of(a.call("project.info")).value("mesh_count", 99) == 0);
    NormalizedResult audit = a.call("audit.query", R"({"scope":"protocol","limit":1000})");
    REQUIRE(audit.ok);
    REQUIRE(audit.result_json.find("capability_not_negotiated") != std::string::npos);
    a.shutdown();
  }
}

TEST_CASE("E5 single-writer lock excludes other entries; readers see committed states only", "[p202][e5]") {
  std::string dir = temp_dir("e5");
  std::string path = dir + "/a.wmfproj";
  UnifiedEntryAdapter a(cfg_for(EntryKind::Cli, "writer-a"));
  NormalizedResult created = a.create_project(path, "untitled", "e5-create");
  REQUIRE(created.ok);
  std::string hash0 = created.project_hash_after;

  UnifiedEntryAdapter b(cfg_for(EntryKind::Mcp, "writer-b"));
  UnifiedEntryAdapter c(cfg_for(EntryKind::Skill, "writer-c"));
  for (UnifiedEntryAdapter* other : {&b, &c}) {
    NormalizedResult locked = other->open_project(path, true);
    REQUIRE(!locked.ok);
    REQUIRE(locked.error_code == "project_locked");
    REQUIRE(locked.retryable);
    REQUIRE(other->open_project(path, false).ok);
    REQUIRE(result_of(other->call("project.info")).value("content_hash", "") == hash0);
  }

  NormalizedResult w = a.execute_command("create_primitive", R"({"kind":"box"})", "e5-c1");
  REQUIRE(w.ok);
  std::string hash1 = w.project_hash_after;
  REQUIRE(hash1 != hash0);
  // Long-lived readers observe a committed state (before or after), never a
  // half-committed one: hash and mesh_count must be mutually consistent.
  for (UnifiedEntryAdapter* other : {&b, &c}) {
    json info = result_of(other->call("project.info"));
    std::string h = info.value("content_hash", "");
    int meshes = info.value("mesh_count", -1);
    REQUIRE(((h == hash0 && meshes == 0) || (h == hash1 && meshes == 1)));
  }
  a.shutdown();
  // After release, B writes; C reopens and reads the new committed state.
  REQUIRE(b.open_project(path, true).ok);
  NormalizedResult w2 = b.execute_command("create_primitive", R"({"kind":"sphere"})", "e5-c2");
  REQUIRE(w2.ok);
  b.shutdown();
  c.close_project();
  REQUIRE(c.open_project(path, false).ok);
  json info = result_of(c.call("project.info"));
  REQUIRE(info.value("content_hash", "") == w2.project_hash_after);
  REQUIRE(info.value("mesh_count", 0) == 2);
}

TEST_CASE("E6 cancel, timeout retry and post-exit terminal query agree across entries", "[p202][e6]") {
  // Cancel at a step boundary: whole-plan rollback, identical semantics
  // whether the cancelling entry is MCP or CLI.
  for (EntryKind kind : {EntryKind::Mcp, EntryKind::Cli}) {
    std::string dir = temp_dir("e6cancel");
    std::string path = dir + "/a.wmfproj";
    EntryConfig cfg = cfg_for(kind, "e6-actor");
    cfg.server.step_delay_ms = 80;
    UnifiedEntryAdapter a(cfg);
    NormalizedResult created = a.create_project(path, "untitled", "e6-create");
    REQUIRE(created.ok);
    std::string hash0 = created.project_hash_after;
    std::string err;
    std::string task_obj = UnifiedEntryAdapter::protocol_task_from_ai_task(box_ai_task(), &err);
    REQUIRE(!task_obj.empty());
    NormalizedResult submitted = a.call("task.execute", json{{"task", json::parse(task_obj)}}.dump(), "e6-task");
    REQUIRE(submitted.ok);
    REQUIRE(!submitted.task_id.empty());
    NormalizedResult cancelled = a.call("task.cancel", json{{"task_id", submitted.task_id}}.dump());
    REQUIRE(cancelled.ok);
    NormalizedResult done = a.wait_task(submitted.task_id);
    REQUIRE(!done.ok);
    REQUIRE(done.error_code == "task_cancelled");
    json info = result_of(a.call("project.info"));
    REQUIRE(info.value("content_hash", "") == hash0);
    REQUIRE(info.value("mesh_count", 99) == 0);
    a.shutdown();
  }

  // Timeout: adapter returns task_timeout carrying the task_id; a retry
  // with the same idempotency key from ANOTHER entry returns the original
  // task (no duplicate execution) and observes its terminal success.
  std::string dir = temp_dir("e6timeout");
  std::string path = dir + "/a.wmfproj";
  std::string task_id;
  {
    EntryConfig cfg = cfg_for(EntryKind::Mcp, "e6-actor");
    cfg.server.step_delay_ms = 80;
    cfg.task_wait_timeout_ms = 30;
    UnifiedEntryAdapter a(cfg);
    REQUIRE(a.create_project(path, "untitled", "e6-create").ok);
    NormalizedResult timed_out = a.call_ai_task("task.execute", box_ai_task(), "e6-task");
    REQUIRE(!timed_out.ok);
    REQUIRE(timed_out.error_code == "task_timeout");
    REQUIRE(timed_out.retryable);
    task_id = timed_out.task_id;
    REQUIRE(!task_id.empty());
    a.shutdown();  // entry exits; task reaches terminal state server-side
  }
  {
    UnifiedEntryAdapter skill(cfg_for(EntryKind::Skill, "e6-actor"));
    REQUIRE(skill.open_project(path, true).ok);
    NormalizedResult status = skill.call("task.status", json{{"task_id", task_id}}.dump());
    REQUIRE(status.ok);
    REQUIRE(result_of(status).value("state", "") == "succeeded");
    NormalizedResult retry = skill.call_ai_task("task.execute", box_ai_task(), "e6-task");
    REQUIRE(retry.ok);
    REQUIRE(retry.deduplicated);
    REQUIRE(retry.task_id == task_id);
    REQUIRE(result_of(skill.call("project.info")).value("mesh_count", 0) == 1);
    skill.shutdown();
  }
  // A third entry (CLI), after both previous entries are gone, still
  // queries the same terminal state.
  {
    UnifiedEntryAdapter cli(cfg_for(EntryKind::Cli, "observer", "read_only"));
    REQUIRE(cli.open_project(path, false).ok);
    NormalizedResult status = cli.call("task.status", json{{"task_id", task_id}}.dump());
    REQUIRE(status.ok);
    REQUIRE(result_of(status).value("state", "") == "succeeded");
  }
}

TEST_CASE("E7 registry classification is preserved through the entry layer", "[p202][e7]") {
  std::string dir = temp_dir("e7");
  auto entry = [](const std::string& id, const std::string& exe, const std::string& pmin = "1.0.0",
                  const std::string& pmax = "1.0.0") {
    return json{{"registration_version", "1.0.0"},
                {"lab_id", id},
                {"name", id},
                {"version", "0.2.0"},
                {"entrypoint", {{"protocol_executable", exe}}},
                {"protocol_min", pmin},
                {"protocol_max", pmax},
                {"capabilities", json::array({"lab.capabilities@1"})}}
        .dump();
  };
  std::string exe = dir + "/wmf-protocol";
  { std::ofstream f(exe); f << "x"; }
  std::string err;
  REQUIRE(protocol::write_registration(dir, entry("weft.model.forge", exe), &err));
  REQUIRE(protocol::write_registration(dir, entry("weft.future.lab", exe, "2.0.0", "2.0.0"), &err));
  REQUIRE(protocol::write_registration(dir, entry("weft.broken.lab", dir + "/missing-exe"), &err));
  REQUIRE(protocol::write_registration(dir, entry("weft.unsafe.lab", "../relative/exe"), &err));
  auto found = protocol::discover_labs(dir, "1.0.0", "1.0.0");
  REQUIRE(found.size() == 4);
  std::map<std::string, std::string> states;
  for (const auto& e : found) states[e.lab_id] = e.state;
  REQUIRE(states["weft.model.forge"] == "available");
  REQUIRE(states["weft.future.lab"] == "incompatible");
  REQUIRE(states["weft.broken.lab"] == "broken");
  REQUIRE(states["weft.unsafe.lab"] == "broken");

  // Entries still reach the same capability surface the registry advertises.
  std::string pdir = temp_dir("e7proj");
  UnifiedEntryAdapter a(cfg_for(EntryKind::Skill, "e7-actor"));
  REQUIRE(a.create_project(pdir + "/a.wmfproj", "untitled", "e7-create").ok);
  NormalizedResult caps = a.call("lab.capabilities");
  REQUIRE(caps.ok);
  REQUIRE(caps.result_json.find("create_primitive") != std::string::npos);
}

TEST_CASE("E8 create state machine: concurrency, mismatched PARTIAL, expiry, lock residue", "[p202][e8]") {
  std::string dir = temp_dir("e8");
  std::string path = dir + "/a.wmfproj";
  // Concurrent creation: exactly one creator wins; the other observes the
  // replay/conflict rules; no duplicate project, no lock residue.
  std::atomic<int> created_ok{0};
  std::atomic<int> rejected{0};
  auto creator = [&](const std::string& actor, const std::string& key) {
    UnifiedEntryAdapter a(cfg_for(EntryKind::Cli, actor));
    NormalizedResult r = a.create_project(path, "raceproj", key);
    if (r.ok && !r.deduplicated) ++created_ok;
    else if (!r.ok) ++rejected;
    a.shutdown();
  };
  std::thread t1(creator, "racer-1", "race-1");
  std::thread t2(creator, "racer-2", "race-2");
  t1.join();
  t2.join();
  REQUIRE(created_ok == 1);
  REQUIRE(rejected == 1);
  {
    UnifiedEntryAdapter a(cfg_for(EntryKind::Cli, "latecomer"));
    NormalizedResult r = a.create_project(path, "raceproj", "race-3");
    REQUIRE(!r.ok);
    REQUIRE(r.error_code == "precondition_failed");
    // No lock residue: a fresh write binding succeeds immediately.
    REQUIRE(a.open_project(path, true).ok);
    REQUIRE(a.execute_command("create_primitive", R"({"kind":"box"})", "e8-c1").ok);
    a.shutdown();
  }

  // PARTIAL with mismatched content (project file holds a mesh, audit
  // genesis removed): NOT eligible for completion; existing conflict.
  std::string mismatch_path = dir + "/mismatch.wmfproj";
  {
    UnifiedEntryAdapter maker(cfg_for(EntryKind::Cli, "maker"));
    REQUIRE(maker.create_project(mismatch_path, "mismatch", "mm-create").ok);
    REQUIRE(maker.execute_command("create_primitive", R"({"kind":"box"})", "mm-c1").ok);
    maker.shutdown();
  }
  fs::remove(mismatch_path + ".audit.json");
  fs::remove_all(mismatch_path + ".protocol");
  {
    UnifiedEntryAdapter a(cfg_for(EntryKind::Cli, "creator"));
    NormalizedResult r = a.create_project(mismatch_path, "mismatch", "mm-1");
    REQUIRE(!r.ok);
    REQUIRE(r.error_code == "precondition_failed");
    a.shutdown();
  }

  // Idempotency expiry: after the 30-day terminal retention, the same key
  // no longer replays; the existing project conflicts instead (design §4.7).
  std::string exp_path = dir + "/expiry.wmfproj";
  int64_t fake_now = 1767225600;  // 2026-01-01T00:00:00Z
  {
    EntryConfig cfg = cfg_for(EntryKind::Cli, "creator");
    cfg.server.now_unix = [&] { return fake_now; };
    UnifiedEntryAdapter a(cfg);
    REQUIRE(a.create_project(exp_path, "expiryproj", "exp-1").ok);
    a.shutdown();
  }
  fake_now += int64_t{31} * 24 * 3600;
  {
    EntryConfig cfg = cfg_for(EntryKind::Skill, "creator");
    cfg.server.now_unix = [&] { return fake_now; };
    UnifiedEntryAdapter a(cfg);
    NormalizedResult r = a.create_project(exp_path, "expiryproj", "exp-1");
    REQUIRE(!r.ok);
    REQUIRE(r.error_code == "precondition_failed");
    a.shutdown();
  }
}

TEST_CASE("E10 Skill workflow runs end to end through the adapter to a gated export", "[p202][e10]") {
  std::string dir = temp_dir("e10");
  std::string path = dir + "/a.wmfproj";
  UnifiedEntryAdapter skill(cfg_for(EntryKind::Skill, "skill-agent", "edit"));
  REQUIRE(skill.create_project(path, "untitled", "e10-create").ok);
  NormalizedResult caps = skill.call("lab.capabilities");
  REQUIRE(caps.ok);
  REQUIRE(caps.result_json.find("create_primitive") != std::string::npos);
  NormalizedResult plan = skill.call_ai_task("task.plan", box_ai_task());
  REQUIRE(plan.ok);
  REQUIRE(result_of(plan).value("plan", json::object()).value("valid", false));
  NormalizedResult dry = skill.call_ai_task("task.dry_run", box_ai_task());
  REQUIRE(dry.ok);
  std::string simulated = result_of(dry).value("simulated_final_hash", "");
  REQUIRE(!simulated.empty());
  NormalizedResult exec = skill.call_ai_task("task.execute", box_ai_task(), "e10-exec");
  REQUIRE(exec.ok);
  REQUIRE(result_of(exec).value("state", "") == "succeeded");
  REQUIRE(exec.project_hash_after == simulated);
  NormalizedResult validate = skill.call("asset.validate");
  REQUIRE(validate.ok);
  REQUIRE(result_of(validate).value("qualified", false));
  std::string out_glb = dir + "/out.glb";
  NormalizedResult exported = skill.call(
      "asset.export", json{{"glb_path", out_glb}, {"manifest_path", dir + "/manifest.json"}}.dump(), "e10-export");
  REQUIRE(exported.ok);
  REQUIRE(fs::exists(out_glb));
  REQUIRE(fs::file_size(out_glb) > 0);
  // Skill is not privileged: a read-only Skill session is denied exactly
  // like any other entry.
  skill.shutdown();
  UnifiedEntryAdapter ro(cfg_for(EntryKind::Skill, "skill-reader", "read_only"));
  REQUIRE(ro.open_project(path, false).ok);
  NormalizedResult denied = ro.execute_command("create_primitive", R"({"kind":"box"})", "e10-ro");
  REQUIRE(!denied.ok);
  REQUIRE(denied.error_code == "permission_denied");
}
