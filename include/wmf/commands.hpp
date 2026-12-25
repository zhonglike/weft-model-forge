#pragma once
// WEFT MODEL FORGE — command capability layer + audit (P1-C5).
//
// Core non-substitutable boundary (ADR-0001): the asset data model, edit
// command/transaction model, geometry kernel interfaces, validation rule
// execution, project/exchange protocols and this AI command layer are
// self-developed core. Third-party structures may only enter through adapter
// I/O (e.g. glTF import/export); they never become the internal source of
// truth and never appear in command parameters. Every mutation of a Project
// by an interactive or AI actor goes through a registered command here:
// registry lookup -> parameter schema validation -> permission check ->
// precondition check -> transactional execution -> validation gate ->
// commit or rollback -> hash-chained audit record.
#include "wmf/types.hpp"
#include "wmf/validation.hpp"
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace wmf {

enum class ActorKind { Human, Ai, System, Engine };  // Engine: P2-01 protocol engine clients
enum class PermissionLevel { ReadOnly = 0, Edit = 1, Admin = 2 };

// Audit outcome taxonomy (P1-C5): every command attempt ends in exactly one.
//  Succeeded   — executed and (for mutations) committed.
//  Rejected    — denied before commit by registry/schema/permission/
//                precondition/validation gate; project unchanged.
//  Failed      — command body ran and errored (or threw); rolled back.
//  NotExecuted — preflight/dry-run only; body never ran, project unchanged.
enum class CommandOutcome { Succeeded, Rejected, Failed, NotExecuted };

enum class CommandEffect { ReadOnly, AssetMutation, ProjectGovernance };

// Validation gate applied to a mutating command's tentative result.
//  Required       — any post-command BLOCKER rolls the transaction back.
//  RepairProgress — commits only when no new blocker appears and the blocker
//                   count strictly decreases (or reaches zero); the project
//                   may remain unqualified while being repaired.
//  None           — read-only commands (validation still recorded).
enum class ValidationGatePolicy { None, Required, RepairProgress };

enum class Undoability { Undoable, NotUndoable, ReadOnly };

struct ActorContext {
  std::string id = "local_user";
  ActorKind kind = ActorKind::Human;
  PermissionLevel permission = PermissionLevel::Admin;
  std::string session_id;
};

struct CommandRequest {
  std::string command;
  std::string params_json = "{}";
  ActorContext actor;
  std::string request_id;  // caller-supplied; generated when empty
  std::string target;      // caller assertion; resolved target wins in audit
  bool dry_run = false;    // preflight only -> NotExecuted audit record
  std::string plan_id;     // P1-C6: AI plan this step belongs to (empty = direct)
  int plan_step = -1;      // P1-C6: step index within the plan (-1 = direct)
};

struct CommandDescriptor;
struct CommandContext {
  Project& project;
  const CommandRequest& request;
  const CommandDescriptor& descriptor;
};

using CommandFn = std::function<Error(CommandContext&, const std::string& params_json)>;
using CommandPreconditionFn = std::function<Error(const Project&, const std::string& params_json)>;
using CommandTargetFn = std::function<std::string(const Project&, const std::string& params_json)>;

// Registered command metadata. Registration validates the descriptor
// (id shape, parameter schema document, duplicate ids) so the registry is
// the single, inspectable capability surface for UI/MCP/Skill/Direct layers.
struct CommandDescriptor {
  std::string id;
  std::string version = "1.0.0";
  std::string description;
  std::string params_schema_json = "{\"type\":\"object\",\"additionalProperties\":false}";
  std::vector<std::string> preconditions;
  std::vector<std::string> side_effects;
  std::vector<std::string> knowledge_refs;
  std::vector<std::string> adr_refs;
  PermissionLevel minimum_permission = PermissionLevel::Edit;
  CommandEffect effect = CommandEffect::AssetMutation;
  ValidationGatePolicy validation_gate = ValidationGatePolicy::Required;
  Undoability undoability = Undoability::Undoable;
  std::string target_kind = "project";
  CommandPreconditionFn precondition_fn;  // optional; runs before the body
  CommandTargetFn target_fn;              // optional; resolves audit target
};

struct AuditRecord {
  uint64_t seq = 0;
  std::string transaction_id;
  std::string request_id;
  std::string timestamp_utc;
  std::string actor_id;
  std::string actor_kind;        // human | ai | system
  std::string actor_permission;  // read_only | edit | admin
  std::string command;
  std::string command_version;
  std::string target;
  std::string params_json;       // canonical JSON when parseable, else raw
  std::string params_sha256;
  CommandOutcome outcome = CommandOutcome::NotExecuted;
  std::string result;            // legacy summary: ok | rejected: ... | error: ... | not_executed: ...
  bool executed = false;         // command body ran
  bool committed = false;        // transaction committed (mutations)
  bool rolled_back = false;
  bool committed_with_blockers = false;  // repair-progress commits only
  std::string error_code;        // empty on success
  std::string message;
  std::string project_hash_before;
  std::string project_hash_after;
  std::string validation_status_before;
  std::string validation_status_after;
  size_t blocker_count_before = 0;
  size_t blocker_count_after = 0;
  std::vector<std::string> blocking_rule_ids;
  std::vector<std::string> new_blocking_rule_ids;
  std::string knowledge_version = kKnowledgeVersion;
  std::string skill_version = kSkillVersion;
  std::string validation_rules_version = kValidationRulesVersion;
  std::string previous_audit_hash;  // hash chain (genesis = 64 zeros)
  std::string audit_hash;           // sha256(previous + canonical record)
  // P1-C6 AI plan linkage. Serialized only when plan_id is non-empty so
  // pre-C6 audit chains keep byte-identical canonical records and hashes.
  std::string plan_id;
  int plan_step = -1;
};

struct CommandResult {
  Error error;
  CommandOutcome outcome = CommandOutcome::NotExecuted;
  uint64_t audit_seq = 0;
  std::string transaction_id;
  bool executed = false;
  bool committed = false;
  bool rolled_back = false;
  std::string project_hash_before;
  std::string project_hash_after;
  ValidationReport validation_before;
  ValidationReport validation_after;
  std::vector<std::string> blocking_rule_ids;
  std::vector<std::string> new_blocking_rule_ids;
  std::string message;
  bool ok() const { return error.ok(); }
};

class CommandLayer {
 public:
  using ClockFn = std::function<std::string()>;  // returns UTC ISO-8601
  explicit CommandLayer(ClockFn clock = {});
  void set_clock(ClockFn clock) { clock_ = std::move(clock); }

  // Registry. register_command validates the descriptor and rejects
  // duplicates/invalid schemas; the legacy overload builds a minimal
  // descriptor (used only by tests/tools, never by built-in commands).
  Error register_command(CommandDescriptor descriptor, CommandFn fn);
  Error register_command(const std::string& name, CommandFn fn, const std::string& description);
  std::vector<std::string> command_names() const;
  const CommandDescriptor* descriptor(const std::string& name) const;
  std::string describe(const std::string& name) const;
  std::string registry_json() const;

  // Full request path with audit. Legacy execute() wraps a local admin actor.
  CommandResult execute_request(Project& p, const CommandRequest& request);
  Error execute(Project& p, const std::string& name, const std::string& params_json);

  // P1-C6: side-effect-free preflight (registry, actor, schema, permission,
  // precondition) against a given project state. No audit record, no
  // execution. Used by the AI planner to validate plan steps against a
  // simulated state before any real execution.
  Error preflight_request(const Project& p, const CommandRequest& request) const;

  // P1-C6: append a plan-level audit event (plan submission, dry-run,
  // completion, rollback). Fills seq/transaction/chain hash, project hashes
  // and validation summary from the current project state. The caller sets
  // command/outcome/actor/plan fields/message; outcome semantics match
  // CommandOutcome. Returns the stored record's result view.
  CommandResult record_event(Project& p, AuditRecord rec);

  // P1-C6 plan atomicity support: snapshot/rollback of the undo stack depth
  // so a failed multi-step plan can restore the exact pre-plan state.
  size_t undo_depth() const { return undo_stack_.size(); }
  void truncate_undo(size_t depth);

  CommandResult undo_request(Project& p, const ActorContext& actor, const std::string& request_id = "");
  CommandResult redo_request(Project& p, const ActorContext& actor, const std::string& request_id = "");
  Error undo(Project& p);
  Error redo(Project& p);
  bool can_undo() const { return !undo_stack_.empty(); }
  bool can_redo() const { return !redo_stack_.empty(); }

  // Audit log: hash-chained, exportable and reloadable with verification.
  const std::vector<AuditRecord>& audit_log() const { return audit_; }
  std::string audit_json() const;
  std::string audit_chain_head() const;
  bool verify_audit_chain(std::string* error = nullptr) const;
  static bool verify_audit_records(const std::vector<AuditRecord>& records, std::string* error = nullptr);
  Error load_audit_json(const std::string& json_text);  // verifies; fail-closed

 private:
  struct RegisteredCommand {
    CommandDescriptor descriptor;
    CommandFn fn;
  };
  std::map<std::string, RegisteredCommand> commands_;
  std::vector<Project> undo_stack_;
  std::vector<Project> redo_stack_;
  std::vector<AuditRecord> audit_;
  uint64_t next_seq_ = 1;
  ClockFn clock_;

  std::string now_utc() const;
  AuditRecord& append_audit(AuditRecord rec);  // assigns seq/txn/chain hash
  CommandResult finish(Project& p, AuditRecord& rec, const ValidationReport& before,
                       const ValidationReport& after);
};

const char* to_string(ActorKind k);
const char* to_string(PermissionLevel p);
const char* to_string(CommandOutcome o);
const char* to_string(ErrorCode c);

}  // namespace wmf
