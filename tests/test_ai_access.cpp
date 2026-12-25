#include <catch2/catch_amalgamated.hpp>
#include "wmf/ai_access.hpp"
#include "wmf/hash.hpp"
#include "wmf/project_io.hpp"
#include "wmf/validation.hpp"
#include <algorithm>
#include <memory>

using namespace wmf;

namespace {
CommandLayer fixed_clock_layer() {
  return CommandLayer([] { return std::string("2026-12-10T07:30:00Z"); });
}

AiTask task(const std::string& json_text) {
  auto r = AiAccess::parse_task(json_text);
  REQUIRE(r.ok());
  return *r.value;
}

const char* kCreateBoxTask = R"({
  "ai_request_id": "ai-req-001",
  "actor_id": "ai-agent-1",
  "permission": "edit",
  "task_type": "create_primitive_asset",
  "params": {"kind": "box", "name": "crate", "sx": 1.2, "sy": 0.8, "sz": 1.0,
             "material": {"name": "painted_metal", "metallic": 0.1, "roughness": 0.4,
                          "license_spdx": "CC0-1.0"}}
})";

bool audit_has(const CommandLayer& layer, const std::string& command, CommandOutcome outcome) {
  for (auto& r : layer.audit_log())
    if (r.command == command && r.outcome == outcome) return true;
  return false;
}
}  // namespace

TEST_CASE("C6 legal loop: plan, dry-run, execute, audit, validate", "[c6][e2e]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  AiAccess ai(layer);
  std::string initial = project_content_hash(p);
  AiTask t = task(kCreateBoxTask);

  AiPlan plan = ai.plan(p, t);
  REQUIRE(plan.valid);
  REQUIRE(plan.steps.size() == 5);
  REQUIRE(plan.steps[0].command == "create_primitive");
  REQUIRE(plan.steps[0].minimum_permission == "edit");
  REQUIRE(!plan.steps[0].side_effects.empty());
  REQUIRE(plan.steps[1].target.find("mesh[0]") != std::string::npos);
  REQUIRE(project_content_hash(p) == initial);  // planning is side-effect free
  REQUIRE(layer.audit_log().empty());           // planning writes no audit

  auto dry = ai.dry_run(p, t);
  REQUIRE(dry.ok());
  REQUIRE(dry.outcome == CommandOutcome::NotExecuted);
  REQUIRE(project_content_hash(p) == initial);  // dry-run: hash unchanged
  REQUIRE(p.meshes.empty());
  REQUIRE(audit_has(layer, "create_primitive", CommandOutcome::NotExecuted));
  REQUIRE(audit_has(layer, "ai_plan_dry_run", CommandOutcome::NotExecuted));

  auto rep = ai.execute(p, t);
  REQUIRE(rep.ok());
  REQUIRE(rep.outcome == CommandOutcome::Succeeded);
  REQUIRE(!rep.rolled_back);
  REQUIRE(p.meshes.size() == 1);
  REQUIRE(p.meshes[0].name == "crate");
  REQUIRE(p.materials.size() == 1);
  REQUIRE(project_content_hash(p) != initial);
  REQUIRE(rep.project_hash_after == rep.simulated_final_hash);  // sim predicted reality
  REQUIRE(validate_project(p).qualified());
  REQUIRE(layer.verify_audit_chain());
  REQUIRE(audit_has(layer, "ai_plan_submit", CommandOutcome::Succeeded));
  REQUIRE(audit_has(layer, "ai_plan_complete", CommandOutcome::Succeeded));

  // AI audit fields: initiator kind, plan linkage, versions, param hashes.
  // (plan_id is per submission: dry-run and execute are distinct plans.)
  int step_records = 0;
  for (auto& r : layer.audit_log()) {
    REQUIRE(r.actor_kind == "ai");
    REQUIRE(r.actor_id == "ai-agent-1");
    REQUIRE(r.request_id == "ai-req-001");
    REQUIRE((r.plan_id == dry.plan_id || r.plan_id == rep.plan_id));
    REQUIRE(r.knowledge_version == kKnowledgeVersion);
    REQUIRE(r.skill_version == kSkillVersion);
    REQUIRE(r.validation_rules_version == kValidationRulesVersion);
    REQUIRE(r.params_sha256 == sha256_hex(r.params_json));
    if (r.plan_id == rep.plan_id && r.plan_step >= 0 && r.outcome == CommandOutcome::Succeeded) ++step_records;
  }
  REQUIRE(step_records == 5);
}

