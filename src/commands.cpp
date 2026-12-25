#include "wmf/commands.hpp"
#include "wmf/geometry.hpp"
#include "wmf/gltf_io.hpp"
#include "wmf/hash.hpp"
#include "wmf/project_io.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <ctime>
#include <map>
#include <set>

namespace wmf {
namespace {
using nlohmann::json;

const std::string kGenesisHash(64, '0');

std::string utc_now() {
  auto now = std::chrono::system_clock::now();
  std::time_t t = std::chrono::system_clock::to_time_t(now);
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  auto pad = [](int v, size_t width) {
    std::string s = std::to_string(v);
    if (s.size() < width) s = std::string(width - s.size(), '0') + s;
    return s;
  };
  return pad(tm.tm_year + 1900, 4) + "-" + pad(tm.tm_mon + 1, 2) + "-" + pad(tm.tm_mday, 2) + "T" +
         pad(tm.tm_hour, 2) + ":" + pad(tm.tm_min, 2) + ":" + pad(tm.tm_sec, 2) + "Z";
}

std::string padded_id(const char* prefix, uint64_t seq) {
  std::string n = std::to_string(seq);
  if (n.size() < 6) n = std::string(6 - n.size(), '0') + n;
  return std::string(prefix) + n;
}

bool valid_command_id(const std::string& id) {
  if (id.empty() || id[0] < 'a' || id[0] > 'z') return false;
  for (char c : id) {
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
  }
  return true;
}

// ---- Parameter schema validation (JSON Schema subset) ----
// Supports: type, enum, properties/required/additionalProperties=false,
// items/minItems/maxItems, minimum/maximum/exclusiveMinimum/
// exclusiveMaximum, minLength/maxLength. Enough to make every built-in
// command's parameter contract explicit and machine-checkable.
void validate_schema_doc(const json& s, const std::string& path, std::vector<std::string>& errs) {
  if (!s.is_object()) { errs.push_back(path + ": schema must be an object"); return; }
  static const std::set<std::string> kTypes = {"object", "array", "string", "boolean", "integer", "number", "null"};
  if (s.contains("type")) {
    if (!s["type"].is_string() || !kTypes.count(s["type"].get<std::string>()))
      errs.push_back(path + ".type: unsupported schema type");
  }
  if (s.contains("enum") && (!s["enum"].is_array() || s["enum"].empty()))
    errs.push_back(path + ".enum: must be a non-empty array");
  if (s.contains("properties")) {
    if (!s["properties"].is_object()) errs.push_back(path + ".properties: must be an object");
    else for (auto& [k, v] : s["properties"].items()) validate_schema_doc(v, path + ".properties." + k, errs);
  }
  if (s.contains("required")) {
    if (!s["required"].is_array()) errs.push_back(path + ".required: must be an array");
    else for (auto& r : s["required"]) if (!r.is_string()) errs.push_back(path + ".required: entries must be strings");
  }
  if (s.contains("items")) validate_schema_doc(s["items"], path + ".items", errs);
  if (s.contains("additionalProperties") && !s["additionalProperties"].is_boolean())
    errs.push_back(path + ".additionalProperties: only boolean form supported");
  for (const char* k : {"minimum", "maximum", "exclusiveMinimum", "exclusiveMaximum"})
    if (s.contains(k) && !s[k].is_number()) errs.push_back(path + "." + k + ": must be a number");
  for (const char* k : {"minItems", "maxItems", "minLength", "maxLength"})
    if (s.contains(k) && (!s[k].is_number_unsigned() && !(s[k].is_number_integer() && s[k].get<int64_t>() >= 0)))
      errs.push_back(path + "." + k + ": must be a non-negative integer");
}

bool type_matches(const json& v, const std::string& t) {
  if (t == "object") return v.is_object();
  if (t == "array") return v.is_array();
  if (t == "string") return v.is_string();
  if (t == "boolean") return v.is_boolean();
  if (t == "integer") return v.is_number_integer() || v.is_number_unsigned();
  if (t == "number") return v.is_number() && std::isfinite(v.get<double>());
  if (t == "null") return v.is_null();
  return false;
}

void validate_value(const json& v, const json& s, const std::string& path, std::vector<std::string>& errs) {
  if (s.contains("enum")) {
    bool hit = false;
    for (auto& e : s["enum"]) if (e == v) hit = true;
    if (!hit) { errs.push_back(path + ": value not in enum"); return; }
  }
  std::string t = s.value("type", s.contains("properties") ? "object" : "");
  if (!t.empty() && !type_matches(v, t)) { errs.push_back(path + ": expected " + t); return; }
  if (v.is_number()) {
    double d = v.get<double>();
    if (s.contains("minimum") && d < s["minimum"].get<double>()) errs.push_back(path + ": below minimum");
    if (s.contains("maximum") && d > s["maximum"].get<double>()) errs.push_back(path + ": above maximum");
    if (s.contains("exclusiveMinimum") && d <= s["exclusiveMinimum"].get<double>()) errs.push_back(path + ": not above exclusiveMinimum");
    if (s.contains("exclusiveMaximum") && d >= s["exclusiveMaximum"].get<double>()) errs.push_back(path + ": not below exclusiveMaximum");
  }
  if (v.is_string()) {
    size_t n = v.get<std::string>().size();
    if (s.contains("minLength") && n < s["minLength"].get<size_t>()) errs.push_back(path + ": shorter than minLength");
    if (s.contains("maxLength") && n > s["maxLength"].get<size_t>()) errs.push_back(path + ": longer than maxLength");
  }
  if (v.is_array()) {
    if (s.contains("minItems") && v.size() < s["minItems"].get<size_t>()) errs.push_back(path + ": fewer than minItems");
    if (s.contains("maxItems") && v.size() > s["maxItems"].get<size_t>()) errs.push_back(path + ": more than maxItems");
    if (s.contains("items"))
      for (size_t i = 0; i < v.size(); ++i) validate_value(v[i], s["items"], path + "[" + std::to_string(i) + "]", errs);
  }
  if (v.is_object()) {
    if (s.contains("required"))
      for (auto& r : s["required"])
        if (!v.contains(r.get<std::string>())) errs.push_back(path + ": missing required field " + r.get<std::string>());
    const json props = s.value("properties", json::object());
    bool additional = s.value("additionalProperties", true);
    for (auto& [k, val] : v.items()) {
      if (props.contains(k)) validate_value(val, props[k], path + "." + k, errs);
      else if (!additional) errs.push_back(path + ": unknown field " + k);
    }
  }
}

Error validate_params(const CommandDescriptor& d, const json& params) {
  json schema = json::parse(d.params_schema_json, nullptr, false);
  if (schema.is_discarded()) return {ErrorCode::InternalError, "registered schema is not valid JSON: " + d.id};
  std::vector<std::string> errs;
  validate_value(params, schema, "params", errs);
  if (!errs.empty()) return {ErrorCode::SchemaViolation, errs.front()};
  return {};
}

Error validate_descriptor(const CommandDescriptor& d) {
  if (!valid_command_id(d.id)) return {ErrorCode::InvalidArgument, "invalid command id: " + d.id};
  if (d.version.empty()) return {ErrorCode::InvalidArgument, "command version empty: " + d.id};
  if (d.description.empty()) return {ErrorCode::InvalidArgument, "command description empty: " + d.id};
  json schema = json::parse(d.params_schema_json, nullptr, false);
  if (schema.is_discarded()) return {ErrorCode::SchemaViolation, "params schema is not valid JSON: " + d.id};
  std::vector<std::string> errs;
  validate_schema_doc(schema, "schema", errs);
  if (!errs.empty()) return {ErrorCode::SchemaViolation, errs.front()};
  if (schema.value("type", "") != "object" && !schema.contains("properties"))
    return {ErrorCode::SchemaViolation, "params schema root must be an object: " + d.id};
  if (d.effect != CommandEffect::ReadOnly && d.side_effects.empty())
    return {ErrorCode::InvalidArgument, "mutating command must declare side effects: " + d.id};
  return {};
}

// ---- Audit record JSON / hash chain ----
json record_json(const AuditRecord& r, bool include_hash) {
  json params = json::parse(r.params_json, nullptr, false);
  json j;
  j["seq"] = r.seq;
  j["transaction_id"] = r.transaction_id;
  j["request_id"] = r.request_id;
  j["timestamp_utc"] = r.timestamp_utc;
  j["actor"] = {{"id", r.actor_id}, {"kind", r.actor_kind}, {"permission", r.actor_permission}};
  j["command"] = r.command;
  j["command_version"] = r.command_version;
  j["target"] = r.target;
  j["params"] = params.is_discarded() ? json(r.params_json) : params;
  j["params_json"] = r.params_json;
  j["params_sha256"] = r.params_sha256;
  j["outcome"] = to_string(r.outcome);
  j["result"] = r.result;
  j["executed"] = r.executed;
  j["committed"] = r.committed;
  j["rolled_back"] = r.rolled_back;
  j["committed_with_blockers"] = r.committed_with_blockers;
  j["error_code"] = r.error_code;
  j["message"] = r.message;
  j["project_hash_before"] = r.project_hash_before;
  j["project_hash_after"] = r.project_hash_after;
  j["validation"] = {{"status_before", r.validation_status_before},
                     {"status_after", r.validation_status_after},
                     {"blocker_count_before", r.blocker_count_before},
                     {"blocker_count_after", r.blocker_count_after},
                     {"blocking_rule_ids", r.blocking_rule_ids},
                     {"new_blocking_rule_ids", r.new_blocking_rule_ids}};
  j["versions"] = {{"knowledge_version", r.knowledge_version},
                   {"skill_version", r.skill_version},
                   {"validation_rules_version", r.validation_rules_version}};
  j["previous_audit_hash"] = r.previous_audit_hash;
  if (include_hash) j["audit_hash"] = r.audit_hash;
  if (!r.plan_id.empty()) {
    j["plan_id"] = r.plan_id;
    j["plan_step"] = r.plan_step;
  }
  return j;
}

std::string record_hash(const AuditRecord& r) {
  return sha256_hex(r.previous_audit_hash + "\n" + record_json(r, false).dump());
}

CommandOutcome outcome_from_string(const std::string& s) {
  if (s == "succeeded") return CommandOutcome::Succeeded;
  if (s == "rejected") return CommandOutcome::Rejected;
  if (s == "failed") return CommandOutcome::Failed;
  return CommandOutcome::NotExecuted;
}

std::map<std::string, int> blocker_signatures(const ValidationReport& rep) {
  std::map<std::string, int> sig;
  for (auto& f : rep.findings)
    if (f.severity == Severity::Blocker) sig[f.rule_id + "|" + f.location + "|" + f.message]++;
  return sig;
}

std::vector<std::string> unique_blocker_rules(const ValidationReport& rep) {
  std::set<std::string> ids;
  for (auto& f : rep.findings) if (f.severity == Severity::Blocker) ids.insert(f.rule_id);
  return {ids.begin(), ids.end()};
}

std::vector<std::string> new_blocker_rules(const ValidationReport& before, const ValidationReport& after) {
  auto b = blocker_signatures(before);
  std::set<std::string> ids;
  for (auto& [sig, count] : blocker_signatures(after)) {
    if (count > b[sig]) ids.insert(sig.substr(0, sig.find('|')));
  }
  return {ids.begin(), ids.end()};
}

std::string join_ids(const std::vector<std::string>& ids) {
  std::string out;
  for (size_t i = 0; i < ids.size(); ++i) { if (i) out += ","; out += ids[i]; }
  return out;
}

// ---- Built-in command helpers ----
Mesh* mesh_at(Project& p, const json& j) {
  int i = j.value("mesh", 0);
  if (i < 0 || i >= int(p.meshes.size())) return nullptr;
  return &p.meshes[size_t(i)];
}

Error mesh_precondition(const Project& p, const std::string& s) {
  json j = json::parse(s, nullptr, false);
  int i = j.value("mesh", 0);
  if (i < 0 || i >= int(p.meshes.size()))
    return {ErrorCode::InvalidArgument, "precondition failed: mesh index out of range"};
  return {};
}

std::string mesh_target(const Project& p, const std::string& s) {
  json j = json::parse(s, nullptr, false);
  int i = j.value("mesh", 0);
  std::string t = "mesh[" + std::to_string(i) + "]";
  if (i >= 0 && i < int(p.meshes.size()) && !p.meshes[size_t(i)].name.empty())
    t += ":" + p.meshes[size_t(i)].name;
  return t;
}

CommandDescriptor desc(std::string id, std::string description, std::string schema,
                       std::vector<std::string> pre, std::vector<std::string> fx,
                       std::vector<std::string> krefs, std::vector<std::string> adrs,
                       PermissionLevel perm, CommandEffect effect, ValidationGatePolicy gate,
                       Undoability undo, std::string target_kind,
                       CommandPreconditionFn pre_fn = nullptr, CommandTargetFn target_fn = nullptr) {
  CommandDescriptor d;
  d.id = std::move(id);
  d.description = std::move(description);
  d.params_schema_json = std::move(schema);
  d.preconditions = std::move(pre);
  d.side_effects = std::move(fx);
  d.knowledge_refs = std::move(krefs);
  d.adr_refs = std::move(adrs);
  d.minimum_permission = perm;
  d.effect = effect;
  d.validation_gate = gate;
  d.undoability = undo;
  d.target_kind = std::move(target_kind);
  d.precondition_fn = std::move(pre_fn);
  d.target_fn = std::move(target_fn);
  return d;
}

const char* kMeshSchema = "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{\"mesh\":{\"type\":\"integer\",\"minimum\":0}}}";

}  // namespace

const char* to_string(ActorKind k) {
  switch (k) { case ActorKind::Human: return "human"; case ActorKind::Ai: return "ai"; case ActorKind::System: return "system"; case ActorKind::Engine: return "engine"; }
  return "system";
}
const char* to_string(PermissionLevel p) {
  switch (p) { case PermissionLevel::ReadOnly: return "read_only"; case PermissionLevel::Edit: return "edit"; case PermissionLevel::Admin: return "admin"; }
  return "read_only";
}
const char* to_string(CommandOutcome o) {
  switch (o) {
    case CommandOutcome::Succeeded: return "succeeded";
    case CommandOutcome::Rejected: return "rejected";
    case CommandOutcome::Failed: return "failed";
    case CommandOutcome::NotExecuted: return "not_executed";
  }
  return "not_executed";
}
const char* to_string(ErrorCode c) {
  switch (c) {
    case ErrorCode::Ok: return "ok";
    case ErrorCode::InvalidArgument: return "invalid_argument";
    case ErrorCode::IoError: return "io_error";
    case ErrorCode::CorruptData: return "corrupt_data";
    case ErrorCode::SchemaViolation: return "schema_violation";
    case ErrorCode::NotFound: return "not_found";
    case ErrorCode::UnsupportedExtension: return "unsupported_extension";
    case ErrorCode::ValidationFailed: return "validation_failed";
    case ErrorCode::LicenseBlocked: return "license_blocked";
    case ErrorCode::PermissionDenied: return "permission_denied";
    case ErrorCode::AuditIntegrityFailed: return "audit_integrity_failed";
    case ErrorCode::InternalError: return "internal_error";
  }
  return "internal_error";
}

CommandLayer::CommandLayer(ClockFn clock) : clock_(std::move(clock)) {
  if (!clock_) clock_ = [] { return utc_now(); };

  register_command(desc("create_primitive", "create a primitive mesh (box|plane|sphere|cylinder|cone)",
      "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
      "\"kind\":{\"type\":\"string\",\"enum\":[\"box\",\"plane\",\"sphere\",\"cylinder\",\"cone\"]},"
      "\"name\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":128},"
      "\"sx\":{\"type\":\"number\",\"exclusiveMinimum\":0,\"maximum\":10000},"
      "\"sy\":{\"type\":\"number\",\"exclusiveMinimum\":0,\"maximum\":10000},"
      "\"sz\":{\"type\":\"number\",\"exclusiveMinimum\":0,\"maximum\":10000},"
      "\"radius\":{\"type\":\"number\",\"exclusiveMinimum\":0,\"maximum\":10000},"
      "\"height\":{\"type\":\"number\",\"exclusiveMinimum\":0,\"maximum\":10000},"
      "\"seg_x\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":512},"
      "\"seg_z\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":512},"
      "\"rings\":{\"type\":\"integer\",\"minimum\":2,\"maximum\":512},"
      "\"sectors\":{\"type\":\"integer\",\"minimum\":3,\"maximum\":1024}}}",
      {}, {"append one mesh to project.meshes"}, {"KB-TOPO-01"}, {"ADR-0001"},
      PermissionLevel::Edit, CommandEffect::AssetMutation, ValidationGatePolicy::Required,
      Undoability::Undoable, "project.meshes[new]", nullptr,
      [](const Project&, const std::string&) { return std::string("project.meshes[new]"); }),
    [](CommandContext& c, const std::string& s) -> Error {
      json j = json::parse(s);
      std::string kind = j.value("kind", "box");
      Mesh m;
      if (kind == "box") m = make_box(j.value("sx", 1.0), j.value("sy", 1.0), j.value("sz", 1.0));
      else if (kind == "plane") m = make_plane(j.value("sx", 1.0), j.value("sz", 1.0), j.value("seg_x", 1), j.value("seg_z", 1));
      else if (kind == "sphere") m = make_sphere(j.value("radius", 0.5), j.value("rings", 16), j.value("sectors", 24));
      else if (kind == "cylinder") m = make_cylinder(j.value("radius", 0.5), j.value("height", 1.0), j.value("sectors", 24));
      else if (kind == "cone") m = make_cone(j.value("radius", 0.5), j.value("height", 1.0), j.value("sectors", 24));
      else return {ErrorCode::InvalidArgument, "unknown primitive kind: " + kind};
      if (m.positions.empty() || m.indices.empty()) return {ErrorCode::InternalError, "primitive generator produced an empty mesh"};
      m.name = j.value("name", m.name);
      c.project.meshes.push_back(std::move(m));
      return {};
    });

  register_command(desc("move_vertex", "move one topological vertex (all coincident split vertices) by delta",
      "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"vertex\",\"delta\"],\"properties\":{"
      "\"mesh\":{\"type\":\"integer\",\"minimum\":0},\"vertex\":{\"type\":\"integer\",\"minimum\":0},"
      "\"delta\":{\"type\":\"array\",\"minItems\":3,\"maxItems\":3,\"items\":{\"type\":\"number\"}}}}",
      {"mesh index in range"}, {"modify the positions of all vertices coincident with the selected vertex (welded group)"}, {"KB-TOPO-02"}, {"ADR-0001"},
      PermissionLevel::Edit, CommandEffect::AssetMutation, ValidationGatePolicy::Required,
      Undoability::Undoable, "mesh", mesh_precondition, mesh_target),
    [](CommandContext& c, const std::string& s) -> Error {
      json j = json::parse(s);
      Mesh* m = mesh_at(c.project, j);
      if (!m) return {ErrorCode::InvalidArgument, "mesh index out of range"};
      uint32_t vertex = j.value("vertex", 0u);
      if (vertex >= m->positions.size()) return {ErrorCode::InvalidArgument, "vertex index out of range"};
      auto& d = j["delta"];
      Vec3 delta{d.at(0).get<double>(), d.at(1).get<double>(), d.at(2).get<double>()};
      // Topological vertex semantics: split vertices sharing the selected
      // position (per-face normals/UVs) move together so closed meshes stay
      // watertight; the kernel move_vertex remains the single-index primitive.
      Vec3 origin = m->positions[vertex];
      for (auto& pos : m->positions)
        if (length(pos - origin) <= 1e-9) pos = pos + delta;
      return {};
    });

  register_command(desc("translate_mesh", "rigidly translate one mesh by delta (composite assembly)",
      "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"delta\"],\"properties\":{"
      "\"mesh\":{\"type\":\"integer\",\"minimum\":0},"
      "\"delta\":{\"type\":\"array\",\"minItems\":3,\"maxItems\":3,\"items\":{\"type\":\"number\"}}}}",
      {"mesh index in range"}, {"modify all vertex positions of the mesh by delta"}, {"KB-TOPO-02"}, {"ADR-0001"},
      PermissionLevel::Edit, CommandEffect::AssetMutation, ValidationGatePolicy::Required,
      Undoability::Undoable, "mesh", mesh_precondition, mesh_target),
    [](CommandContext& c, const std::string& s) -> Error {
      json j = json::parse(s);
      Mesh* m = mesh_at(c.project, j);
      if (!m) return {ErrorCode::InvalidArgument, "mesh index out of range"};
      auto& d = j["delta"];
      translate_mesh(*m, {d.at(0).get<double>(), d.at(1).get<double>(), d.at(2).get<double>()});
      return {};
    });

  register_command(desc("generate_collision_proxies", "generate box (AABB) collision proxies for all meshes (workflow step 6)",
      "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{}}",
      {"project has at least one mesh"}, {"replace project.collision_proxies with one box proxy per mesh"}, {"KB-TOPO-01"}, {"ADR-0001"},
      PermissionLevel::Edit, CommandEffect::AssetMutation, ValidationGatePolicy::Required,
      Undoability::Undoable, "project", nullptr, nullptr),
    [](CommandContext& c, const std::string&) -> Error {
      if (c.project.meshes.empty()) return {ErrorCode::InvalidArgument, "no meshes to generate collision proxies for"};
      std::vector<CollisionProxy> proxies;
      for (size_t i = 0; i < c.project.meshes.size(); ++i) {
        const Mesh& m = c.project.meshes[i];
        if (m.positions.empty()) return {ErrorCode::InvalidArgument, "mesh " + std::to_string(i) + " has no positions"};
        Vec3 lo = m.positions[0], hi = m.positions[0];
        for (const auto& v : m.positions) {
          lo = {std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z)};
          hi = {std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z)};
        }
        CollisionProxy cp;
        cp.mesh_index = int32_t(i);
        cp.kind = "box";
        cp.center = {(lo.x + hi.x) / 2, (lo.y + hi.y) / 2, (lo.z + hi.z) / 2};
        cp.extents = {(hi.x - lo.x) / 2, (hi.y - lo.y) / 2, (hi.z - lo.z) / 2};
        proxies.push_back(cp);
      }
      c.project.collision_proxies = std::move(proxies);
      return {};
    });

  register_command(desc("extrude_face", "extrude a face along its normal",
      "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"face\",\"distance\"],\"properties\":{"
      "\"mesh\":{\"type\":\"integer\",\"minimum\":0},\"face\":{\"type\":\"integer\",\"minimum\":0},"
      "\"distance\":{\"type\":\"number\"}}}",
      {"mesh index in range"}, {"append 3 vertices and 6 faces; replace the extruded face"}, {"KB-TOPO-02"}, {"ADR-0001"},
      PermissionLevel::Edit, CommandEffect::AssetMutation, ValidationGatePolicy::Required,
      Undoability::Undoable, "mesh", mesh_precondition, mesh_target),
    [](CommandContext& c, const std::string& s) -> Error {
      json j = json::parse(s);
      Mesh* m = mesh_at(c.project, j);
      if (!m) return {ErrorCode::InvalidArgument, "mesh index out of range"};
      return extrude_face(*m, j.value("face", 0u), j.value("distance", 0.1));
    });

  register_command(desc("weld_vertices", "weld vertices within tolerance",
      "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
      "\"mesh\":{\"type\":\"integer\",\"minimum\":0},\"tolerance\":{\"type\":\"number\",\"minimum\":0,\"maximum\":10}}}",
      {"mesh index in range"}, {"merge vertices; drop faces degenerate after welding"}, {"KB-TOPO-03"}, {"ADR-0001"},
      PermissionLevel::Edit, CommandEffect::AssetMutation, ValidationGatePolicy::RepairProgress,
      Undoability::Undoable, "mesh", mesh_precondition, mesh_target),
    [](CommandContext& c, const std::string& s) -> Error {
      json j = json::parse(s);
      Mesh* m = mesh_at(c.project, j);
      if (!m) return {ErrorCode::InvalidArgument, "mesh index out of range"};
      size_t merged = 0;
      return weld_vertices(*m, j.value("tolerance", 1e-6), merged);
    });

  register_command(desc("flip_normals", "flip winding and normals", kMeshSchema,
      {"mesh index in range"}, {"reverse triangle winding; negate vertex normals"}, {"KB-NORM-01"}, {"ADR-0001"},
      PermissionLevel::Edit, CommandEffect::AssetMutation, ValidationGatePolicy::RepairProgress,
      Undoability::Undoable, "mesh", mesh_precondition, mesh_target),
    [](CommandContext& c, const std::string& s) -> Error {
      json j = json::parse(s);
      Mesh* m = mesh_at(c.project, j);
      if (!m) return {ErrorCode::InvalidArgument, "mesh index out of range"};
      flip_normals(*m);
      return {};
    });

  register_command(desc("recompute_normals", "recompute smooth vertex normals", kMeshSchema,
      {"mesh index in range"}, {"replace vertex normals with area-weighted smooth normals"}, {"KB-NORM-01"}, {"ADR-0001"},
      PermissionLevel::Edit, CommandEffect::AssetMutation, ValidationGatePolicy::RepairProgress,
      Undoability::Undoable, "mesh", mesh_precondition, mesh_target),
    [](CommandContext& c, const std::string& s) -> Error {
      json j = json::parse(s);
      Mesh* m = mesh_at(c.project, j);
      if (!m) return {ErrorCode::InvalidArgument, "mesh index out of range"};
      compute_vertex_normals(*m);
      return {};
    });

  register_command(desc("compute_tangents", "compute tangents from UV and normals", kMeshSchema,
      {"mesh index in range", "complete UV set and vertex normals present"},
      {"replace vertex tangents (xyz + handedness w)"}, {"KB-NORM-02"}, {"ADR-0001"},
      PermissionLevel::Edit, CommandEffect::AssetMutation, ValidationGatePolicy::RepairProgress,
      Undoability::Undoable, "mesh",
      [](const Project& p, const std::string& s) -> Error {
        Error e = mesh_precondition(p, s);
        if (!e.ok()) return e;
        json j = json::parse(s);
        const Mesh& m = p.meshes[size_t(j.value("mesh", 0))];
        if (m.uvs.size() != m.positions.size() || m.normals.size() != m.positions.size())
          return {ErrorCode::InvalidArgument, "precondition failed: tangents require complete UVs and normals"};
        return {};
      }, mesh_target),
    [](CommandContext& c, const std::string& s) -> Error {
      json j = json::parse(s);
      Mesh* m = mesh_at(c.project, j);
      if (!m) return {ErrorCode::InvalidArgument, "mesh index out of range"};
      compute_tangents(*m);
      return {};
    });

  register_command(desc("set_material", "create a PBR material and optionally assign to a mesh",
      "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"name\"],\"properties\":{"
      "\"name\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":128},"
      "\"base_color_factor\":{\"type\":\"array\",\"minItems\":4,\"maxItems\":4,\"items\":{\"type\":\"number\",\"minimum\":0,\"maximum\":1}},"
      "\"metallic\":{\"type\":\"number\",\"minimum\":0,\"maximum\":1},"
      "\"roughness\":{\"type\":\"number\",\"minimum\":0,\"maximum\":1},"
      "\"base_color_texture\":{\"type\":\"string\",\"maxLength\":512},"
      "\"metallic_roughness_texture\":{\"type\":\"string\",\"maxLength\":512},"
      "\"normal_texture\":{\"type\":\"string\",\"maxLength\":512},"
      "\"color_space_marked\":{\"type\":\"boolean\"},"
      "\"license_spdx\":{\"type\":\"string\",\"maxLength\":128},"
      "\"mesh\":{\"type\":\"integer\",\"minimum\":0}}}",
      {"mesh index in range when mesh is given", "textured materials require a license record (V-LIC-01 gate)"},
      {"append one material; optionally set mesh.material_index"}, {"KB-PBR-01", "KB-LIC-01"}, {"ADR-0001", "ADR-0003"},
      PermissionLevel::Edit, CommandEffect::AssetMutation, ValidationGatePolicy::Required,
      Undoability::Undoable, "material",
      [](const Project& p, const std::string& s) -> Error {
        json j = json::parse(s);
        if (!j.contains("mesh")) return {};
        return mesh_precondition(p, s);
      },
      [](const Project& p, const std::string& s) {
        json j = json::parse(s);
        if (j.contains("mesh")) return mesh_target(p, s);
        return std::string("project.materials[new]");
      }),
    [](CommandContext& c, const std::string& s) -> Error {
      json j = json::parse(s);
      Mesh* target = nullptr;
      if (j.contains("mesh")) {
        target = mesh_at(c.project, j);
        if (!target) return {ErrorCode::InvalidArgument, "mesh index out of range"};
      }
      Material mat;
      mat.name = j.value("name", "material");
      if (j.contains("base_color_factor")) {
        auto& b = j["base_color_factor"];
        mat.base_color_factor = {b.at(0).get<double>(), b.at(1).get<double>(), b.at(2).get<double>(), b.at(3).get<double>()};
      }
      mat.metallic = j.value("metallic", 0.0);
      mat.roughness = j.value("roughness", 1.0);
      mat.base_color_texture = j.value("base_color_texture", "");
      mat.metallic_roughness_texture = j.value("metallic_roughness_texture", "");
      mat.normal_texture = j.value("normal_texture", "");
      mat.color_space_marked = j.value("color_space_marked", false);
      mat.license_spdx = j.value("license_spdx", "");
      int idx = int(c.project.materials.size());
      c.project.materials.push_back(mat);
      if (target) target->material_index = idx;
      return {};
    });

  register_command(desc("normalize_weights", "normalize skin weights", kMeshSchema,
      {"mesh index in range", "complete skin weights present"},
      {"rescale every vertex weight vector to sum 1"}, {"KB-SKIN-01"}, {"ADR-0001"},
      PermissionLevel::Edit, CommandEffect::AssetMutation, ValidationGatePolicy::RepairProgress,
      Undoability::Undoable, "mesh",
      [](const Project& p, const std::string& s) -> Error {
        Error e = mesh_precondition(p, s);
        if (!e.ok()) return e;
        json j = json::parse(s);
        const Mesh& m = p.meshes[size_t(j.value("mesh", 0))];
        if (m.weights.size() != m.positions.size() || m.weights.empty())
          return {ErrorCode::InvalidArgument, "precondition failed: mesh has no complete skin weights to normalize"};
        return {};
      }, mesh_target),
    [](CommandContext& c, const std::string& s) -> Error {
      json j = json::parse(s);
      Mesh* m = mesh_at(c.project, j);
      if (!m) return {ErrorCode::InvalidArgument, "mesh index out of range"};
      return normalize_weights(*m);
    });

  register_command(desc("set_project_license", "record the reviewed project license (admin)",
      "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"license_spdx\",\"commercial_use\",\"evidence_ref\"],\"properties\":{"
      "\"license_spdx\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":128},"
      "\"commercial_use\":{\"type\":\"string\",\"enum\":[\"allowed\",\"restricted\",\"forbidden\"]},"
      "\"evidence_ref\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":512}}}",
      {"admin permission", "review evidence reference supplied"},
      {"set project.license_spdx and project.license_commercial_use"}, {"KB-LIC-01"}, {"ADR-0003"},
      PermissionLevel::Admin, CommandEffect::ProjectGovernance, ValidationGatePolicy::RepairProgress,
      Undoability::Undoable, "project.license", nullptr,
      [](const Project&, const std::string&) { return std::string("project.license"); }),
    [](CommandContext& c, const std::string& s) -> Error {
      json j = json::parse(s);
      c.project.license_spdx = j.value("license_spdx", "");
      c.project.license_commercial_use = j.value("commercial_use", "");
      return {};
    });

  register_command(desc("clear_unreviewed_asset", "clear one asset from the unreviewed queue after license review (admin)",
      "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"asset\",\"license_spdx\",\"commercial_use\",\"evidence_ref\"],\"properties\":{"
      "\"asset\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":512},"
      "\"license_spdx\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":128},"
      "\"commercial_use\":{\"type\":\"string\",\"enum\":[\"allowed\",\"restricted\",\"forbidden\"]},"
      "\"evidence_ref\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":512}}}",
      {"admin permission", "asset present in project.unreviewed_assets", "review evidence reference supplied"},
      {"remove one entry from project.unreviewed_assets"}, {"KB-LIC-01"}, {"ADR-0003"},
      PermissionLevel::Admin, CommandEffect::ProjectGovernance, ValidationGatePolicy::RepairProgress,
      Undoability::Undoable, "project.unreviewed_assets",
      [](const Project& p, const std::string& s) -> Error {
        json j = json::parse(s);
        std::string asset = j.value("asset", "");
        if (std::find(p.unreviewed_assets.begin(), p.unreviewed_assets.end(), asset) == p.unreviewed_assets.end())
          return {ErrorCode::InvalidArgument, "precondition failed: asset is not in the unreviewed queue: " + asset};
        return {};
      },
      [](const Project&, const std::string& s) {
        json j = json::parse(s);
        return std::string("project.unreviewed_assets:") + j.value("asset", "");
      }),
    [](CommandContext& c, const std::string& s) -> Error {
      json j = json::parse(s);
      std::string asset = j.value("asset", "");
      auto& v = c.project.unreviewed_assets;
      auto it = std::find(v.begin(), v.end(), asset);
      if (it == v.end()) return {ErrorCode::InvalidArgument, "asset is not in the unreviewed queue: " + asset};
      v.erase(it);
      return {};
    });

  register_command(desc("validate", "run validation engine (fails when blockers exist)",
      "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{}}",
      {}, {"none (read-only)"}, {"KB-TOPO-01", "KB-LIC-01"}, {"ADR-0003"},
      PermissionLevel::ReadOnly, CommandEffect::ReadOnly, ValidationGatePolicy::None,
      Undoability::ReadOnly, "project", nullptr,
      [](const Project&, const std::string&) { return std::string("project"); }),
    [](CommandContext& c, const std::string&) -> Error {
      auto rep = validate_project(c.project);
      if (!rep.qualified())
        return {ErrorCode::ValidationFailed,
                "validation failed: " + std::to_string(rep.blocker_count()) + " blockers [" +
                    join_ids(unique_blocker_rules(rep)) + "]"};
      return {};
    });

  // P2-01: GLB import as a registered command so the protocol asset.import
  // method mutates the project only through the C5 pipeline (schema,
  // permission, transaction, validation gate incl. V-LIC-01, audit).
  // Import replaces meshes/materials/skeleton/collision proxies with the
  // imported project's; project identity fields (name, license record,
  // knowledge refs) are preserved. Import failures produce no partial
  // project (C4 semantics); gate interception rolls back.
  register_command(desc("import_glb", "import a .glb file into the project (replaces meshes/materials/skeleton)",
      "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"glb_path\"],\"properties\":{"
      "\"glb_path\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":4096},"
      "\"expected_content_hash\":{\"type\":\"string\",\"minLength\":64,\"maxLength\":64}}}",
      {"glb file exists and parses as glTF 2.0 binary"},
      {"replace project.meshes/materials/skeleton/collision_proxies with imported content"},
      {"KB-FMT-01", "KB-LIC-01"}, {"ADR-0002", "ADR-0006"},
      PermissionLevel::Edit, CommandEffect::AssetMutation, ValidationGatePolicy::Required,
      Undoability::Undoable, "project", nullptr,
      [](const Project&, const std::string&) { return std::string("project"); }),
    [](CommandContext& c, const std::string& s) -> Error {
      json j = json::parse(s);
      std::string path = j.value("glb_path", "");
      std::vector<uint8_t> bytes;
      {
        std::ifstream f(path, std::ios::binary);
        if (!f) return {ErrorCode::IoError, "cannot read glb file: " + path};
        bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
      }
      if (j.contains("expected_content_hash")) {
        std::string actual = sha256_hex(bytes);
        if (actual != j.value("expected_content_hash", ""))
          return {ErrorCode::CorruptData,
                  "glb content hash mismatch: expected " + j.value("expected_content_hash", "") +
                      ", actual " + actual};
      }
      ImportResult imp = import_glb(bytes, c.project.name);
      if (!imp.ok()) {
        ErrorCode code = imp.report.kind == ImportErrorKind::CorruptData ? ErrorCode::CorruptData
                         : imp.report.kind == ImportErrorKind::UnsupportedExtension ? ErrorCode::UnsupportedExtension
                         : ErrorCode::InvalidArgument;
        return {code, "glb import failed: " + imp.report.message};
      }
      Project& p = c.project;
      p.meshes = imp.project->meshes;
      p.materials = imp.project->materials;
      p.skeleton = imp.project->skeleton;
      p.collision_proxies = imp.project->collision_proxies;
      // Imported unreviewed material assets join the license review queue
      // so V-LIC-01 can intercept unreviewed third-party content.
      for (const auto& a : imp.project->unreviewed_assets)
        if (std::find(p.unreviewed_assets.begin(), p.unreviewed_assets.end(), a) == p.unreviewed_assets.end())
          p.unreviewed_assets.push_back(a);
      return {};
    });
}

