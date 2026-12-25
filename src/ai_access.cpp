#include "wmf/ai_access.hpp"
#include "wmf/hash.hpp"
#include "wmf/project_io.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <set>

namespace wmf {
namespace {
using nlohmann::json;

Error bad(const std::string& m) { return {ErrorCode::InvalidArgument, m}; }
Error schema_bad(const std::string& m) { return {ErrorCode::SchemaViolation, m}; }

bool keys_subset(const json& j, const std::set<std::string>& allowed, std::string& offender) {
  for (auto& [k, _] : j.items())
    if (!allowed.count(k)) { offender = k; return false; }
  return true;
}

bool finite_number(const json& j, const char* key) {
  return !j.contains(key) || (j[key].is_number() && std::isfinite(j[key].get<double>()));
}

std::string effect_str(CommandEffect e) {
  return e == CommandEffect::ReadOnly ? "read_only" : e == CommandEffect::AssetMutation ? "asset_mutation" : "project_governance";
}
std::string gate_str(ValidationGatePolicy g) {
  return g == ValidationGatePolicy::Required ? "required" : g == ValidationGatePolicy::RepairProgress ? "repair_progress" : "none";
}

const std::set<std::string> kMaterialKeys = {"name", "base_color_factor", "metallic", "roughness",
                                             "base_color_texture", "metallic_roughness_texture",
                                             "normal_texture", "color_space_marked", "license_spdx"};

Error check_material(const json& m) {
  if (!m.is_object()) return schema_bad("material must be an object");
  std::string off;
  if (!keys_subset(m, kMaterialKeys, off)) return schema_bad("unknown material field: " + off);
  if (!m.contains("name") || !m["name"].is_string() || m["name"].get<std::string>().empty())
    return schema_bad("material.name is required");
  return {};
}

json material_params(const json& m, int mesh_index) {
  json out = m;
  out["mesh"] = mesh_index;
  return out;
}

struct StepSpec { std::string command; json params; };

Error build_steps(const Project& p, const AiTask& task, const json& params, std::vector<StepSpec>& steps) {
  const std::string& t = task.task_type;
  std::string off;
  auto mesh_param = [&](int& idx) -> Error {
    if (!params.contains("mesh") || !params["mesh"].is_number_integer() || params["mesh"].get<int64_t>() < 0)
      return schema_bad("params.mesh (non-negative integer) is required");
    idx = int(params["mesh"].get<int64_t>());
    if (idx >= int(p.meshes.size())) return bad("mesh index out of range at plan time");
    return {};
  };

  if (t == "create_primitive_asset") {
    static const std::set<std::string> allowed = {"kind", "name", "sx", "sy", "sz", "radius", "height",
                                                  "seg_x", "seg_z", "rings", "sectors", "material"};
    if (!keys_subset(params, allowed, off)) return schema_bad("unknown field in create_primitive_asset params: " + off);
    static const std::set<std::string> kinds = {"box", "plane", "sphere", "cylinder", "cone"};
    if (!params.contains("kind") || !params["kind"].is_string() || !kinds.count(params["kind"].get<std::string>()))
      return schema_bad("params.kind must be one of box|plane|sphere|cylinder|cone");
    for (const char* k : {"sx", "sy", "sz", "radius", "height"})
      if (!finite_number(params, k)) return schema_bad(std::string("params.") + k + " must be a finite number");
    json cp;
    for (auto& [k, v] : params.items()) if (k != "material") cp[k] = v;
    int idx = int(p.meshes.size());
    steps.push_back({"create_primitive", cp});
    steps.push_back({"recompute_normals", {{"mesh", idx}}});
    steps.push_back({"compute_tangents", {{"mesh", idx}}});
    if (params.contains("material")) {
      Error e = check_material(params["material"]);
      if (!e.ok()) return e;
      steps.push_back({"set_material", material_params(params["material"], idx)});
    }
    steps.push_back({"validate", json::object()});
    return {};
  }
  if (t == "repair_mesh") {
    static const std::set<std::string> allowed = {"mesh", "weld", "weld_tolerance", "flip", "tangents", "weights"};
    if (!keys_subset(params, allowed, off)) return schema_bad("unknown field in repair_mesh params: " + off);
    int idx = 0;
    Error e = mesh_param(idx);
    if (!e.ok()) return e;
    // Welding is opt-in: on a UV-seamed mesh it collapses seams and the
    // validation gate (V-UV-02) rightly rejects it; the default repair
    // path is normals/tangents only.
    if (params.value("weld", false)) {
      json weld{{"mesh", idx}};
      if (params.contains("weld_tolerance")) weld["tolerance"] = params["weld_tolerance"];
      steps.push_back({"weld_vertices", weld});
    }
    if (params.value("flip", false)) steps.push_back({"flip_normals", {{"mesh", idx}}});
    steps.push_back({"recompute_normals", {{"mesh", idx}}});
    if (params.value("tangents", true)) steps.push_back({"compute_tangents", {{"mesh", idx}}});
    if (params.value("weights", false)) steps.push_back({"normalize_weights", {{"mesh", idx}}});
    steps.push_back({"validate", json::object()});
    return {};
  }
  if (t == "assign_material") {
    static const std::set<std::string> allowed = {"mesh", "material"};
    if (!keys_subset(params, allowed, off)) return schema_bad("unknown field in assign_material params: " + off);
    int idx = 0;
    Error e = mesh_param(idx);
    if (!e.ok()) return e;
    if (!params.contains("material")) return schema_bad("params.material is required");
    e = check_material(params["material"]);
    if (!e.ok()) return e;
    steps.push_back({"set_material", material_params(params["material"], idx)});
    steps.push_back({"validate", json::object()});
    return {};
  }
  if (t == "move_vertex") {
    static const std::set<std::string> allowed = {"mesh", "vertex", "delta"};
    if (!keys_subset(params, allowed, off)) return schema_bad("unknown field in move_vertex params: " + off);
    int idx = 0;
    Error e = mesh_param(idx);
    if (!e.ok()) return e;
    if (!params.contains("vertex") || !params.contains("delta")) return schema_bad("params.vertex and params.delta are required");
    steps.push_back({"move_vertex", params});
    steps.push_back({"recompute_normals", {{"mesh", idx}}});
    steps.push_back({"validate", json::object()});
    return {};
  }
  if (t == "extrude_face") {
    static const std::set<std::string> allowed = {"mesh", "face", "distance"};
    if (!keys_subset(params, allowed, off)) return schema_bad("unknown field in extrude_face params: " + off);
    int idx = 0;
    Error e = mesh_param(idx);
    if (!e.ok()) return e;
    if (!params.contains("face") || !params.contains("distance")) return schema_bad("params.face and params.distance are required");
    steps.push_back({"extrude_face", params});
    steps.push_back({"recompute_normals", {{"mesh", idx}}});
    steps.push_back({"validate", json::object()});
    return {};
  }
  if (t == "validate_project") {
    if (!params.empty()) return schema_bad("validate_project takes no params");
    steps.push_back({"validate", json::object()});
    return {};
  }
  if (t == "set_project_license") {
    static const std::set<std::string> allowed = {"license_spdx", "commercial_use", "evidence_ref"};
    if (!keys_subset(params, allowed, off)) return schema_bad("unknown field in set_project_license params: " + off);
    steps.push_back({"set_project_license", params});
    return {};
  }
  if (t == "build_table_asset" || t == "build_cup_asset") {
    // Nine-step workflow composite topics (T-10 fixed set): parts list ->
    // primitive geometry -> assembly transforms -> normals/tangents ->
    // material -> collision proxies -> validation. Every step is a
    // registered command; the plan stays dry-runnable and rollback-safe.
    bool table = t == "build_table_asset";
    static const std::set<std::string> allowed_table = {"name", "top_w", "top_d", "top_t", "leg_h", "leg_t", "material"};
    static const std::set<std::string> allowed_cup = {"name", "radius", "height", "handle_len", "material"};
    if (!keys_subset(params, table ? allowed_table : allowed_cup, off))
      return schema_bad("unknown field in " + t + " params: " + off);
    std::string name = params.value("name", table ? std::string("table") : std::string("cup"));
    if (name.empty()) return schema_bad("params.name must be non-empty");
    for (const char* k : {"top_w", "top_d", "top_t", "leg_h", "leg_t", "radius", "height", "handle_len"})
      if (!finite_number(params, k)) return schema_bad(std::string("params.") + k + " must be a finite number");
    if (params.contains("material")) {
      Error e = check_material(params["material"]);
      if (!e.ok()) return e;
    }
    struct Part { json create; Vec3 delta; };
    std::vector<Part> parts;
    auto box = [&](const std::string& pname, double sx, double sy, double sz, Vec3 d) {
      parts.push_back({{{"kind", "box"}, {"name", pname}, {"sx", sx}, {"sy", sy}, {"sz", sz}}, d});
    };
    if (table) {
      double tw = params.value("top_w", 1.2), td = params.value("top_d", 0.7), tt = params.value("top_t", 0.05);
      double lh = params.value("leg_h", 0.72), lt = params.value("leg_t", 0.06);
      if (tw <= 0 || td <= 0 || tt <= 0 || lh <= 0 || lt <= 0) return schema_bad("table dimensions must be positive");
      box(name + "_top", tw, tt, td, {0, lh + tt / 2, 0});
      double ix = tw / 2 - lt / 2 - 0.02, iz = td / 2 - lt / 2 - 0.02;
      const char* leg_names[4] = {"_leg_fl", "_leg_fr", "_leg_bl", "_leg_br"};
      double sx4[4] = {-ix, ix, -ix, ix}, sz4[4] = {iz, iz, -iz, -iz};
      for (int i = 0; i < 4; ++i) box(name + leg_names[i], lt, lh, lt, {sx4[i], lh / 2, sz4[i]});
    } else {
      double r = params.value("radius", 0.09), h = params.value("height", 0.22), hl = params.value("handle_len", 0.07);
      if (r <= 0 || h <= 0 || hl <= 0) return schema_bad("cup dimensions must be positive");
      parts.push_back({{{"kind", "cylinder"}, {"name", name + "_body"}, {"radius", r}, {"height", h}, {"sectors", 32}}, {0, h / 2, 0}});
      double ht = r * 0.28;
      box(name + "_handle_top", hl, ht, ht, {r + hl / 2 - 0.005, h * 0.78, 0});
      box(name + "_handle_grip", ht, h * 0.44, ht, {r + hl - ht / 2, h * 0.56, 0});
      box(name + "_handle_bottom", hl, ht, ht, {r + hl / 2 - 0.005, h * 0.34, 0});
    }
    int base = int(p.meshes.size());
    for (size_t i = 0; i < parts.size(); ++i) {
      int idx = base + int(i);
      steps.push_back({"create_primitive", parts[i].create});
      steps.push_back({"translate_mesh", {{"mesh", idx}, {"delta", {parts[i].delta.x, parts[i].delta.y, parts[i].delta.z}}}});
      steps.push_back({"recompute_normals", {{"mesh", idx}}});
      steps.push_back({"compute_tangents", {{"mesh", idx}}});
    }
    if (params.contains("material"))
      for (size_t i = 0; i < parts.size(); ++i)
        steps.push_back({"set_material", material_params(params["material"], base + int(i))});
    steps.push_back({"generate_collision_proxies", json::object()});
    steps.push_back({"validate", json::object()});
    return {};
  }
  if (t == "command_plan") {
    static const std::set<std::string> allowed = {"steps"};
    if (!keys_subset(params, allowed, off)) return schema_bad("unknown field in command_plan params: " + off);
    if (!params.contains("steps") || !params["steps"].is_array() || params["steps"].empty() || params["steps"].size() > 32)
      return schema_bad("params.steps must be an array of 1..32 steps");
    for (auto& s : params["steps"]) {
      if (!s.is_object()) return schema_bad("each plan step must be an object");
      static const std::set<std::string> step_keys = {"command", "params"};
      if (!keys_subset(s, step_keys, off)) return schema_bad("unknown field in plan step: " + off);
      if (!s.contains("command") || !s["command"].is_string() || s["command"].get<std::string>().empty())
        return schema_bad("plan step command is required");
      json sp = s.value("params", json::object());
      if (!sp.is_object()) return schema_bad("plan step params must be an object");
      steps.push_back({s["command"].get<std::string>(), sp});
    }
    return {};
  }
  return bad("unknown task_type: " + t);
}

CommandRequest make_request(const AiTask& task, const AiPlan& plan, const AiPlanStep& step) {
  CommandRequest req;
  req.command = step.command;
  req.params_json = step.params_json;
  req.actor = {task.actor_id, ActorKind::Ai, task.permission, "ai-session"};
  req.request_id = task.ai_request_id;
  req.plan_id = plan.plan_id;
  req.plan_step = step.index;
  return req;
}

}  // namespace

std::string AiPlan::to_json() const {
  json j;
  j["plan_id"] = plan_id;
  j["ai_request_id"] = ai_request_id;
  j["task_type"] = task_type;
  j["valid"] = valid;
  if (!valid) {
    j["invalid_outcome"] = to_string(invalid_outcome);
    j["invalid_error"] = invalid_error.message;
    j["failing_step"] = failing_step;
  }
  j["simulated_final_hash"] = simulated_final_hash;
  j["versions"] = {{"knowledge_version", knowledge_version},
                   {"skill_version", skill_version},
                   {"validation_rules_version", validation_rules_version}};
  j["steps"] = json::array();
  for (auto& s : steps) {
    json sj;
    sj["index"] = s.index;
    sj["command"] = s.command;
    sj["params"] = json::parse(s.params_json, nullptr, false);
    sj["target"] = s.target;
    sj["minimum_permission"] = s.minimum_permission;
    sj["side_effects"] = s.side_effects;
    sj["effect"] = s.effect;
    sj["validation_gate"] = s.validation_gate;
    j["steps"].push_back(sj);
  }
  return j.dump(2);
}

std::string AiExecutionReport::to_json() const {
  json j;
  j["format"] = "wmf.ai_execution.v1";
  j["plan_id"] = plan_id;
  j["ai_request_id"] = ai_request_id;
  j["outcome"] = to_string(outcome);
  j["dry_run"] = dry_run;
  j["rolled_back"] = rolled_back;
  j["project_hash_before"] = project_hash_before;
  j["project_hash_after"] = project_hash_after;
  j["simulated_final_hash"] = simulated_final_hash;
  j["message"] = message;
  if (!error.ok()) j["error"] = {{"code", to_string(error.code)}, {"message", error.message}};
  j["plan"] = json::parse(plan.to_json(), nullptr, false);
  j["step_results"] = json::array();
  for (auto& r : step_results) {
    j["step_results"].push_back({{"audit_seq", r.audit_seq},
                                 {"transaction_id", r.transaction_id},
                                 {"outcome", to_string(r.outcome)},
                                 {"executed", r.executed},
                                 {"committed", r.committed},
                                 {"rolled_back", r.rolled_back},
                                 {"project_hash_before", r.project_hash_before},
                                 {"project_hash_after", r.project_hash_after},
                                 {"blocking_rule_ids", r.blocking_rule_ids},
                                 {"message", r.message}});
  }
  return j.dump(2);
}

std::string AiAccess::task_schema_json() {
  return "{\"type\":\"object\",\"additionalProperties\":false,"
         "\"required\":[\"ai_request_id\",\"actor_id\",\"task_type\"],\"properties\":{"
         "\"ai_request_id\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":128},"
         "\"actor_id\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":128},"
         "\"permission\":{\"type\":\"string\",\"enum\":[\"read_only\",\"edit\",\"admin\"]},"
         "\"explicit_admin_authorization\":{\"type\":\"boolean\"},"
         "\"task_type\":{\"type\":\"string\",\"enum\":[\"create_primitive_asset\",\"repair_mesh\","
         "\"assign_material\",\"move_vertex\",\"extrude_face\",\"validate_project\","
         "\"set_project_license\",\"command_plan\",\"build_table_asset\",\"build_cup_asset\"]},"
         "\"params\":{\"type\":\"object\"}}}";
}

