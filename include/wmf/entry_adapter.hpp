#pragma once
// WEFT MODEL FORGE — unified entry adapter (P2-02).
//
// MCP / Direct CLI / Skill converge on ONE adapter over ONE ProtocolServer
// over the C5 Command Layer (WFM-P2-01 verdict, P2-02 authorization).
// Entries only parse arguments, adapt to the protocol and present results;
// they never copy command execution, validation, transaction or audit
// logic and never write project files, asset directories, lock files or
// audit chains directly. Every mutation passes actor authorization,
// capability negotiation, idempotency, the single-writer lock, the
// transaction/validation gate and audit inside the protocol layer.
//
// All entries return the same NormalizedResult contract for the same
// request: shared method names, params schemas (protocol::method_schemas_json),
// idempotency fingerprinting, error structure/codes, task state machine and
// audit association, all produced by the protocol layer — never re-invented
// per entry. Evidence scope: PREPARATORY / mock_engine (WF-LAB-001 P2-03B
// freeze; no real engine integration claim, P2-03C/D NOT YET AUTHORIZED).
#include "wmf/protocol.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace wmf::entry {

enum class EntryKind { Mcp, Cli, Skill };
const char* to_string(EntryKind k);

struct EntryConfig {
  EntryKind entry = EntryKind::Cli;
  std::string actor_id = "local_user";
  std::string actor_kind = "human";           // human | ai | system | engine
  std::string permission_ceiling = "edit";    // read_only | edit | admin
  std::vector<std::string> capabilities;      // empty = all server capabilities
  protocol::ServerConfig server;
  int task_wait_timeout_ms = 120000;          // execute_task_and_wait bound
};

// Normalized result contract (P2-02 design §2). error codes pass through
// the protocol closed set; the adapter adds only task_timeout (retryable,
// carries task_id), transport_error (unparseable envelope) and
// session_error (hello/open failure wrapper, inner code kept in details).
struct NormalizedResult {
  bool ok = false;
  std::string error_code;
  std::string error_message;
  bool retryable = false;
  std::string details_json = "{}";
  std::string result_json;  // protocol result payload ("" when none)
  std::string method;
  std::string request_id;
  std::string task_id;
  bool deduplicated = false;
  std::string project_hash_after;
  uint64_t audit_seq = 0;
  bool has_audit_seq = false;
  std::string audit_chain_head;
  EntryKind entry = EntryKind::Cli;

  std::string normalized_json() const;
};

class UnifiedEntryAdapter {
 public:
  explicit UnifiedEntryAdapter(EntryConfig cfg);
  ~UnifiedEntryAdapter();
  UnifiedEntryAdapter(const UnifiedEntryAdapter&) = delete;
  UnifiedEntryAdapter& operator=(const UnifiedEntryAdapter&) = delete;

  // One protocol call. Auto-hellos on first use. When idempotency_key is
  // empty for a method that requires one, a unique key is generated (pass
  // an explicit key for cross-entry / retry deduplication). request_id
  // defaults to a generated unique id.
  NormalizedResult call(const std::string& method, const std::string& params_json = "{}",
                        const std::string& idempotency_key = "", const std::string& request_id = "");

  NormalizedResult hello();
  NormalizedResult open_project(const std::string& path, bool write_mode);
  // Opens when unbound or when a read binding must upgrade to write;
  // otherwise returns the cached binding result without a protocol call.
  NormalizedResult ensure_open(const std::string& path, bool write_mode);
  NormalizedResult create_project(const std::string& path, const std::string& name = "",
                                  const std::string& idempotency_key = "");
  NormalizedResult execute_command(const std::string& command, const std::string& params_json,
                                   const std::string& idempotency_key = "", const std::string& permission = "",
                                   bool explicit_admin = false, bool dry_run = false,
                                   const std::string& request_id = "");
  // task.execute + poll task.status to a terminal state. Terminal
  // non-success maps to ok=false with the task's error code; waiting past
  // task_wait_timeout_ms returns task_timeout (retryable, task_id set) and
  // the same idempotency key retry returns the original task.
  NormalizedResult execute_task_and_wait(const std::string& task_obj_json,
                                         const std::string& idempotency_key = "",
                                         const std::string& request_id = "");
  NormalizedResult wait_task(const std::string& task_id);
  // C6 AiTask document entry (CLI ai-*, MCP task tools, Skill workflow):
  // converts {task_type, params, permission, ...} to the protocol task
  // object and dispatches task.plan / task.dry_run / task.execute (waiting
  // for execute). Conversion failures return schema_violation without
  // sending anything.
  NormalizedResult call_ai_task(const std::string& method, const std::string& ai_task_json,
                                const std::string& idempotency_key = "", const std::string& request_id = "");

  void close_project();
  void shutdown();
  bool session_ready() const { return !session_id_.empty(); }
  const std::string& session_id() const { return session_id_; }
  const EntryConfig& config() const { return cfg_; }

  // AiTask document -> protocol task object JSON ("" + *error on failure).
  static std::string protocol_task_from_ai_task(const std::string& ai_task_json, std::string* error = nullptr);

 private:
  NormalizedResult send_envelope(const std::string& method, const std::string& params_json,
                                 const std::string& idempotency_key, const std::string& request_id);
  NormalizedResult session_error(const std::string& method, const std::string& request_id,
                                 const NormalizedResult& inner);
  std::string next_id(const std::string& prefix);
  std::string generate_idempotency_key();

  EntryConfig cfg_;
  std::unique_ptr<protocol::ProtocolServer> server_;
  std::string session_id_;
  std::string bound_path_;
  bool bound_write_ = false;
  std::string last_open_result_json_;
  uint64_t counter_ = 0;
  bool shut_down_ = false;
};

}  // namespace wmf::entry