std::string CommandLayer::now_utc() const { return clock_ ? clock_() : utc_now(); }

Error CommandLayer::register_command(CommandDescriptor descriptor, CommandFn fn) {
  if (!fn) return {ErrorCode::InvalidArgument, "command function is empty: " + descriptor.id};
  Error e = validate_descriptor(descriptor);
  if (!e.ok()) return e;
  if (commands_.count(descriptor.id))
    return {ErrorCode::InvalidArgument, "duplicate command registration: " + descriptor.id};
  std::string id = descriptor.id;
  commands_[id] = {std::move(descriptor), std::move(fn)};
  return {};
}

Error CommandLayer::register_command(const std::string& name, CommandFn fn, const std::string& description) {
  CommandDescriptor d;
  d.id = name;
  d.description = description;
  d.params_schema_json = "{\"type\":\"object\"}";
  d.side_effects = {"legacy registered command (unspecified)"};
  d.adr_refs = {"ADR-0001"};
  return register_command(std::move(d), std::move(fn));
}

std::vector<std::string> CommandLayer::command_names() const {
  std::vector<std::string> names;
  for (auto& [n, _] : commands_) names.push_back(n);
  return names;
}

const CommandDescriptor* CommandLayer::descriptor(const std::string& name) const {
  auto it = commands_.find(name);
  return it == commands_.end() ? nullptr : &it->second.descriptor;
}

