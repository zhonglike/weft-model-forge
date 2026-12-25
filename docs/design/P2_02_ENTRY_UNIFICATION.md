# P2-02 三入口统一 — 设计基线

**Checkpoint**: P2-02 (Three-Entry Unification)
**Authorization**: WFM-P2-01 verdict 2026-12-10 (PASS/CLOSED; P2-02 AUTHORIZED; `docs/reviews/WFM_P2_01_VERDICT.md`)
**Baseline**: `ca900df` (P2-01 close)
**Evidence scope**: `mock_engine`（真实引擎集成不在本检查点声称范围）

## 1. 目标与架构

MCP / Direct CLI / Skill 三入口收敛为同一协议与命令内核的不同入口：

```
MCP tools ──────┐
Direct CLI ─────┼──> UnifiedEntryAdapter ──> ProtocolServer (weft.lab.protocol v1)
Skill client ───┘        (in-process)              │
                                                   ▼
                                            Command Layer (C5)
                                                   │
                                      Transaction → Validation → Audit
```

- 业务逻辑只有一份：入口只做参数解析、协议适配、结果呈现。入口代码不得复制命令执行、校验、事务、审计逻辑，不得直接修改工程文件、资产目录、锁文件或审计链。
- `wmf::entry::UnifiedEntryAdapter`（`include/wmf/entry_adapter.hpp`）是三入口共享的唯一适配层：构造协议信封、调用 `ProtocolServer::handle_message`（transport=`in_process`）、把响应归一化为 `NormalizedResult`。
- 协议层仍是唯一写路径：所有变更经 Actor 授权、能力协商、幂等、单写锁、事务、验证门与审计。入口不得绕过 C5/C6。

## 2. 归一化结果契约

三入口对同一请求产生同一规范化结果。`NormalizedResult::normalized_json()` 固定结构：

```json
{
  "ok": true|false,
  "error": null | {"code": "...", "message": "...", "retryable": bool, "details": {...}},
  "result": { ... } | null,
  "meta": {
    "entry": "mcp|cli|skill",
    "method": "task.execute",
    "request_id": "...",
    "task_id": "...",
    "deduplicated": false,
    "project_hash_after": "...",
    "audit_seq": 0,
    "audit_chain_head": "..."
  }
}
```

- 错误码直通协议封闭集（`capability_not_negotiated`、`idempotency_conflict`、`permission_denied`、`project_locked`、`validation_blocked` 等，语义冻结于 P2-00/P2-01 裁决）；适配层新增码仅 `task_timeout`（等待终态超时，retryable，携带 task_id）、`transport_error`（信封不可解析）、`session_error`（hello/open 失败的归一化包装，内层码保留在 details）。
- 幂等指纹、任务状态机、审计关联 ID 全部由协议层产生，入口不另造。
- 入口呈现：MCP tool result text = `normalized_json()`；CLI `--json` 打印 `normalized_json()`，默认人类输出由同一 NormalizedResult 渲染（保留既有工具解析的行格式：`hash=`、`CHECKPOINT`、`created`、`exported` 等）；Skill 文档示例以 normalized JSON 为准。

### CLI 退出码映射

| 情形 | 退出码 |
|---|---|
| ok | 0 |
| NormalizedResult 错误（任意 error.code） | 1 |
| 用法错误（参数缺失/未知子命令） | 2 |
| `validate` 且报告不 qualified（ok=true 的验证结论） | 3 |
| `roundtrip` 比较不通过 | 4 |

## 3. 入口映射（单一事实源）

协议 method 参数 schema、命令注册表 schema 与 AI task schema 由 `wmf::protocol::method_schemas_json()` 从协议 method_table + C5 注册表 + C6 task schema 同源生成。MCP `tools/list` 的 inputSchema、CLI `protocol-schemas` 输出、Skill 的 `method_schemas.json` 全部来自该生成物；CTest `skill_schema_sync` 校验提交的 Skill schema 文件与生成物逐字节一致，防漂移。