Result<AiTask> AiAccess::parse_task(const std::string& task_json) {
  Result<AiTask> out;
  json j = json::parse(task_json, nullptr, false);
  if (j.is_discarded() || !j.is_object()) {
    out.error = schema_bad("AI task must be a JSON object");
    return out;
  }
  static const std::set<std::string> allowed = {"ai_request_id", "actor_id", "permission",
                                                "explicit_admin_authorization", "task_type", "params"};
  std::string off;
  if (!keys_subset(j, allowed, off)) {
    out.error = schema_bad("unknown field in AI task (raw structure injection rejected): " + off);
    return out;
  }
  AiTask t;
  auto need_str = [&](const char* key, std::string& dst) -> bool {
    if (!j.contains(key) || !j[key].is_string() || j[key].get<std::string>().empty() ||
        j[key].get<std::string>().size() > 128) return false;
    dst = j[key].get<std::string>();
    return true;
  };
  if (!need_str("ai_request_id", t.ai_request_id)) { out.error = schema_bad("ai_request_id (non-empty string) is required"); return out; }
  if (!need_str("actor_id", t.actor_id)) { out.error = schema_bad("actor_id (non-empty string) is required"); return out; }
  if (!need_str("task_type", t.task_type)) { out.error = schema_bad("task_type (non-empty string) is required"); return out; }
  std::string perm = j.value("permission", "edit");
  if (perm == "read_only") t.permission = PermissionLevel::ReadOnly;
  else if (perm == "edit") t.permission = PermissionLevel::Edit;
  else if (perm == "admin") t.permission = PermissionLevel::Admin;
  else { out.error = schema_bad("permission must be read_only|edit|admin"); return out; }
  if (j.contains("explicit_admin_authorization") && !j["explicit_admin_authorization"].is_boolean()) {
    out.error = schema_bad("explicit_admin_authorization must be a boolean");
    return out;
  }
  t.explicit_admin_authorization = j.value("explicit_admin_authorization", false);
  json params = j.value("params", json::object());
  if (!params.is_object()) { out.error = schema_bad("params must be an object"); return out; }
  t.params_json = params.dump();
  t.task_json = j.dump();
  out.value = t;
  return out;
}