std::string CommandLayer::describe(const std::string& name) const {
  auto* d = descriptor(name);
  return d ? d->description : "";
}

std::string CommandLayer::registry_json() const {
  json out;
  out["format"] = "wmf.command_registry.v1";
  out["versions"] = {{"knowledge_version", kKnowledgeVersion},
                     {"skill_version", kSkillVersion},
                     {"validation_rules_version", kValidationRulesVersion}};
  out["commands"] = json::array();
  for (auto& [_, rc] : commands_) {
    const auto& d = rc.descriptor;
    json schema = json::parse(d.params_schema_json, nullptr, false);
    out["commands"].push_back({
        {"id", d.id}, {"version", d.version}, {"description", d.description},
        {"params_schema", schema.is_discarded() ? json(d.params_schema_json) : schema},
        {"preconditions", d.preconditions}, {"side_effects", d.side_effects},
        {"knowledge_refs", d.knowledge_refs}, {"adr_refs", d.adr_refs},
        {"minimum_permission", to_string(d.minimum_permission)},
        {"effect", d.effect == CommandEffect::ReadOnly ? "read_only" : d.effect == CommandEffect::AssetMutation ? "asset_mutation" : "project_governance"},
        {"validation_gate", d.validation_gate == ValidationGatePolicy::Required ? "required" : d.validation_gate == ValidationGatePolicy::RepairProgress ? "repair_progress" : "none"},
        {"undoability", d.undoability == Undoability::Undoable ? "undoable" : d.undoability == Undoability::NotUndoable ? "not_undoable" : "read_only"},
        {"target_kind", d.target_kind}});
  }
  return out.dump(2);
}