TEST_CASE("C6 unregistered command and raw injection are rejected", "[c6][reject]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  AiAccess ai(layer);
  std::string initial = project_content_hash(p);

  // Unregistered command inside an AI-proposed plan.
  AiTask t1 = task(R"({"ai_request_id":"ai-req-101","actor_id":"ai-agent-1","task_type":"command_plan",
    "params":{"steps":[{"command":"delete_everything","params":{}}]}})");
  auto r1 = ai.execute(p, t1);
  REQUIRE(!r1.ok());
  REQUIRE(r1.outcome == CommandOutcome::Rejected);
  REQUIRE(project_content_hash(p) == initial);
  REQUIRE(audit_has(layer, "ai_plan_submit", CommandOutcome::Rejected));

  // Raw project structure injection at task level: parse-level rejection.
  auto injected = AiAccess::parse_task(
      R"({"ai_request_id":"ai-req-102","actor_id":"ai-agent-1","task_type":"validate_project",
          "project":{"meshes":[{"positions":[[0,0,0]]}]}})");
  REQUIRE(!injected.ok());
  REQUIRE(injected.error.code == ErrorCode::SchemaViolation);

  // Raw structure smuggled into step params: command schema rejects it.
  AiTask t2 = task(R"({"ai_request_id":"ai-req-103","actor_id":"ai-agent-1","task_type":"command_plan",
    "params":{"steps":[{"command":"move_vertex","params":{"mesh":0,"vertex":0,"delta":[0,0,0],"positions":[[9,9,9]]}}]}})");
  auto r2 = ai.execute(p, t2);
  REQUIRE(r2.outcome == CommandOutcome::Rejected);
  REQUIRE(r2.error.code == ErrorCode::SchemaViolation);
  REQUIRE(project_content_hash(p) == initial);

  // Unknown task type and schema-violating task params.
  AiTask t3 = task(R"({"ai_request_id":"ai-req-104","actor_id":"ai-agent-1","task_type":"make_game","params":{}})");
  REQUIRE(ai.execute(p, t3).outcome == CommandOutcome::Rejected);
  AiTask t4 = task(R"({"ai_request_id":"ai-req-105","actor_id":"ai-agent-1","task_type":"create_primitive_asset",
    "params":{"kind":"torus"}})");
  auto r4 = ai.execute(p, t4);
  REQUIRE(r4.outcome == CommandOutcome::Rejected);
  REQUIRE(r4.error.code == ErrorCode::SchemaViolation);
  REQUIRE(project_content_hash(p) == initial);
  REQUIRE(layer.verify_audit_chain());
}