AiPlan AiAccess::build_plan(const Project& p, const AiTask& task, Error& err) {
  AiPlan plan;
  plan.ai_request_id = task.ai_request_id;
  plan.task_type = task.task_type;
  plan.plan_id = "plan-" + sha256_hex(task.ai_request_id + "|" + task.task_type + "|" + task.params_json +
                                      "|" + std::to_string(layer_.audit_log().size())).substr(0, 12);
  json params = json::parse(task.params_json, nullptr, false);
  if (params.is_discarded()) { err = schema_bad("task params are not valid JSON"); return plan; }
  std::vector<StepSpec> specs;
  err = build_steps(p, task, params, specs);
  if (!err.ok()) return plan;
  for (size_t i = 0; i < specs.size(); ++i) {
    AiPlanStep s;
    s.index = int(i);
    s.command = specs[i].command;
    s.params_json = specs[i].params.dump();
    plan.steps.push_back(std::move(s));
  }
  return plan;
}

AiPlan AiAccess::plan(const Project& p, const AiTask& task) {
  Error err;
  AiPlan plan = build_plan(p, task, err);
  if (!err.ok()) {
    plan.valid = false;
    plan.invalid_outcome = CommandOutcome::Rejected;
    plan.invalid_error = err;
    return plan;
  }
  Project sim = p;
  CommandLayer scratch = layer_;  // mirrors registry; its audit is discarded
  for (auto& step : plan.steps) {
    const CommandDescriptor* d = layer_.descriptor(step.command);
    if (!d) {
      plan.valid = false;
      plan.invalid_outcome = CommandOutcome::Rejected;
      plan.invalid_error = bad("unregistered command in plan: " + step.command);
      plan.failing_step = step.index;
      return plan;
    }
    step.minimum_permission = to_string(d->minimum_permission);
    step.side_effects = d->side_effects;
    step.effect = effect_str(d->effect);
    step.validation_gate = gate_str(d->validation_gate);
    if (d->minimum_permission == PermissionLevel::Admin &&
        !(task.permission == PermissionLevel::Admin && task.explicit_admin_authorization)) {
      plan.valid = false;
      plan.invalid_outcome = CommandOutcome::Rejected;
      plan.invalid_error = {ErrorCode::PermissionDenied,
                            "admin-only command " + step.command +
                                " requires admin permission and explicit_admin_authorization"};
      plan.failing_step = step.index;
      return plan;
    }
    CommandRequest req = make_request(task, plan, step);
    try {
      step.target = d->target_fn ? d->target_fn(sim, step.params_json) : d->target_kind;
    } catch (const std::exception& ex) {
      plan.valid = false;
      plan.invalid_outcome = CommandOutcome::Rejected;
      plan.invalid_error = {ErrorCode::InternalError, std::string("target resolution threw: ") + ex.what()};
      plan.failing_step = step.index;
      return plan;
    }
    Error pre = layer_.preflight_request(sim, req);
    if (!pre.ok()) {
      plan.valid = false;
      plan.invalid_outcome = CommandOutcome::Rejected;
      plan.invalid_error = pre;
      plan.failing_step = step.index;
      return plan;
    }
    CommandResult sres = scratch.execute_request(sim, req);
    if (!sres.ok()) {
      plan.valid = false;
      plan.invalid_outcome = CommandOutcome::Failed;
      plan.invalid_error = sres.error;
      plan.failing_step = step.index;
      return plan;
    }
  }
  plan.valid = true;
  plan.simulated_final_hash = project_content_hash(sim);
  return plan;
}