AuditRecord& CommandLayer::append_audit(AuditRecord rec) {
  rec.seq = next_seq_++;
  rec.transaction_id = padded_id("txn-", rec.seq);
  if (rec.request_id.empty()) rec.request_id = padded_id("req-", rec.seq);
  if (rec.timestamp_utc.empty()) rec.timestamp_utc = now_utc();
  rec.previous_audit_hash = audit_.empty() ? kGenesisHash : audit_.back().audit_hash;
  rec.audit_hash = record_hash(rec);
  audit_.push_back(std::move(rec));
  return audit_.back();
}

bool CommandLayer::verify_audit_records(const std::vector<AuditRecord>& records, std::string* error) {
  auto fail = [&](const std::string& m) { if (error) *error = m; return false; };
  std::string prev = kGenesisHash;
  for (size_t i = 0; i < records.size(); ++i) {
    const auto& r = records[i];
    if (r.seq != i + 1) return fail("audit seq gap at index " + std::to_string(i));
    if (r.previous_audit_hash != prev) return fail("audit chain break at seq " + std::to_string(r.seq));
    if (r.params_sha256 != sha256_hex(r.params_json)) return fail("audit params hash mismatch at seq " + std::to_string(r.seq));
    if (r.timestamp_utc.empty() || r.actor_id.empty() || r.command.empty() || r.target.empty())
      return fail("audit record missing required field at seq " + std::to_string(r.seq));
    if (record_hash(r) != r.audit_hash) return fail("audit hash mismatch at seq " + std::to_string(r.seq));
    prev = r.audit_hash;
  }
  return true;
}

