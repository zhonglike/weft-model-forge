#include <catch2/catch_amalgamated.hpp>
#include "wmf/commands.hpp"
#include "wmf/geometry.hpp"
#include "wmf/project_io.hpp"
#include <algorithm>
#include <stdexcept>

using namespace wmf;

namespace {
CommandLayer fixed_clock_layer() {
  return CommandLayer([] { return std::string("2026-12-10T06:30:00Z"); });
}
ActorContext ai_editor() { return {"ai-agent-1", ActorKind::Ai, PermissionLevel::Edit, "session-1"}; }
ActorContext ai_reader() { return {"ai-agent-1", ActorKind::Ai, PermissionLevel::ReadOnly, "session-1"}; }
ActorContext admin() { return {"owner", ActorKind::Human, PermissionLevel::Admin, "session-1"}; }
CommandRequest req(std::string cmd, std::string params, ActorContext actor, bool dry = false) {
  CommandRequest r;
  r.command = std::move(cmd);
  r.params_json = std::move(params);
  r.actor = std::move(actor);
  r.dry_run = dry;
  return r;
}
bool has_rule(const std::vector<std::string>& ids, const std::string& id) {
  return std::find(ids.begin(), ids.end(), id) != ids.end();
}
}  // namespace

TEST_CASE("T-03 command transaction, undo chain restores initial hash", "[c5][t03]") {
  Project p;
  std::string initial = project_content_hash(p);
  CommandLayer layer = fixed_clock_layer();
  REQUIRE(layer.execute(p, "create_primitive", "{\"kind\":\"box\"}").ok());
  REQUIRE(layer.execute(p, "extrude_face", "{\"mesh\":0,\"face\":0,\"distance\":0.25}").ok());
  REQUIRE(layer.execute(p, "move_vertex", "{\"mesh\":0,\"vertex\":0,\"delta\":[0.1,0,0]}").ok());
  REQUIRE(layer.execute(p, "flip_normals", "{\"mesh\":0}").ok());
  REQUIRE(project_content_hash(p) != initial);
  for (int i = 0; i < 4; ++i) REQUIRE(layer.undo(p).ok());
  REQUIRE(project_content_hash(p) == initial);
  REQUIRE(layer.redo(p).ok());
  REQUIRE(p.meshes.size() == 1);
  REQUIRE(layer.verify_audit_chain());
}

TEST_CASE("registry descriptors are complete and registration is governed", "[c5][registry]") {
  CommandLayer layer = fixed_clock_layer();
  auto names = layer.command_names();
  REQUIRE(names.size() == 15);  // C8: + translate_mesh, generate_collision_proxies; P2-01: + import_glb
  for (auto& n : names) {
    const CommandDescriptor* d = layer.descriptor(n);
    REQUIRE(d != nullptr);
    REQUIRE(!d->version.empty());
    REQUIRE(!d->description.empty());
    REQUIRE(d->params_schema_json.find("additionalProperties") != std::string::npos);
    REQUIRE(!d->side_effects.empty());
    REQUIRE(!d->knowledge_refs.empty());
    REQUIRE(!d->adr_refs.empty());
  }
  std::string reg = layer.registry_json();
  REQUIRE(reg.find("wmf.command_registry.v1") != std::string::npos);
  REQUIRE(reg.find("params_schema") != std::string::npos);
  REQUIRE(reg.find("minimum_permission") != std::string::npos);
  REQUIRE(reg.find("validation_gate") != std::string::npos);

  CommandDescriptor dup;
  dup.id = "create_primitive";
  dup.description = "duplicate";
  dup.side_effects = {"none"};
  auto dup_err = layer.register_command(dup, [](CommandContext&, const std::string&) { return Error{}; });
  REQUIRE(!dup_err.ok());

  CommandDescriptor bad;
  bad.id = "bad_schema_cmd";
  bad.description = "bad schema";
  bad.params_schema_json = "{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"nonsense\"}}}";
  bad.side_effects = {"none"};
  auto bad_err = layer.register_command(bad, [](CommandContext&, const std::string&) { return Error{}; });
  REQUIRE(!bad_err.ok());
  REQUIRE(layer.descriptor("bad_schema_cmd") == nullptr);
}