CommandResult AiAccess::audit_plan_event(Project& p, const AiTask& task, const AiPlan& plan,
                                         const std::string& command, CommandOutcome outcome,
                                         bool executed, bool committed, bool rolled_back,
                                         const std::string& message, const std::string& error_code) {
  AuditRecord rec;
  rec.request_id = task.ai_request_id;
  rec.actor_id = task.actor_id;
  rec.actor_kind = to_string(ActorKind::Ai);
  rec.actor_permission = to_string(task.permission);
  rec.command = command;
  rec.command_version = "1.0.0";
  rec.target = "project";
  rec.params_json = task.task_json;
  rec.outcome = outcome;
  rec.executed = executed;
  rec.committed = committed;
  rec.rolled_back = rolled_back;
  rec.error_code = error_code;
  rec.message = message;
  rec.plan_id = plan.plan_id;
  rec.plan_step = -1;
  return layer_.record_event(p, rec);
}

AiExecutionReport AiAccess::dry_run(Project& p, const AiTask& task) {
  AiExecutionReport rep;
  rep.dry_run = true;
  rep.ai_request_id = task.ai_request_id;
  rep.project_hash_before = project_content_hash(p);
  rep.plan = plan(p, task);
  rep.plan_id = rep.plan.plan_id;
  rep.simulated_final_hash = rep.plan.simulated_final_hash;
  if (!rep.plan.valid) {
    audit_plan_event(p, task, rep.plan, "ai_plan_submit", rep.plan.invalid_outcome, false, false, false,
                     "plan rejected at step " + std::to_string(rep.plan.failing_step) + ": " + rep.plan.invalid_error.message,
                     to_string(rep.plan.invalid_error.code));
    rep.error = rep.plan.invalid_error;
    rep.outcome = rep.plan.invalid_outcome;
    rep.message = "plan invalid; nothing executed";
    rep.project_hash_after = project_content_hash(p);
    return rep;
  }
  audit_plan_event(p, task, rep.plan, "ai_plan_submit", CommandOutcome::Succeeded, false, false, false,
                   "plan accepted (" + std::to_string(rep.plan.steps.size()) + " steps); dry-run follows");
  for (auto& step : rep.plan.steps) {
    AuditRecord rec;
    rec.request_id = task.ai_request_id;
    rec.actor_id = task.actor_id;
    rec.actor_kind = to_string(ActorKind::Ai);
    rec.actor_permission = to_string(task.permission);
    rec.command = step.command;
    const CommandDescriptor* d = layer_.descriptor(step.command);
    rec.command_version = d ? d->version : "";
    rec.target = step.target;
    rec.params_json = step.params_json;
    rec.outcome = CommandOutcome::NotExecuted;
    rec.message = "dry-run: step preflighted and simulated; not executed";
    rec.plan_id = rep.plan.plan_id;
    rec.plan_step = step.index;
    layer_.record_event(p, rec);
  }
  audit_plan_event(p, task, rep.plan, "ai_plan_dry_run", CommandOutcome::NotExecuted, false, false, false,
                   "dry-run complete; simulated final hash " + rep.plan.simulated_final_hash);
  rep.outcome = CommandOutcome::NotExecuted;
  rep.message = "dry-run complete; project unchanged";
  rep.project_hash_after = project_content_hash(p);
  return rep;
}