bool CommandLayer::verify_audit_chain(std::string* error) const { return verify_audit_records(audit_, error); }

std::string CommandLayer::audit_chain_head() const {
  return audit_.empty() ? kGenesisHash : audit_.back().audit_hash;
}

std::string CommandLayer::audit_json() const {
  json out;
  out["format"] = "wmf.audit.v1";
  out["record_count"] = audit_.size();
  out["chain_head"] = audit_chain_head();
  out["records"] = json::array();
  for (auto& r : audit_) out["records"].push_back(record_json(r, true));
  return out.dump(2);
}

Error CommandLayer::load_audit_json(const std::string& json_text) {
  json root = json::parse(json_text, nullptr, false);
  if (root.is_discarded()) return {ErrorCode::SchemaViolation, "audit JSON is not parseable"};
  json arr;
  if (root.is_array()) arr = root;
  else if (root.is_object() && root.contains("records")) arr = root["records"];
  else return {ErrorCode::SchemaViolation, "audit JSON has no records array"};
  if (!arr.is_array()) return {ErrorCode::SchemaViolation, "audit records must be an array"};
  std::vector<AuditRecord> records;
  try {
    for (auto& j : arr) {
      AuditRecord r;
      r.seq = j.value("seq", uint64_t{0});
      r.transaction_id = j.value("transaction_id", "");
      r.request_id = j.value("request_id", "");
      r.timestamp_utc = j.value("timestamp_utc", "");
      if (j.contains("actor")) {
        r.actor_id = j["actor"].value("id", "");
        r.actor_kind = j["actor"].value("kind", "");
        r.actor_permission = j["actor"].value("permission", "");
      }
      r.command = j.value("command", "");
      r.command_version = j.value("command_version", "");
      r.target = j.value("target", "");
      if (j.contains("params_json")) r.params_json = j["params_json"].get<std::string>();
      else if (j.contains("params")) r.params_json = j["params"].dump();
      r.params_sha256 = j.value("params_sha256", "");
      r.outcome = outcome_from_string(j.value("outcome", "not_executed"));
      r.result = j.value("result", "");
      r.executed = j.value("executed", false);
      r.committed = j.value("committed", false);
      r.rolled_back = j.value("rolled_back", false);
      r.committed_with_blockers = j.value("committed_with_blockers", false);
      r.error_code = j.value("error_code", "");
      r.message = j.value("message", "");
      r.project_hash_before = j.value("project_hash_before", "");
      r.project_hash_after = j.value("project_hash_after", "");
      if (j.contains("validation")) {
        r.validation_status_before = j["validation"].value("status_before", "");
        r.validation_status_after = j["validation"].value("status_after", "");
        r.blocker_count_before = j["validation"].value("blocker_count_before", size_t{0});
        r.blocker_count_after = j["validation"].value("blocker_count_after", size_t{0});
        for (auto& x : j["validation"].value("blocking_rule_ids", json::array())) r.blocking_rule_ids.push_back(x.get<std::string>());
        for (auto& x : j["validation"].value("new_blocking_rule_ids", json::array())) r.new_blocking_rule_ids.push_back(x.get<std::string>());
      }
      if (j.contains("versions")) {
        r.knowledge_version = j["versions"].value("knowledge_version", r.knowledge_version);
        r.skill_version = j["versions"].value("skill_version", r.skill_version);
        r.validation_rules_version = j["versions"].value("validation_rules_version", r.validation_rules_version);
      }
      r.previous_audit_hash = j.value("previous_audit_hash", "");
      r.audit_hash = j.value("audit_hash", "");
      r.plan_id = j.value("plan_id", "");
      r.plan_step = j.value("plan_step", -1);
      records.push_back(std::move(r));
    }
  } catch (const std::exception& e) {
    return {ErrorCode::SchemaViolation, std::string("audit record parse: ") + e.what()};
  }
  std::string verr;
  if (!verify_audit_records(records, &verr)) return {ErrorCode::AuditIntegrityFailed, verr};
  audit_ = std::move(records);
  next_seq_ = audit_.size() + 1;
  undo_stack_.clear();
  redo_stack_.clear();
  return {};
}