TEST_CASE("four audit outcomes: succeeded, rejected, failed, not_executed", "[c5][audit]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();

  auto ok = layer.execute_request(p, req("create_primitive", "{\"kind\":\"box\"}", ai_editor()));
  REQUIRE(ok.ok());
  REQUIRE(ok.outcome == CommandOutcome::Succeeded);
  REQUIRE(ok.executed);
  REQUIRE(ok.committed);
  REQUIRE(p.meshes.size() == 1);

  std::string before = project_content_hash(p);
  auto schema = layer.execute_request(p, req("move_vertex", "{\"mesh\":0,\"vertex\":0,\"delta\":[0,0,0],\"positions\":[[0,0,0]]}", ai_editor()));
  REQUIRE(!schema.ok());
  REQUIRE(schema.outcome == CommandOutcome::Rejected);
  REQUIRE(schema.error.code == ErrorCode::SchemaViolation);
  REQUIRE(!schema.executed);
  REQUIRE(project_content_hash(p) == before);

  auto perm = layer.execute_request(p, req("create_primitive", "{\"kind\":\"sphere\"}", ai_reader()));
  REQUIRE(perm.outcome == CommandOutcome::Rejected);
  REQUIRE(perm.error.code == ErrorCode::PermissionDenied);
  REQUIRE(project_content_hash(p) == before);

  auto pre = layer.execute_request(p, req("move_vertex", "{\"mesh\":99,\"vertex\":0,\"delta\":[0,0,0]}", ai_editor()));
  REQUIRE(pre.outcome == CommandOutcome::Rejected);
  REQUIRE(!pre.executed);
  REQUIRE(project_content_hash(p) == before);

  auto failed = layer.execute_request(p, req("extrude_face", "{\"mesh\":0,\"face\":9999,\"distance\":1}", ai_editor()));
  REQUIRE(failed.outcome == CommandOutcome::Failed);
  REQUIRE(failed.executed);
  REQUIRE(failed.rolled_back);
  REQUIRE(project_content_hash(p) == before);

  auto dry = layer.execute_request(p, req("create_primitive", "{\"kind\":\"sphere\"}", ai_editor(), true));
  REQUIRE(dry.ok());
  REQUIRE(dry.outcome == CommandOutcome::NotExecuted);
  REQUIRE(!dry.executed);
  REQUIRE(p.meshes.size() == 1);

  auto unreg = layer.execute_request(p, req("rm_rf_everything", "{}", ai_editor()));
  REQUIRE(unreg.outcome == CommandOutcome::Rejected);
  REQUIRE(unreg.error.code == ErrorCode::InvalidArgument);

  const auto& log = layer.audit_log();
  REQUIRE(log.size() == 7);
  for (size_t i = 0; i < log.size(); ++i) {
    REQUIRE(log[i].seq == i + 1);
    REQUIRE(log[i].timestamp_utc == "2026-12-10T06:30:00Z");
    REQUIRE(log[i].actor_id == "ai-agent-1");
    REQUIRE(log[i].actor_kind == "ai");
    REQUIRE(!log[i].target.empty());
    REQUIRE(!log[i].project_hash_before.empty());
    REQUIRE(!log[i].project_hash_after.empty());
    REQUIRE(log[i].knowledge_version == kKnowledgeVersion);
    REQUIRE(log[i].skill_version == kSkillVersion);
    REQUIRE(log[i].validation_rules_version == kValidationRulesVersion);
  }
  REQUIRE(log[0].target == "project.meshes[new]");
  REQUIRE(layer.verify_audit_chain());
}

TEST_CASE("throwing command rolls back and audits as failed", "[c5][rollback]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  CommandDescriptor d;
  d.id = "explode_for_test";
  d.description = "mutate then throw (test only)";
  d.params_schema_json = "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{}}";
  d.side_effects = {"append one mesh then throw"};
  d.knowledge_refs = {"KB-TOPO-01"};
  d.adr_refs = {"ADR-0001"};
  REQUIRE(layer.register_command(d, [](CommandContext& c, const std::string&) -> Error {
    c.project.meshes.push_back(make_box(1, 1, 1));
    throw std::runtime_error("boom");
  }).ok());
  std::string before = project_content_hash(p);
  auto r = layer.execute_request(p, req("explode_for_test", "{}", ai_editor()));
  REQUIRE(r.outcome == CommandOutcome::Failed);
  REQUIRE(r.error.code == ErrorCode::InternalError);
  REQUIRE(r.rolled_back);
  REQUIRE(p.meshes.empty());
  REQUIRE(project_content_hash(p) == before);
  REQUIRE(layer.audit_log().back().outcome == CommandOutcome::Failed);
  REQUIRE(layer.verify_audit_chain());
}