| 入口操作 | 协议 method | 说明 |
|---|---|---|
| MCP `wmf_list_commands` / CLI `commands` | `lab.capabilities` | 含命令注册表 |
| MCP `wmf_plan_task` / CLI `ai-plan` | `task.plan` | 只读规划 |
| MCP `wmf_dry_run_task` / CLI `ai-dry-run` | `task.dry_run` | 预检+模拟，审计 not_executed |
| MCP `wmf_execute_task` / CLI `ai-exec` | `task.execute` + 等待终态 | 异步提交，适配层轮询 `task.status` |
| MCP `wmf_task_status` / CLI `task-status` | `task.status` | |
| MCP `wmf_task_cancel` / CLI `task-cancel` | `task.cancel` | 步界取消，整计划回滚 |
| MCP `wmf_execute_command` / CLI `exec`、`add` | `command.execute` | `add` = create_primitive 快捷形态 |
| MCP `wmf_validate` / CLI `validate` | `asset.validate` | |
| MCP `wmf_get_audit` / CLI `audit` | `audit.query` | scope=project/protocol |
| MCP `wmf_project_info` / CLI `info`、`hash` | `project.info` | read_only 绑定 |
| MCP `wmf_export_asset` / CLI `export` | `asset.export` | 验证门拦截在协议层 |
| MCP `wmf_import_asset` / CLI `import` | `project.create` + `asset.import` | 目标工程不存在才创建；已存在返回 create 冲突（不再静默覆盖） |
| MCP `wmf_list_assets` | `asset.list` | |
| CLI `new` | `project.create` | 见 §4 create 状态机 |
| CLI `roundtrip` | `asset.export` + 只读重导入比较 | 比较为只读验证工具，不改源工程 |
| CLI `view-snapshot/view-render/view-bench` | （只读视图层） | 不写工程；读取最近已提交文件状态，声明只读一致性 |
| CLI `checkpoint-loop` | `project.create` + `command.execute` 循环 | T-14 测试驱动，经适配层执行 |

Skill 入口：`skills/weft-model-forge-ai/SKILL.md` 以协议 method 序列表达工作流（capabilities → plan → dry_run → execute → validate → export），经 wmf-mcp tools 或 wmf-cli 执行；Skill 会话 actor_kind=`ai`，与 MCP/CLI 同走能力协商、权限天花板与审计，非特权入口。

## 4. create 状态机（P2-01 裁决要求项）

`project.create` 在协议层实现显式状态机。状态：`ABSENT`、`CREATING`（创建锁持有中）、`CREATED`、`PARTIAL`（工程文件已落盘但审计 genesis/协议状态未完成，崩溃窗口）、`CONFLICT`。

创建序列化：创建者在工程审计 lockdir（与单写锁同一 lockdir 格式）上取得创建锁后才评估状态；锁的 stale-break 规则与单写锁一致（死 pid 立即打破、ownerless 30s 宽限），锁残留不永久阻塞。

转移（actor=A，幂等键=K，请求指纹=H(method+规范 params)）：

1. **ABSENT**（工程文件不存在）→ 写工程文件 → 写审计 genesis → 加载上下文 → 幂等 begin+finish → 审计 `project_created` → **CREATED**，返回工程信息，`deduplicated=false`。
2. **CREATED + 同 (A,K,H)** → 返回原创建结果，`deduplicated=true`，不重复创建、不改工程哈希。
3. **CREATED + 同 (A,K) 异 H** → `idempotency_conflict`，原记录不被覆盖。
4. **CREATED + 无匹配记录**（不同键或不同 actor）→ `precondition_failed`（details 含 `existing_project_hash`、`project_id`），不覆盖既有工程。
5. **PARTIAL**（工程文件存在且可加载、内容哈希等于同名新建空工程哈希、审计链为空、协议状态无任务/幂等记录）→ 补完创建（审计 genesis + 幂等记录 + `project_created` 审计），返回 `recovered=true` → **CREATED**。内容不符的既有工程不适用补完，按规则 4 冲突处理。
6. 并发创建：后到者在创建锁上等待；取得锁后按规则 2/3/4 评估，不产生重复工程、半创建工程或锁残留。
7. 崩溃窗口：工程文件落盘后、状态落盘前崩溃 → PARTIAL，下次 create 按规则 5 补完；状态落盘后崩溃 → CREATED，下次 create 按规则 2 重放。

