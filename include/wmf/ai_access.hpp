#pragma once
// WEFT MODEL FORGE — AI access minimal loop (P1-C6).
//
// AI actors never touch project data directly. A structured AI task is
// parsed strictly (unknown fields are rejected as injection attempts),
// turned into a finite plan of *registered* commands by a deterministic
// planner, preflighted step-by-step against a simulated project state
// (registry/schema/permission/precondition checks plus a full scratch
// execution through the same C5 gates), and only then executed through
// CommandLayer::execute_request with an AI actor. Every submission,
// dry-run, step, rejection, failure and rollback is written to the C5
// hash-chained audit with plan linkage (plan_id + plan_step).
//
// Boundaries (GPT WFM-P1-C5 verdict): no natural-language system, no
// multi-agent autonomy, no raw project/third-party structure injection,
// no unregistered commands, no validation-gate bypass, no admin-only
// commands without explicit authorization, no knowledge/rule self-editing.
#include "wmf/commands.hpp"
#include <string>
#include <vector>

namespace wmf {

struct AiTask {
  std::string ai_request_id;
  std::string actor_id;
  PermissionLevel permission = PermissionLevel::Edit;
  bool explicit_admin_authorization = false;
  std::string task_type;
  std::string params_json = "{}";  // canonical JSON object
  std::string task_json;           // canonical full task document (audit params)
};

struct AiPlanStep {
  int index = 0;
  std::string command;
  std::string params_json = "{}";  // canonical
  std::string target;              // resolved against simulated state
  std::string minimum_permission;
  std::vector<std::string> side_effects;
  std::string effect;
  std::string validation_gate;
};

struct AiPlan {
  std::string plan_id;
  std::string ai_request_id;
  std::string task_type;
  std::vector<AiPlanStep> steps;
  bool valid = false;
  // When invalid: Rejected = denied at parse/preflight stage (registry,
  // schema, permission, precondition, injection); Failed = a simulated
  // execution step failed (command body error or validation-gate
  // interception), i.e. the plan would have rolled back.
  CommandOutcome invalid_outcome = CommandOutcome::Rejected;
  Error invalid_error;
  int failing_step = -1;
  std::string simulated_final_hash;
  std::string knowledge_version = kKnowledgeVersion;
  std::string skill_version = kSkillVersion;
  std::string validation_rules_version = kValidationRulesVersion;
  std::string to_json() const;
};

struct AiExecutionReport {
  Error error;
  CommandOutcome outcome = CommandOutcome::NotExecuted;
  bool dry_run = false;
  bool rolled_back = false;
  std::string plan_id;
  std::string ai_request_id;
  std::string project_hash_before;
  std::string project_hash_after;
  std::string simulated_final_hash;
  AiPlan plan;
  std::vector<CommandResult> step_results;
  std::string message;
  bool ok() const { return error.ok(); }
  std::string to_json() const;
};

class AiAccess {
 public:
  explicit AiAccess(CommandLayer& layer) : layer_(layer) {}

  // Strict task parsing: only the documented fields are accepted; any
  // other key (e.g. an embedded raw "project" structure) is rejected.
  static Result<AiTask> parse_task(const std::string& task_json);
  static std::string task_schema_json();

  // Deterministic planning + simulation. Does not modify the project or
  // the audit chain.
  AiPlan plan(const Project& p, const AiTask& task);

  // Dry-run: plan + audit records (not_executed), project untouched.
  AiExecutionReport dry_run(Project& p, const AiTask& task);

  // Execute: plan, then replay steps through the C5 pipeline. Any step
  // failure rolls the whole plan back to the pre-plan snapshot and writes
  // a rollback audit record.
  AiExecutionReport execute(Project& p, const AiTask& task);

 private:
  CommandLayer& layer_;
  AiPlan build_plan(const Project& p, const AiTask& task, Error& err);
  CommandResult audit_plan_event(Project& p, const AiTask& task, const AiPlan& plan,
                                 const std::string& command, CommandOutcome outcome,
                                 bool executed, bool committed, bool rolled_back,
                                 const std::string& message, const std::string& error_code = "");
};

}  // namespace wmf