CommandResult CommandLayer::finish(Project& p, AuditRecord& rec, const ValidationReport& before,
                                   const ValidationReport& after) {
  rec.project_hash_after = project_content_hash(p);
  rec.validation_status_before = before.status();
  rec.validation_status_after = after.status();
  rec.blocker_count_before = before.blocker_count();
  rec.blocker_count_after = after.blocker_count();
  rec.blocking_rule_ids = unique_blocker_rules(after);
  rec.new_blocking_rule_ids = new_blocker_rules(before, after);
  AuditRecord& stored = append_audit(rec);
  CommandResult res;
  res.outcome = stored.outcome;
  res.audit_seq = stored.seq;
  res.transaction_id = stored.transaction_id;
  res.executed = stored.executed;
  res.committed = stored.committed;
  res.rolled_back = stored.rolled_back;
  res.project_hash_before = stored.project_hash_before;
  res.project_hash_after = stored.project_hash_after;
  res.validation_before = before;
  res.validation_after = after;
  res.blocking_rule_ids = stored.blocking_rule_ids;
  res.new_blocking_rule_ids = stored.new_blocking_rule_ids;
  res.message = stored.message;
  return res;
}

// T-11 traceability: a committed mutation records the knowledge entries its
// command descriptor cites into the project, so the exported Manifest can
// resolve every ref against the knowledge base. Dedup by id; version binds
// to the current knowledge version.
void append_knowledge_refs(Project& p, const CommandDescriptor& d) {
  for (const auto& id : d.knowledge_refs) {
    bool present = false;
    for (const auto& k : p.knowledge_refs)
      if (k.id == id) { present = true; break; }
    if (!present) p.knowledge_refs.push_back({id, kKnowledgeVersion});
  }
}

