# 命令能力层与审计设计（P1-C5）

状态：IMPLEMENTED（P1-C5，待 WFM-P1-C5 COMPLETION REVIEW 裁决）｜ 依据：ADR-0001（核心不可替代边界）、ADR-0003（验证门）、ADR-0004（版本绑定）、WFM P1-C4 裁决 §3

## 1. 核心不可替代边界（ADR-0001 落位）

以下为自研核心，任何接入层（UI / MCP / Skill / Direct / AI）不得绕过、替换或在其外维护第二真相源：

| 核心 | 载体 | 边界规则 |
|---|---|---|
| 资产数据模型 | `include/wmf/types.hpp`（Project/Mesh/Material/Bone） | 第三方结构（如 glTF JSON 节点、外部工具内部对象）不得进入核心类型；适配层完成转换后才可进入 |
| 编辑命令与事务模型 | `CommandLayer`（本设计） | 一切 Project 修改经已注册命令的事务执行；无命令外写路径供接入层使用 |
| 拓扑/几何内核接口 | `geometry.hpp` | 命令只调用内核接口，不复制几何算法 |
| 验证规则执行 | `validate_project` + `rule_registry()` | 命令层只消费验证结论，不改写规则语义；vrules 版本独立治理 |
| 项目与交换协议 | `.wmfproj` / glTF+Manifest | 命令参数不得携带原始工程 JSON 或第三方结构注入核心（schema `additionalProperties:false` 锁定） |
| AI 命令层 | 本设计的注册表 + 请求/审计模型 | AI 只能调用已注册命令；未注册命令一律拒绝并审计 |

第三方组件只在适配层 I/O 出现（当前：nlohmann/json 作 JSON 编解码、glTF 读写自研于 `gltf_io.cpp`），其数据结构不成为内部真相源；新第三方接入仍须先过许可证矩阵（L-A 原文复核）。

## 2. 命令注册表

每条命令以 `CommandDescriptor` 注册，注册时校验（ID 形状、schema 文档合法性、重复 ID、变更命令必须声明副作用），非法描述符拒绝注册：

- `id` / `version` / `description`
- `params_schema_json`：JSON Schema 子集（type/enum/properties/required/additionalProperties=false/items/min-maxItems/数值界/字符串长度界），执行前机器校验
- `preconditions`（声明）+ 可选 `precondition_fn`（机器检查，如 mesh 索引在界内、权重完整）
- `side_effects`：副作用声明（如「append one mesh」）
- `minimum_permission`：read_only / edit / admin
- `effect`：read_only / asset_mutation / project_governance
- `validation_gate`：required / repair_progress / none（见 §4）
- `undoability`：undoable / not_undoable / read_only
- `knowledge_refs` / `adr_refs`：五项绑定中的知识与 ADR 锚点
- `target_kind` + 可选 `target_fn`：解析审计目标对象（如 `mesh[0]:box`）

注册表可经 `registry_json()` 导出（`wmf-cli commands --json`），是 UI/MCP/Skill/Direct 共用的唯一能力清单来源；接入层不得维护私有的命令列表。

## 3. 请求与执行管线

`CommandRequest`：command、params_json、actor（id/kind/permission/session）、request_id、target（调用方断言）、dry_run。

执行顺序（任一步失败即终止并审计，Project 不变）：

1. 审计链完整性校验（链断裂则 fail-closed 拒绝执行，不追加记录）。
2. 注册表查找（未注册 → Rejected）。
3. 目标解析（target_fn；失败 → Rejected）。
4. 发起者标识检查（actor.id 非空）。
5. 参数解析与 schema 校验（非对象/未知字段/类型/枚举/界 → Rejected，SchemaViolation）。
6. 权限检查（actor.permission < minimum → Rejected，PermissionDenied）。
7. 前置条件检查（precondition_fn → Rejected）。
8. dry_run → NotExecuted（预检通过但不执行）。
9. 事务执行：快照 → 命令体（异常边界捕获）→ 失败回滚（Failed；ValidationFailed 归 Rejected）。
10. 验证门（§4）：通过提交（推撤销栈）、拦截回滚（Rejected）。
11. 审计追加（§5）。

## 4. 验证门（不得绕开 V-LIC-01 等拦截）

变更命令在命令体成功后运行完整 `validate_project`：