TEST_CASE("validation gate intercepts V-LIC-01 and geometry blockers", "[c5][gate]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  REQUIRE(layer.execute_request(p, req("create_primitive", "{\"kind\":\"box\"}", ai_editor())).ok());
  std::string before = project_content_hash(p);

  auto lic = layer.execute_request(p, req("set_material",
      "{\"name\":\"unreviewed\",\"base_color_texture\":\"albedo.png\",\"color_space_marked\":true,\"mesh\":0}", ai_editor()));
  REQUIRE(lic.outcome == CommandOutcome::Rejected);
  REQUIRE(lic.error.code == ErrorCode::ValidationFailed);
  REQUIRE(has_rule(lic.blocking_rule_ids, "V-LIC-01"));
  REQUIRE(p.materials.empty());
  REQUIRE(project_content_hash(p) == before);

  auto lic_ok = layer.execute_request(p, req("set_material",
      "{\"name\":\"reviewed\",\"base_color_texture\":\"albedo.png\",\"color_space_marked\":true,\"license_spdx\":\"CC0-1.0\",\"mesh\":0}", ai_editor()));
  REQUIRE(lic_ok.outcome == CommandOutcome::Succeeded);
  REQUIRE(p.materials.size() == 1);

  std::string before_move = project_content_hash(p);
  // Moving corner 0 onto the adjacent corner degenerates faces (V-MESH-02).
  auto geo = layer.execute_request(p, req("move_vertex", "{\"mesh\":0,\"vertex\":0,\"delta\":[1,0,0]}", ai_editor()));
  REQUIRE(geo.outcome == CommandOutcome::Rejected);
  REQUIRE(geo.error.code == ErrorCode::ValidationFailed);
  REQUIRE(!geo.blocking_rule_ids.empty());
  REQUIRE(project_content_hash(p) == before_move);
}

TEST_CASE("repair progress commits without bypassing license interception", "[c5][gate]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  REQUIRE(layer.execute_request(p, req("create_primitive", "{\"kind\":\"box\"}", ai_editor())).ok());
  // Fixture: simulate an imported, unqualified asset (missing normals,
  // unverified project license, one unreviewed third-party asset).
  p.meshes[0].normals.clear();
  p.license_spdx = "";
  p.license_commercial_use = "unverified";
  p.unreviewed_assets.push_back("external_texture_pack");
  auto rep0 = validate_project(p);
  REQUIRE(rep0.blocker_count() == 3);

  auto repair = layer.execute_request(p, req("recompute_normals", "{\"mesh\":0}", ai_editor()));
  REQUIRE(repair.outcome == CommandOutcome::Succeeded);
  REQUIRE(layer.audit_log().back().committed_with_blockers);
  REQUIRE(validate_project(p).blocker_count() == 2);

  // A non-repair asset mutation may not proceed while V-LIC-01 stands.
  auto blocked = layer.execute_request(p, req("create_primitive", "{\"kind\":\"sphere\"}", ai_editor()));
  REQUIRE(blocked.outcome == CommandOutcome::Rejected);
  REQUIRE(has_rule(blocked.blocking_rule_ids, "V-LIC-01"));
  REQUIRE(p.meshes.size() == 1);

  // License governance is admin-only.
  auto ai_lic = layer.execute_request(p, req("set_project_license",
      "{\"license_spdx\":\"Apache-2.0\",\"commercial_use\":\"allowed\",\"evidence_ref\":\"review-2026-12-10\"}", ai_editor()));
  REQUIRE(ai_lic.outcome == CommandOutcome::Rejected);
  REQUIRE(ai_lic.error.code == ErrorCode::PermissionDenied);

  auto lic = layer.execute_request(p, req("set_project_license",
      "{\"license_spdx\":\"Apache-2.0\",\"commercial_use\":\"allowed\",\"evidence_ref\":\"review-2026-12-10\"}", admin()));
  REQUIRE(lic.outcome == CommandOutcome::Succeeded);
  REQUIRE(validate_project(p).blocker_count() == 1);

  auto clear = layer.execute_request(p, req("clear_unreviewed_asset",
      "{\"asset\":\"external_texture_pack\",\"license_spdx\":\"CC0-1.0\",\"commercial_use\":\"allowed\",\"evidence_ref\":\"review-2026-12-10\"}", admin()));
  REQUIRE(clear.outcome == CommandOutcome::Succeeded);
  REQUIRE(validate_project(p).qualified());
  REQUIRE(layer.verify_audit_chain());
}

