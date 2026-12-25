# P1-C6 AI 接入最小闭环 — 设计

基线：`d86150a`（P1-C5 关闭裁决见 `docs/reviews/WFM_P1_C5_VERDICT.md`）。
实现：`include/wmf/ai_access.hpp`、`src/ai_access.cpp`；接入：`apps/wmf_mcp/`（MCP Server）、
`apps/wmf_cli/`（Direct：`ai-plan`/`ai-dry-run`/`ai-exec`）、`skills/weft-model-forge-ai/SKILL.md`（Skill）。

## 1. 边界总则

AI 不是第二个编辑器内核。AI 只能提交**结构化任务**；任务被确定性规划器翻译成
**已注册命令**的有限步骤计划；每一步都经过 C5 的完整管线
（注册表 → schema → 权限 → 前置条件 → 快照事务 → 验证门 → 哈希链审计）。
AI 永远不能：直接写项目数据、注入原始项目/第三方结构、调用未注册命令、
绕过验证门、以 edit 权限调用 admin-only 命令、修改知识库/规则库/ADR、
关闭验证规则。本阶段不接外部 LLM API（凭据归所有者，未授权不接入）；
规划器是确定性规则实现，任务类型是有限集合。

## 2. AI 请求（任务）数据结构

```json
{
  "ai_request_id": "ai-req-001",
  "actor_id": "ai-agent-1",
  "permission": "edit",
  "explicit_admin_authorization": false,
  "task_type": "create_primitive_asset",
  "params": { }
}
```

严格解析（`AiAccess::parse_task`）：顶层只允许上述六个字段，出现任何其他键
（例如内嵌的 `"project"` 原始结构）即以 `schema_violation` 拒绝——这是原始结构
注入的第一道拦截。`permission ∈ read_only|edit|admin`，缺省 `edit`。
`ai_request_id`/`actor_id`/`task_type` 为必填非空字符串（≤128）。
机器可读 schema：`AiAccess::task_schema_json()`（MCP 工具 inputSchema 同源）。

任务类型（有限集合，参数均有字段白名单，命令层 schema 再校验一遍）：

| task_type | params 要点 | 生成的计划步骤 |
|---|---|---|
| `create_primitive_asset` | kind（五基础体）、尺寸、material? | create_primitive → recompute_normals → compute_tangents → [set_material] → validate |
| `repair_mesh` | mesh、weld?（显式请求才焊接）、weld_tolerance?、flip?、tangents?、weights? | [weld_vertices] → [flip_normals] → recompute_normals → [compute_tangents] → [normalize_weights] → validate。焊接默认关闭：对带 UV 接缝的网格焊接会塌接缝，验证门 V-UV-02 会正确拦截并回滚 |
| `assign_material` | mesh、material | set_material → validate |
| `move_vertex` | mesh、vertex、delta | move_vertex → recompute_normals → validate |
| `extrude_face` | mesh、face、distance | extrude_face → recompute_normals → validate |
| `validate_project` | （空） | validate |
| `set_project_license` | license_spdx、commercial_use、evidence_ref | set_project_license（admin-only） |
| `command_plan` | steps[{command, params}]（1..32） | AI 提议的步骤原样进入计划校验 |

`command_plan` 是 AI 自由提议路径：步骤不因「AI 提议」而获得任何豁免，
每步照常走注册表/schema/权限/前置/验证门。

## 3. 计划数据结构

`AiPlan`：`plan_id`（确定性派生：sha256(ai_request_id|task_type|params|审计长度) 前 12 位）、
`ai_request_id`、`task_type`、步骤表、`valid`、失效分类、`simulated_final_hash`、
三版本绑定（knowledge/skill/vrules）。每步 `AiPlanStep`：
`index`、`command`、规范化 `params_json`、对模拟状态解析的 `target`、
`minimum_permission`、`side_effects`（取自命令 descriptor）、`effect`、`validation_gate`。
计划 JSON 见 `AiPlan::to_json()`。

## 4. 规划与预检（执行前）

`AiAccess::plan()` 两阶段，**不修改真实项目、不写审计**：

