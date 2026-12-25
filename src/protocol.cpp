// WEFT MODEL FORGE — unified Lab protocol foundation (P2-01).
// See include/wmf/protocol.hpp and docs/design/P2_01_PROTOCOL_FOUNDATION.md.
#include "wmf/protocol.hpp"
#include "wmf/gltf_io.hpp"
#include "wmf/hash.hpp"
#include "wmf/project_io.hpp"
#include "wmf/validation.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace wmf::protocol {
namespace {
using nlohmann::json;
namespace fs = std::filesystem;

// ---------- small utilities ----------
std::string pad_num(long long v, size_t width) {
  std::string s = std::to_string(v);
  if (s.size() < width) s = std::string(width - s.size(), '0') + s;
  return s;
}
std::string iso_utc(int64_t unix_s) {
  std::time_t t = static_cast<std::time_t>(unix_s);
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  return pad_num(tm.tm_year + 1900, 4) + "-" + pad_num(tm.tm_mon + 1, 2) + "-" + pad_num(tm.tm_mday, 2) +
         "T" + pad_num(tm.tm_hour, 2) + ":" + pad_num(tm.tm_min, 2) + ":" + pad_num(tm.tm_sec, 2) + "Z";
}
int64_t system_now_unix() {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
std::atomic<uint64_t> g_uuid_counter{0};
std::string make_uuid(const std::string& seed) {
  uint64_t n = ++g_uuid_counter;
  std::string h = sha256_hex(seed + "|" + std::to_string(current_pid()) + "|" + std::to_string(system_now_unix()) +
                             "|" + std::to_string(n));
  // Format as UUID v4-shaped string from hash bytes.
  return h.substr(0, 8) + "-" + h.substr(8, 4) + "-4" + h.substr(13, 3) + "-a" + h.substr(17, 3) + "-" +
         h.substr(20, 12);
}
std::string canonical_json(const json& j) { return j.dump(); }  // nlohmann objects are key-sorted

bool read_text_file(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}
bool write_text_atomic(const std::string& path, const std::string& text) {
  fs::path target(path);
  std::error_code ec;
  if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec);
  fs::path tmp = target;
  tmp += ".tmp-" + std::to_string(current_pid());
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << text;
    f.flush();
    if (!f) return false;
  }
  fs::rename(tmp, target, ec);
  if (ec) { fs::remove(tmp, ec); return false; }
  return true;
}
std::string canonical_path_str(const std::string& path) {
  std::error_code ec;
  fs::path p = fs::weakly_canonical(fs::absolute(fs::path(path), ec), ec);
  return p.generic_string();
}
std::string project_id_for_path(const std::string& canonical_path) { return sha256_hex(canonical_path); }

PermissionLevel parse_permission(const std::string& s, PermissionLevel fallback) {
  if (s == "read_only") return PermissionLevel::ReadOnly;
  if (s == "edit") return PermissionLevel::Edit;
  if (s == "admin") return PermissionLevel::Admin;
  return fallback;
}
ActorKind parse_actor_kind(const std::string& s) {
  if (s == "ai") return ActorKind::Ai;
  if (s == "engine") return ActorKind::Engine;
  if (s == "system") return ActorKind::System;
  return ActorKind::Human;
}
bool valid_actor_kind(const std::string& s) {
  return s == "human" || s == "ai" || s == "engine" || s == "system";
}

// Cross-process single-writer lock, byte-compatible with
// apps/common/audit_lock.hpp (same lockdir + owner.txt format) so the
// protocol server, wmf-cli and wmf-mcp exclude each other.
class ProjectWriteLock {
 public:
  explicit ProjectWriteLock(std::string audit_path) : dir_(audit_path + ".lockdir") {}
  ~ProjectWriteLock() { release(); }
  ProjectWriteLock(const ProjectWriteLock&) = delete;
  ProjectWriteLock& operator=(const ProjectWriteLock&) = delete;

  bool acquire(int timeout_ms = 2000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::error_code ec;
    while (true) {
      if (fs::create_directory(dir_, ec)) {
        token_ = std::to_string(current_pid()) + "-" +
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        std::ofstream f(dir_ / "owner.txt", std::ios::binary | std::ios::trunc);
        if (!f) { fs::remove_all(dir_, ec); return false; }
        f << "pid=" << current_pid() << "\ntoken=" << token_ << "\nacquired_unix=" << system_now_unix() << "\n";
        f.flush();
        if (!f) { fs::remove_all(dir_, ec); return false; }
        held_ = true;
        return true;
      }
      if (try_break_stale()) continue;
      if (std::chrono::steady_clock::now() >= deadline) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  void release() {
    if (!held_) return;
    held_ = false;
    std::error_code ec;
    if (read_owner_field(dir_, "token") == token_) fs::remove_all(dir_, ec);
  }
  bool held() const { return held_; }
  static std::string read_owner_field(const fs::path& dir, const std::string& key) {
    std::ifstream f(dir / "owner.txt", std::ios::binary);
    if (!f) return {};
    std::string line, prefix = key + "=";
    while (std::getline(f, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.rfind(prefix, 0) == 0) return line.substr(prefix.size());
    }
    return {};
  }
  std::string holder_description() const {
    std::string pid = read_owner_field(dir_, "pid");
    return pid.empty() ? std::string("unknown holder") : "pid " + pid;
  }

 private:
  fs::path dir_;
  bool held_ = false;
  std::string token_;
  bool try_break_stale() {
    std::error_code ec;
    if (!fs::exists(dir_, ec)) return true;
    std::string pid_s = read_owner_field(dir_, "pid");
    bool stale = false;
    if (!pid_s.empty()) {
      try { stale = !process_alive(std::stoll(pid_s)); } catch (...) { stale = false; }
    } else {
      auto mtime = fs::last_write_time(dir_, ec);
      if (!ec) stale = (fs::file_time_type::clock::now() - mtime) > std::chrono::seconds(30);
    }
    if (!stale) return false;
    fs::path trash = dir_;
    trash += ".stale." + std::to_string(current_pid()) + "-" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    fs::rename(dir_, trash, ec);
    if (ec) return false;
    fs::remove_all(trash, ec);
    return true;
  }
};

struct ProtoError {
  std::string code{};
  std::string message{};
  bool retryable = false;
  json details = json::object();
  bool has_audit_ref = false;
  uint64_t audit_seq = 0;
  std::string audit_chain_head{};
};

json error_json(const ProtoError& e) {
  json j = {{"code", e.code}, {"message", e.message}, {"retryable", e.retryable}};
  if (!e.details.empty()) j["details"] = e.details;
  if (e.has_audit_ref) j["audit_ref"] = {{"seq", e.audit_seq}, {"chain_head", e.audit_chain_head}};
  return j;
}

// Strict params whitelist validation (protocol params layer; ADR-0007).
struct ParamSpec {
  std::map<std::string, std::string> fields;  // name -> type tag
  std::set<std::string> required;
};
bool check_params(const json& params, const ParamSpec& spec, ProtoError& err) {
  if (!params.is_object()) {
    err = {"schema_violation", "params must be a JSON object", false, {}};
    return false;
  }
  for (const auto& r : spec.required)
    if (!params.contains(r)) {
      err = {"schema_violation", "missing required field: " + r, false, {{"field_path", "params." + r}}};
      return false;
    }
  for (auto& [k, v] : params.items()) {
    auto it = spec.fields.find(k);
    if (it == spec.fields.end()) {
      err = {"schema_violation", "unknown field: " + k, false, {{"field_path", "params." + k}}};
      return false;
    }
    const std::string& t = it->second;
    bool ok = t == "any" || (t == "string" && v.is_string()) || (t == "boolean" && v.is_boolean()) ||
              (t == "object" && v.is_object()) || (t == "array" && v.is_array()) ||
              (t == "integer" && v.is_number_integer()) || (t == "number" && v.is_number());
    if (!ok) {
      err = {"schema_violation", "field " + k + " must be " + t, false, {{"field_path", "params." + k}}};
      return false;
    }
  }
  return true;
}

std::string map_error_code(ErrorCode c) {
  switch (c) {
    case ErrorCode::ValidationFailed: return "validation_blocked";
    case ErrorCode::LicenseBlocked: return "license_blocked";
    case ErrorCode::PermissionDenied: return "permission_denied";
    case ErrorCode::SchemaViolation: return "schema_violation";
    case ErrorCode::CorruptData: return "asset_corrupt";
    case ErrorCode::NotFound: return "asset_not_found";
    case ErrorCode::InvalidArgument: return "precondition_failed";
    case ErrorCode::UnsupportedExtension: return "precondition_failed";
    default: return "internal_error";
  }
}

}  // namespace

// ---------- public helpers ----------
bool parse_semver(const std::string& text, SemVer& out) {
  int parts[3] = {-1, -1, -1};
  size_t start = 0;
  for (int i = 0; i < 3; ++i) {
    size_t dot = (i < 2) ? text.find('.', start) : std::string::npos;
    std::string piece = text.substr(start, dot == std::string::npos ? dot : dot - start);
    if (piece.empty() || piece.size() > 9) return false;
    for (char ch : piece)
      if (ch < '0' || ch > '9') return false;
    parts[i] = std::stoi(piece);
    if (i < 2) {
      if (dot == std::string::npos) return false;
      start = dot + 1;
    }
  }
  out = {parts[0], parts[1], parts[2]};
  return true;
}
int compare_semver(const SemVer& a, const SemVer& b) {
  if (a.major != b.major) return a.major < b.major ? -1 : 1;
  if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
  if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
  return 0;
}
bool negotiate_version(const std::string& cmin, const std::string& cmax, const std::string& smin,
                       const std::string& smax, std::string& out) {
  SemVer a, b, c, d;
  if (!parse_semver(cmin, a) || !parse_semver(cmax, b) || !parse_semver(smin, c) || !parse_semver(smax, d))
    return false;
  SemVer lo = compare_semver(a, c) >= 0 ? a : c;
  SemVer hi = compare_semver(b, d) <= 0 ? b : d;
  if (compare_semver(lo, hi) > 0) return false;
  out = std::to_string(hi.major) + "." + std::to_string(hi.minor) + "." + std::to_string(hi.patch);
  return true;
}
bool parse_capability(const std::string& text, Capability& out) {
  if (text.empty()) return false;
  std::string name = text;
  int version = 1;
  auto at = text.find('@');
  if (at != std::string::npos) {
    name = text.substr(0, at);
    std::string vs = text.substr(at + 1);
    if (vs.empty()) return false;
    for (char ch : vs) if (ch < '0' || ch > '9') return false;
    version = std::stoi(vs);
    if (version < 1) return false;
  }
  if (name.empty() || name.front() < 'a' || name.front() > 'z') return false;
  for (char ch : name)
    if (!((ch >= 'a' && ch <= 'z') || ch == '.' || ch == '_')) return false;
  out = {name, version};
  return true;
}
std::string capability_string(const Capability& c) { return c.name + "@" + std::to_string(c.version); }
std::vector<Capability> server_capabilities() {
  return {{"lab.capabilities", 1}, {"project.lifecycle", 1}, {"project.query", 1}, {"task.plan", 1},
          {"task.execute", 1},     {"task.query", 1},        {"task.cancel", 1},   {"command.execute", 1},
          {"asset.validate", 1},   {"asset.export.glb", 1},  {"asset.import.glb", 1}, {"asset.query", 1},
          {"audit.query", 1},      {"event.progress", 1},    {"event.asset_changed", 1}};
}

int64_t current_pid() {
#ifdef _WIN32
  return int64_t(GetCurrentProcessId());
#else
  return int64_t(getpid());
#endif
}
bool process_alive(int64_t pid) {
  if (pid <= 0) return false;
#ifdef _WIN32
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
  if (!h) return false;
  DWORD code = 0;
  bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
  CloseHandle(h);
  return alive;
#else
  if (kill(pid_t(pid), 0) == 0) return true;
  return errno == EPERM;
#endif
}

namespace {
std::string env_var(const char* name) {
#ifdef _WIN32
  char* buf = nullptr;
  size_t len = 0;
  if (_dupenv_s(&buf, &len, name) != 0 || !buf) return {};
  std::string value(buf);
  std::free(buf);
  return value;
#else
  const char* v = std::getenv(name);
  return v ? v : "";
#endif
}
}  // namespace

std::string default_registry_dir() {
#ifdef _WIN32
  std::string base = env_var("LOCALAPPDATA");
  return (base.empty() ? std::string(".") : base) + "/weftforge/labs";
#else
  std::string home = env_var("HOME");
  return (home.empty() ? std::string(".") : home) + "/.local/share/weftforge/labs";
#endif
}
std::string default_runtime_dir() {
#ifdef _WIN32
  std::string base = env_var("LOCALAPPDATA");
  return (base.empty() ? std::string(".") : base) + "/weftforge/run";
#else
  std::string xdg = env_var("XDG_RUNTIME_DIR");
  if (!xdg.empty()) return xdg + "/weft-model-forge";
  return "/tmp/weft-model-forge-" + std::to_string(current_pid());
#endif
}

namespace {
bool path_is_safe_absolute(const std::string& p) {
  fs::path fp(p);
  if (!fp.is_absolute()) return false;
  for (const auto& part : fp)
    if (part == "..") return false;
  return true;
}
bool validate_registration(const json& j, std::string& reason) {
  if (!j.is_object()) { reason = "entry is not a JSON object"; return false; }
  for (const char* f : {"registration_version", "lab_id", "name", "version", "entrypoint", "protocol_min",
                        "protocol_max", "capabilities"})
    if (!j.contains(f)) { reason = std::string("missing required field: ") + f; return false; }
  SemVer v;
  if (!parse_semver(j.value("protocol_min", ""), v) || !parse_semver(j.value("protocol_max", ""), v)) {
    reason = "protocol range unparseable";
    return false;
  }
  if (!j["entrypoint"].is_object() || !j["entrypoint"].contains("protocol_executable")) {
    reason = "entrypoint.protocol_executable missing";
    return false;
  }
  return true;
}
}  // namespace

bool write_registration(const std::string& registry_dir, const std::string& entry_json, std::string* error) {
  json j = json::parse(entry_json, nullptr, false);
  if (j.is_discarded()) { if (error) *error = "registration entry is not valid JSON"; return false; }
  std::string reason;
  if (!validate_registration(j, reason)) { if (error) *error = reason; return false; }
  std::string lab_id = j.value("lab_id", "");
  if (lab_id.empty() || lab_id.find('/') != std::string::npos || lab_id.find('\\') != std::string::npos ||
      lab_id.find("..") != std::string::npos) {
    if (error) *error = "lab_id is not a safe registry key";
    return false;
  }
  std::string path = (fs::path(registry_dir) / (lab_id + ".json")).generic_string();
  if (!write_text_atomic(path, j.dump(2))) { if (error) *error = "cannot write registration file"; return false; }
  return true;
}

std::vector<RegistrationEntry> discover_labs(const std::string& registry_dir, const std::string& client_min,
                                             const std::string& client_max) {
  std::vector<RegistrationEntry> out;
  std::error_code ec;
  if (!fs::is_directory(registry_dir, ec)) return out;
  for (const auto& de : fs::directory_iterator(registry_dir, ec)) {
    if (!de.is_regular_file(ec) || de.path().extension() != ".json") continue;
    RegistrationEntry e;
    std::string text;
    if (!read_text_file(de.path().generic_string(), text)) continue;
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded()) {
      e.lab_id = de.path().stem().generic_string();
      e.state = "broken";
      e.reason = "entry is not valid JSON";
      out.push_back(e);
      continue;
    }
    e.lab_id = j.value("lab_id", de.path().stem().generic_string());
    e.entry_json = j.dump();
    std::string reason;
    if (!validate_registration(j, reason)) {
      e.state = "broken";
      e.reason = reason;
      out.push_back(e);
      continue;
    }
    std::string exe = j["entrypoint"].value("protocol_executable", "");
    if (!path_is_safe_absolute(exe)) {
      e.state = "broken";
      e.reason = "path_safety: protocol_executable must be an absolute path without .. components";
      out.push_back(e);
      continue;
    }
    if (j.contains("install_path") && !path_is_safe_absolute(j.value("install_path", ""))) {
      e.state = "broken";
      e.reason = "path_safety: install_path must be an absolute path without .. components";
      out.push_back(e);
      continue;
    }
    if (!fs::is_regular_file(exe, ec)) {
      e.state = "broken";
      e.reason = "executable_missing: " + exe;
      out.push_back(e);
      continue;
    }
    std::string negotiated;
    if (!negotiate_version(client_min, client_max, j.value("protocol_min", ""), j.value("protocol_max", ""),
                           negotiated)) {
      e.state = "incompatible";
      e.reason = "protocol range [" + j.value("protocol_min", "") + ", " + j.value("protocol_max", "") +
                 "] has no intersection with client [" + client_min + ", " + client_max + "]";
      out.push_back(e);
      continue;
    }
    e.state = "available";
    e.reason = "negotiated protocol " + negotiated;
    out.push_back(e);
  }
  std::sort(out.begin(), out.end(), [](const RegistrationEntry& a, const RegistrationEntry& b) {
    return a.lab_id < b.lab_id;
  });
  return out;
}