幂等作用域为 (actor, project_id)（P2-00 定版）；create 的 project_id 由规范路径派生。终态幂等记录保留 30 天（P2-01 既有规则）；过期后同键重试按规则 4 处理（工程已存在），不承诺完整重放。

## 5. 一致性与并发语义

- **跨入口幂等**：幂等记录持久化于工程协议状态（`<project>.protocol/state.json`），作用域 (actor, project)。入口进程各自持有 ProtocolServer 时，顺序进程经持久化状态去重；同键同内容返回原任务/原结果，异内容冲突拒绝。
- **单写锁跨入口全局**：三入口共享同一 lockdir 格式与作用域。写绑定会话持锁期间，其他入口的写绑定以 `project_locked`（retryable）拒绝；只读绑定可并行，读取最近已提交状态，不读半提交事务（工程文件原子保存 + 审计链头校验保证）。
- **只读陈旧性**（已接受边界）：长驻进程的只读上下文读最近已提交状态；短驻入口进程（CLI/MCP 单次调用）每次加载最新落盘状态。
- **断连与终态查询**：任务状态持久化于协议状态；任一入口断开/崩溃后，其他入口经 `task.status` 查询终态；执行中任务在写绑定恢复时按 P2-01 恢复规则处理（accepted 重排队、executing 快照回滚置 failed+recovered）。
- **取消/超时重试**：取消为步界取消（协议层语义）；适配层等待超时返回 `task_timeout` + task_id，同幂等键重试返回原任务不重复执行。

## 6. 验收矩阵

| # | 验收项 | 证据 |
|---|---|---|
| E1 | 同一命令三入口：工程哈希、审计事件序列（command/outcome/params_hash/前后哈希）、错误结构一致 | `tests/test_entry_unification.cpp` [p202][e1] |
| E2 | 同幂等键跨入口不重复执行（顺序进程 + 同服务器多会话） | [p202][e2] |
| E3 | 未授权（read_only 天花板）三入口拒绝且入审计 | [p202][e3] |
| E4 | 未协商能力三入口 `capability_not_negotiated` | [p202][e4] |
| E5 | 单写锁三入口互斥；只读绑定可并行读最近提交状态 | [p202][e5] |
| E6 | 取消/超时重试/断连查询语义一致；入口崩溃后他入口可查终态 | [p202][e6] |
| E7 | 注册表 available/incompatible/broken 分类保持 | [p202][e7]（复用 discover_labs） |
| E8 | create 状态机：重放/冲突/既有冲突/PARTIAL 补完/并发创建/锁残留恢复 | [p202][e8] |
| E9 | 进程级：wmf-cli 与 wmf-mcp 对同一工程顺序操作哈希/审计一致 | CTest `entry_unification_processes` |
| E10 | Skill schema 同源：生成物与提交文件逐字节一致；Skill 工作流经适配层端到端 | CTest `skill_schema_sync` + [p202][e10] |
| E11 | 双平台：Linux 全量 + Windows 关键入口（windows-test-host） | 构建/CTest 记录 |

## 7. 边界与非目标

- 不含真实 WEFTFORGE 引擎集成（P2-03 协调延期）；证据标注 `mock_engine`。
- 单互斥串行化、跨进程只读陈旧性、asset_id 往返不保证字节等同：已接受边界（P2-01 裁决），进入用户可见文档。
- view-* 为只读呈现路径，不经协议写路径；其只读一致性声明为「读取最近已提交文件状态」。
- 入口不得新增业务逻辑：新能力必须先进入协议 method_table 与命令注册表，再由入口映射。