1. **构建**：按任务类型生成步骤；参数白名单/类型/有限性检查；mesh 索引在计划时校验。
2. **模拟**：复制项目为模拟状态，逐步：
   - 注册表查找（未注册 → 计划失效，`rejected`）；
   - admin 规则：步骤要求 admin 时，任务必须同时具备 `permission=admin` 与
     `explicit_admin_authorization=true`，否则 `rejected/permission_denied`；
   - `CommandLayer::preflight_request`（actor、schema、权限、前置条件）对模拟状态校验
     （失败 → `rejected`）；
   - 在镜像注册表的 scratch CommandLayer 上真实执行该步推进模拟状态
     （命令体错误或验证门拦截 → 计划失效，`failed`）。
3. 全部通过 → `valid=true`，记录 `simulated_final_hash`。

失效分类语义：`rejected` = 解析/预检阶段被拒（注入、未注册、schema、权限、前置）；
`failed` = 模拟执行阶段失败（命令体错误或验证门拦截，即真实执行会回滚的情形）。

## 5. 执行与回滚

`AiAccess::execute()`：
1. 规划；写 `ai_plan_submit` 审计（有效 → succeeded；无效 → rejected/failed，结束）。
2. 快照项目 + 记录 undo 栈深度。
3. 逐步 `execute_request`（actor kind = ai，带 `plan_id`/`plan_step`/`ai_request_id`）。
4. 任一步失败 → 恢复快照、截断 undo 栈至计划前深度、写 `ai_plan_rollback`
   （failed, rolled_back=true）审计，计划结果 `failed`。计划是原子的：
   不存在「前几步已提交、后几步失败」的半完成状态。
5. 全部成功 → 写 `ai_plan_complete` 审计。真实最终哈希应等于 `simulated_final_hash`
   （确定性管线；测试锁定）。

`dry_run()`：规划后写 `ai_plan_submit` + 每步 `not_executed` 记录 + `ai_plan_dry_run`
记录（附模拟最终哈希）；真实项目哈希不变。

## 6. 审计扩展

C5 `AuditRecord` 新增 `plan_id`/`plan_step`，**仅当 plan_id 非空时序列化**，
保证 C6 之前审计链的规范记录与哈希逐字不变（旧侧车继续可验证）。
AI 记录与人工/CLI 记录的区分：`actor.kind = "ai"`、`actor.id`、`request_id = ai_request_id`、
`plan_id`、`plan_step`、参数哈希、项目前后哈希、验证状态与拦截规则、三版本。
计划级事件命令名：`ai_plan_submit` / `ai_plan_dry_run` / `ai_plan_complete` / `ai_plan_rollback`
（与 C5 的 `undo`/`redo` 同为审计伪命令，不进命令注册表，不可被任务引用——
`command_plan` 引用它们会因未注册被拒）。

## 7. 接入方式（三路同源）

- **MCP**（`wmf-mcp <project.wmfproj>`，stdio JSON-RPC 2.0）：工具
  `wmf_list_commands`、`wmf_plan_task`、`wmf_dry_run_task`、`wmf_execute_task`、
  `wmf_validate`、`wmf_get_audit`。工具 inputSchema 由任务 schema 生成。
- **Direct**（`wmf-cli ai-plan|ai-dry-run|ai-exec <project> <task.json>`）：与 MCP 共用
  `AiAccess` 与同一命令层。
- **Skill**（`skills/weft-model-forge-ai/SKILL.md`）：给 AI 宿主的工作流说明
  （先 plan/dry-run、看审计、失败处理、禁止事项），不含任何绕过路径。

并发：C6 引入 MCP+CLI 双入口，按裁决要求先实现并发写锁——
`apps/common/audit_lock.hpp`（审计文件旁目录锁，原子创建、限时重试、fail-closed），
CLI 的 `exec`/`ai-*` 与 MCP 的每次调用都在锁内重读项目+审计、执行、持久化。
跨会话 undo 持久化：C6 不需要跨会话恢复（审计侧车已持久化，undo 栈为会话内状态，
与 C5 一致），继续登记为未决跟踪项。

## 8. 验收映射（裁决 11 项证据）

见 `docs/reports/WFM_P1_C6_COMPLETION_REVIEW.md` 的证据索引：
设计文档（本文）、数据结构（§2/§3）、端到端测试、拒绝测试、dry-run 哈希测试、
回滚测试、AI 审计字段测试、篡改检出测试、Linux 构建测试、Windows 构建测试、
低配/GPU 单独报告（NOT VERIFIED，不混入 C6 结论）。