std::vector<EndpointInfo> discover_endpoints(const std::string& runtime_dir, bool cleanup_stale) {
  std::vector<EndpointInfo> out;
  std::error_code ec;
  if (!fs::is_directory(runtime_dir, ec)) return out;
  for (const auto& de : fs::directory_iterator(runtime_dir, ec)) {
    std::string name = de.path().filename().generic_string();
    if (name.rfind("endpoint-", 0) != 0 || de.path().extension() != ".json") continue;
    std::string text;
    if (!read_text_file(de.path().generic_string(), text)) continue;
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
      if (cleanup_stale) fs::remove(de.path(), ec);
      continue;
    }
    EndpointInfo info;
    info.endpoint_path = j.value("endpoint", "");
    info.transport = j.value("transport", "socket");
    info.pid = j.value("pid", int64_t{0});
    info.token = j.value("token", "");
    info.protocol_min = j.value("protocol_min", "");
    info.protocol_max = j.value("protocol_max", "");
    info.file_path = de.path().generic_string();
    if (!process_alive(info.pid)) {
      if (cleanup_stale) fs::remove(de.path(), ec);
      continue;
    }
    out.push_back(info);
  }
  return out;
}

// ---------- server implementation ----------
namespace {

struct Session {
  std::string session_id;
  std::string actor_id;
  std::string actor_kind = "human";
  PermissionLevel ceiling = PermissionLevel::Edit;
  std::string negotiated_version = kProtocolVersion;
  std::map<std::string, int> capabilities;  // effective name -> version
  std::string transport;
  int64_t last_activity_unix = 0;
  std::string bound_project_path;
  bool write_binding = false;
  std::set<std::string> subscriptions;
  std::deque<std::string> events;
};

struct TaskRecord {
  std::string task_id, plan_id, ai_request_id;
  std::string actor_id, actor_kind = "ai";
  PermissionLevel permission = PermissionLevel::Edit;
  bool explicit_admin = false;
  std::string task_json;  // canonical AiTask document
  std::string state = "accepted";
  json steps = json::array();
  std::vector<int> completed_steps;
  bool cancel_requested = false, rolled_back = false, recovered = false;
  std::string project_hash_before, project_hash_after, simulated_final_hash;
  std::string error_code, error_message;
  int failing_step = -1;
  int64_t created_unix = 0, terminal_unix = 0;
  std::string snapshot_ref;
  std::string idempotency_key;
  bool terminal() const {
    return state == "succeeded" || state == "failed" || state == "rejected" || state == "cancelled" ||
           state == "not_executed";
  }
};

struct IdempotencyRecord {
  std::string scope_actor, scope_project, key, request_hash, method, request_id;
  std::string task_id;
  std::string result_json;
  bool terminal = false;
  int64_t terminal_unix = 0;
};

struct ProtocolAuditRecord {
  uint64_t seq = 0;
  int64_t ts_unix = 0;
  std::string actor_id, actor_kind, event, method, code, message, task_id;
  std::string prev_hash, hash;
};

struct ProjectContext {
  std::string path;  // canonical
  std::string project_id;
  Project project;
  CommandLayer layer;
  bool loaded = false;
  bool write_locked = false;
  std::string write_session_id;
  std::unique_ptr<ProjectWriteLock> lock;
  std::map<std::string, TaskRecord> tasks;
  std::vector<IdempotencyRecord> idempotency;
  std::vector<ProtocolAuditRecord> protocol_audit;
  std::string audit_path() const { return path + ".audit.json"; }
  std::string state_dir() const { return path + ".protocol"; }
  std::string state_path() const { return state_dir() + "/state.json"; }
  std::string snapshot_path(const std::string& task_id) const { return state_dir() + "/snapshots/" + task_id + ".json"; }
};

struct MethodInfo {
  std::string capability;
  PermissionLevel min_permission = PermissionLevel::ReadOnly;
  bool requires_binding = false;
  bool requires_idempotency = false;
  ParamSpec params;
};

const std::map<std::string, MethodInfo>& method_table() {
  static const std::map<std::string, MethodInfo> table = {
      {"lab.capabilities", {"lab.capabilities", PermissionLevel::ReadOnly, false, false, {{}, {}}}},
      {"project.create",
       {"project.lifecycle", PermissionLevel::Edit, false, true,
        {{{"path", "string"}, {"name", "string"}}, {"path"}}}},
      {"project.open",
       {"project.lifecycle", PermissionLevel::ReadOnly, false, false,
        {{{"path", "string"}, {"mode", "string"}}, {"path"}}}},
      {"project.close", {"project.lifecycle", PermissionLevel::ReadOnly, true, false, {{}, {}}}},
      {"project.info", {"project.query", PermissionLevel::ReadOnly, true, false, {{}, {}}}},
      {"task.plan",
       {"task.plan", PermissionLevel::ReadOnly, true, false, {{{"task", "object"}}, {"task"}}}},
      {"task.dry_run",
       {"task.plan", PermissionLevel::Edit, true, false, {{{"task", "object"}}, {"task"}}}},
      {"task.execute",
       {"task.execute", PermissionLevel::Edit, true, true, {{{"task", "object"}}, {"task"}}}},
      {"task.status",
       {"task.query", PermissionLevel::ReadOnly, true, false, {{{"task_id", "string"}}, {"task_id"}}}},
      {"task.cancel",
       {"task.cancel", PermissionLevel::Edit, true, false, {{{"task_id", "string"}}, {"task_id"}}}},
      {"command.execute",
       {"command.execute", PermissionLevel::Edit, true, true,
        {{{"command", "string"},
          {"params", "object"},
          {"permission", "string"},
          {"explicit_admin_authorization", "boolean"},
          {"dry_run", "boolean"}},
         {"command"}}}},
      {"asset.validate", {"asset.validate", PermissionLevel::ReadOnly, true, false, {{}, {}}}},
      {"asset.export",
       {"asset.export.glb", PermissionLevel::Edit, true, true,
        {{{"glb_path", "string"}, {"manifest_path", "string"}, {"test_export", "boolean"}}, {"glb_path"}}}},
      {"asset.import",
       {"asset.import.glb", PermissionLevel::Edit, true, true,
        {{{"glb_path", "string"}, {"expected_content_hash", "string"}}, {"glb_path"}}}},
      {"asset.list", {"asset.query", PermissionLevel::ReadOnly, true, false, {{}, {}}}},
      {"asset.get",
       {"asset.query", PermissionLevel::ReadOnly, true, false, {{{"asset_id", "string"}}, {"asset_id"}}}},
      {"audit.query",
       {"audit.query", PermissionLevel::ReadOnly, true, false,
        {{{"scope", "string"},
          {"request_id", "string"},
          {"task_id", "string"},
          {"actor_id", "string"},
          {"from_seq", "integer"},
          {"limit", "integer"}},
         {}}}},
      {"event.subscribe",
       {"event.progress", PermissionLevel::ReadOnly, false, false, {{{"topics", "array"}}, {"topics"}}}},
  };
  return table;
}

// Protocol task object (params.task for task.plan/dry_run/execute). Shared
// by build_ai_task_json validation and method_schemas_json generation so
// the published schema can never drift from the enforced one (P2-02).
const ParamSpec& task_object_spec() {
  static const ParamSpec spec{{{"task_type", "string"},
                               {"parameters", "object"},
                               {"permission", "string"},
                               {"explicit_admin_authorization", "boolean"},
                               {"knowledge_refs", "array"},
                               {"ai_request_id", "string"}},
                              {"task_type"}};
  return spec;
}

json param_spec_schema(const ParamSpec& spec) {
  json props = json::object();
  for (const auto& [name, type] : spec.fields) {
    if (type == "any") props[name] = json::object();
    else props[name] = {{"type", type}};
  }
  json required = json::array();
  for (const auto& r : spec.required) required.push_back(r);
  return {{"type", "object"}, {"additionalProperties", false}, {"properties", props}, {"required", required}};
}

}  // namespace