TEST_CASE("audit chain export, reload and tamper detection", "[c5][audit]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  REQUIRE(layer.execute_request(p, req("create_primitive", "{\"kind\":\"box\"}", ai_editor())).ok());
  REQUIRE(layer.execute_request(p, req("validate", "{}", ai_reader())).ok());
  std::string exported = layer.audit_json();
  REQUIRE(exported.find("wmf.audit.v1") != std::string::npos);
  REQUIRE(exported.find("audit_hash") != std::string::npos);

  CommandLayer reloaded = fixed_clock_layer();
  REQUIRE(reloaded.load_audit_json(exported).ok());
  REQUIRE(reloaded.audit_log().size() == 2);
  REQUIRE(reloaded.audit_chain_head() == layer.audit_chain_head());
  REQUIRE(reloaded.verify_audit_chain());

  std::string tampered = exported;
  auto pos = tampered.find("ai-agent-1");
  REQUIRE(pos != std::string::npos);
  tampered.replace(pos, 10, "ai-agent-9");
  CommandLayer victim = fixed_clock_layer();
  auto err = victim.load_audit_json(tampered);
  REQUIRE(!err.ok());
  REQUIRE(err.code == ErrorCode::AuditIntegrityFailed);
  REQUIRE(victim.audit_log().empty());

  auto copy = layer.audit_log();
  copy[0].message = "forged";
  std::string verr;
  REQUIRE(!CommandLayer::verify_audit_records(copy, &verr));
  REQUIRE(!verr.empty());
}

TEST_CASE("undo and redo are audited and permission checked", "[c5][audit]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  REQUIRE(layer.execute_request(p, req("create_primitive", "{\"kind\":\"box\"}", ai_editor())).ok());
  auto undo = layer.undo_request(p, ai_editor());
  REQUIRE(undo.outcome == CommandOutcome::Succeeded);
  REQUIRE(p.meshes.empty());
  REQUIRE(layer.audit_log().back().command == "undo");

  auto redo_denied = layer.redo_request(p, ai_reader());
  REQUIRE(redo_denied.outcome == CommandOutcome::Rejected);
  REQUIRE(redo_denied.error.code == ErrorCode::PermissionDenied);
  REQUIRE(p.meshes.empty());

  auto redo = layer.redo_request(p, ai_editor());
  REQUIRE(redo.outcome == CommandOutcome::Succeeded);
  REQUIRE(p.meshes.size() == 1);

  auto undo2 = layer.undo_request(p, ai_editor());
  REQUIRE(undo2.outcome == CommandOutcome::Succeeded);
  auto undo_empty = layer.undo_request(p, ai_editor());
  REQUIRE(undo_empty.outcome == CommandOutcome::Rejected);
  REQUIRE(layer.verify_audit_chain());
}

TEST_CASE("validate command is read-only and rejects blockers", "[c5]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  REQUIRE(layer.execute_request(p, req("create_primitive", "{\"kind\":\"plane\"}", ai_editor())).ok());
  auto ok = layer.execute_request(p, req("validate", "{}", ai_reader()));
  REQUIRE(ok.outcome == CommandOutcome::Succeeded);  // open mesh = warning only
  REQUIRE(ok.executed);
  REQUIRE(!ok.committed);
  p.meshes[0].closed_use = true;
  auto bad = layer.execute_request(p, req("validate", "{}", ai_reader()));
  REQUIRE(bad.outcome == CommandOutcome::Rejected);
  REQUIRE(bad.error.code == ErrorCode::ValidationFailed);
  REQUIRE(bad.executed);
  REQUIRE(!bad.blocking_rule_ids.empty());
}

TEST_CASE("schema rejects raw structure injection and out-of-range values", "[c5][registry]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  auto inject = layer.execute_request(p, req("create_primitive", "{\"kind\":\"box\",\"project\":{\"meshes\":[]}}", ai_editor()));
  REQUIRE(inject.outcome == CommandOutcome::Rejected);
  REQUIRE(inject.error.code == ErrorCode::SchemaViolation);
  REQUIRE(p.meshes.empty());
  auto range = layer.execute_request(p, req("set_material", "{\"name\":\"m\",\"metallic\":2}", ai_editor()));
  REQUIRE(range.outcome == CommandOutcome::Rejected);
  REQUIRE(range.error.code == ErrorCode::SchemaViolation);
  auto badjson = layer.execute_request(p, req("create_primitive", "not json", ai_editor()));
  REQUIRE(badjson.outcome == CommandOutcome::Rejected);
  REQUIRE(layer.verify_audit_chain());
}