CommandResult CommandLayer::execute_request(Project& p, const CommandRequest& request) {
  CommandResult early;
  std::string chain_err;
  if (!verify_audit_chain(&chain_err)) {
    early.error = {ErrorCode::AuditIntegrityFailed, chain_err};
    early.outcome = CommandOutcome::Rejected;
    early.message = chain_err;
    return early;
  }

  Project snapshot = p;
  ValidationReport before;
  AuditRecord rec;
  rec.request_id = request.request_id;
  rec.actor_id = request.actor.id;
  rec.actor_kind = to_string(request.actor.kind);
  rec.actor_permission = to_string(request.actor.permission);
  rec.command = request.command;
  rec.plan_id = request.plan_id;
  rec.plan_step = request.plan_step;
  rec.target = request.target.empty() ? "project" : request.target;
  json parsed = json::parse(request.params_json, nullptr, false);
  rec.params_json = parsed.is_discarded() ? request.params_json : parsed.dump();
  rec.params_sha256 = sha256_hex(rec.params_json);
  rec.project_hash_before = project_content_hash(p);

  auto complete = [&](CommandOutcome outcome, Error e, bool executed, bool committed, bool rolled_back,
                      bool with_blockers, const ValidationReport& after, const std::string& message) {
    rec.outcome = outcome;
    rec.executed = executed;
    rec.committed = committed;
    rec.rolled_back = rolled_back;
    rec.committed_with_blockers = with_blockers;
    rec.error_code = e.ok() ? "" : to_string(e.code);
    rec.message = message;
    rec.result = outcome == CommandOutcome::Succeeded ? "ok"
                 : outcome == CommandOutcome::Rejected ? "rejected: " + e.message
                 : outcome == CommandOutcome::Failed ? "error: " + e.message
                 : "not_executed: " + message;
    CommandResult res = finish(p, rec, before, after);
    res.error = e;
    return res;
  };

  try {
    before = validate_project(p);
  } catch (const std::exception& ex) {
    return complete(CommandOutcome::Failed, {ErrorCode::InternalError, std::string("pre-command validation threw: ") + ex.what()},
                    false, false, false, false, before, "pre-command validation failed");
  }

  auto it = commands_.find(request.command);
  if (it == commands_.end()) {
    rec.result = "unregistered command rejected";
    CommandResult res = complete(CommandOutcome::Rejected,
        {ErrorCode::InvalidArgument, "unregistered command: " + request.command},
        false, false, false, false, before, "command is not in the registry");
    return res;
  }
  const CommandDescriptor& d = it->second.descriptor;
  rec.command_version = d.version;
  try {
    rec.target = d.target_fn ? d.target_fn(p, rec.params_json) : (request.target.empty() ? d.target_kind : request.target);
  } catch (const std::exception& ex) {
    return complete(CommandOutcome::Rejected, {ErrorCode::InternalError, std::string("target resolution threw: ") + ex.what()},
                    false, false, false, false, before, "target resolution failed");
  }

  if (request.actor.id.empty())
    return complete(CommandOutcome::Rejected, {ErrorCode::InvalidArgument, "actor id is required"},
                    false, false, false, false, before, "initiator is not identified");
  if (parsed.is_discarded() || !parsed.is_object())
    return complete(CommandOutcome::Rejected, {ErrorCode::SchemaViolation, "params must be a JSON object"},
                    false, false, false, false, before, "parameter document rejected");
  Error schema_err = validate_params(d, parsed);
  if (!schema_err.ok())
    return complete(CommandOutcome::Rejected, schema_err, false, false, false, false, before,
                    "parameter schema validation failed");
  if (static_cast<int>(request.actor.permission) < static_cast<int>(d.minimum_permission))
    return complete(CommandOutcome::Rejected,
        {ErrorCode::PermissionDenied, "actor permission " + std::string(to_string(request.actor.permission)) +
                                      " below required " + to_string(d.minimum_permission) + " for " + d.id},
        false, false, false, false, before, "permission check failed");
  if (d.precondition_fn) {
    Error pre;
    try { pre = d.precondition_fn(p, rec.params_json); }
    catch (const std::exception& ex) { pre = {ErrorCode::InternalError, std::string("precondition threw: ") + ex.what()}; }
    if (!pre.ok())
      return complete(CommandOutcome::Rejected, pre, false, false, false, false, before, "precondition check failed");
  }
  if (request.dry_run)
    return complete(CommandOutcome::NotExecuted, {}, false, false, false, false, before,
                    "dry run: registry, schema, permission and preconditions passed; command not executed");

  Error body_err;
  try {
    CommandContext ctx{p, request, d};
    body_err = it->second.fn(ctx, rec.params_json);
  } catch (const std::exception& ex) {
    p = snapshot;
    return complete(CommandOutcome::Failed, {ErrorCode::InternalError, std::string("command threw exception: ") + ex.what()},
                    true, false, true, false, before, "exception during execution; transaction rolled back");
  } catch (...) {
    p = snapshot;
    return complete(CommandOutcome::Failed, {ErrorCode::InternalError, "command threw an unknown exception"},
                    true, false, true, false, before, "exception during execution; transaction rolled back");
  }

  if (!body_err.ok()) {
    p = snapshot;
    CommandOutcome outcome = body_err.code == ErrorCode::ValidationFailed ? CommandOutcome::Rejected : CommandOutcome::Failed;
    return complete(outcome, body_err, true, false, d.effect != CommandEffect::ReadOnly, false, before,
                    outcome == CommandOutcome::Rejected ? "validation gate rejected the command"
                                                        : "command body failed; transaction rolled back");
  }

  if (d.effect == CommandEffect::ReadOnly)
    return complete(CommandOutcome::Succeeded, {}, true, false, false, false, before, "read-only command completed");

  ValidationReport after;
  try { after = validate_project(p); }
  catch (const std::exception& ex) {
    p = snapshot;
    return complete(CommandOutcome::Failed, {ErrorCode::InternalError, std::string("post-command validation threw: ") + ex.what()},
                    true, false, true, false, before, "post-command validation failed; transaction rolled back");
  }

  if (after.blocker_count() > 0) {
    auto fresh = new_blocker_rules(before, after);
    bool repair_commit = d.validation_gate == ValidationGatePolicy::RepairProgress && fresh.empty() &&
                         after.blocker_count() < before.blocker_count();
    if (!repair_commit) {
      p = snapshot;
      std::string msg = "validation gate rejected the transaction: " + std::to_string(after.blocker_count()) +
                        " blockers [" + join_ids(unique_blocker_rules(after)) + "]";
      return complete(CommandOutcome::Rejected, {ErrorCode::ValidationFailed, msg},
                      true, false, true, false, after, "post-command validation gate interception");
    }
    std::string hash_after = project_content_hash(p);
    bool changed = hash_after != rec.project_hash_before;
    if (changed) { append_knowledge_refs(p, d); undo_stack_.push_back(snapshot); redo_stack_.clear(); }
    return complete(CommandOutcome::Succeeded, {}, true, changed, false, true, after,
                    "repair progress committed; project remains unqualified with " +
                        std::to_string(after.blocker_count()) + " blockers");
  }

  std::string hash_after = project_content_hash(p);
  bool changed = hash_after != rec.project_hash_before;
  if (changed) { append_knowledge_refs(p, d); undo_stack_.push_back(std::move(snapshot)); redo_stack_.clear(); }
  return complete(CommandOutcome::Succeeded, {}, true, changed, false, false, after,
                  changed ? "transaction committed" : "command completed with no state change");
}