std::string method_schemas_json() {
  json task_obj_schema = param_spec_schema(task_object_spec());
  task_obj_schema["properties"]["permission"]["enum"] = json::array({"read_only", "edit", "admin"});
  task_obj_schema["description"] =
      "Protocol task object. `parameters` is validated per task_type by the C6 planner against ai_task_schema.";

  json methods = json::array();
  {
    json hello_props = json::object();
    for (const auto& [name, type] :
         std::vector<std::pair<std::string, std::string>>{{"product", "string"},
                                                          {"product_version", "string"},
                                                          {"protocol_min", "string"},
                                                          {"protocol_max", "string"},
                                                          {"capabilities", "array"},
                                                          {"platform", "object"},
                                                          {"session_permission_ceiling", "string"},
                                                          {"connection_token", "string"}})
      hello_props[name] = {{"type", type}};
    methods.push_back(
        {{"method", "protocol.hello"},
         {"capability", ""},
         {"min_permission", "read_only"},
         {"requires_binding", false},
         {"requires_idempotency", false},
         {"params_schema",
          {{"type", "object"},
           {"additionalProperties", false},
           {"properties", hello_props},
           {"required", json::array({"protocol_min", "protocol_max", "capabilities"})}}}});
  }
  for (const auto& [name, mi] : method_table()) {
    json schema = param_spec_schema(mi.params);
    if (schema["properties"].contains("task")) schema["properties"]["task"] = task_obj_schema;
    methods.push_back({{"method", name},
                       {"capability", mi.capability},
                       {"min_permission", to_string(mi.min_permission)},
                       {"requires_binding", mi.requires_binding},
                       {"requires_idempotency", mi.requires_idempotency},
                       {"params_schema", schema}});
  }

  CommandLayer registry;
  json doc;
  doc["format"] = "wmf.method_schemas.v1";
  doc["evidence_scope"] = "mock_engine";
  doc["protocol"] = {{"name", kProtocolName},
                     {"version", kProtocolVersion},
                     {"min", kProtocolMinVersion},
                     {"max", kProtocolMaxVersion}};
  doc["methods"] = methods;
  doc["ai_task_schema"] = json::parse(AiAccess::task_schema_json());
  doc["commands"] = json::parse(registry.registry_json());
  doc["error_codes"] = json::array({"asset_corrupt", "asset_not_found", "capability_not_negotiated",
                                     "idempotency_conflict", "incompatible_protocol", "internal_error",
                                     "license_blocked", "permission_denied", "precondition_failed",
                                     "project_locked", "project_not_found", "schema_violation", "task_cancelled",
                                     "task_not_found", "unknown_method", "validation_blocked"});
  doc["adapter_error_codes"] = json::array({"session_error", "task_timeout", "transport_error"});
  return doc.dump(2) + "\n";
}

struct ProtocolServer::Impl {
  ServerConfig cfg;
  std::string token;
  std::mutex mu;
  std::condition_variable cv;
  std::map<std::string, Session> sessions;
  std::map<std::string, std::shared_ptr<ProjectContext>> projects;
  std::deque<std::pair<std::string, std::string>> queue;  // (project path, task id)
  std::thread worker;
  bool worker_started = false;
  bool stop = false;
  bool crash = false;
  bool shutdown_requested = false;
  int64_t shutdown_deadline_unix = 0;
  CommandLayer registry_layer;  // describe-only (command registry introspection)
  uint64_t task_counter = 0;

  int64_t now() const { return cfg.now_unix ? cfg.now_unix() : system_now_unix(); }

  // ----- envelope helpers -----
  json base_envelope(const json& req, const std::string& kind) {
    json j;
    j["protocol_version"] = req.value("protocol_version", std::string(kProtocolVersion));
    j["message_id"] = make_uuid(req.value("message_id", std::string()) + kind);
    j["kind"] = kind;
    if (req.contains("message_id")) j["in_reply_to"] = req["message_id"];
    if (req.contains("session_id")) j["session_id"] = req["session_id"];
    if (req.contains("request_id")) j["request_id"] = req["request_id"];
    j["sent_at"] = iso_utc(now());
    return j;
  }
  std::string respond_result(const json& req, const json& result) {
    json j = base_envelope(req, "response");
    j["result"] = result;
    return j.dump();
  }
  std::string respond_error(const json& req, const ProtoError& e) {
    json j = base_envelope(req, "response");
    j["error"] = error_json(e);
    return j.dump();
  }

  // ----- protocol audit (hash-chained, separate from project audit) -----
  void protocol_audit(ProjectContext& ctx, const std::string& actor_id, const std::string& actor_kind,
                      const std::string& event, const std::string& method, const std::string& code,
                      const std::string& message, const std::string& task_id = "") {
    ProtocolAuditRecord r;
    r.seq = ctx.protocol_audit.size() + 1;
    r.ts_unix = now();
    r.actor_id = actor_id;
    r.actor_kind = actor_kind;
    r.event = event;
    r.method = method;
    r.code = code;
    r.message = message;
    r.task_id = task_id;
    r.prev_hash = ctx.protocol_audit.empty() ? std::string(64, '0') : ctx.protocol_audit.back().hash;
    json body = {{"seq", r.seq}, {"ts", r.ts_unix}, {"actor_id", r.actor_id}, {"actor_kind", r.actor_kind},
                 {"event", r.event}, {"method", r.method}, {"code", r.code}, {"message", r.message},
                 {"task_id", r.task_id}, {"prev_hash", r.prev_hash}};
    r.hash = sha256_hex(canonical_json(body));
    ctx.protocol_audit.push_back(r);
  }
  // Project-audit event through the C5 record path (hash-chained).
  CommandResult record_audit_event(ProjectContext& ctx, const std::string& actor_id, const std::string& actor_kind,
                                   PermissionLevel permission, const std::string& request_id,
                                   const std::string& plan_id, const std::string& command, CommandOutcome outcome,
                                   bool executed, bool committed, bool rolled_back, const std::string& message,
                                   const std::string& error_code = "", const std::string& params_json = "{}") {
    AuditRecord rec;
    rec.request_id = request_id;
    rec.actor_id = actor_id;
    rec.actor_kind = actor_kind;
    rec.actor_permission = to_string(permission);
    rec.command = command;
    rec.command_version = "1.0.0";
    rec.target = "project";
    rec.params_json = params_json;
    rec.outcome = outcome;
    rec.executed = executed;
    rec.committed = committed;
    rec.rolled_back = rolled_back;
    rec.error_code = error_code;
    rec.message = message;
    rec.plan_id = plan_id;
    rec.plan_step = -1;
    return ctx.layer.record_event(ctx.project, rec);
  }
  bool verify_protocol_audit(const ProjectContext& ctx) const {
    std::string prev(64, '0');
    for (const auto& r : ctx.protocol_audit) {
      if (r.prev_hash != prev) return false;
      json body = {{"seq", r.seq}, {"ts", r.ts_unix}, {"actor_id", r.actor_id}, {"actor_kind", r.actor_kind},
                   {"event", r.event}, {"method", r.method}, {"code", r.code}, {"message", r.message},
                   {"task_id", r.task_id}, {"prev_hash", r.prev_hash}};
      if (sha256_hex(canonical_json(body)) != r.hash) return false;
      prev = r.hash;
    }
    return true;
  }

  // ----- persistence -----
  bool persist_project(ProjectContext& ctx) {
    Error e = project_save(ctx.project, ctx.path);
    if (!e.ok()) return false;
    return write_text_atomic(ctx.audit_path(), ctx.layer.audit_json());
  }
  bool persist_audit_only(ProjectContext& ctx) { return write_text_atomic(ctx.audit_path(), ctx.layer.audit_json()); }

