// WEFT MODEL FORGE — unified entry adapter implementation (P2-02).
// See include/wmf/entry_adapter.hpp and docs/design/P2_02_ENTRY_UNIFICATION.md.
#include "wmf/entry_adapter.hpp"
#include "wmf/types.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <filesystem>
#include <thread>

namespace wmf::entry {
namespace {
using nlohmann::json;
namespace fs = std::filesystem;

bool method_requires_idempotency(const std::string& method) {
  return method == "task.execute" || method == "command.execute" || method == "asset.export" ||
         method == "asset.import" || method == "project.create";
}

bool task_terminal(const std::string& state) {
  return state == "succeeded" || state == "failed" || state == "rejected" || state == "cancelled" ||
         state == "not_executed";
}

std::string canonical_path_str(const std::string& path) {
  std::error_code ec;
  return fs::weakly_canonical(fs::absolute(fs::path(path), ec), ec).generic_string();
}

void fill_meta_from_result(NormalizedResult& r, const json& result) {
  if (!result.is_object()) return;
  if (result.contains("task_id")) r.task_id = result.value("task_id", r.task_id);
  if (result.contains("deduplicated")) r.deduplicated = result.value("deduplicated", false);
  if (result.contains("project_hash_after")) r.project_hash_after = result.value("project_hash_after", "");
  else if (result.contains("content_hash")) r.project_hash_after = result.value("content_hash", "");
  else if (result.contains("project_hash")) r.project_hash_after = result.value("project_hash", "");
  if (result.contains("audit_seq")) {
    r.audit_seq = result.value("audit_seq", uint64_t{0});
    r.has_audit_seq = true;
  }
  if (result.contains("audit_chain_head")) r.audit_chain_head = result.value("audit_chain_head", "");
  else if (result.contains("chain_head")) r.audit_chain_head = result.value("chain_head", "");
}
}  // namespace

const char* to_string(EntryKind k) {
  switch (k) {
    case EntryKind::Mcp: return "mcp";
    case EntryKind::Cli: return "cli";
    case EntryKind::Skill: return "skill";
  }
  return "cli";
}

std::string NormalizedResult::normalized_json() const {
  json j;
  j["ok"] = ok;
  if (ok) {
    j["error"] = nullptr;
  } else {
    json details = json::parse(details_json, nullptr, false);
    if (details.is_discarded() || !details.is_object()) details = json::object();
    j["error"] = {{"code", error_code}, {"message", error_message}, {"retryable", retryable}, {"details", details}};
  }
  if (result_json.empty()) {
    j["result"] = nullptr;
  } else {
    json result = json::parse(result_json, nullptr, false);
    j["result"] = result.is_discarded() ? json(nullptr) : result;
  }
  j["meta"] = {{"entry", to_string(entry)},
               {"method", method},
               {"request_id", request_id},
               {"task_id", task_id},
               {"deduplicated", deduplicated},
               {"project_hash_after", project_hash_after},
               {"audit_seq", audit_seq},
               {"audit_chain_head", audit_chain_head}};
  return j.dump(2);
}

UnifiedEntryAdapter::UnifiedEntryAdapter(EntryConfig cfg)
    : cfg_(std::move(cfg)), server_(std::make_unique<protocol::ProtocolServer>(cfg_.server)) {}

UnifiedEntryAdapter::~UnifiedEntryAdapter() { shutdown(); }

void UnifiedEntryAdapter::shutdown() {
  if (shut_down_) return;
  shut_down_ = true;
  if (server_) server_->shutdown();
}

std::string UnifiedEntryAdapter::next_id(const std::string& prefix) {
  return prefix + "-" + to_string(cfg_.entry) + "-" + std::to_string(protocol::current_pid()) + "-" +
         std::to_string(++counter_);
}

std::string UnifiedEntryAdapter::generate_idempotency_key() {
  auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  return std::string("auto-") + to_string(cfg_.entry) + "-" + std::to_string(protocol::current_pid()) + "-" +
         std::to_string(now) + "-" + std::to_string(++counter_);
}

NormalizedResult UnifiedEntryAdapter::session_error(const std::string& method, const std::string& request_id,
                                                    const NormalizedResult& inner) {
  NormalizedResult r;
  r.ok = false;
  r.entry = cfg_.entry;
  r.method = method;
  r.request_id = request_id;
  r.error_code = "session_error";
  r.error_message = "session establishment failed: " + inner.error_message;
  r.retryable = inner.retryable;
  json details = {{"inner_code", inner.error_code}, {"inner_message", inner.error_message}};
  json inner_details = json::parse(inner.details_json, nullptr, false);
  if (!inner_details.is_discarded() && inner_details.is_object()) details["inner_details"] = inner_details;
  r.details_json = details.dump();
  return r;
}

NormalizedResult UnifiedEntryAdapter::send_envelope(const std::string& method, const std::string& params_json,
                                                    const std::string& idempotency_key,
                                                    const std::string& request_id) {
  NormalizedResult r;
  r.entry = cfg_.entry;
  r.method = method;
  r.request_id = request_id.empty() ? next_id("req") : request_id;
  json params = json::parse(params_json, nullptr, false);
  if (params.is_discarded() || !params.is_object()) {
    r.error_code = "transport_error";
    r.error_message = "params is not a JSON object";
    return r;
  }
  json env;
  env["protocol_version"] = protocol::kProtocolVersion;
  env["message_id"] = next_id("msg");
  env["kind"] = "request";
  env["method"] = method;
  env["actor"] = {{"kind", cfg_.actor_kind}, {"id", cfg_.actor_id}};
  env["request_id"] = r.request_id;
  if (!session_id_.empty()) env["session_id"] = session_id_;
  env["params"] = params;
  std::string idem = idempotency_key;
  if (idem.empty() && method_requires_idempotency(method)) idem = generate_idempotency_key();
  if (!idem.empty()) env["idempotency_key"] = idem;

  std::string resp_text = server_->handle_message(env.dump(), "in_process");
  json resp = json::parse(resp_text, nullptr, false);
  if (resp.is_discarded() || !resp.is_object()) {
    r.error_code = "transport_error";
    r.error_message = "protocol response is not a JSON object";
    return r;
  }
  if (resp.contains("error")) {
    const json& e = resp["error"];
    r.ok = false;
    r.error_code = e.value("code", "internal_error");
    r.error_message = e.value("message", "");
    r.retryable = e.value("retryable", false);
    r.details_json = e.contains("details") ? e["details"].dump() : "{}";
    if (e.contains("details") && e["details"].value("deduplicated", false)) r.deduplicated = true;
    if (e.contains("audit_ref")) {
      r.audit_seq = e["audit_ref"].value("seq", uint64_t{0});
      r.has_audit_seq = true;
      r.audit_chain_head = e["audit_ref"].value("chain_head", "");
    }
    return r;
  }
  json result = resp.value("result", json::object());
  r.ok = true;
  r.result_json = result.dump();
  fill_meta_from_result(r, result);
  return r;
}

NormalizedResult UnifiedEntryAdapter::hello() {
  if (!session_id_.empty()) {
    NormalizedResult r;
    r.ok = true;
    r.entry = cfg_.entry;
    r.method = "protocol.hello";
    r.result_json = json{{"session_id", session_id_}, {"already_established", true}}.dump();
    return r;
  }
  json caps = json::array();
  if (cfg_.capabilities.empty()) {
    for (const auto& c : protocol::server_capabilities()) caps.push_back(protocol::capability_string(c));
  } else {
    for (const auto& c : cfg_.capabilities) caps.push_back(c);
  }
  json params = {{"product", std::string("wmf-entry-") + to_string(cfg_.entry)},
                 {"product_version", kProductVersion},
                 {"protocol_min", protocol::kProtocolMinVersion},
                 {"protocol_max", protocol::kProtocolMaxVersion},
                 {"capabilities", caps},
                 {"session_permission_ceiling", cfg_.permission_ceiling}};
  NormalizedResult r = send_envelope("protocol.hello", params.dump(), "", "");
  if (!r.ok) return session_error("protocol.hello", r.request_id, r);
  json result = json::parse(r.result_json, nullptr, false);
  session_id_ = result.value("session_id", "");
  if (session_id_.empty()) {
    NormalizedResult inner;
    inner.error_code = "internal_error";
    inner.error_message = "hello response carried no session_id";
    return session_error("protocol.hello", r.request_id, inner);
  }
  return r;
}

NormalizedResult UnifiedEntryAdapter::call(const std::string& method, const std::string& params_json,
                                           const std::string& idempotency_key, const std::string& request_id) {
  if (method != "protocol.hello" && session_id_.empty()) {
    NormalizedResult h = hello();
    if (!h.ok) return session_error(method, request_id, h);
  }
  return send_envelope(method, params_json, idempotency_key, request_id);
}

NormalizedResult UnifiedEntryAdapter::open_project(const std::string& path, bool write_mode) {
  json params = {{"path", path}, {"mode", write_mode ? "write" : "read_only"}};
  NormalizedResult r = call("project.open", params.dump());
  if (r.ok) {
    bound_path_ = canonical_path_str(path);
    bound_write_ = write_mode;
    last_open_result_json_ = r.result_json;
  }
  return r;
}

NormalizedResult UnifiedEntryAdapter::ensure_open(const std::string& path, bool write_mode) {
  if (!bound_path_.empty() && bound_path_ == canonical_path_str(path) && (bound_write_ || !write_mode)) {
    NormalizedResult r;
    r.ok = true;
    r.entry = cfg_.entry;
    r.method = "project.open";
    r.result_json = last_open_result_json_;
    json result = json::parse(r.result_json, nullptr, false);
    if (!result.is_discarded()) fill_meta_from_result(r, result);
    return r;
  }
  return open_project(path, write_mode);
}

NormalizedResult UnifiedEntryAdapter::create_project(const std::string& path, const std::string& name,
                                                     const std::string& idempotency_key) {
  json params = {{"path", path}};
  if (!name.empty()) params["name"] = name;
  NormalizedResult r = call("project.create", params.dump(), idempotency_key);
  if (r.ok) {
    bound_path_ = canonical_path_str(path);
    bound_write_ = true;
    last_open_result_json_ = r.result_json;
  }
  return r;
}

NormalizedResult UnifiedEntryAdapter::execute_command(const std::string& command, const std::string& params_json,
                                                      const std::string& idempotency_key,
                                                      const std::string& permission, bool explicit_admin,
                                                      bool dry_run, const std::string& request_id) {
  json cmd_params = json::parse(params_json, nullptr, false);
  if (cmd_params.is_discarded() || !cmd_params.is_object()) {
    NormalizedResult r;
    r.entry = cfg_.entry;
    r.method = "command.execute";
    r.request_id = request_id;
    r.error_code = "transport_error";
    r.error_message = "command params is not a JSON object";
    return r;
  }
  json params = {{"command", command}, {"params", cmd_params}};
  if (!permission.empty()) params["permission"] = permission;
  if (explicit_admin) params["explicit_admin_authorization"] = true;
  if (dry_run) params["dry_run"] = true;
  return call("command.execute", params.dump(), idempotency_key, request_id);
}

NormalizedResult UnifiedEntryAdapter::wait_task(const std::string& task_id) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(cfg_.task_wait_timeout_ms);
  NormalizedResult last;
  while (true) {
    NormalizedResult r = call("task.status", json{{"task_id", task_id}}.dump());
    if (!r.ok) return r;
    last = r;
    json status = json::parse(r.result_json, nullptr, false);
    std::string state = status.value("state", "");
    if (task_terminal(state)) {
      if (state == "succeeded" || state == "not_executed") return r;
      NormalizedResult f = r;
      f.ok = false;
      if (status.contains("error")) {
        f.error_code = status["error"].value("code", "internal_error");
        f.error_message = status["error"].value("message", "task ended in state " + state);
      } else {
        f.error_code = state == "cancelled" ? "task_cancelled" : "internal_error";
        f.error_message = "task ended in state " + state;
      }
      f.retryable = false;
      return f;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      NormalizedResult t = r;
      t.ok = false;
      t.error_code = "task_timeout";
      t.error_message = "task did not reach a terminal state within " +
                        std::to_string(cfg_.task_wait_timeout_ms) + " ms; retry with the same idempotency key";
      t.retryable = true;
      t.task_id = task_id;
      return t;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

NormalizedResult UnifiedEntryAdapter::execute_task_and_wait(const std::string& task_obj_json,
                                                            const std::string& idempotency_key,
                                                            const std::string& request_id) {
  json task_obj = json::parse(task_obj_json, nullptr, false);
  if (task_obj.is_discarded() || !task_obj.is_object()) {
    NormalizedResult r;
    r.entry = cfg_.entry;
    r.method = "task.execute";
    r.request_id = request_id;
    r.error_code = "transport_error";
    r.error_message = "task object is not a JSON object";
    return r;
  }
  NormalizedResult r = call("task.execute", json{{"task", task_obj}}.dump(), idempotency_key, request_id);
  if (!r.ok) return r;
  if (r.task_id.empty()) return r;
  NormalizedResult w = wait_task(r.task_id);
  w.method = "task.execute";
  w.request_id = r.request_id;
  w.deduplicated = r.deduplicated || w.deduplicated;
  return w;
}

std::string UnifiedEntryAdapter::protocol_task_from_ai_task(const std::string& ai_task_json, std::string* error) {
  json doc = json::parse(ai_task_json, nullptr, false);
  if (doc.is_discarded() || !doc.is_object()) {
    if (error) *error = "task document is not a JSON object";
    return "";
  }
  if (!doc.contains("task_type") || !doc["task_type"].is_string()) {
    if (error) *error = "task document requires task_type";
    return "";
  }
  json task_obj;
  task_obj["task_type"] = doc["task_type"];
  if (doc.contains("parameters")) task_obj["parameters"] = doc["parameters"];
  else if (doc.contains("params")) task_obj["parameters"] = doc["params"];
  else task_obj["parameters"] = json::object();
  if (doc.contains("permission")) task_obj["permission"] = doc["permission"];
  if (doc.contains("explicit_admin_authorization"))
    task_obj["explicit_admin_authorization"] = doc["explicit_admin_authorization"];
  if (doc.contains("ai_request_id")) task_obj["ai_request_id"] = doc["ai_request_id"];
  if (doc.contains("knowledge_refs")) task_obj["knowledge_refs"] = doc["knowledge_refs"];
  return task_obj.dump();
}

NormalizedResult UnifiedEntryAdapter::call_ai_task(const std::string& method, const std::string& ai_task_json,
                                                   const std::string& idempotency_key,
                                                   const std::string& request_id) {
  std::string err;
  std::string task_obj_json = protocol_task_from_ai_task(ai_task_json, &err);
  if (task_obj_json.empty()) {
    NormalizedResult r;
    r.entry = cfg_.entry;
    r.method = method;
    r.request_id = request_id;
    r.error_code = "schema_violation";
    r.error_message = "task rejected: " + err;
    return r;
  }
  if (method == "task.execute") return execute_task_and_wait(task_obj_json, idempotency_key, request_id);
  json task_obj = json::parse(task_obj_json);
  return call(method, json{{"task", task_obj}}.dump(), idempotency_key, request_id);
}

void UnifiedEntryAdapter::close_project() {
  if (bound_path_.empty() || session_id_.empty()) return;
  (void)call("project.close", "{}");
  bound_path_.clear();
  bound_write_ = false;
  last_open_result_json_.clear();
}

}  // namespace wmf::entry