Error CommandLayer::execute(Project& p, const std::string& name, const std::string& params_json) {
  CommandRequest req;
  req.command = name;
  req.params_json = params_json;
  req.actor = {"local_user", ActorKind::Human, PermissionLevel::Admin, ""};
  return execute_request(p, req).error;
}

Error CommandLayer::preflight_request(const Project& p, const CommandRequest& request) const {
  auto it = commands_.find(request.command);
  if (it == commands_.end())
    return {ErrorCode::InvalidArgument, "unregistered command: " + request.command};
  const CommandDescriptor& d = it->second.descriptor;
  if (request.actor.id.empty())
    return {ErrorCode::InvalidArgument, "actor id is required"};
  json parsed = json::parse(request.params_json, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object())
    return {ErrorCode::SchemaViolation, "params must be a JSON object"};
  Error schema_err = validate_params(d, parsed);
  if (!schema_err.ok()) return schema_err;
  if (static_cast<int>(request.actor.permission) < static_cast<int>(d.minimum_permission))
    return {ErrorCode::PermissionDenied, "actor permission " + std::string(to_string(request.actor.permission)) +
                                      " below required " + to_string(d.minimum_permission) + " for " + d.id};
  if (d.precondition_fn) {
    try {
      Error pre = d.precondition_fn(p, parsed.dump());
      if (!pre.ok()) return pre;
    } catch (const std::exception& ex) {
      return {ErrorCode::InternalError, std::string("precondition threw: ") + ex.what()};
    }
  }
  return {};
}

CommandResult CommandLayer::record_event(Project& p, AuditRecord rec) {
  CommandResult early;
  std::string chain_err;
  if (!verify_audit_chain(&chain_err)) {
    early.error = {ErrorCode::AuditIntegrityFailed, chain_err};
    early.outcome = CommandOutcome::Rejected;
    early.message = chain_err;
    return early;
  }
  if (rec.params_json.empty()) rec.params_json = "{}";
  json parsed = json::parse(rec.params_json, nullptr, false);
  if (!parsed.is_discarded()) rec.params_json = parsed.dump();
  rec.params_sha256 = sha256_hex(rec.params_json);
  rec.project_hash_before = project_content_hash(p);
  if (rec.result.empty()) {
    rec.result = rec.outcome == CommandOutcome::Succeeded ? "ok"
                 : rec.outcome == CommandOutcome::Rejected ? "rejected: " + rec.message
                 : rec.outcome == CommandOutcome::Failed ? "error: " + rec.message
                 : "not_executed: " + rec.message;
  }
  ValidationReport current = validate_project(p);
  CommandResult res = finish(p, rec, current, current);
  if (rec.outcome == CommandOutcome::Rejected || rec.outcome == CommandOutcome::Failed)
    res.error = {rec.error_code == "permission_denied" ? ErrorCode::PermissionDenied
                 : rec.error_code == "schema_violation" ? ErrorCode::SchemaViolation
                 : rec.error_code == "validation_failed" ? ErrorCode::ValidationFailed
                 : ErrorCode::InvalidArgument, rec.message};
  return res;
}

void CommandLayer::truncate_undo(size_t depth) {
  if (undo_stack_.size() > depth) undo_stack_.resize(depth);
  redo_stack_.clear();
}

CommandResult CommandLayer::undo_request(Project& p, const ActorContext& actor, const std::string& request_id) {
  AuditRecord rec;
  rec.request_id = request_id;
  rec.actor_id = actor.id;
  rec.actor_kind = to_string(actor.kind);
  rec.actor_permission = to_string(actor.permission);
  rec.command = "undo";
  rec.command_version = "1.0.0";
  rec.target = "project";
  rec.params_json = "{}";
  rec.params_sha256 = sha256_hex(rec.params_json);
  rec.project_hash_before = project_content_hash(p);
  ValidationReport before = validate_project(p);
  auto complete = [&](CommandOutcome outcome, Error e, bool executed, bool committed, const ValidationReport& after,
                      const std::string& message) {
    rec.outcome = outcome;
    rec.executed = executed;
    rec.committed = committed;
    rec.error_code = e.ok() ? "" : to_string(e.code);
    rec.message = message;
    rec.result = outcome == CommandOutcome::Succeeded ? "ok" : "rejected: " + e.message;
    CommandResult res = finish(p, rec, before, after);
    res.error = e;
    return res;
  };
  if (actor.id.empty())
    return complete(CommandOutcome::Rejected, {ErrorCode::InvalidArgument, "actor id is required"}, false, false, before, "initiator is not identified");
  if (static_cast<int>(actor.permission) < static_cast<int>(PermissionLevel::Edit))
    return complete(CommandOutcome::Rejected, {ErrorCode::PermissionDenied, "undo requires edit permission"}, false, false, before, "permission check failed");
  if (undo_stack_.empty())
    return complete(CommandOutcome::Rejected, {ErrorCode::InvalidArgument, "nothing to undo"}, false, false, before, "undo stack is empty");
  redo_stack_.push_back(p);
  p = undo_stack_.back();
  undo_stack_.pop_back();
  return complete(CommandOutcome::Succeeded, {}, true, true, validate_project(p), "undo committed");
}

CommandResult CommandLayer::redo_request(Project& p, const ActorContext& actor, const std::string& request_id) {
  AuditRecord rec;
  rec.request_id = request_id;
  rec.actor_id = actor.id;
  rec.actor_kind = to_string(actor.kind);
  rec.actor_permission = to_string(actor.permission);
  rec.command = "redo";
  rec.command_version = "1.0.0";
  rec.target = "project";
  rec.params_json = "{}";
  rec.params_sha256 = sha256_hex(rec.params_json);
  rec.project_hash_before = project_content_hash(p);
  ValidationReport before = validate_project(p);
  auto complete = [&](CommandOutcome outcome, Error e, bool executed, bool committed, const ValidationReport& after,
                      const std::string& message) {
    rec.outcome = outcome;
    rec.executed = executed;
    rec.committed = committed;
    rec.error_code = e.ok() ? "" : to_string(e.code);
    rec.message = message;
    rec.result = outcome == CommandOutcome::Succeeded ? "ok" : "rejected: " + e.message;
    CommandResult res = finish(p, rec, before, after);
    res.error = e;
    return res;
  };
  if (actor.id.empty())
    return complete(CommandOutcome::Rejected, {ErrorCode::InvalidArgument, "actor id is required"}, false, false, before, "initiator is not identified");
  if (static_cast<int>(actor.permission) < static_cast<int>(PermissionLevel::Edit))
    return complete(CommandOutcome::Rejected, {ErrorCode::PermissionDenied, "redo requires edit permission"}, false, false, before, "permission check failed");
  if (redo_stack_.empty())
    return complete(CommandOutcome::Rejected, {ErrorCode::InvalidArgument, "nothing to redo"}, false, false, before, "redo stack is empty");
  undo_stack_.push_back(p);
  p = redo_stack_.back();
  redo_stack_.pop_back();
  return complete(CommandOutcome::Succeeded, {}, true, true, validate_project(p), "redo committed");
}

Error CommandLayer::undo(Project& p) {
  return undo_request(p, {"local_user", ActorKind::Human, PermissionLevel::Admin, ""}).error;
}
Error CommandLayer::redo(Project& p) {
  return redo_request(p, {"local_user", ActorKind::Human, PermissionLevel::Admin, ""}).error;
}

}  // namespace wmf