  json task_to_state_json(const TaskRecord& t) const {
    json j;
    j["task_id"] = t.task_id;
    j["plan_id"] = t.plan_id;
    j["ai_request_id"] = t.ai_request_id;
    j["actor_id"] = t.actor_id;
    j["actor_kind"] = t.actor_kind;
    j["permission"] = to_string(t.permission);
    j["explicit_admin"] = t.explicit_admin;
    j["task_json"] = t.task_json;
    j["state"] = t.state;
    j["steps"] = t.steps;
    j["completed_steps"] = t.completed_steps;
    j["cancel_requested"] = t.cancel_requested;
    j["rolled_back"] = t.rolled_back;
    j["recovered"] = t.recovered;
    j["project_hash_before"] = t.project_hash_before;
    j["project_hash_after"] = t.project_hash_after;
    j["simulated_final_hash"] = t.simulated_final_hash;
    j["error_code"] = t.error_code;
    j["error_message"] = t.error_message;
    j["failing_step"] = t.failing_step;
    j["created_unix"] = t.created_unix;
    j["terminal_unix"] = t.terminal_unix;
    j["snapshot_ref"] = t.snapshot_ref;
    j["idempotency_key"] = t.idempotency_key;
    return j;
  }
  bool persist_state(ProjectContext& ctx) {
    json j;
    j["format"] = "wmf.protocol_state.v1";
    j["project_id"] = ctx.project_id;
    j["project_path"] = ctx.path;
    j["tasks"] = json::array();
    for (const auto& [id, t] : ctx.tasks) j["tasks"].push_back(task_to_state_json(t));
    j["idempotency"] = json::array();
    for (const auto& r : ctx.idempotency)
      j["idempotency"].push_back({{"scope_actor", r.scope_actor}, {"scope_project", r.scope_project},
                                  {"key", r.key}, {"request_hash", r.request_hash}, {"method", r.method},
                                  {"request_id", r.request_id}, {"task_id", r.task_id},
                                  {"result_json", r.result_json}, {"terminal", r.terminal},
                                  {"terminal_unix", r.terminal_unix}});
    j["protocol_audit"] = json::array();
    for (const auto& r : ctx.protocol_audit)
      j["protocol_audit"].push_back({{"seq", r.seq}, {"ts", r.ts_unix}, {"actor_id", r.actor_id},
                                     {"actor_kind", r.actor_kind}, {"event", r.event}, {"method", r.method},
                                     {"code", r.code}, {"message", r.message}, {"task_id", r.task_id},
                                     {"prev_hash", r.prev_hash}, {"hash", r.hash}});
    return write_text_atomic(ctx.state_path(), j.dump());
  }
  bool load_state(ProjectContext& ctx, std::string& err) {
    std::string text;
    if (!read_text_file(ctx.state_path(), text)) return true;  // no state yet is fine
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object() || j.value("format", "") != "wmf.protocol_state.v1") {
      err = "protocol state file is corrupt";
      return false;
    }
    ctx.tasks.clear();
    for (const auto& tj : j.value("tasks", json::array())) {
      TaskRecord t;
      t.task_id = tj.value("task_id", "");
      t.plan_id = tj.value("plan_id", "");
      t.ai_request_id = tj.value("ai_request_id", "");
      t.actor_id = tj.value("actor_id", "");
      t.actor_kind = tj.value("actor_kind", "ai");
      t.permission = parse_permission(tj.value("permission", "edit"), PermissionLevel::Edit);
      t.explicit_admin = tj.value("explicit_admin", false);
      t.task_json = tj.value("task_json", "");
      t.state = tj.value("state", "accepted");
      t.steps = tj.value("steps", json::array());
      for (const auto& s : tj.value("completed_steps", json::array())) t.completed_steps.push_back(s.get<int>());
      t.cancel_requested = tj.value("cancel_requested", false);
      t.rolled_back = tj.value("rolled_back", false);
      t.recovered = tj.value("recovered", false);
      t.project_hash_before = tj.value("project_hash_before", "");
      t.project_hash_after = tj.value("project_hash_after", "");
      t.simulated_final_hash = tj.value("simulated_final_hash", "");
      t.error_code = tj.value("error_code", "");
      t.error_message = tj.value("error_message", "");
      t.failing_step = tj.value("failing_step", -1);
      t.created_unix = tj.value("created_unix", int64_t{0});
      t.terminal_unix = tj.value("terminal_unix", int64_t{0});
      t.snapshot_ref = tj.value("snapshot_ref", "");
      t.idempotency_key = tj.value("idempotency_key", "");
      if (!t.task_id.empty()) ctx.tasks[t.task_id] = t;
    }
    ctx.idempotency.clear();
    for (const auto& rj : j.value("idempotency", json::array())) {
      IdempotencyRecord r;
      r.scope_actor = rj.value("scope_actor", "");
      r.scope_project = rj.value("scope_project", "");
      r.key = rj.value("key", "");
      r.request_hash = rj.value("request_hash", "");
      r.method = rj.value("method", "");
      r.request_id = rj.value("request_id", "");
      r.task_id = rj.value("task_id", "");
      r.result_json = rj.value("result_json", "");
      r.terminal = rj.value("terminal", false);
      r.terminal_unix = rj.value("terminal_unix", int64_t{0});
      ctx.idempotency.push_back(r);
    }
    ctx.protocol_audit.clear();
    for (const auto& aj : j.value("protocol_audit", json::array())) {
      ProtocolAuditRecord r;
      r.seq = aj.value("seq", uint64_t{0});
      r.ts_unix = aj.value("ts", int64_t{0});
      r.actor_id = aj.value("actor_id", "");
      r.actor_kind = aj.value("actor_kind", "");
      r.event = aj.value("event", "");
      r.method = aj.value("method", "");
      r.code = aj.value("code", "");
      r.message = aj.value("message", "");
      r.task_id = aj.value("task_id", "");
      r.prev_hash = aj.value("prev_hash", "");
      r.hash = aj.value("hash", "");
      ctx.protocol_audit.push_back(r);
    }
    if (!verify_protocol_audit(ctx)) {
      err = "protocol audit chain verification failed";
      return false;
    }
    return true;
  }

  // ----- idempotency -----
  void prune_idempotency(ProjectContext& ctx) {
    int64_t cutoff = now() - int64_t(kIdempotencyRetentionDays) * 86400;
    ctx.idempotency.erase(std::remove_if(ctx.idempotency.begin(), ctx.idempotency.end(),
                                         [&](const IdempotencyRecord& r) {
                                           return r.terminal && r.terminal_unix > 0 && r.terminal_unix < cutoff;
                                         }),
                          ctx.idempotency.end());
  }
  IdempotencyRecord* find_idempotency(ProjectContext& ctx, const std::string& actor_id, const std::string& key) {
    for (auto& r : ctx.idempotency)
      if (r.scope_actor == actor_id && r.scope_project == ctx.project_id && r.key == key) return &r;
    return nullptr;
  }
  // Returns: 0 = proceed (record created/pending), 1 = replay (result filled), -1 = conflict (error filled).
  int idempotency_begin(ProjectContext& ctx, const std::string& actor_id, const std::string& key,
                        const std::string& method, const std::string& request_id, const std::string& request_hash,
                        json& replay_result, ProtoError& err) {
    IdempotencyRecord* rec = find_idempotency(ctx, actor_id, key);
    if (!rec) {
      IdempotencyRecord r;
      r.scope_actor = actor_id;
      r.scope_project = ctx.project_id;
      r.key = key;
      r.request_hash = request_hash;
      r.method = method;
      r.request_id = request_id;
      ctx.idempotency.push_back(r);
      persist_state(ctx);
      return 0;
    }
    if (rec->request_hash != request_hash) {
      err = {"idempotency_conflict",
             "idempotency key reused with different request content",
             false,
             {{"idempotency_scope", actor_id + "|" + ctx.project_id}, {"original_task_id", rec->task_id}}};
      return -1;
    }
    if (rec->terminal) {
      replay_result = json::parse(rec->result_json, nullptr, false);
      if (replay_result.is_discarded()) replay_result = json::object();
      if (replay_result.contains("error") && !replay_result.contains("task_id")) {
        // Replay of a stored synchronous failure returns the same error,
        // not a success. (Task-status results carry task_id and an error
        // field describing the task outcome; those replay as results.)
        json e = replay_result["error"];
        err = {e.value("code", "internal_error"), e.value("message", ""), e.value("retryable", false),
               e.value("details", json::object())};
        err.details["deduplicated"] = true;
        return 2;
      }
      replay_result["deduplicated"] = true;
      return 1;
    }
    // Pending: task still in flight (or crashed sync op not yet recovered).
    if (!rec->task_id.empty()) {
      auto it = ctx.tasks.find(rec->task_id);
      if (it != ctx.tasks.end()) {
        replay_result = task_status_json(ctx, it->second);
        replay_result["deduplicated"] = true;
        return 1;
      }
    }
    err = {"precondition_failed", "an identical request is still in flight", true, {}};
    return -1;
  }
  void idempotency_finish(ProjectContext& ctx, const std::string& actor_id, const std::string& key,
                          const json& result, const std::string& task_id = "") {
    IdempotencyRecord* rec = find_idempotency(ctx, actor_id, key);
    if (!rec) return;
    rec->terminal = true;
    rec->terminal_unix = now();
    rec->result_json = result.dump();
    if (!task_id.empty()) rec->task_id = task_id;
    prune_idempotency(ctx);
    persist_state(ctx);
  }

  // ----- task status / project info -----
  json task_status_json(ProjectContext& ctx, const TaskRecord& t) {
    json j;
    j["task_id"] = t.task_id;
    j["state"] = t.state;
    j["plan_id"] = t.plan_id;
    j["current_step"] = int(t.completed_steps.size());
    j["total_steps"] = int(t.steps.size());
    j["completed_steps"] = t.completed_steps;
    j["cancel_requested"] = t.cancel_requested;
    j["rolled_back"] = t.rolled_back;
    j["recovered"] = t.recovered;
    j["recovery_pending"] = !ctx.write_locked && !t.terminal();
    j["project_hash_before"] = t.project_hash_before;
    j["project_hash_after"] = t.project_hash_after;
    if (!t.error_code.empty()) j["error"] = {{"code", t.error_code}, {"message", t.error_message}, {"retryable", false}};
    j["audit_chain_head"] = ctx.layer.audit_chain_head();
    j["deduplicated"] = false;
    return j;
  }
  json project_info_json(ProjectContext& ctx) {
    json j;
    j["project_id"] = ctx.project_id;
    j["name"] = ctx.project.name;
    j["schema_version"] = ctx.project.schema_version;
    j["path"] = ctx.path;
    j["content_hash"] = project_content_hash(ctx.project);
    j["mesh_count"] = ctx.project.meshes.size();
    size_t tris = 0;
    for (const auto& m : ctx.project.meshes) tris += m.face_count();
    j["triangle_count"] = tris;
    j["material_count"] = ctx.project.materials.size();
    j["skeleton_count"] = ctx.project.skeleton.size();
    j["audit_chain_head"] = ctx.layer.audit_chain_head();
    j["audit_record_count"] = ctx.layer.audit_log().size();
    j["validation_status"] = validate_project(ctx.project).status();
    j["write_locked"] = ctx.write_locked;
    return j;
  }
  json asset_ref_json(ProjectContext& ctx) {
    std::vector<uint8_t> bytes;
    ExportResult ex = export_glb(ctx.project, bytes, true);
    json j;
    j["asset_id"] = ex.manifest_json.empty() ? "" : json::parse(ex.manifest_json).value("asset_id", "");
    j["content_hash"] = ex.content_hash;
    j["format"] = "glb";
    j["format_version"] = "2.0";
    ValidationReport rep = validate_project(ctx.project);
    j["validation_status"] = rep.status();
    j["qualified"] = rep.qualified();
    size_t tris = 0;
    for (const auto& m : ctx.project.meshes) tris += m.face_count();
    j["triangle_count"] = tris;
    j["source_project_id"] = ctx.project_id;
    return j;
  }

  // ----- events -----
  void emit_event(ProjectContext& ctx, const std::string& method, const std::string& task_id, const json& payload) {
    std::string topic = method == "task.progress" ? "task.progress" : "asset.changed";
    for (auto& [sid, s] : sessions) {
      if (s.bound_project_path != ctx.path) continue;
      if (!s.subscriptions.count(topic)) continue;
      json ev;
      ev["protocol_version"] = s.negotiated_version;
      ev["message_id"] = make_uuid(sid + method + task_id);
      ev["kind"] = "event";
      ev["method"] = method;
      ev["session_id"] = sid;
      if (!task_id.empty()) ev["task_id"] = task_id;
      ev["result"] = payload;
      ev["sent_at"] = iso_utc(now());
      s.events.push_back(ev.dump());
      while (s.events.size() > 256) s.events.pop_front();
    }
  }

  // ----- project open / recovery -----
  bool load_project_files(ProjectContext& ctx, ProtoError& err) {
    auto loaded = project_load(ctx.path);
    if (!loaded.ok()) {
      if (loaded.error.code == ErrorCode::IoError)
        err = {"project_not_found", "project file not found: " + ctx.path, false, {}};
      else
        err = {"asset_corrupt", "project file is corrupt: " + loaded.error.message, false, {}};
      return false;
    }
    ctx.project = *loaded.value;
    ctx.layer = CommandLayer();
    std::string audit_text;
    if (read_text_file(ctx.audit_path(), audit_text)) {
      Error le = ctx.layer.load_audit_json(audit_text);
      if (!le.ok()) {
        err = {"precondition_failed", "project audit chain failed integrity verification: " + le.message, false, {}};
        return false;
      }
      std::string verr;
      if (!ctx.layer.verify_audit_chain(&verr)) {
        err = {"precondition_failed", "project audit chain failed integrity verification: " + verr, false, {}};
        return false;
      }
      if (!ctx.layer.audit_log().empty() &&
          ctx.layer.audit_log().back().project_hash_after != project_content_hash(ctx.project)) {
        err = {"precondition_failed",
               "project changed outside the command layer: content hash does not match the audit chain head", false, {}};
        return false;
      }
    }
    std::string serr;
    if (!load_state(ctx, serr)) {
      err = {"internal_error", serr, false, {}};
      return false;
    }
    ctx.loaded = true;
    return true;
  }

  void recover_tasks(ProjectContext& ctx) {
    // Pending synchronous idempotency records: finalize from the project
    // audit when the operation actually committed, else drop (never ran).
    std::vector<IdempotencyRecord> kept;
    for (auto& rec : ctx.idempotency) {
      if (rec.terminal || !rec.task_id.empty()) { kept.push_back(rec); continue; }
      bool committed = false;
      uint64_t seq = 0;
      std::string outcome;
      for (const auto& ar : ctx.layer.audit_log())
        if (ar.request_id == rec.request_id && !rec.request_id.empty()) {
          committed = true;
          seq = ar.seq;
          outcome = to_string(ar.outcome);
        }
      if (committed) {
        rec.terminal = true;
        rec.terminal_unix = now();
        json res = {{"recovered", true}, {"audit_seq", seq}, {"outcome", outcome},
                    {"project_hash_after", project_content_hash(ctx.project)}, {"deduplicated", false}};
        rec.result_json = res.dump();
        kept.push_back(rec);
      }
      // else: never executed; dropping the record lets a retry proceed.
    }
    ctx.idempotency = kept;

    for (auto& [id, t] : ctx.tasks) {
      if (t.terminal()) continue;
      t.recovered = true;
      if (t.state == "accepted" || t.state == "planning" || t.state == "preflight") {
        t.state = "accepted";
        queue.emplace_back(ctx.path, id);
        protocol_audit(ctx, "system", "system", "task_recovery_requeued", "task.execute", "",
                       "task re-queued after server restart (no step had executed)", id);
      } else if (t.state == "executing") {
        // Roll back to the pre-plan snapshot; never silently resume steps.
        bool restored = false;
        if (!t.snapshot_ref.empty()) {
          std::string snap_text;
          if (read_text_file(ctx.state_dir() + "/snapshots/" + t.snapshot_ref, snap_text)) {
            auto parsed = project_from_json(snap_text);
            if (parsed.ok()) {
              ctx.project = *parsed.value;
              restored = true;
            }
          }
        }
        t.state = "failed";
        t.rolled_back = restored;
        t.error_code = "internal_error";
        t.error_message = restored ? "server restarted during execution; rolled back to pre-plan snapshot"
                                   : "server restarted during execution; snapshot missing, project left as-is";
        t.terminal_unix = now();
        t.project_hash_after = project_content_hash(ctx.project);
        record_audit_event(ctx, "system", "system", PermissionLevel::Admin, t.ai_request_id, t.plan_id,
                           "protocol_recovery", CommandOutcome::Failed, restored, false, restored, t.error_message,
                           "internal_error", t.task_json);
        persist_project(ctx);
        if (!t.snapshot_ref.empty()) {
          std::error_code ec;
          fs::remove(ctx.state_dir() + "/snapshots/" + t.snapshot_ref, ec);
          t.snapshot_ref.clear();
        }
        protocol_audit(ctx, "system", "system", "task_recovery_rollback", "task.execute", "internal_error",
                       t.error_message, id);
        if (!t.idempotency_key.empty())
          idempotency_finish(ctx, t.actor_id, t.idempotency_key, task_status_json(ctx, t), id);
      }
    }
    prune_idempotency(ctx);
    persist_state(ctx);
  }

  std::shared_ptr<ProjectContext> open_project(const std::string& path, bool write_mode, Session& session,
                                               ProtoError& err, json& recovery_summary) {
    std::string canon = canonical_path_str(path);
    auto it = projects.find(canon);
    std::shared_ptr<ProjectContext> ctx;
    if (it != projects.end()) ctx = it->second;
    if (!ctx) {
      ctx = std::make_shared<ProjectContext>();
      ctx->path = canon;
      ctx->project_id = project_id_for_path(canon);
      projects[canon] = ctx;
    }
    if (write_mode) {
      if (ctx->write_locked && ctx->write_session_id != session.session_id) {
        err = {"project_locked", "project is already open for writing by another session", true,
               {{"holder_session", ctx->write_session_id}}};
        return nullptr;
      }
      if (!ctx->write_locked) {
        auto lock = std::make_unique<ProjectWriteLock>(ctx->audit_path());
        if (!lock->acquire(2000)) {
          err = {"project_locked", "project write lock is held by another process (" + lock->holder_description() + ")",
                 true, {{"holder_actor", lock->holder_description()}}};
          return nullptr;
        }
        ctx->lock = std::move(lock);
        ctx->write_locked = true;
        if (!load_project_files(*ctx, err)) {
          ctx->lock->release();
          ctx->lock.reset();
          ctx->write_locked = false;
          return nullptr;
        }
        size_t before = ctx->tasks.size();
        recover_tasks(*ctx);
        cv.notify_all();  // wake the worker for re-queued recovered tasks
        json recovered = json::array();
        for (const auto& [id, t] : ctx->tasks)
          if (t.recovered) recovered.push_back(id);
        recovery_summary = {{"recovered_tasks", recovered}, {"task_count_before", before}};
      }
      ctx->write_session_id = session.session_id;
      session.bound_project_path = canon;
      session.write_binding = true;
    } else {
      if (!ctx->loaded) {
        if (!load_project_files(*ctx, err)) return nullptr;
      } else if (!ctx->write_locked) {
        // Refresh to the latest committed state: a read binding opened
        // after another process/entry committed must observe that commit,
        // not the state this server first loaded. (When this server holds
        // the write lock its in-memory state is authoritative.) Load into
        // a scratch context and swap on success so a failed refresh never
        // leaves a half-updated context behind.
        ProjectContext fresh;
        fresh.path = ctx->path;
        fresh.project_id = ctx->project_id;
        if (!load_project_files(fresh, err)) return nullptr;
        ctx->project = std::move(fresh.project);
        ctx->layer = std::move(fresh.layer);
        ctx->tasks = std::move(fresh.tasks);
        ctx->idempotency = std::move(fresh.idempotency);
        ctx->protocol_audit = std::move(fresh.protocol_audit);
        ctx->loaded = true;
      }
      session.bound_project_path = canon;
      session.write_binding = false;
      recovery_summary = {{"recovered_tasks", json::array()}};
    }
    return ctx;
  }

  void maybe_release_write_lock(ProjectContext& ctx) {
    if (!ctx.write_locked) return;
    if (!ctx.write_session_id.empty() && sessions.count(ctx.write_session_id)) return;
    for (const auto& [id, t] : ctx.tasks)
      if (!t.terminal()) return;
    if (ctx.lock) { ctx.lock->release(); ctx.lock.reset(); }
    ctx.write_locked = false;
    ctx.write_session_id.clear();
  }

  std::shared_ptr<ProjectContext> bound_ctx(Session& session, ProtoError& err) {
    if (session.bound_project_path.empty()) {
      err = {"precondition_failed", "no project is open in this session; call project.open first", false, {}};
      return nullptr;
    }
    auto it = projects.find(session.bound_project_path);
    if (it == projects.end() || !it->second->loaded) {
      err = {"precondition_failed", "bound project context is unavailable", false, {}};
      return nullptr;
    }
    return it->second;
  }
  bool require_write(Session& session, ProtoError& err) {
    if (!session.write_binding) {
      err = {"permission_denied", "session is bound read-only; mutation requires a write binding", false, {}};
      return false;
    }
    return true;
  }

  // ----- rejection audit (project-bound when possible) -----
  void audit_rejection(const std::string& actor_id, const std::string& actor_kind, const std::string& method,
                       const ProtoError& e, const std::string& request_id) {
    // Protocol-level audit is always recorded when a project context exists
    // for the session; the project audit records the rejection event when a
    // project is bound (C5 rule: every request leaves an audit record).
    for (auto& [path, ctx] : projects) {
      (void)path;
      if (!ctx->loaded) continue;
      protocol_audit(*ctx, actor_id, actor_kind, "request_rejected", method, e.code, e.message);
      persist_state(*ctx);
      break;
    }
    (void)request_id;
  }
  void audit_project_rejection(ProjectContext& ctx, Session& session, const std::string& method,
                               const ProtoError& e, const std::string& request_id) {
    CommandResult r = record_audit_event(ctx, session.actor_id, session.actor_kind, session.ceiling, request_id, "",
                                         "protocol." + method, CommandOutcome::Rejected, false, false, false,
                                         e.message, e.code);
    persist_audit_only(ctx);
    protocol_audit(ctx, session.actor_id, session.actor_kind, "request_rejected", method, e.code, e.message);
    persist_state(ctx);
    (void)r;
  }

  // ----- worker -----
  void ensure_worker() {
    if (worker_started) return;
    worker_started = true;
    worker = std::thread([this] { worker_loop(); });
  }
  void worker_loop() {
    while (true) {
      std::unique_lock<std::mutex> lk(mu);
      cv.wait(lk, [&] { return stop || crash || !queue.empty(); });
      if (crash) return;
      if (queue.empty()) {
        if (stop) return;
        continue;
      }
      auto [path, task_id] = queue.front();
      queue.pop_front();
      run_task(path, task_id, lk);
      if (crash) return;
    }
  }

  void run_task(const std::string& path, const std::string& task_id, std::unique_lock<std::mutex>& lk) {
    auto cit = projects.find(path);
    if (cit == projects.end()) return;
    ProjectContext& ctx = *cit->second;
    auto tit = ctx.tasks.find(task_id);
    if (tit == ctx.tasks.end() || tit->second.terminal()) return;
    TaskRecord& t = tit->second;

    auto finish = [&](const std::string& state) {
      t.state = state;
      t.terminal_unix = now();
      t.project_hash_after = project_content_hash(ctx.project);
      if (!t.snapshot_ref.empty()) {
        std::error_code ec;
        fs::remove(ctx.state_dir() + "/snapshots/" + t.snapshot_ref, ec);
        t.snapshot_ref.clear();
      }
      persist_state(ctx);
      if (!t.idempotency_key.empty())
        idempotency_finish(ctx, t.actor_id, t.idempotency_key, task_status_json(ctx, t), task_id);
      emit_event(ctx, "task.progress", task_id, task_status_json(ctx, t));
      maybe_release_write_lock(ctx);
    };
    auto audit_plan = [&](const std::string& command, CommandOutcome outcome, bool executed, bool changed,
                          bool rolled, const std::string& message, const std::string& code = "") {
      record_audit_event(ctx, t.actor_id, t.actor_kind, t.permission, t.ai_request_id, t.plan_id, command, outcome,
                         executed, changed, rolled, message, code, t.task_json);
    };

    t.state = "planning";
    persist_state(ctx);
    auto parsed = AiAccess::parse_task(t.task_json);
    if (!parsed.ok()) {
      t.error_code = "schema_violation";
      t.error_message = parsed.error.message;
      finish("failed");
      return;
    }
    AiTask ai_task = *parsed.value;
    AiAccess ai(ctx.layer);
    AiPlan plan = ai.plan(ctx.project, ai_task);
    t.plan_id = plan.plan_id;
    t.simulated_final_hash = plan.simulated_final_hash;
    t.project_hash_before = project_content_hash(ctx.project);
    t.steps = json::array();
    for (const auto& s : plan.steps)
      t.steps.push_back({{"index", s.index}, {"command", s.command}, {"params_json", s.params_json}, {"target", s.target}});
    t.state = "preflight";
    persist_state(ctx);

    if (!plan.valid) {
      audit_plan("ai_plan_submit", plan.invalid_outcome, false, false,
                 plan.invalid_outcome == CommandOutcome::Failed,
                 "plan not executed on the real project; simulated execution failed and rolled back at step " +
                     std::to_string(plan.failing_step) + ": " + plan.invalid_error.message,
                 to_string(plan.invalid_error.code));
      persist_audit_only(ctx);
      t.error_code = map_error_code(plan.invalid_error.code);
      t.error_message = plan.invalid_error.message;
      t.failing_step = plan.failing_step;
      t.rolled_back = plan.invalid_outcome == CommandOutcome::Failed;
      finish(plan.invalid_outcome == CommandOutcome::Rejected ? "rejected" : "failed");
      return;
    }
    audit_plan("ai_plan_submit", CommandOutcome::Succeeded, false, false, false,
               "plan accepted (" + std::to_string(plan.steps.size()) + " steps); execution follows");
    Project snapshot = ctx.project;
    size_t undo_depth0 = ctx.layer.undo_depth();
    t.snapshot_ref = task_id + ".json";
    write_text_atomic(ctx.state_dir() + "/snapshots/" + t.snapshot_ref, project_to_json(ctx.project));
    t.state = "executing";
    persist_audit_only(ctx);
    persist_state(ctx);

    for (const auto& step : plan.steps) {
      if (crash) return;  // leave persisted state exactly as a crash would
      if (shutdown_requested && now() > shutdown_deadline_unix) t.cancel_requested = true;
      if (t.cancel_requested) {
        ctx.project = snapshot;
        ctx.layer.truncate_undo(undo_depth0);
        audit_plan("ai_plan_rollback", CommandOutcome::Failed, true, false, true,
                   "task cancelled by client at step boundary before step " + std::to_string(step.index) +
                       "; rolled back to pre-plan state");
        persist_project(ctx);
        t.rolled_back = true;
        t.error_code = "task_cancelled";
        t.error_message = "task cancelled at a step boundary; rolled back to pre-plan state";
        finish("cancelled");
        return;
      }
      CommandRequest req;
      req.command = step.command;
      req.params_json = step.params_json;
      req.actor = {t.actor_id, parse_actor_kind(t.actor_kind), t.permission, "protocol"};
      req.request_id = t.ai_request_id;
      req.plan_id = t.plan_id;
      req.plan_step = step.index;
      CommandResult r = ctx.layer.execute_request(ctx.project, req);
      t.completed_steps.push_back(step.index);
      persist_project(ctx);
      persist_state(ctx);
      emit_event(ctx, "task.progress", task_id, task_status_json(ctx, t));
      if (!r.ok()) {
        ctx.project = snapshot;
        ctx.layer.truncate_undo(undo_depth0);
        audit_plan("ai_plan_rollback", CommandOutcome::Failed, true, false, true,
                   "plan rolled back at step " + std::to_string(step.index) + " (" + step.command + "): " +
                       r.error.message,
                   to_string(r.error.code));
        persist_project(ctx);
        t.rolled_back = true;
        t.error_code = map_error_code(r.error.code);
        t.error_message = r.error.message;
        t.failing_step = step.index;
        finish("failed");
        return;
      }
      if (cfg.step_delay_ms > 0 && &step != &plan.steps.back()) {
        lk.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(cfg.step_delay_ms));
        lk.lock();
        if (crash) return;
      }
    }
    audit_plan("ai_plan_complete", CommandOutcome::Succeeded, true,
               project_content_hash(ctx.project) != t.project_hash_before, false,
               "plan executed; final hash " + project_content_hash(ctx.project));
    persist_audit_only(ctx);
    finish("succeeded");
    json changed = {{"project_id", ctx.project_id}, {"task_id", task_id},
                    {"project_hash_after", t.project_hash_after}};
    emit_event(ctx, "asset.changed", task_id, changed);
  }

  // ----- method handlers -----
  json build_ai_task_json(Session& session, const json& task_obj, const std::string& envelope_request_id,
                          ProtoError& err) {
    if (!check_params(task_obj, task_object_spec(), err)) return json();
    PermissionLevel declared = task_obj.contains("permission")
                                   ? parse_permission(task_obj.value("permission", "edit"), PermissionLevel::Edit)
                                   : session.ceiling;
    if (task_obj.contains("permission") && task_obj.value("permission", "") != "read_only" &&
        task_obj.value("permission", "") != "edit" && task_obj.value("permission", "") != "admin") {
      err = {"schema_violation", "task.permission must be read_only|edit|admin", false,
             {{"field_path", "params.task.permission"}}};
      return json();
    }
    PermissionLevel effective = std::min(session.ceiling, declared);
    json j;
    j["ai_request_id"] = task_obj.value("ai_request_id", envelope_request_id);
    j["actor_id"] = session.actor_id;
    j["task_type"] = task_obj.value("task_type", "");
    j["permission"] = to_string(effective);
    j["explicit_admin_authorization"] = task_obj.value("explicit_admin_authorization", false);
    j["params"] = task_obj.value("parameters", json::object());
    return j;
  }

  std::string handle_hello(const json& req, const std::string& transport, const std::string& connection_token) {
    json params = req.value("params", json::object());
    static const ParamSpec spec{{{"product", "string"},
                                 {"product_version", "string"},
                                 {"protocol_min", "string"},
                                 {"protocol_max", "string"},
                                 {"capabilities", "array"},
                                 {"platform", "object"},
                                 {"session_permission_ceiling", "string"},
                                 {"connection_token", "string"}},
                                {"protocol_min", "protocol_max", "capabilities"}};
    ProtoError err;
    if (!check_params(params, spec, err)) return respond_error(req, err);
    if (!req.contains("actor") || !req["actor"].is_object() || !valid_actor_kind(req["actor"].value("kind", "")) ||
        req["actor"].value("id", "").empty()) {
      return respond_error(req, {"schema_violation", "hello requires a valid actor (kind and id)", false, {}});
    }
    bool authenticated = transport != "socket";
    if (transport == "socket" && !token.empty()) {
      std::string presented = params.value("connection_token", connection_token);
      if (presented != token)
        return respond_error(req, {"permission_denied", "socket connection token missing or invalid", false, {}});
      authenticated = true;
    }
    std::string negotiated;
    if (!negotiate_version(params.value("protocol_min", ""), params.value("protocol_max", ""), kProtocolMinVersion,
                           kProtocolMaxVersion, negotiated)) {
      ProtoError e{"incompatible_protocol", "no protocol version intersection; no session created and no task executed",
                   false, {}};
      e.details = {{"protocol_range_local", json::array({kProtocolMinVersion, kProtocolMaxVersion})},
                   {"protocol_range_remote",
                    json::array({params.value("protocol_min", ""), params.value("protocol_max", "")})}};
      return respond_error(req, e);
    }
    std::map<std::string, int> client_caps;
    for (const auto& c : params["capabilities"]) {
      if (!c.is_string()) return respond_error(req, {"schema_violation", "capabilities must be strings", false, {}});
      Capability cap;
      if (!parse_capability(c.get<std::string>(), cap))
        return respond_error(req, {"schema_violation", "malformed capability: " + c.get<std::string>(), false, {}});
      client_caps[cap.name] = cap.version;
    }
    std::map<std::string, int> effective;
    for (const auto& sc : server_capabilities()) {
      auto it = client_caps.find(sc.name);
      if (it != client_caps.end()) effective[sc.name] = std::min(sc.version, it->second);
    }
    Session s;
    s.session_id = make_uuid(req.value("message_id", std::string()) + "session");
    s.actor_id = req["actor"].value("id", "");
    s.actor_kind = req["actor"].value("kind", "human");
    s.negotiated_version = negotiated;
    s.capabilities = effective;
    s.transport = transport;
    s.last_activity_unix = now();
    PermissionLevel declared_ceiling =
        parse_permission(params.value("session_permission_ceiling", "edit"), PermissionLevel::Edit);
    if (declared_ceiling == PermissionLevel::Admin && !authenticated) declared_ceiling = PermissionLevel::Edit;
    s.ceiling = declared_ceiling;
    sessions[s.session_id] = s;

    json caps = json::array();
    json cap_versions = json::object();
    for (const auto& [n, v] : effective) {
      caps.push_back(n + "@" + std::to_string(v));
      cap_versions[n] = v;
    }
    json result;
    result["negotiated_version"] = negotiated;
    result["session_id"] = s.session_id;
    result["capabilities"] = caps;
    result["capability_versions"] = cap_versions;
    result["lab"] = {{"lab_id", kLabId},
                     {"name", "WEFT MODEL FORGE"},
                     {"version", "0.1.0"},
                     {"asset_exchange_version", "1.0.0"},
                     {"knowledge_version", kKnowledgeVersion},
                     {"vrules_version", kValidationRulesVersion}};
    result["server_protocol_min"] = kProtocolMinVersion;
    result["server_protocol_max"] = kProtocolMaxVersion;
    result["session_permission_ceiling"] = to_string(s.ceiling);
    json resp_req = req;
    resp_req["session_id"] = s.session_id;
    resp_req["protocol_version"] = negotiated;
    return respond_result(resp_req, result);
  }
};

