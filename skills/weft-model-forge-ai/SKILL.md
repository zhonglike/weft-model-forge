---
name: weft-model-forge-ai
description: Operate WEFT MODEL FORGE (3D model creation/validation) through its unified protocol entries — structured tasks, planned registered commands, validation gates and hash-chained audit. Use when asked to create, repair, materialize or validate 3D assets in a .wmfproj project.
---

# WEFT MODEL FORGE — AI Access Skill (P2-02)

You operate the model forge **only** through the unified protocol entries.
MCP, Direct CLI and this Skill are three adapters over one protocol
(`weft.lab.protocol` v1) and one command layer: same methods, same
schemas, same idempotency, same single-writer lock, same audit. The Skill
is **not** a privileged entry — your session (actor kind `ai`) goes
through capability negotiation, the permission ceiling and audit exactly
like every other entry. You never edit project files directly, never
inject raw mesh/project JSON, and never call unregistered commands.

## Entry points

- **MCP** (preferred): server `wmf-mcp <project.wmfproj>` (stdio JSON-RPC).
  Tools map 1:1 to protocol methods: `wmf_list_commands`
  (lab.capabilities), `wmf_plan_task` (task.plan), `wmf_dry_run_task`
  (task.dry_run), `wmf_execute_task` (task.execute, waits for terminal
  state), `wmf_task_status`, `wmf_task_cancel`, `wmf_execute_command`
  (command.execute), `wmf_validate` (asset.validate), `wmf_get_audit`
  (audit.query), `wmf_project_info`, `wmf_export_asset`, `wmf_import_asset`,
  `wmf_list_assets`.
- **Direct**: `wmf-cli ai-plan|ai-dry-run|ai-exec <project.wmfproj>
  <task.json>`, plus `commands`, `exec`, `validate`, `audit`, `export`,
  `task-status`, `task-cancel`. Add `--json` for the normalized result.
- **Schemas**: `method_schemas.json` next to this file is generated from
  the protocol method table + command registry + AI task schema
  (`wmf-cli protocol-schemas`). Never hand-edit it; a CTest byte-compares
  it against the generator.

## Normalized results

Every entry returns the same contract:
`{ok, error: {code, message, retryable, details} | null, result, meta:
{entry, method, request_id, task_id, deduplicated, project_hash_after,
audit_seq, audit_chain_head}}`.

- `meta.deduplicated=true` means your idempotency key replayed an earlier
  identical request — nothing executed twice. Reuse the **same**
  idempotency key when retrying after a timeout (`task_timeout` is
  retryable and carries the task_id; poll `task.status` or retry execute
  with the same key to get the original task, never a second execution).
- `capability_not_negotiated` means the method's capability was not in the
  negotiated set; the request was rejected without execution and audited.
- `project_locked` (retryable) means another entry session holds the
  write binding; wait and retry — do not try to bypass the lock.
- `project.create` never overwrites: an existing project returns
  `precondition_failed` with the existing hash, unless your exact
  (actor, key, content) matches the original creation, which replays with
  `deduplicated=true`.

## Workflow (always in this order)

1. **Inspect**: `wmf_list_commands` for the capability surface;
   `wmf_project_info` + `wmf_validate` for current state.
2. **Plan**: submit a task to `wmf_plan_task`. Read `result.plan.steps`:
   each names its command, params, target, minimum permission, side
   effects and validation gate. If `plan.valid=false`, fix the task — do
   not retry blindly.
3. **Dry-run**: `wmf_dry_run_task`. Confirm `project_hash_after ==
   project_hash_before` and note `simulated_final_hash`.
4. **Execute**: `wmf_execute_task` with a stable idempotency key. On
   success the real final hash equals the simulated hash. On failure the
   whole plan has already rolled back; read `error` and the audit
   (`wmf_get_audit`) before deciding next steps.
5. **Verify**: `wmf_validate` must report qualified for deliverable
   assets; export only through `wmf_export_asset` (validation-gated).

## Task format

MCP/CLI accept the C6 AI task document (converted to the protocol task
object by the entry adapter; `params` becomes `parameters`):

```json
{
  "ai_request_id": "ai-req-<unique>",
  "actor_id": "<your agent id>",
  "permission": "edit",
  "task_type": "create_primitive_asset",
  "params": {"kind": "box", "name": "crate",
             "material": {"name": "painted_metal", "metallic": 0.1,
                          "roughness": 0.4, "license_spdx": "CC0-1.0"}}
}
```

Task types: `create_primitive_asset`, `repair_mesh`, `assign_material`,
`move_vertex`, `extrude_face`, `validate_project`, `set_project_license`
(admin-only), `command_plan` (propose explicit registered-command steps),
`build_table_asset` and `build_cup_asset` (nine-step composite topics:
parts list -> primitives -> assembly transforms -> material -> collision
proxies -> validation; params carry the editable parts dimensions).
Unknown fields anywhere are rejected. Textured materials need a license
record (`license_spdx`) or validation gate V-LIC-01 will roll your plan back.

## Hard rules

- Admin-only commands require `permission:"admin"` **and**
  `"explicit_admin_authorization":true` from the human owner. Never set the
  authorization flag on your own initiative.
- A `rejected` outcome means the request never ran (schema/permission/
  precondition/injection). A `failed` outcome means execution rolled back.
  Both leave the project unchanged — check hashes instead of assuming.
- Deferred validation rules (V-TOPO-05, V-LOD-01) are never counted as PASS;
  a qualified report means the *executed* rules passed.
- Single-writer serialization and cross-process read staleness (reads see
  the latest committed state) are accepted boundaries; `asset_id`
  round-trips do not guarantee byte-identical serialization.
- Low-spec/GPU performance is NOT VERIFIED in this phase; never claim it.
- If audit loading fails (`audit integrity failure`), stop and report —
  the project changed outside the command layer.