TEST_CASE("C6 permission gates: read-only and admin-only commands", "[c6][permission]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  AiAccess ai(layer);
  std::string initial = project_content_hash(p);

  AiTask ro = task(R"({"ai_request_id":"ai-req-201","actor_id":"ai-agent-1","permission":"read_only",
    "task_type":"create_primitive_asset","params":{"kind":"box"}})");
  auto r_ro = ai.execute(p, ro);
  REQUIRE(r_ro.outcome == CommandOutcome::Rejected);
  REQUIRE(r_ro.error.code == ErrorCode::PermissionDenied);
  REQUIRE(project_content_hash(p) == initial);

  // Read-only AI may still validate.
  AiTask ro_val = task(R"({"ai_request_id":"ai-req-202","actor_id":"ai-agent-1","permission":"read_only",
    "task_type":"validate_project","params":{}})");
  REQUIRE(ai.execute(p, ro_val).outcome == CommandOutcome::Succeeded);

  const char* lic = R"("task_type":"set_project_license",
    "params":{"license_spdx":"CC0-1.0","commercial_use":"allowed","evidence_ref":"review-2026-12-10"})";
  AiTask edit_admin = task(std::string(R"({"ai_request_id":"ai-req-203","actor_id":"ai-agent-1","permission":"edit",)") + lic + "}");
  REQUIRE(ai.execute(p, edit_admin).error.code == ErrorCode::PermissionDenied);

  AiTask admin_no_auth = task(std::string(R"({"ai_request_id":"ai-req-204","actor_id":"ai-agent-1","permission":"admin",)") + lic + "}");
  REQUIRE(ai.execute(p, admin_no_auth).error.code == ErrorCode::PermissionDenied);

  AiTask admin_auth = task(std::string(
      R"({"ai_request_id":"ai-req-205","actor_id":"ai-agent-1","permission":"admin","explicit_admin_authorization":true,)") + lic + "}");
  auto r_admin = ai.execute(p, admin_auth);
  REQUIRE(r_admin.outcome == CommandOutcome::Succeeded);
  REQUIRE(p.license_spdx == "CC0-1.0");
  REQUIRE(layer.verify_audit_chain());
}

TEST_CASE("C6 validation-gate BLOCKER rolls the plan back", "[c6][rollback]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  REQUIRE(layer.execute(p, "create_primitive", "{\"kind\":\"box\"}").ok());
  std::string before = project_content_hash(p);
  AiAccess ai(layer);

  // Textured material without a license record -> V-LIC-01 BLOCKER.
  AiTask t = task(R"({"ai_request_id":"ai-req-301","actor_id":"ai-agent-1","task_type":"assign_material",
    "params":{"mesh":0,"material":{"name":"unlicensed_tex","base_color_texture":"tex/wood.png",
                                   "color_space_marked":true}}})");
  auto rep = ai.execute(p, t);
  REQUIRE(!rep.ok());
  REQUIRE(rep.outcome == CommandOutcome::Failed);
  REQUIRE(rep.rolled_back);
  REQUIRE(rep.error.code == ErrorCode::ValidationFailed);
  REQUIRE(project_content_hash(p) == before);  // hash restored
  REQUIRE(p.materials.empty());
  REQUIRE(audit_has(layer, "ai_plan_submit", CommandOutcome::Failed));
  REQUIRE(layer.verify_audit_chain());

  // Command-body failure (invalid face) also fails closed.
  AiTask t2 = task(R"({"ai_request_id":"ai-req-302","actor_id":"ai-agent-1","task_type":"command_plan",
    "params":{"steps":[{"command":"extrude_face","params":{"mesh":0,"face":9999,"distance":1}}]}})");
  auto rep2 = ai.execute(p, t2);
  REQUIRE(rep2.outcome == CommandOutcome::Failed);
  REQUIRE(project_content_hash(p) == before);
}

TEST_CASE("C6 plan atomicity: mid-plan failure restores pre-plan state", "[c6][atomicity]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  auto calls = std::make_shared<int>(0);
  // Succeeds during simulation (first call), fails during real execution.
  auto reg = layer.register_command("flaky_step",
      [calls](CommandContext&, const std::string&) -> Error {
        if (++(*calls) > 1) return {ErrorCode::InternalError, "simulated mid-plan failure"};
        return {};
      }, "test-only flaky command");
  REQUIRE(reg.ok());
  AiAccess ai(layer);
  std::string initial = project_content_hash(p);

  AiTask t = task(R"({"ai_request_id":"ai-req-401","actor_id":"ai-agent-1","task_type":"command_plan",
    "params":{"steps":[{"command":"create_primitive","params":{"kind":"box"}},
                        {"command":"flaky_step","params":{}}]}})");
  auto rep = ai.execute(p, t);
  REQUIRE(rep.outcome == CommandOutcome::Failed);
  REQUIRE(rep.rolled_back);
  REQUIRE(rep.step_results.size() == 2);
  REQUIRE(rep.step_results[0].outcome == CommandOutcome::Succeeded);  // step 1 had committed
  REQUIRE(project_content_hash(p) == initial);                        // ...and was rolled back
  REQUIRE(p.meshes.empty());
  REQUIRE(!layer.can_undo());  // undo stack restored to pre-plan depth
  REQUIRE(audit_has(layer, "ai_plan_rollback", CommandOutcome::Failed));
  REQUIRE(layer.verify_audit_chain());
}