ProtocolServer::ProtocolServer(ServerConfig cfg) : impl_(std::make_unique<Impl>()) {
  impl_->cfg = std::move(cfg);
  impl_->ensure_worker();
}
ProtocolServer::~ProtocolServer() { shutdown(); }
void ProtocolServer::set_connection_token(std::string token) {
  std::lock_guard<std::mutex> lk(impl_->mu);
  impl_->token = std::move(token);
}
std::string ProtocolServer::connection_token() const { return impl_->token; }
void ProtocolServer::shutdown() {
  Impl& im = *impl_;
  {
    std::lock_guard<std::mutex> lk(im.mu);
    if (im.stop) return;
    im.shutdown_requested = true;
    im.shutdown_deadline_unix = im.now() + im.cfg.shutdown_wait_s;
    im.stop = true;
  }
  im.cv.notify_all();
  if (im.worker.joinable()) im.worker.join();
  std::lock_guard<std::mutex> lk(im.mu);
  for (auto& [path, ctx] : im.projects) {
    (void)path;
    if (ctx->loaded) im.persist_state(*ctx);
    if (ctx->lock) { ctx->lock->release(); ctx->lock.reset(); }
    ctx->write_locked = false;
  }
}
void ProtocolServer::simulate_crash() {
  Impl& im = *impl_;
  {
    std::lock_guard<std::mutex> lk(im.mu);
    im.crash = true;
    im.stop = true;
  }
  im.cv.notify_all();
  if (im.worker.joinable()) im.worker.join();
  // Intentionally: no state persist, no lock release bookkeeping beyond
  // process death semantics (lockdir remains; stale-break handles it).
  std::lock_guard<std::mutex> lk(im.mu);
  for (auto& [path, ctx] : im.projects) {
    (void)path;
    if (ctx->lock) ctx->lock.reset();  // destructor releases via token check (process-death equivalent: dir removed)
  }
}
std::vector<std::string> ProtocolServer::poll_events(const std::string& session_id) {
  std::lock_guard<std::mutex> lk(impl_->mu);
  auto it = impl_->sessions.find(session_id);
  if (it == impl_->sessions.end()) return {};
  std::vector<std::string> out(it->second.events.begin(), it->second.events.end());
  it->second.events.clear();
  return out;
}

