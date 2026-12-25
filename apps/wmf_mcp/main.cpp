// wmf-mcp: MCP (Model Context Protocol) server for WEFT MODEL FORGE.
//
// P2-02 three-entry unification: MCP is a protocol client/adapter, not a
// second command layer. Every tool maps to a weft.lab.protocol method and
// runs through wmf::entry::UnifiedEntryAdapter -> ProtocolServer -> C5
// Command Layer (capability negotiation, permission ceiling, idempotency,
// single-writer lock, validation gate, hash-chained audit). Tool
// inputSchemas derive from protocol::method_schemas_json() — the same
// generated document behind `wmf-cli protocol-schemas` and the Skill's
// method_schemas.json — and tool result text is the shared
// NormalizedResult JSON. Transport: line-delimited JSON-RPC 2.0 over stdio.
//
// Usage: wmf-mcp <project.wmfproj>
// Actor: WMF_ACTOR_ID env (default "mcp-client"), kind "ai". The session
// ceiling is admin so task-declared permissions govern (effective =
// min(ceiling, declared)); admin commands still require the task/tool to
// declare permission "admin" plus explicit_admin_authorization.
#include "wmf/entry_adapter.hpp"
#include "wmf/protocol.hpp"
#include <nlohmann/json.hpp>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

using namespace wmf;
using nlohmann::json;
using entry::NormalizedResult;
using entry::UnifiedEntryAdapter;