TEST_CASE("C6 audit chain tampering is detected", "[c6][audit]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  AiAccess ai(layer);
  REQUIRE(ai.execute(p, task(kCreateBoxTask)).ok());
  std::string good = layer.audit_json();

  CommandLayer reloaded;
  REQUIRE(reloaded.load_audit_json(good).ok());
  REQUIRE(reloaded.verify_audit_chain());

  // Tamper with an outcome.
  std::string tampered = good;
  auto pos = tampered.find("\"succeeded\"");
  REQUIRE(pos != std::string::npos);
  tampered.replace(pos, 11, "\"rejected\"");
  CommandLayer victim;
  auto e1 = victim.load_audit_json(tampered);
  REQUIRE(!e1.ok());
  REQUIRE(e1.code == ErrorCode::AuditIntegrityFailed);

  // Tamper with plan linkage.
  std::string tampered2 = good;
  auto pos2 = tampered2.find("plan-");
  REQUIRE(pos2 != std::string::npos);
  tampered2[pos2 + 5] = tampered2[pos2 + 5] == 'a' ? 'b' : 'a';
  CommandLayer victim2;
  REQUIRE(!victim2.load_audit_json(tampered2).ok());

  // Tamper with a project hash.
  std::string tampered3 = good;
  auto pos3 = tampered3.find("project_hash_after");
  REQUIRE(pos3 != std::string::npos);
  auto digit = tampered3.find_first_of("0123456789abcdef", pos3 + 20);
  REQUIRE(digit != std::string::npos);
  tampered3[digit] = tampered3[digit] == 'a' ? 'b' : 'a';
  CommandLayer victim3;
  REQUIRE(!victim3.load_audit_json(tampered3).ok());
}

TEST_CASE("C6 repair and move tasks run through the same gates", "[c6][tasks]") {
  Project p;
  CommandLayer layer = fixed_clock_layer();
  AiAccess ai(layer);
  REQUIRE(ai.execute(p, task(kCreateBoxTask)).ok());

  AiTask mv = task(R"({"ai_request_id":"ai-req-501","actor_id":"ai-agent-1","task_type":"move_vertex",
    "params":{"mesh":0,"vertex":0,"delta":[0.05,0,0]}})");
  REQUIRE(ai.execute(p, mv).outcome == CommandOutcome::Succeeded);

  AiTask repair = task(R"({"ai_request_id":"ai-req-502","actor_id":"ai-agent-1","task_type":"repair_mesh",
    "params":{"mesh":0}})");
  auto rep = ai.execute(p, repair);
  REQUIRE(rep.outcome == CommandOutcome::Succeeded);
  REQUIRE(validate_project(p).qualified());

  // Explicit weld on a UV-seamed box collapses seams -> V-UV-02 gate
  // interception -> plan fails and rolls back (honest gate behavior).
  std::string before_weld = project_content_hash(p);
  AiTask weld = task(R"({"ai_request_id":"ai-req-504","actor_id":"ai-agent-1","task_type":"repair_mesh",
    "params":{"mesh":0,"weld":true,"weld_tolerance":0.000001}})");
  auto weld_rep = ai.execute(p, weld);
  REQUIRE(weld_rep.outcome == CommandOutcome::Failed);
  REQUIRE(weld_rep.error.code == ErrorCode::ValidationFailed);
  REQUIRE(project_content_hash(p) == before_weld);
  REQUIRE(layer.verify_audit_chain());

  // Repair against a missing mesh is rejected at plan time.
  AiTask bad_mesh = task(R"({"ai_request_id":"ai-req-503","actor_id":"ai-agent-1","task_type":"repair_mesh",
    "params":{"mesh":7}})");
  REQUIRE(ai.execute(p, bad_mesh).outcome == CommandOutcome::Rejected);
}