std::string ProtocolServer::handle_message(const std::string& envelope_json, const std::string& transport,
                                           const std::string& connection_token) {
  Impl& im = *impl_;
  std::lock_guard<std::mutex> lk(im.mu);
  json req = json::parse(envelope_json, nullptr, false);
  if (req.is_discarded() || !req.is_object()) {
    json synth;
    synth["protocol_version"] = kProtocolVersion;
    return im.respond_error(synth, {"schema_violation", "envelope is not a JSON object", false, {}});
  }
  std::string method = req.value("method", "");
  std::string request_id = req.value("request_id", "");
  auto fail = [&](ProtoError e) { return im.respond_error(req, e); };

  // Envelope validation.
  SemVer pv;
  if (req.value("kind", "") != "request" || method.empty() || req.value("message_id", "").empty() ||
      !parse_semver(req.value("protocol_version", ""), pv))
    return fail({"schema_violation",
                 "envelope requires kind=request, message_id, method and a semver protocol_version", false, {}});

  if (method == "protocol.hello") return im.handle_hello(req, transport, connection_token);

  // Session lookup + idle expiry.
  std::string session_id = req.value("session_id", "");
  auto sit = im.sessions.find(session_id);
  if (sit == im.sessions.end())
    return fail({"precondition_failed", "no session; call protocol.hello first", false, {}});
  Session& session = sit->second;
  if (im.now() - session.last_activity_unix > im.cfg.session_idle_timeout_s) {
    std::string bound = session.bound_project_path;
    im.sessions.erase(sit);
    auto cit = im.projects.find(bound);
    if (cit != im.projects.end()) im.maybe_release_write_lock(*cit->second);
    return fail({"precondition_failed", "session expired; call protocol.hello again", true, {}});
  }
  session.last_activity_unix = im.now();

  // Actor binding.
  if (!req.contains("actor") || !req["actor"].is_object() ||
      req["actor"].value("id", "") != session.actor_id || req["actor"].value("kind", "") != session.actor_kind)
    return fail({"permission_denied", "envelope actor does not match the session actor", false, {}});

  auto mit = method_table().find(method);
  if (mit == method_table().end()) return fail({"unknown_method", "unknown method: " + method, false, {}});
  const MethodInfo& mi = mit->second;

  json params = req.value("params", json::object());
  ProtoError perr;
  if (!check_params(params, mi.params, perr)) return fail(perr);

  // Capability gate (frozen capability_not_negotiated semantics).
  if (!session.capabilities.count(mi.capability)) {
    ProtoError e{"capability_not_negotiated",
                 "capability " + mi.capability + " is not in the negotiated set; request rejected without execution",
                 false, {}};
    json negotiated = json::array();
    for (const auto& [n, v] : session.capabilities) negotiated.push_back(n + "@" + std::to_string(v));
    e.details = {{"capability", mi.capability}, {"negotiated_capabilities", negotiated}};
    if (!session.bound_project_path.empty()) {
      auto cit = im.projects.find(session.bound_project_path);
      if (cit != im.projects.end() && cit->second->loaded)
        im.audit_project_rejection(*cit->second, session, method, e, request_id);
    }
    return fail(e);
  }

  // Permission gate (session ceiling).
  if (session.ceiling < mi.min_permission) {
    ProtoError e{"permission_denied",
                 std::string("session permission ceiling ") + to_string(session.ceiling) + " is below required " +
                     to_string(mi.min_permission) + " for " + method,
                 false, {}};
    if (!session.bound_project_path.empty()) {
      auto cit = im.projects.find(session.bound_project_path);
      if (cit != im.projects.end() && cit->second->loaded)
        im.audit_project_rejection(*cit->second, session, method, e, request_id);
    }
    return fail(e);
  }

  // Idempotency key presence for write methods.
  std::string idem_key = req.value("idempotency_key", "");
  if (mi.requires_idempotency && idem_key.empty())
    return fail({"schema_violation", "method " + method + " requires idempotency_key", false,
                 {{"field_path", "idempotency_key"}}});
  std::string request_hash = sha256_hex(method + "|" + params.dump());

  // ----- dispatch -----
  if (method == "lab.capabilities") {
    json caps = json::array();
    for (const auto& c : server_capabilities()) caps.push_back({{"name", c.name}, {"version", c.version}});
    json effective = json::array();
    for (const auto& [n, v] : session.capabilities) effective.push_back(n + "@" + std::to_string(v));
    json result;
    result["protocol"] = {{"name", kProtocolName},
                          {"min", kProtocolMinVersion},
                          {"max", kProtocolMaxVersion},
                          {"version", session.negotiated_version}};
    result["capabilities"] = caps;
    result["effective_capabilities"] = effective;
    result["commands"] = json::parse(im.registry_layer.registry_json());
    result["asset_formats"] = json::array({"glb"});
    result["asset_exchange_version"] = "1.0.0";
    result["tolerance_version"] = kToleranceVersion;
    return im.respond_result(req, result);
  }

  if (method == "project.create") {
    // Explicit create state machine (P2-02 design §4, P2-01 verdict item):
    // ABSENT -> CREATED; CREATED + same (actor,key,hash) -> replay;
    // CREATED + same (actor,key) different hash -> idempotency_conflict;
    // CREATED + no record -> precondition_failed (never overwrite);
    // PARTIAL (fresh-content project file landed, audit/state incomplete)
    // -> completion with recovered=true. Creators serialize cross-process
    // on the project write lock (same lockdir + stale-break rules as the
    // single-writer lock), so no duplicate/half-created project or lock
    // residue can result.
    std::string canon = canonical_path_str(params.value("path", ""));
    std::string pid = project_id_for_path(canon);
    std::shared_ptr<ProjectContext> ctx;
    auto existing = im.projects.find(canon);
    if (existing != im.projects.end()) ctx = existing->second;
    bool reuse_lock = ctx && ctx->write_locked && ctx->write_session_id == session.session_id;
    if (ctx && ctx->write_locked && !reuse_lock)
      return fail({"project_locked", "project is already open for writing by another session", true,
                   {{"holder_session", ctx->write_session_id}}});
    std::unique_ptr<ProjectWriteLock> create_lock;
    if (!reuse_lock) {
      create_lock = std::make_unique<ProjectWriteLock>(canon + ".audit.json");
      if (!create_lock->acquire(2000))
        return fail({"project_locked",
                     "project creation is serialized by another process (" + create_lock->holder_description() + ")",
                     true, {{"holder_actor", create_lock->holder_description()}}});
    }
    auto release_create_lock = [&] {
      if (create_lock) create_lock->release();
    };
    auto bind_write = [&] {
      if (!reuse_lock) {
        ctx->lock = std::move(create_lock);
        ctx->write_locked = true;
      }
      ctx->write_session_id = session.session_id;
      session.bound_project_path = canon;
      session.write_binding = true;
    };
    if (!ctx) {
      ctx = std::make_shared<ProjectContext>();
      ctx->path = canon;
      ctx->project_id = pid;
      im.projects[canon] = ctx;
    }

    if (!fs::exists(canon)) {
      // ABSENT -> CREATED. Leftover protocol state from a deleted project
      // file is an orphaned incarnation and is reset with the audit chain.
      Project p;
      p.name = params.value("name", fs::path(canon).stem().generic_string());
      Error se = project_save(p, canon);
      if (!se.ok()) {
        release_create_lock();
        return fail({"internal_error", "cannot create project file: " + se.message, false, {}});
      }
      CommandLayer fresh;
      write_text_atomic(canon + ".audit.json", fresh.audit_json());
      ProtoError lerr;
      if (!im.load_project_files(*ctx, lerr)) {
        release_create_lock();
        return fail(lerr);
      }
      ctx->tasks.clear();
      ctx->idempotency.clear();
      ctx->protocol_audit.clear();
      bind_write();
      json replay;
      ProtoError ierr;
      int idem = im.idempotency_begin(*ctx, session.actor_id, idem_key, method, request_id, request_hash, replay, ierr);
      if (idem != 0) return fail(ierr);  // unreachable after reset; fail closed
      json result = im.project_info_json(*ctx);
      result["deduplicated"] = false;
      result["recovered"] = false;
      im.idempotency_finish(*ctx, session.actor_id, idem_key, result);
      im.protocol_audit(*ctx, session.actor_id, session.actor_kind, "project_created", method, "", "project created");
      im.persist_state(*ctx);
      return im.respond_result(req, result);
    }

    // Existing project file: reload under the create lock (unless this
    // session already holds the write binding, in which case ctx is the
    // current state) and evaluate CREATED/PARTIAL/CONFLICT.
    if (!reuse_lock) {
      ProtoError lerr;
      if (!im.load_project_files(*ctx, lerr)) {
        release_create_lock();
        return fail(lerr);
      }
    }
    im.prune_idempotency(*ctx);
    Project fresh_content;
    fresh_content.name = ctx->project.name;
    bool content_is_fresh = project_content_hash(ctx->project) == project_content_hash(fresh_content);
    bool audit_empty = ctx->layer.audit_log().empty();
    IdempotencyRecord* rec = im.find_idempotency(*ctx, session.actor_id, idem_key);
    bool pending_match = rec && !rec->terminal && rec->request_hash == request_hash;
    // A completed creation leaves a project_created protocol-audit event;
    // its absence is what distinguishes a crash-window PARTIAL from a
    // CREATED project whose idempotency record merely expired (design
    // §4.7: expired records conflict, they do not re-complete creation).
    bool creation_completed = false;
    for (const auto& pa : ctx->protocol_audit)
      if (pa.event == "project_created") creation_completed = true;
    bool partial = !creation_completed && content_is_fresh && audit_empty && ctx->tasks.empty() &&
                   (ctx->idempotency.empty() || (pending_match && ctx->idempotency.size() == 1));
    if (partial) {
      // PARTIAL -> CREATED: complete audit genesis + idempotency record.
      if (!fs::exists(ctx->audit_path())) {
        CommandLayer fresh;
        write_text_atomic(ctx->audit_path(), fresh.audit_json());
      }
      bind_write();
      if (!rec) {
        json replay;
        ProtoError ierr;
        int idem = im.idempotency_begin(*ctx, session.actor_id, idem_key, method, request_id, request_hash, replay, ierr);
        if (idem != 0) return fail(ierr);
      }
      json result = im.project_info_json(*ctx);
      result["deduplicated"] = false;
      result["recovered"] = true;
      im.idempotency_finish(*ctx, session.actor_id, idem_key, result);
      im.protocol_audit(*ctx, session.actor_id, session.actor_kind, "project_created", method, "",
                     "project creation completed from PARTIAL state (crash-window recovery)");
      im.persist_state(*ctx);
      return im.respond_result(req, result);
    }
    if (rec) {
      if (rec->request_hash != request_hash) {
        ProtoError e{"idempotency_conflict", "idempotency key reused with different request content", false,
                     {{"idempotency_scope", session.actor_id + "|" + pid}, {"original_task_id", rec->task_id}}};
        im.protocol_audit(*ctx, session.actor_id, session.actor_kind, "request_rejected", method, e.code, e.message);
        im.persist_state(*ctx);
        release_create_lock();
        return fail(e);
      }
      if (rec->terminal) {
        json result = json::parse(rec->result_json, nullptr, false);
        if (result.is_discarded() || !result.is_object()) result = im.project_info_json(*ctx);
        result["deduplicated"] = true;
        bind_write();
        return im.respond_result(req, result);
      }
      release_create_lock();
      return fail({"precondition_failed", "an identical create request is still in flight", true, {}});
    }
    ProtoError e{"precondition_failed", "project file already exists: " + canon, false,
                 {{"existing_project_hash", project_content_hash(ctx->project)}, {"project_id", pid}}};
    im.protocol_audit(*ctx, session.actor_id, session.actor_kind, "request_rejected", method, e.code, e.message);
    im.persist_state(*ctx);
    release_create_lock();
    return fail(e);
  }

  if (method == "project.open") {
    std::string mode = params.value("mode", "write");
    if (mode != "write" && mode != "read_only")
      return fail({"schema_violation", "mode must be write|read_only", false, {{"field_path", "params.mode"}}});
    json recovery;
    ProtoError oerr;
    auto ctx = im.open_project(params.value("path", ""), mode == "write", session, oerr, recovery);
    if (!ctx) return fail(oerr);
    json result = im.project_info_json(*ctx);
    result["recovery"] = recovery;
    im.protocol_audit(*ctx, session.actor_id, session.actor_kind, "project_opened", method, "",
                      mode == "write" ? "opened for writing" : "opened read-only");
    im.persist_state(*ctx);
    return im.respond_result(req, result);
  }

  if (method == "event.subscribe") {
    std::set<std::string> topics;
    for (const auto& t : params["topics"]) {
      if (!t.is_string()) return fail({"schema_violation", "topics must be strings", false, {}});
      std::string topic = t.get<std::string>();
      if (topic != "task.progress" && topic != "asset.changed")
        return fail({"schema_violation", "unknown event topic: " + topic, false, {{"field_path", "params.topics"}}});
      topics.insert(topic);
    }
    session.subscriptions = topics;
    json subscribed = json::array();
    for (const auto& t : topics) subscribed.push_back(t);
    return im.respond_result(req, {{"subscribed", subscribed}});
  }

  // All remaining methods require a bound project.
  ProtoError berr;
  auto ctx = im.bound_ctx(session, berr);
  if (!ctx) return fail(berr);
  ProjectContext& c = *ctx;

  if (method == "project.close") {
    session.bound_project_path.clear();
    session.write_binding = false;
    if (c.write_session_id == session.session_id) c.write_session_id.clear();
    im.maybe_release_write_lock(c);
    return im.respond_result(req, {{"closed", true}});
  }
  if (method == "project.info") return im.respond_result(req, im.project_info_json(c));

  if (method == "task.plan" || method == "task.dry_run" || method == "task.execute") {
    ProtoError terr;
    json ai_task_json = im.build_ai_task_json(session, params["task"], request_id, terr);
    if (!terr.code.empty()) return fail(terr);
    auto parsed = AiAccess::parse_task(ai_task_json.dump());
    if (!parsed.ok())
      return fail({"schema_violation", "task rejected: " + parsed.error.message, false, {{"field_path", "params.task"}}});
    AiTask ai_task = *parsed.value;

    if (method == "task.execute") {
      ProtoError werr;
      if (!im.require_write(session, werr)) return fail(werr);
      json replay;
      ProtoError ierr;
      int idem = im.idempotency_begin(c, session.actor_id, idem_key, method, request_id, request_hash, replay, ierr);
      if (idem < 0 || idem == 2) return fail(ierr);
      if (idem == 1) return im.respond_result(req, replay);
      TaskRecord t;
      t.task_id = "task-" + make_uuid(idem_key + request_hash).substr(0, 13) + "-" + std::to_string(++im.task_counter);
      t.ai_request_id = ai_task.ai_request_id;
      t.actor_id = session.actor_id;
      t.actor_kind = session.actor_kind;
      t.permission = ai_task.permission;
      t.explicit_admin = ai_task.explicit_admin_authorization;
      t.task_json = ai_task_json.dump();
      t.state = "accepted";
      t.created_unix = im.now();
      t.idempotency_key = idem_key;
      t.project_hash_before = project_content_hash(c.project);
      c.tasks[t.task_id] = t;
      if (auto* rec = im.find_idempotency(c, session.actor_id, idem_key)) rec->task_id = t.task_id;
      im.protocol_audit(c, session.actor_id, session.actor_kind, "task_accepted", method, "", "task accepted", t.task_id);
      im.persist_state(c);
      im.queue.emplace_back(c.path, t.task_id);
      im.cv.notify_all();
      return im.respond_result(req, im.task_status_json(c, c.tasks[t.task_id]));
    }

    // plan / dry_run: synchronous, terminal not_executed records.
    TaskRecord t;
    t.task_id = "task-" + make_uuid(request_id + method).substr(0, 13) + "-" + std::to_string(++im.task_counter);
    t.ai_request_id = ai_task.ai_request_id;
    t.actor_id = session.actor_id;
    t.actor_kind = session.actor_kind;
    t.permission = ai_task.permission;
    t.explicit_admin = ai_task.explicit_admin_authorization;
    t.task_json = ai_task_json.dump();
    t.state = "not_executed";
    t.created_unix = im.now();
    t.terminal_unix = im.now();
    t.project_hash_before = project_content_hash(c.project);
    AiAccess ai(c.layer);
    AiPlan plan;
    json extra;
    if (method == "task.plan") {
      plan = ai.plan(c.project, ai_task);
    } else {
      ProtoError werr;
      if (!im.require_write(session, werr)) return fail(werr);
      AiExecutionReport rep = ai.dry_run(c.project, ai_task);
      plan = rep.plan;
      im.persist_audit_only(c);
      extra = {{"dry_run_outcome", to_string(rep.outcome)}, {"simulated_final_hash", rep.simulated_final_hash}};
    }
    t.plan_id = plan.plan_id;
    t.simulated_final_hash = plan.simulated_final_hash;
    t.steps = json::array();
    for (const auto& s : plan.steps)
      t.steps.push_back({{"index", s.index}, {"command", s.command}, {"params_json", s.params_json}, {"target", s.target}});
    if (!plan.valid) {
      t.error_code = map_error_code(plan.invalid_error.code);
      t.error_message = plan.invalid_error.message;
      t.failing_step = plan.failing_step;
    }
    t.project_hash_after = project_content_hash(c.project);
    c.tasks[t.task_id] = t;
    im.protocol_audit(c, session.actor_id, session.actor_kind,
                      method == "task.plan" ? "task_planned" : "task_dry_run", method, "", "plan computed", t.task_id);
    im.persist_state(c);
    json result = im.task_status_json(c, t);
    result["plan"] = json::parse(plan.to_json());
    for (auto& [k, v] : extra.items()) result[k] = v;
    return im.respond_result(req, result);
  }

  if (method == "task.status") {
    auto it = c.tasks.find(params.value("task_id", ""));
    if (it == c.tasks.end()) return fail({"task_not_found", "no such task in the bound project", false, {}});
    return im.respond_result(req, im.task_status_json(c, it->second));
  }
  if (method == "task.cancel") {
    ProtoError werr;
    if (!im.require_write(session, werr)) return fail(werr);
    auto it = c.tasks.find(params.value("task_id", ""));
    if (it == c.tasks.end()) return fail({"task_not_found", "no such task in the bound project", false, {}});
    TaskRecord& t = it->second;
    if (!t.terminal()) {
      t.cancel_requested = true;
      if (t.state == "accepted") {
        t.state = "cancelled";
        t.terminal_unix = im.now();
        t.project_hash_after = project_content_hash(c.project);
        t.error_code = "task_cancelled";
        t.error_message = "task cancelled before execution started";
        im.record_audit_event(c, t.actor_id, t.actor_kind, t.permission, t.ai_request_id, t.plan_id, "ai_plan_rollback",
                           CommandOutcome::Failed, false, false, false, t.error_message, "task_cancelled",
                           t.task_json);
        im.persist_audit_only(c);
        if (!t.idempotency_key.empty())
          im.idempotency_finish(c, t.actor_id, t.idempotency_key, im.task_status_json(c, t), t.task_id);
      }
      im.protocol_audit(c, session.actor_id, session.actor_kind, "task_cancel_requested", method, "",
                        "cancellation requested (step-boundary confirmation)", t.task_id);
      im.persist_state(c);
    }
    return im.respond_result(req, im.task_status_json(c, t));
  }

  if (method == "command.execute" || method == "asset.import") {
    ProtoError werr;
    if (!im.require_write(session, werr)) return fail(werr);
    json replay;
    ProtoError ierr;
    int idem = im.idempotency_begin(c, session.actor_id, idem_key, method, request_id, request_hash, replay, ierr);
    if (idem < 0 || idem == 2) return fail(ierr);
    if (idem == 1) return im.respond_result(req, replay);

    std::string command = method == "asset.import" ? "import_glb" : params.value("command", "");
    json cmd_params = method == "asset.import" ? json{{"glb_path", params.value("glb_path", "")}}
                                               : params.value("params", json::object());
    if (method == "asset.import" && params.contains("expected_content_hash"))
      cmd_params["expected_content_hash"] = params["expected_content_hash"];
    PermissionLevel declared = params.contains("permission")
                                   ? parse_permission(params.value("permission", "edit"), PermissionLevel::Edit)
                                   : session.ceiling;
    PermissionLevel effective = std::min(session.ceiling, declared);
    bool explicit_admin = params.value("explicit_admin_authorization", false);
    const CommandDescriptor* desc = c.layer.descriptor(command);
    if (desc && desc->minimum_permission == PermissionLevel::Admin && !(effective == PermissionLevel::Admin && explicit_admin)) {
      ProtoError e{"permission_denied",
                   "command " + command + " requires admin permission with explicit_admin_authorization", false, {}};
      im.audit_project_rejection(c, session, method, e, request_id);
      json stored = {{"error", error_json(e)}, {"deduplicated", false}};
      im.idempotency_finish(c, session.actor_id, idem_key, stored);
      return fail(e);
    }
    CommandRequest creq;
    creq.command = command;
    creq.params_json = cmd_params.dump();
    creq.dry_run = method == "command.execute" && params.value("dry_run", false);
    creq.actor = {session.actor_id, parse_actor_kind(session.actor_kind), effective, session.session_id};
    creq.request_id = request_id;
    std::string hash_before = project_content_hash(c.project);
    CommandResult r = c.layer.execute_request(c.project, creq);
    im.persist_project(c);
    json result;
    result["command"] = command;
    result["outcome"] = to_string(r.outcome);
    result["audit_seq"] = r.audit_seq;
    result["project_hash_before"] = hash_before;
    result["project_hash_after"] = project_content_hash(c.project);
    result["blocking_rule_ids"] = r.blocking_rule_ids;
    result["audit_chain_head"] = c.layer.audit_chain_head();
    result["dry_run"] = creq.dry_run;
    result["deduplicated"] = false;
    if (method == "asset.import" && r.ok()) result["asset"] = im.asset_ref_json(c);
    if (r.ok() && result["project_hash_after"] != hash_before)
      im.emit_event(c, "asset.changed", "", {{"project_id", c.project_id}, {"project_hash_after", result["project_hash_after"]}});
    if (!r.ok()) {
      ProtoError e{map_error_code(r.error.code), r.error.message, false, {}};
      if (!r.blocking_rule_ids.empty()) e.details = {{"rule_ids", r.blocking_rule_ids}};
      e.has_audit_ref = true;
      e.audit_seq = r.audit_seq;
      e.audit_chain_head = c.layer.audit_chain_head();
      result["error"] = error_json(e);
      im.idempotency_finish(c, session.actor_id, idem_key, result);
      return fail(e);
    }
    im.idempotency_finish(c, session.actor_id, idem_key, result);
    return im.respond_result(req, result);
  }

  if (method == "asset.validate") {
    ValidationReport rep = validate_project(c.project);
    json result = json::parse(rep.to_json());
    result["project_hash"] = project_content_hash(c.project);
    return im.respond_result(req, result);
  }

  if (method == "asset.export") {
    ProtoError werr;
    if (!im.require_write(session, werr)) return fail(werr);
    json replay;
    ProtoError ierr;
    int idem = im.idempotency_begin(c, session.actor_id, idem_key, method, request_id, request_hash, replay, ierr);
    if (idem < 0 || idem == 2) return fail(ierr);
    if (idem == 1) return im.respond_result(req, replay);
    bool test_export = params.value("test_export", false);
    ValidationReport rep = validate_project(c.project);
    if (!rep.qualified() && !test_export) {
      ProtoError e{"validation_blocked",
                   "export blocked by validation: " + std::to_string(rep.blocker_count()) + " blockers", false, {}};
      std::vector<std::string> rules;
      for (const auto& f : rep.findings)
        if (f.severity == Severity::Blocker && std::find(rules.begin(), rules.end(), f.rule_id) == rules.end())
          rules.push_back(f.rule_id);
      e.details = {{"rule_ids", rules}};
      im.audit_project_rejection(c, session, method, e, request_id);
      im.idempotency_finish(c, session.actor_id, idem_key, {{"error", error_json(e)}, {"deduplicated", false}});
      return fail(e);
    }
    std::string glb_path = canonical_path_str(params.value("glb_path", ""));
    std::string manifest_path = params.contains("manifest_path")
                                    ? canonical_path_str(params.value("manifest_path", ""))
                                    : glb_path + ".manifest.json";
    ExportResult ex = export_glb_file(c.project, glb_path, manifest_path, test_export);
    if (!ex.ok()) {
      CommandResult ar = im.record_audit_event(c, session.actor_id, session.actor_kind, session.ceiling, request_id, "",
                                            "asset_export", CommandOutcome::Failed, false, false, false,
                                            "export failed: " + ex.error.message, to_string(ex.error.code));
      im.persist_audit_only(c);
      ProtoError e{"internal_error", "export failed: " + ex.error.message, false, {}};
      e.has_audit_ref = true;
      e.audit_seq = ar.audit_seq;
      e.audit_chain_head = c.layer.audit_chain_head();
      im.idempotency_finish(c, session.actor_id, idem_key, {{"error", error_json(e)}, {"deduplicated", false}});
      return fail(e);
    }
    im.record_audit_event(c, session.actor_id, session.actor_kind, session.ceiling, request_id, "", "asset_export",
                       CommandOutcome::Succeeded, true, false, false,
                       "exported " + glb_path + " (content " + ex.content_hash + ")");
    im.persist_audit_only(c);
    json asset = im.asset_ref_json(c);
    asset["package_path"] = glb_path;
    asset["manifest_ref"] = manifest_path;
    json result;
    result["asset"] = asset;
    result["test_export"] = test_export;
    result["validation_report_ref"] = (fs::path(manifest_path).parent_path() / "validation_report.json").generic_string();
    result["project_hash_after"] = project_content_hash(c.project);
    result["audit_chain_head"] = c.layer.audit_chain_head();
    result["deduplicated"] = false;
    im.idempotency_finish(c, session.actor_id, idem_key, result);
    im.protocol_audit(c, session.actor_id, session.actor_kind, "asset_exported", method, "",
                      "exported " + glb_path);
    im.persist_state(c);
    return im.respond_result(req, result);
  }

  if (method == "asset.list") {
    json meshes = json::array();
    for (size_t i = 0; i < c.project.meshes.size(); ++i) {
      const auto& m = c.project.meshes[i];
      meshes.push_back({{"index", i}, {"name", m.name}, {"triangles", m.face_count()}, {"vertices", m.vertex_count()}});
    }
    return im.respond_result(req, {{"assets", json::array({im.asset_ref_json(c)})}, {"meshes", meshes}});
  }
  if (method == "asset.get") {
    json asset = im.asset_ref_json(c);
    if (asset.value("asset_id", "") != params.value("asset_id", ""))
      return fail({"asset_not_found", "no asset with id " + params.value("asset_id", "") + " in the bound project",
                   false, {}});
    return im.respond_result(req, {{"asset", asset}});
  }

  if (method == "audit.query") {
    std::string scope = params.value("scope", "project");
    if (scope != "project" && scope != "protocol")
      return fail({"schema_violation", "scope must be project|protocol", false, {{"field_path", "params.scope"}}});
    size_t limit = size_t(params.value("limit", int64_t{100}));
    if (limit == 0 || limit > 1000) limit = 100;
    json records = json::array();
    if (scope == "project") {
      std::string want_plan;
      if (params.contains("task_id")) {
        auto it = c.tasks.find(params.value("task_id", ""));
        if (it == c.tasks.end()) return fail({"task_not_found", "no such task in the bound project", false, {}});
        want_plan = it->second.plan_id;
      }
      json all = json::parse(c.layer.audit_json());
      for (const auto& rec : all.value("records", json::array())) {
        if (params.contains("request_id") && rec.value("request_id", "") != params.value("request_id", "")) continue;
        if (params.contains("actor_id") && rec["actor"].value("id", "") != params.value("actor_id", "")) continue;
        if (params.contains("from_seq") && rec.value("seq", uint64_t{0}) < uint64_t(params.value("from_seq", int64_t{0})))
          continue;
        if (!want_plan.empty() && rec.value("plan_id", "") != want_plan) continue;
        records.push_back(rec);
        if (records.size() >= limit) break;
      }
      std::string verr;
      bool verified = c.layer.verify_audit_chain(&verr);
      return im.respond_result(req, {{"scope", "project"},
                                     {"records", records},
                                     {"chain_verified", verified},
                                     {"chain_head", c.layer.audit_chain_head()},
                                     {"record_count", c.layer.audit_log().size()}});
    }
    for (const auto& r : c.protocol_audit) {
      if (params.contains("task_id") && r.task_id != params.value("task_id", "")) continue;
      if (params.contains("actor_id") && r.actor_id != params.value("actor_id", "")) continue;
      if (params.contains("from_seq") && r.seq < uint64_t(params.value("from_seq", int64_t{0}))) continue;
      records.push_back({{"seq", r.seq}, {"ts_unix", r.ts_unix}, {"actor_id", r.actor_id}, {"actor_kind", r.actor_kind},
                         {"event", r.event}, {"method", r.method}, {"code", r.code}, {"message", r.message},
                         {"task_id", r.task_id}, {"hash", r.hash}});
      if (records.size() >= limit) break;
    }
    return im.respond_result(req, {{"scope", "protocol"},
                                   {"records", records},
                                   {"chain_verified", im.verify_protocol_audit(c)},
                                   {"chain_head", c.protocol_audit.empty() ? std::string(64, '0') : c.protocol_audit.back().hash},
                                   {"record_count", c.protocol_audit.size()}});
  }

  return fail({"unknown_method", "unhandled method: " + method, false, {}});
}

}  // namespace wmf::protocol