namespace {

std::string g_project_path;
std::unique_ptr<UnifiedEntryAdapter> g_adapter;

json tool_result(const std::string& text, bool is_error) {
  return {{"content", json::array({{{"type", "text"}, {"text", text}}})}, {"isError", is_error}};
}

json normalized_tool_result(const NormalizedResult& r, bool is_error) {
  return tool_result(r.normalized_json(), is_error);
}

json result_of(const NormalizedResult& r) {
  json j = json::parse(r.result_json, nullptr, false);
  return j.is_discarded() ? json::object() : j;
}

std::string task_text_from_args(const json& args, bool& ok) {
  ok = false;
  if (!args.contains("task")) return "";
  if (args["task"].is_string()) { ok = true; return args["task"].get<std::string>(); }
  if (args["task"].is_object()) { ok = true; return args["task"].dump(); }
  return "";
}

json call_tool(const std::string& name, const json& args) {
  UnifiedEntryAdapter& adapter = *g_adapter;
  std::string idem = args.value("idempotency_key", "");
  auto ensure = [&](bool write_mode) -> NormalizedResult { return adapter.ensure_open(g_project_path, write_mode); };

  if (name == "wmf_list_commands") {
    NormalizedResult r = adapter.call("lab.capabilities");
    return normalized_tool_result(r, !r.ok);
  }
  if (name == "wmf_plan_task" || name == "wmf_dry_run_task" || name == "wmf_execute_task") {
    bool ok = false;
    std::string task_text = task_text_from_args(args, ok);
    if (!ok) return tool_result("error: arguments.task (object or JSON string) is required", true);
    bool write_mode = name != "wmf_plan_task";
    NormalizedResult open = ensure(write_mode);
    if (!open.ok) return normalized_tool_result(open, true);
    std::string method = name == "wmf_plan_task" ? "task.plan" : name == "wmf_dry_run_task" ? "task.dry_run" : "task.execute";
    NormalizedResult r = adapter.call_ai_task(method, task_text, idem);
    bool is_error = !r.ok;
    if (r.ok && method != "task.execute") {
      // Plan/dry-run are protocol successes even for an invalid plan; the
      // tool-level error mirrors the plan verdict (C6 semantics).
      is_error = !result_of(r).value("plan", json::object()).value("valid", false);
    }
    return normalized_tool_result(r, is_error);
  }
  if (name == "wmf_task_status" || name == "wmf_task_cancel") {
    NormalizedResult open = ensure(name == "wmf_task_cancel");
    if (!open.ok) return normalized_tool_result(open, true);
    NormalizedResult r = adapter.call(name == "wmf_task_status" ? "task.status" : "task.cancel",
                                      json{{"task_id", args.value("task_id", "")}}.dump());
    return normalized_tool_result(r, !r.ok);
  }
  if (name == "wmf_execute_command") {
    NormalizedResult open = ensure(true);
    if (!open.ok) return normalized_tool_result(open, true);
    json params = args.value("params", json::object());
    NormalizedResult r = adapter.execute_command(args.value("command", ""), params.dump(), idem,
                                                 args.value("permission", "edit"),
                                                 args.value("explicit_admin_authorization", false),
                                                 args.value("dry_run", false));
    return normalized_tool_result(r, !r.ok);
  }
  if (name == "wmf_validate") {
    NormalizedResult open = ensure(false);
    if (!open.ok) return normalized_tool_result(open, true);
    NormalizedResult r = adapter.call("asset.validate");
    return normalized_tool_result(r, !r.ok);
  }
  if (name == "wmf_get_audit") {
    NormalizedResult open = ensure(false);
    if (!open.ok) return normalized_tool_result(open, true);
    json params = json::object();
    for (const char* k : {"scope", "request_id", "task_id", "actor_id", "from_seq", "limit"})
      if (args.contains(k)) params[k] = args[k];
    NormalizedResult r = adapter.call("audit.query", params.dump());
    return normalized_tool_result(r, !r.ok);
  }
  if (name == "wmf_project_info") {
    NormalizedResult open = ensure(false);
    if (!open.ok) return normalized_tool_result(open, true);
    NormalizedResult r = adapter.call("project.info");
    return normalized_tool_result(r, !r.ok);
  }
  if (name == "wmf_export_asset") {
    NormalizedResult open = ensure(true);
    if (!open.ok) return normalized_tool_result(open, true);
    json params = {{"glb_path", args.value("glb_path", "")}};
    if (args.contains("manifest_path")) params["manifest_path"] = args["manifest_path"];
    if (args.contains("test_export")) params["test_export"] = args["test_export"];
    NormalizedResult r = adapter.call("asset.export", params.dump(), idem);
    return normalized_tool_result(r, !r.ok);
  }
  if (name == "wmf_import_asset") {
    NormalizedResult open = ensure(true);
    if (!open.ok) return normalized_tool_result(open, true);
    json params = {{"glb_path", args.value("glb_path", "")}};
    if (args.contains("expected_content_hash")) params["expected_content_hash"] = args["expected_content_hash"];
    NormalizedResult r = adapter.call("asset.import", params.dump(), idem);
    return normalized_tool_result(r, !r.ok);
  }
  if (name == "wmf_list_assets") {
    NormalizedResult open = ensure(false);
    if (!open.ok) return normalized_tool_result(open, true);
    NormalizedResult r = adapter.call("asset.list");
    return normalized_tool_result(r, !r.ok);
  }
  return tool_result("error: unknown tool: " + name, true);
}

json method_params_schema(const json& schemas, const std::string& method) {
  for (const auto& m : schemas.value("methods", json::array()))
    if (m.value("method", "") == method) return m.value("params_schema", json::object());
  return {{"type", "object"}, {"additionalProperties", false}, {"properties", json::object()}};
}

json with_idempotency_key(json schema) {
  schema["properties"]["idempotency_key"] = {{"type", "string"}};
  return schema;
}

json tools_list() {
  json schemas = json::parse(protocol::method_schemas_json());
  json ai_task_schema = schemas.value("ai_task_schema", json::object());
  auto tool = [](const char* name, const char* desc, json schema) {
    return json{{"name", name}, {"description", desc}, {"inputSchema", schema}};
  };
  json task_input = {{"type", "object"},
                     {"additionalProperties", false},
                     {"required", json::array({"task"})},
                     {"properties",
                      {{"task", ai_task_schema}, {"idempotency_key", {{"type", "string"}}}}}};
  json empty_input = {{"type", "object"}, {"additionalProperties", false}, {"properties", json::object()}};
  return {{"tools", json::array({
      tool("wmf_list_commands", "List negotiated capabilities and registered WMF commands with schemas, permissions and validation gates (lab.capabilities)", empty_input),
      tool("wmf_plan_task", "Plan a structured AI task into registered-command steps (task.plan; no execution, no audit write)", task_input),
      tool("wmf_dry_run_task", "Dry-run a structured AI task: preflight + simulation, audit not_executed records, project unchanged (task.dry_run)", task_input),
      tool("wmf_execute_task", "Execute a structured AI task through the C5 command pipeline with validation gate, rollback and hash-chained audit; waits for the terminal task state (task.execute)", task_input),
      tool("wmf_task_status", "Query a task's state by task_id (task.status)", method_params_schema(schemas, "task.status")),
      tool("wmf_task_cancel", "Request step-boundary cancellation of a task; the whole plan rolls back (task.cancel)", method_params_schema(schemas, "task.cancel")),
      tool("wmf_execute_command", "Execute one registered command through the C5 pipeline (command.execute)", with_idempotency_key(method_params_schema(schemas, "command.execute"))),
      tool("wmf_validate", "Run the validation engine on the current project (asset.validate)", empty_input),
      tool("wmf_get_audit", "Query the hash-chained project or protocol audit log (audit.query)", method_params_schema(schemas, "audit.query")),
      tool("wmf_project_info", "Project identity, counts, content hash and audit head (project.info)", empty_input),
      tool("wmf_export_asset", "Export the project as GLB through the validation gate (asset.export)", with_idempotency_key(method_params_schema(schemas, "asset.export"))),
      tool("wmf_import_asset", "Import a GLB into the bound project, replacing meshes/materials/skeleton (asset.import)", with_idempotency_key(method_params_schema(schemas, "asset.import"))),
      tool("wmf_list_assets", "List the bound project's asset reference and meshes (asset.list)", empty_input),
  })}};
}

void send(const json& j) {
  std::cout << j.dump() << "\n";
  std::cout.flush();
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: wmf-mcp <project.wmfproj>\n");
    return 2;
  }
  g_project_path = argv[1];
  entry::EntryConfig cfg;
  cfg.entry = entry::EntryKind::Mcp;
#ifdef _WIN32
  char* actor_buf = nullptr;
  size_t actor_len = 0;
  std::string actor_env_str;
  if (_dupenv_s(&actor_buf, &actor_len, "WMF_ACTOR_ID") == 0 && actor_buf) {
    actor_env_str = actor_buf;
    std::free(actor_buf);
  }
  cfg.actor_id = !actor_env_str.empty() ? actor_env_str : "mcp-client";
#else
  const char* actor_env = std::getenv("WMF_ACTOR_ID");
  cfg.actor_id = actor_env && *actor_env ? actor_env : "mcp-client";
#endif
  cfg.actor_kind = "ai";
  cfg.permission_ceiling = "admin";
  g_adapter = std::make_unique<UnifiedEntryAdapter>(cfg);
  {
    NormalizedResult probe = g_adapter->open_project(g_project_path, false);
    if (!probe.ok) {
      std::fprintf(stderr, "wmf-mcp: cannot load project: %s\n", probe.error_message.c_str());
      return 1;
    }
  }
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line.empty()) continue;
    json req = json::parse(line, nullptr, false);
    if (req.is_discarded() || !req.is_object()) continue;
    std::string method = req.value("method", "");
    bool has_id = req.contains("id") && !req["id"].is_null();
    json id = has_id ? req["id"] : json(nullptr);
    auto reply = [&](json result) {
      if (has_id) send({{"jsonrpc", "2.0"}, {"id", id}, {"result", result}});
    };
    auto reply_error = [&](int code, const std::string& msg) {
      if (has_id) send({{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", msg}}}});
    };
    if (method == "initialize") {
      reply({{"protocolVersion", "2024-11-05"},
             {"capabilities", {{"tools", json::object()}}},
             {"serverInfo", {{"name", "weft-model-forge"}, {"version", kProductVersion}}}});
    } else if (method == "notifications/initialized" || method.rfind("notifications/", 0) == 0) {
      continue;
    } else if (method == "ping") {
      reply(json::object());
    } else if (method == "tools/list") {
      reply(tools_list());
    } else if (method == "tools/call") {
      json params = req.value("params", json::object());
      std::string name = params.value("name", "");
      json args = params.value("arguments", json::object());
      reply(call_tool(name, args));
    } else {
      reply_error(-32601, "method not found: " + method);
    }
  }
  g_adapter->shutdown();
  return 0;
}