- **Required**（创建/移动/挤出/材质等）：暂态结果有任何 BLOCKER → 回滚，审计 Rejected 并记录 blocking_rule_ids。例如给网格指派无许可证记录的纹理材质触发 V-LIC-01，事务被拦截、材质不落盘。
- **RepairProgress**（recompute_normals / normalize_weights / weld_vertices / flip_normals / compute_tangents / 许可证治理命令）：仅当「无新 BLOCKER 且 BLOCKER 数严格减少（或归零）」时提交，审计标记 `committed_with_blockers`（项目仍不合格、导出仍被门禁）；否则回滚。此策略使不合格资产可被逐步修复，同时不允许借修复之名引入新问题或绕过许可证拦截。
- **None**（validate 等只读命令）：验证结论即命令结果；有 BLOCKER 时命令以 ValidationFailed 被 Rejected（executed=true、无状态变化）。

新 BLOCKER 判定用 BLOCKER 签名多重集（rule_id|location|message）差分，避免计数聚合掩盖新增问题。导出门（ADR-0003，C4 落地）与命令门共用同一验证引擎，命令层不复制规则。

## 5. 审计模型

每条尝试（包括被拒绝与 dry-run）追加一条 `AuditRecord`：

- 身份与时间：seq、transaction_id（txn-NNNNNN）、request_id、timestamp_utc（可注入时钟，测试确定性）
- 发起者：actor id/kind（human/ai/system）/permission（read_only/edit/admin）
- 命令：command、command_version、target（解析后目标对象）
- 参数：params_json（规范化）+ params_sha256
- 结果四分：outcome ∈ {succeeded, rejected, failed, not_executed}；executed/committed/rolled_back/committed_with_blockers；error_code；message
- 状态证据：project_hash_before/after、validation status 与 BLOCKER 数（前后）、blocking_rule_ids、new_blocking_rule_ids
- 版本绑定（ADR-0004）：knowledge_version、skill_version、validation_rules_version
- 完整性：previous_audit_hash + audit_hash（SHA-256 哈希链，创世值 64 个 0）

完整性验证 `verify_audit_records`：seq 连续、链前驱匹配、参数哈希匹配、必填字段非空、逐条重算哈希。`load_audit_json` 先验证后载入（fail-closed，篡改记录拒绝载入且不改变现有状态）。CLI 将审计持久化为 `<project>.audit.json` 侧车文件：执行前载入验证、执行后原子写回；侧车与工程文件哈希不一致时可由链尾 project_hash_after 对照发现。

撤销/重做同样走审计（command=undo/redo，edit 权限，空栈 Rejected），使状态迁移全程可追溯。

## 6. 失败与回滚语义

- 命令体返回错误 → 快照回滚，审计 Failed（ValidationFailed 除外归 Rejected）。
- 命令体抛异常（含未知异常）→ 快照回滚，审计 Failed（InternalError），异常不穿越命令层。
- 验证门拦截 → 快照回滚，审计 Rejected，暂态验证报告保留在结果中供定位。
- 回滚后 project_content_hash 必须等于执行前哈希（测试锁定）；失败不产生半完成状态、不推撤销栈、不清重做栈。

## 7. 与后续检查点的接口

- P1-C6（AI 接入）：MCP/Skill/Direct 三种接入共用本注册表与 `execute_request`；AI actor 以 kind=ai、permission 分级进入，许可证治理命令需 admin，AI 默认 edit 不可越权。导入/导出文件命令在 C6 以注册命令形式包装适配层 I/O（导出已由 ADR-0003 门禁；导入的未审资产以 unreviewed 登记进入，仍受 V-LIC-01 拦截）。
- P1-C7（低配视口）：视口编辑操作经同一命令层，增量更新以审计 transaction_id 为变更锚点。
- 审计记录的版本绑定字段与 Manifest 的 knowledge/skill/vrules 字段同源，资产级追溯（T-11）在 C8 集成时对齐。

## 8. 五项绑定（C5）

| 绑定 | 落点 |
|---|---|
| 知识条目 | 命令描述符 knowledge_refs（KB-TOPO/KB-NORM/KB-SKIN/KB-PBR/KB-LIC 系列）；验证 finding 的 knowledge_ref 不变 |
| ADR 条款 | ADR-0001 核心边界（§1）、ADR-0003 验证门（§4）、ADR-0004 版本绑定（§5） |
| 自动化测试 | tests/test_commands.cpp（[c5] 标签）：注册表治理、四类审计结果、回滚、异常、权限、schema、V-LIC-01 拦截、修复进度、审计链篡改、撤销审计 |
| 验证规则 | vrules-1.0.0 全量经命令门执行；deferred 规则仍不报 PASS |
| 失败样本 | 未注册命令、未知参数字段、越权许可证命令、face 越界、抛异常命令、篡改审计链、纹理无许可证材质（V-LIC-01） |