AiExecutionReport AiAccess::execute(Project& p, const AiTask& task) {
  AiExecutionReport rep;
  rep.ai_request_id = task.ai_request_id;
  rep.project_hash_before = project_content_hash(p);
  rep.plan = plan(p, task);
  rep.plan_id = rep.plan.plan_id;
  rep.simulated_final_hash = rep.plan.simulated_final_hash;
  if (!rep.plan.valid) {
    audit_plan_event(p, task, rep.plan, "ai_plan_submit", rep.plan.invalid_outcome, false, false,
                     rep.plan.invalid_outcome == CommandOutcome::Failed,
                     "plan not executed on the real project; simulated execution failed and rolled back at step " +
                         std::to_string(rep.plan.failing_step) + ": " + rep.plan.invalid_error.message,
                     to_string(rep.plan.invalid_error.code));
    rep.error = rep.plan.invalid_error;
    rep.outcome = rep.plan.invalid_outcome;
    rep.rolled_back = rep.plan.invalid_outcome == CommandOutcome::Failed;
    rep.message = "plan invalid; nothing executed";
    rep.project_hash_after = project_content_hash(p);
    return rep;
  }
  audit_plan_event(p, task, rep.plan, "ai_plan_submit", CommandOutcome::Succeeded, false, false, false,
                   "plan accepted (" + std::to_string(rep.plan.steps.size()) + " steps); execution follows");
  Project snapshot = p;
  size_t undo_depth0 = layer_.undo_depth();
  for (auto& step : rep.plan.steps) {
    CommandRequest req = make_request(task, rep.plan, step);
    CommandResult r = layer_.execute_request(p, req);
    rep.step_results.push_back(r);
    if (!r.ok()) {
      p = snapshot;
      layer_.truncate_undo(undo_depth0);
      audit_plan_event(p, task, rep.plan, "ai_plan_rollback", CommandOutcome::Failed, true, false, true,
                       "plan rolled back at step " + std::to_string(step.index) + " (" + step.command +
                           "): " + r.error.message,
                       to_string(r.error.code));
      rep.error = r.error;
      rep.outcome = CommandOutcome::Failed;
      rep.rolled_back = true;
      rep.message = "plan execution failed; rolled back to pre-plan state";
      rep.project_hash_after = project_content_hash(p);
      return rep;
    }
  }
  rep.project_hash_after = project_content_hash(p);
  audit_plan_event(p, task, rep.plan, "ai_plan_complete", CommandOutcome::Succeeded, true,
                   rep.project_hash_after != rep.project_hash_before, false,
                   "plan executed; final hash " + rep.project_hash_after);
  rep.outcome = CommandOutcome::Succeeded;
  rep.message = "plan executed";
  return rep;
}

}  // namespace wmf
