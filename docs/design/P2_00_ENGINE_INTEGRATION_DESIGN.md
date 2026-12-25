# P2-00 设计：WEFTFORGE 引擎集成架构与统一协议

状态：P2-00 设计稿（待 WFM-P2-00 ARCHITECTURE & PROTOCOL DESIGN REVIEW 裁决）
依据：`docs/reviews/WFM_P1_C8_VERDICT.md`（C8 PASS/CLOSED、Phase 1 EXIT APPROVED、Phase 2 AUTHORIZED WITH GATES）
基线：weft-model-forge `421d48f`（C8 关闭）；引擎侧调查基线 weftforge `54ca5ae`（M5-010 IMPLEMENTING，2026-12-10 只读调查）

本文是 Phase 2 的设计交付，不含实现代码。P2-01..04 的实施授权以本设计评审通过为前提，逐级门控。

## 0. 设计总则

Phase 2 的目标是让独立的 WEFT MODEL FORGE 通过统一协议安全接入 WEFTFORGE，同时保持 WFM 独立应用、独立仓库、独立项目和独立版本治理。六条红线（裁决原文，设计全程受其约束）：

1. WFM 保持独立原生应用，不得变成只能依附 WEFTFORGE 的内部模块。
2. 引擎不得绕过 WFM Command / Transaction / Validation / Audit 直接修改工程文件。
3. MCP、Skill、Direct 必须使用统一的受控执行能力层。
4. 引擎与 WFM 不得建立互相冲突的资产真相源。
5. 协议必须版本化，Schema 必须有兼容策略。
6. 不得用单次成功调用替代兼容性验收。

一句话架构：**WFM 是资产创作的权威侧，引擎是资产消费与编排侧；两者之间只有一条版本化协议通道，所有写操作收敛到 WFM 的 C5 命令层。**

## 1. WEFTFORGE 现有资产系统与 WFM 接口调查（只读，2026-12-10）

调查方法：只读检查引擎仓库 `~/workspace/weftforge`（HEAD `54ca5ae`）的公开头文件与设计文档。未修改引擎仓库任何文件。以下结论区分「已实现」与「规划/缺失」，不得假定规划项已落地。

### 1.1 引擎当前状态

- 里程碑：M0–M4 PASS 关闭；M5（物理+WEFT BODY）001–009 VERIFIED，010 集成验收 IMPLEMENTING（E2E-01..12 已通过，待 Windows round6 与 M5 收官评审）；M6 WEFT REALITY 未启动（仅设计草案与低配规格分支）；M7 UI STUDIO + GAME FRAMEWORK 未启动（仅准备文档）。
- 平台：Ubuntu 主开发（lavapipe 功能验证，GPU 性能 NOT VERIFIED）；Windows 节点 windows-test-host 构建/测试在用；Win32 交互窗口后端（WIN-NODE-005）PLANNED，未实现。
- 结论：引擎当前处于「核心运行时与物理收官」阶段，**资产创作工具链集成所需的引擎侧设施大部分尚未建成**。Phase 2 的引擎侧工作（发现/启动/Workshop 入口/资产导入管线）属于 M6/M7 时间线的新增工作，不在 M5 范围内。P2-00 设计必须按「引擎侧从零建接入面」规划，而不是假设现成接口。

### 1.2 引擎资产系统现状（已实现部分）

| 设施 | 位置 | 现状 |
|---|---|---|
| glTF 加载 | `include/weftforge/assets/gltf_loader.h` | 已实现（M2）：场景加载、PBR 渲染消费面 |
| 图像 I/O | `include/weftforge/assets/image_io.h` | 已实现（stb_image 适配） |
| 编辑器资产库 | `include/weftforge/editor/asset_library.h` | M3 基础：扫描项目 `assets/` 树、按扩展名分类、内容寻址 ID 注册（ADR-0009 manifest）、引用查询、按内容哈希重定位 |
| 编辑器文档/工程 | `include/weftforge/editor/document.h`、`project.h`、`document_io.h` | 已实现：编辑器文档模型、工程打开/保存、版本化 JSON 持久化（ADR-0008） |
| 编辑器命令 | `include/weftforge/editor/commands.h` | 已实现：编辑器内 undo/redo 命令栈（引擎内部，与 WFM 命令层无关） |
| 核心插件地基 | `include/weftforge/core/plugin.h`（WF-M1-007） | 已实现：进程内插件注册表、语义版本 manifest 解析（文本格式）、依赖解析与按序加载、失败隔离（单插件失败不崩核心、依赖者被拒绝） |
| 核心基础设施 | `core/`（result、sha256、serialization、job_system、event_bus、module_registry、resource_handle） | 已实现，可复用于协议层（Result 错误模型、SHA-256、序列化） |

### 1.3 引擎侧缺口（Phase 2 必须新建或等待的设施）

| 缺口 | 现状 | 对 Phase 2 的影响 |
|---|---|---|
| Lab 发现与 Workshop 入口 | **不存在**。规划文档与 Lab 家族裁决已定义 Workshop 入口与 Plugin Manifest v1 方向，但引擎代码中无 Workshop UI、无 Lab 注册表、无进程启动管理 | P2-01 需在引擎侧新建「Lab 发现」最小面（见 §2.2 的两段式方案：先文件式注册表，后 Workshop UI） |
| 跨进程通信（IPC） | **不存在**。现有 plugin.h 是进程内静态注册，无 IPC、无命名管道/套接字通道 | P2-01 需新建 IPC 通道（见 §2.3 传输选型） |
| 引擎资产导入管线（cook/import） | 部分存在：M5-002 形状 cook（物理侧）已实现；面向渲染资产的导入/cook 管线（LOD/HLOD、材质变体、纹理压缩）属于 M6 低配规格的 Cook 方向，未实现 | P2-03 引擎资产集成初期只做「GLB+Manifest 导入到资产库并可被场景引用」，不等待 M6 Cook 全量 |
| 引擎 AI 接入面 | **不存在**（引擎无 MCP/Skill/Direct 对外接入；Project Aether 的 G14 MCP 是另一引擎的已完成工作，不可混用） | 引擎侧 AI 接入不在 Phase 2 范围；Phase 2 只统一 WFM 的三入口并让引擎以 Direct 客户端身份接入 |
| Win32 交互窗口后端 | PLANNED（WIN-NODE-005），M6 范围 | WFM 的 Windows GUI 独立运行不受影响；引擎内嵌入口的 Windows 验证须等 WIN-NODE-005 或以独立进程拉起方式绕开（见 §2.4） |
| 资产版本/依赖图（引擎侧） | 资产库只有文件级 manifest，无资产间依赖图、无版本兼容治理 | P2-03 需在引擎资产库之上加「外部资产引用记录」（见 §5.3），不改 ADR-0009 的内容寻址根基 |

### 1.4 WFM 侧现状（Phase 1 出口，可直接复用的地基）

| 设施 | 位置 | 状态 |
|---|---|---|
| 工程格式 .wmfproj | `src/project_io.cpp`、schema `wfm.project.v1` | VERIFIED（C1）：ZIP+JSON、原子保存、哈希校验、损坏显式错误+.bak 恢复 |
| 命令能力层 | `include/wmf/commands.hpp`（14 命令注册表） | VERIFIED（C5）：descriptor/schema/权限/前置/事务/验证门/哈希链审计 |
| AI 接入最小闭环 | `include/wmf/ai_access.hpp`、`apps/wmf_mcp`、`apps/wmf_cli`、`skills/weft-model-forge-ai` | VERIFIED（C6）：结构化任务→计划→dry-run→执行→整计划回滚 |
| 资产交换 | `schemas/asset-manifest.schema.json`、GLB 导出+Manifest | VERIFIED（C4/C8）：冻结容差 `glTF-roundtrip-tolerance-1.0.0`、validation_status 准入、T-09 引擎侧拒绝协议已由测试消费者验证 |
| 视口 | `include/wmf/view.hpp`、`apps/wmf_view` | VERIFIED（C7）：V0 快照/V1 CPU 预览/V2 分级，View 只读 |
| 跨进程审计锁 | `apps/common/audit_lock.hpp` | VERIFIED（C7 跟进关闭）：目录原子锁、死 pid 恢复、token 安全释放 |

结论：WFM 侧的受控执行地基完整，Phase 2 的主要新建工作在「协议层 + 引擎侧接入面」，不在 WFM 核心重构。

### 1.5 接口映射总表（调查结论 → 设计落点）

| 引擎现有设施 | WFM 对应物 | Phase 2 接法 |
|---|---|---|
| editor asset_library（内容寻址 manifest） | Asset Manifest（asset_id UUID + content_hash） | 引擎导入时以 content_hash 与自身 manifest 对账；asset_id 作为外部引用键登记，不替换引擎 AssetId（§5.3） |
| gltf_loader | GLB 导出（冻结容差） | 引擎以 gltf_loader 消费 GLB；Manifest 先行校验（validation_status/compatibility），failed 拒绝正式导入（T-09 语义正式化） |
| core/plugin.h（进程内注册） | Plugin Manifest 草案（asset_exchange §5） | 不复用进程内插件机制承载 Lab；Lab 走独立进程+IPC，plugin.h 仅作版本解析语义参考（ADR-0005） |
| core/result.h、sha256.h | WFM 错误模型、内容哈希 | 协议错误码与引擎 Result 语义对齐（具名错误、不静默失败），哈希算法统一 SHA-256 |
| editor commands（引擎内 undo） | WFM 命令层 | 两套命令系统互不穿透：引擎内编辑走引擎命令，WFM 资产编辑走协议→WFM 命令层（§4.3） |
| 无 Workshop / 无 IPC | wmf-mcp（stdio JSON-RPC）、wmf-cli | P2-01 新建：文件式 Lab 注册表 + 本地 IPC 通道；MCP stdio 通道复用为协议的传输之一（§2.3） |

## 2. 进程、通信与生命周期架构

### 2.1 拓扑

```
┌─────────────────────────┐        ┌──────────────────────────────┐
│ WEFTFORGE Editor        │        │ WEFT MODEL FORGE (独立进程)    │
│  ├─ Lab Discovery       │  IPC   │  ├─ Protocol Endpoint         │
│  ├─ Protocol Client     │◄──────►│  ├─ Unified Capability Layer  │
│  ├─ Asset Library       │        │  ├─ C5 Command Layer          │
│  └─ Workshop UI (M7)    │        │  ├─ Geometry Core / Validation│
└─────────────────────────┘        │  └─ Audit Chain               │
        ▲                          └──────────────────────────────┘
        │ Direct (同机程序/CLI)                ▲ MCP (Agent Host) / Skill
```

- WFM 永远是独立进程、独立窗口、独立项目文件。引擎内入口的语义是「发现并拉起/连接 WFM 进程，在引擎侧呈现任务状态与资产结果」，不是把 WFM 界面嵌入引擎窗口（红线 1）。
- 引擎进程崩溃不影响 WFM 工程数据；WFM 进程崩溃不影响引擎工程数据。两侧只通过协议交换值语义数据（请求/响应/资产包），不共享内存、不共享可变状态。

### 2.2 发现与注册（两段式）

**第一段（P2-01，不依赖 Workshop UI）**：文件式 Lab 注册表。

- 注册表位置：用户级目录（如 `%LOCALAPPDATA%/weftforge/labs/`、`~/.local/share/weftforge/labs/`），每 Lab 一份 `lab-registration.json`（Schema 见 §6）。
- 注册内容：lab_id、名称、版本、安装路径、可执行文件、协议版本范围、能力声明、资产交换版本。由 WFM 安装/首次运行时自注册，也可由引擎「定位已有安装」手动登记。
- 引擎发现流程：扫描注册表 → 逐项校验（文件存在、版本可解析）→ 状态分类（可用/不兼容/未安装/损坏）→ 供 UI 与 Direct 客户端消费。状态语义沿用 Lab 家族裁决的入口状态机：未规划不显示、规划中、开发中、不兼容（带原因）、未安装（带安装/定位入口）、可用、启动失败（带日志入口）。禁止假按钮：无真实可执行文件不得显示「可用」。

**第二段（M7 Workshop 落地时）**：注册表成为 Workshop 的数据源，Workshop 只做呈现与拉起，不改变注册语义。P2-01 的注册表格式即按 Workshop 终局设计，避免二次迁移。

### 2.3 传输选型

统一协议的逻辑层与传输层分离。P2-01 交付两种传输，语义完全一致：

| 传输 | 用途 | 说明 |
|---|---|---|
| stdio JSON-RPC 2.0 | MCP 通道、引擎拉起子进程的默认通道 | 复用 C6 wmf-mcp 的已验证通道形态；引擎以子进程方式拉起 `wmf-protocol --stdio`，帧格式与 MCP 一致但方法集为统一协议方法（§3.3） |
| 本地套接字（Unix domain socket / Windows named pipe） | 连接已在运行的 WFM 实例（用户先开 WFM、引擎后连接） | WFM 启动时在用户级运行时目录发布端点文件（含 pid、协议版本、端点路径、一次性连接令牌）；引擎发现端点后连接 |

不采用：TCP 监听（无远程需求、扩大攻击面）；共享内存（跨平台语义与生命周期复杂，资产包走文件引用不走内存）；进程内动态库加载（违反独立进程红线，且引擎 plugin.h 明确声明当前无稳定插件 ABI）。

连接令牌：本地同用户信任模型下的一次性随机令牌，仅防误连与串话，不作身份认证宣称。权限治理在协议层（§7.1），不依赖传输层。

### 2.4 生命周期

| 阶段 | 语义 |
|---|---|
| 拉起 | 引擎（或 Direct 客户端）拉起 WFM 协议端点进程；或连接已运行实例的套接字端点。两种方式在协议层无区别 |
| 握手 | `protocol.hello`：双方交换协议版本范围、能力集、产品版本、平台信息；取交集定版；无交集 → 具名错误 `incompatible_protocol` 并断开，不静默降级（§6.2） |
| 会话 | 请求/响应 + 服务端事件通知（任务进度、资产变更）；每请求带 request_id、幂等键、发起者身份 |
| 工程绑定 | 会话可绑定一个 .wmfproj（`project.open`）；未绑定时仅允许能力查询与工程创建类方法；绑定后所有资产操作作用于该工程 |
| 断开 | 任一侧退出或通道中断：进行中任务按 §7.3 恢复语义处置；WFM 工程文件始终处于已提交状态（事务原子性保证），引擎侧资产库不产生半成品导入 |
| 退出 | WFM 独立运行时不依赖引擎存活；引擎拉起的端点进程在会话结束时由引擎回收，WFM GUI 实例（如用户另行打开）不受影响 |

多会话：同一 WFM 工程同一时刻只允许一个写会话（审计锁语义的协议级延伸）；第二个写会话请求返回 `project_locked` 并附持有者信息；只读会话（查询/验证/导出预览）可并行。锁的底层机制复用 C7 已验证的跨进程审计锁，不新造第二套锁。

### 2.5 独立运行与引擎内入口共存

- WFM 独立运行：CLI/GUI/MCP 三入口照常，协议端点是第四个入口面，与三入口共用同一能力层（§4）。
- 引擎内入口：引擎呈现「在 Model Forge 中编辑」类动作 → 拉起或连接 WFM → 发送结构化任务（如打开指定工程、执行组合任务、导出资产）→ 接收任务状态与资产引用 → 导入资产库。用户在 WFM 窗口中的手工编辑与引擎发起的任务走同一命令层、同一审计链（发起者字段区分 human/ai/engine）。
- 同一工程被 WFM GUI 与引擎会话同时打开时，写锁规则（§2.4）保证单写者；引擎会话的写请求在 GUI 持有写锁期间返回 `project_locked`，不排队静默等待。

## 3. 统一协议设计

协议名：`weft.lab.protocol`，当前设计版本 `1.0.0`（P2-01 冻结首版）。机器可读 Schema 在 `schemas/p2-protocol/`。

### 3.1 报文信封

所有请求/响应/事件共用信封（`envelope.schema.json`）：

- `protocol_version`：发送方协议版本（语义化）。
- `message_id`：全局唯一（UUID），响应以 `in_reply_to` 回指。
- `request_id`：任务级标识（一个任务可含多条报文）。
- `idempotency_key`：写请求的幂等键；重复投递返回首次结果，不重复执行（§7.3）。
- `actor`：发起者 `{kind: human|ai|engine|system, id, display_name?}`，原样进入 WFM 审计链。
- `method` / `result` / `error`：方法名或结果/错误体。
- `sent_at`：UTC 时间戳（仅记录，不作排序依据；排序以 WFM 审计 seq 为准）。

### 3.2 标识体系

| 标识 | 规则 |
|---|---|
| lab_id | `weft.model.forge`（Lab 家族注册名） |
| project_id | 工程内容哈希派生 + 工程内 UUID；跨机器可比对 |
| asset_id | Asset Manifest 的 UUID（不绑定生产软件，沿用 Phase 0 规则） |
| content_hash | SHA-256，资产包与工程状态的完整性锚点 |
| task_id / plan_id | 与 C6 AI 计划体系一致；引擎发起的任务同样生成 plan 并入审计 |
| session_id | 握手时由 WFM 分配 |

资产真相源规则：同一资产在 WFM 工程内以 Geometry Core 数据为唯一真相；引擎侧保存的是导入副本 + 外部引用记录（asset_id + content_hash + 来源工程）。引擎侧副本被修改不回写 WFM；需要改资产必须经协议回到 WFM 命令层（红线 4）。

### 3.3 方法集（v1）

| 方法 | 语义 | 权限下限 |
|---|---|---|
| `protocol.hello` | 版本协商与能力发现 | 无（握手） |
| `lab.capabilities` | 能力集、命令注册表摘要、支持的资产类型/格式 | read_only |
| `project.create` / `project.open` / `project.close` | 工程生命周期 | edit（create/open 写会话） |
| `project.info` | 工程元数据、内容哈希、资产清单摘要 | read_only |
| `task.plan` | 结构化任务 → 命令计划（不执行） | read_only |
| `task.dry_run` | 计划预检+影子模拟，审计 not_executed | read_only |
| `task.execute` | 执行计划（事务+验证门+审计，失败整计划回滚） | edit（admin 命令需双授权，沿用 C6 规则） |
| `task.status` / `task.cancel` | 任务状态查询与取消 | read_only / edit |
| `command.execute` | 单条已注册命令执行（与 task.execute 同一管线） | 按命令 descriptor |
| `asset.validate` | 对工程或指定资产跑验证引擎，返回报告 | read_only |
| `asset.export` | 导出 GLB+Manifest+验证报告（验证门拦截 failed 正式导出） | edit |
| `asset.import` | 导入外部 GLB 到工程（经验证与许可门） | edit |
| `asset.list` / `asset.get` | 资产清单与单资产引用信息 | read_only |
| `audit.query` | 审计链查询（按 request_id/task_id/区间） | read_only |
| `event.subscribe` | 订阅任务进度/资产变更事件 | read_only |

方法集是封闭集：未知方法返回 `unknown_method`；参数经 JSON Schema 校验（`additionalProperties: false`），与 C5/C6 的拒绝语义一致。协议层不提供「直接写工程文件」「执行任意脚本」「绕过验证导出」类方法，未来也不得以扩展名义加入（扩展规则见 §6.3）。

### 3.4 任务状态与进度

任务状态机：`accepted → planning → preflight → executing → (succeeded | failed | rejected | cancelled)`，与 C6 审计四态（succeeded/rejected/failed/not_executed）对齐映射：dry_run 完成记 not_executed；preflight 拒绝记 rejected；执行期验证门失败记 failed 并回滚。进度事件 `task.progress` 携带当前步骤序号/总步数/步骤命令 ID/已用时；进度只报告已完成步骤，不预估百分比造假。

### 3.5 错误结构

错误体（`error.schema.json`）：`code`（具名枚举）、`message`（人类可读）、`details`（结构化上下文：命令 ID、规则 ID、字段路径等）、`retryable`（布尔）、`audit_ref`（对应审计记录 seq，如有）。错误码首版枚举：

`incompatible_protocol`、`unknown_method`、`schema_violation`、`permission_denied`、`precondition_failed`、`validation_blocked`（附拦截规则列表）、`project_locked`、`project_not_found`、`asset_not_found`、`asset_corrupt`、`license_blocked`、`task_not_found`、`task_cancelled`、`timeout`、`internal_error`。

错误语义与引擎 `core/result.h` 对齐：具名、带上下文、不静默。`internal_error` 必须附带可定位信息（审计 ref 或日志引用），禁止裸「失败了」。

## 4. MCP / Skill / Direct 统一接入设计

### 4.1 汇聚结构

```
MCP 工具调用 ─┐
Skill 工作流 ─┼─► Unified Protocol（§3）─► Capability Layer ─► C5 Command Layer
Direct 调用 ──┘        （信封/权限/审计一致）   （任务规划/预检）    （事务/验证门/审计链）
引擎客户端 ───┘
```

四种发起面（MCP、Skill、Direct CLI、引擎客户端）全部收敛到同一协议语义。C6 已实现 MCP/CLI/Skill 三入口共用命令层；P2-02 的工作是把三入口的对外语义提升为协议 v1 的正式定义，并新增引擎客户端作为第四发起面，而不是为引擎另开通道。

### 4.2 一致性契约

| 维度 | 契约 |
|---|---|
| 语义 | 同一结构化任务经任一入口，产生相同的计划、相同的审计记录结构、相同的错误码 |
| Schema | MCP 工具 inputSchema、Skill 文档中的参数说明、Direct CLI 参数、协议方法参数，四者同源生成（以命令注册表 descriptor + 协议 Schema 为单一来源），禁止手工维护四份 |
| 权限 | read_only/edit/admin 三级与 admin 双授权规则四入口一致；引擎客户端默认 edit，admin 需显式授权标志 |
| 错误 | 同一失败在四入口返回同一错误码与等价 details |
| 审计 | actor.kind 区分 human/ai/engine/system；其余字段（参数哈希、前后工程哈希、验证结果、版本三绑定）一致 |
| 幂等 | 写请求四入口均支持 idempotency_key；重复请求返回首次结果并标记 `deduplicated: true` |

### 4.3 与引擎内部命令系统的边界

引擎编辑器的 commands（引擎内 undo 栈）与 WFM 命令层是两套独立系统，互不穿透：

- 引擎内场景编辑（摆物体、改材质参数）走引擎命令，不经 WFM。
- 资产几何/拓扑/UV/权重等模型级编辑走协议→WFM 命令层，结果以新资产包形式回流引擎资产库（新 content_hash，旧引用保留历史）。
- 引擎不得把「直接改 GLB 文件」作为资产编辑路径；资产库中的导入副本视为只读产物，编辑动作一律跳转 WFM。

## 5. 资产引用、导入、导出与状态回传

### 5.1 资产生命周期

```
WFM 工程内编辑（命令层）→ 验证（Validation Engine）→ 导出资产包（GLB+Manifest+报告）
  → 引擎导入校验（Manifest 先行）→ 引擎资产库登记（内容寻址）→ 场景引用
  → 资产变更（回 WFM 编辑）→ 新版本导出 → 引擎更新引用（新哈希，旧版保留）
```

- 生成：引擎或 AI 发起结构化任务，WFM 规划并执行，产物为工程内资产。
- 修改：永远回到 WFM 工程内经命令层修改；引擎侧不产生「分叉版本」。
- 验证：导出前强制验证门；`validation_status=failed` 的包引擎必须拒绝正式导入（T-09 语义在协议层正式化：`asset.export` 在 failed 时只允许显式 `test_export: true` 且 Manifest 标记非正式，引擎导入端对非正式包返回 `license_blocked` 同级的 `validation_blocked` 拒绝，除非用户显式以草案导入并警告）。
- 导入：引擎导入顺序为 Manifest 校验（协议版本、validation_status、content_hash、依赖完整性）→ GLB 解析（gltf_loader）→ 资产库登记 → 引用建立。任一步失败整包拒绝，不产生半成品登记。

### 5.2 资产包与引用传递

- 资产包经文件系统传递（GLB+Manifest+纹理+验证报告的目录或单文件包），协议只传引用（路径 + content_hash + asset_id），不传大块二进制。接收方以 content_hash 校验后才使用，防传输出错与串包。
- 依赖（纹理/子资产）以 Manifest `dependencies[]` 声明（asset_id+相对路径+哈希），引擎导入时逐个校验存在性与哈希，缺失具名报错点名。
- 坐标/单位：交换基准右手系、Y-up、米（沿用 Phase 0 规则）；转换显式记录于 Manifest。

### 5.3 引擎侧外部引用记录

引擎资产库（ADR-0009 内容寻址）之上新增「外部资产引用记录」：`{engine_asset_id, source_lab_id, source_asset_id, source_project_id, content_hash, manifest_ref, imported_at, validation_status}`。规则：

- 引擎 AssetId 与 WFM asset_id 并存映射，不互相替换（各自内容寻址体系独立）。
- 同一 content_hash 重复导入去重（复用既有登记）。
- WFM 侧资产更新后，引擎以新 content_hash 建立新引用，旧引用标记 superseded 但不删除（场景历史引用可追溯）。
- 引擎不得依据外部引用记录反向修改 WFM 工程；引用记录只读于 WFM 侧状态。

### 5.4 状态回传

引擎获取 WFM 状态的通道：`task.status`（任务级）、`event.subscribe`（进度与资产变更事件）、`asset.list/get`（资产级）、`audit.query`（审计级）、`project.info`（工程级哈希与清单）。引擎 UI 的「资产已更新」提示以 content_hash 变化为准，不以文件 mtime 猜测。

## 6. 协议 Schema 与版本协商

### 6.1 Schema 组织

`schemas/p2-protocol/`（JSON Schema 2020-12）：

| 文件 | 内容 |
|---|---|
| `envelope.schema.json` | 报文信封（请求/响应/事件共用） |
| `handshake.schema.json` | `protocol.hello` 请求与响应（版本范围、能力集、平台） |
| `error.schema.json` | 错误体与错误码枚举 |
| `task.schema.json` | 结构化任务、计划、任务状态、进度事件 |
| `asset-ref.schema.json` | 资产引用、导出结果、导入校验结果 |
| `lab-registration.schema.json` | Lab 注册表条目（发现机制） |

Schema 是协议的规范文本：P2-01 实现必须以 Schema 校验报文，测试必须覆盖 Schema 的正反样本。命令参数 Schema 继续以命令注册表 descriptor 为源，协议层通过 `lab.capabilities` 暴露其摘要与版本，不复制定义。

### 6.2 版本协商规则

- 协议版本语义化：主版本=破坏性变更，次版本=向后兼容新增，修订=澄清与勘误。
- 握手：双方各声明 `[min_version, max_version]` 支持区间与能力集；协商结果取区间交集内的最高版本；交集为空 → `incompatible_protocol` 拒绝并在错误 details 中给出双方区间（可诊断，不静默降级）。
- 最低兼容版本：协议 v1 的最低兼容为 `1.0.0`；WFM 与引擎各自声明最低支持版本，低于对方最低版本时拒绝。
- 能力协商：能力集为具名字符串集（如 `asset.export.glb`、`task.composite`、`event.progress`）；会话只使用双方交集能力；调用交集外能力返回 `permission_denied` 同级的具名错误 `capability_not_negotiated`（并入 error 枚举，P2-01 定版时确认枚举名）。

### 6.3 兼容与迁移规则

- 未知字段：接收方忽略未知字段（前向兼容），但 Schema 校验的 `additionalProperties: false` 适用于**方法参数**（防注入与拼写错误），信封层允许未知扩展字段并忽略——两层规则不同，设计中明确区分，避免 C6 严格 schema 语义被协议层稀释。
- 必需字段：新增必需字段属破坏性变更，升主版本；次版本只能新增可选字段与新方法/新能力。
- 枚举扩展：错误码与状态枚举可追加新值（次版本）；接收方遇未知枚举值按 `internal_error` 同级具名处理并保留原值记录，不崩溃。
- 工程格式迁移：.wmfproj 迁移链（C1 已实现显式迁移+失败安全中止）独立于协议版本；协议层只报告工程格式版本，迁移由 WFM 内部完成，引擎不参与工程文件迁移。
- 资产格式兼容：GLB/glTF 兼容以冻结容差 `glTF-roundtrip-tolerance-1.0.0` 与已批准扩展清单（C4 定版）为准；协议层在 Manifest `compatibility` 字段声明资产交换版本范围，引擎按范围准入。

## 7. 权限、错误、取消、超时、恢复与审计

### 7.1 权限

- 三级权限 read_only < edit < admin，沿用 C5/C6 语义；admin 命令需 `permission=admin` 且显式授权标志双满足（C6 规则不变）。
- 会话级权限：握手后会话声明最高权限；单请求权限不得超过会话上限；引擎客户端会话默认上限 edit。
- 许可门（V-LIC-01 等）与权限正交：有权限不等于许可通过；验证门与许可门对所有发起面一视同仁。
- 本地信任模型：同机同用户为信任边界；协议不提供远程认证宣称；连接令牌仅防误连（§2.3）。

### 7.2 错误与失败语义

- 拒绝（rejected）：schema/权限/前置条件失败，工程哈希不变，审计记 rejected。
- 失败（failed）：执行期验证门拦截或内部错误，整计划回滚，审计记 failed + 回滚事件。
- 部分成功不存在：任务要么全步提交，要么全回滚（C6 原子性不变）。
- 导出失败不破坏源工程；导入失败不产生半成品登记（§5.1）。

### 7.3 取消、超时、幂等与恢复

- 取消：`task.cancel` 对 executing 任务在步骤边界生效（当前步完成或回滚后停止，后续步不执行）；已提交步骤不回滚（任务记 cancelled + 已完成步清单）。计划级取消语义在 P2-01 以测试定版。
- 超时：请求级超时由调用方声明（默认 30s，导出类长任务走任务状态轮询/事件，不占用请求超时）；超时不等于失败——任务继续在 WFM 侧执行，调用方以 task_id 查询结果。
- 幂等：写请求带 idempotency_key；WFM 以 (actor, idempotency_key) 去重，重复投递返回首次结果。去重记录随审计链持久化，进程重启后仍有效（保留期 P2-01 定版，建议与审计同生命周期）。
- 通信中断恢复：会话断开时，executing 任务继续执行至完成或步骤边界取消（策略：默认继续，理由是任务已通过预检且事务原子；调用方可重连后以 task_id 查询）。重连后以 `task.status` + `audit.query` 对账，不重放写请求。
- 进程退出恢复：WFM 进程崩溃后，工程文件处于最后已提交状态（原子保存）；审计链可验证（T-14 已验证检查点恢复）；引擎侧以 content_hash 对账资产引用，不猜测中间状态。
- 引擎退出：WFM 不受影响；引擎重启后重新发现+握手，以资产引用记录与 WFM 当前状态对账。

### 7.4 审计关联

- WFM 审计链是唯一审计真相：协议层每条写请求、任务事件、导出/导入动作都映射到审计记录（沿用 C5/C6 字段：发起者、参数哈希、前后工程哈希、验证结果、版本三绑定、链哈希）。
- 引擎侧保存审计引用（audit seq + 链头哈希），不复制审计内容为第二真相；争议时以 WFM 审计链为准。
- `audit.query` 支持按 request_id/task_id/actor/区间查询，返回记录与链验证结果。

## 8. Windows / Linux 兼容性矩阵（设计目标，P2-04 验收）

| 兼容领域 | 必须验证 | 设计落点 |
|---|---|---|
| WFM ↔ WEFTFORGE 版本 | 版本协商、最低兼容版本、拒绝不兼容版本 | §6.2 握手规则；不兼容返回具名错误含双方区间 |
| 协议 Schema | 向后兼容、未知字段、必需字段、版本迁移 | §6.3 两层规则；Schema 正反样本测试 |
| 工程格式 | .wmfproj Schema 和迁移 | C1 迁移链；协议只报告版本 |
| 资产格式 | GLB/glTF 版本与扩展兼容 | 冻结容差 + 已批准扩展清单；未知 required 扩展具名拒绝（C4 语义） |
| AI 接入 | MCP / Skill / Direct / 引擎四入口行为一致 | §4.2 一致性契约；同任务四入口对照测试 |
| 权限与审计 | 发起者身份、权限、操作结果一致 | actor 字段贯穿；admin 双授权四入口一致 |
| 故障恢复 | 引擎退出、WFM 退出、通信中断、任务中断 | §7.3 恢复语义；强杀/断连注入测试 |
| 平台 | Windows 与 Linux 已支持能力明确区分 | 下表 |

平台能力区分（Phase 2 出口口径）：

| 能力 | Windows | Linux |
|---|---|---|
| WFM 协议端点（stdio/套接字） | 支持（named pipe） | 支持（Unix socket） |
| WFM GUI | 支持（Win32，C7 已验证） | NOT VERIFIED（headless + CPU 帧缓冲；--gui 退出 3） |
| 引擎发现/拉起 | 支持（P2-01 验证） | 支持（P2-01 验证） |
| 引擎 GUI 内入口 | 待 WIN-NODE-005（引擎 Win32 后端未实现）；Phase 2 以独立进程拉起+状态回传为限 | 引擎 X11 运行时 NOT VERIFIED；同左以拉起+回传为限 |
| GPU 视口 | NOT VERIFIED（无 GPU 路径） | NOT VERIFIED |

测试规划（P2-04 出口验收，P2-01 起逐步建）：不兼容版本握手拒绝、无权限请求拒绝、非法资产导入拒绝（failed/许可/哈希不符/依赖缺失）、重复请求幂等、通信中断重连对账、WFM 强杀后任务状态对账、引擎强杀后资产引用对账、四入口同任务结果一致性、Schema 未知字段/缺失必需字段、跨版本（旧 WFM × 新引擎、新 WFM × 旧引擎）协商矩阵。

## 9. 分阶段任务清单（P2-01..04）

### P2-01 协议与独立接入地基（P2-00 评审通过后实施）

- 协议 v1 定版：Schema 冻结（`schemas/p2-protocol/`）、方法集实现（§3.3）、版本协商与能力协商。
- WFM 侧：`wmf-protocol` 端点（stdio + 本地套接字）、会话与写锁、幂等去重、事件订阅。
- 引擎侧：Lab 注册表发现、协议客户端、拉起/连接管理、状态分类呈现（最小 UI 或 CLI 呈现，不等待 Workshop）。
- 基础兼容性测试：握手协商矩阵、Schema 正反样本、错误码覆盖、幂等与断连对账。
- 出口：WFM-P2-01 COMPLETION REVIEW（协议地基关闭审查）。

### P2-02 MCP / Skill / Direct 统一（P2-01 通过后）

- 三入口语义对齐协议 v1：MCP 工具集映射协议方法、Skill 文档参数同源生成、Direct CLI 协议化。
- 四入口一致性对照测试（同任务→同计划/同错误/同审计结构）。
- 出口：WFM-P2-02 COMPLETION REVIEW。

### P2-03 引擎资产集成（P2-02 通过后）

- 引擎导入管线：Manifest 先行校验→GLB 导入→资产库登记→外部引用记录（§5.3）。
- 引擎发起任务全链：创建/编辑/验证/导出资产并接收结果；资产更新回流与 superseded 引用。
- 引擎内入口最小面：拉起 WFM、发送任务、呈现状态与结果（不等待 M7 Workshop 完整 UI）。
- 出口：WFM-P2-03 COMPLETION REVIEW。

### P2-04 跨版本与故障兼容验收（Phase 2 出口）

- §8 矩阵全量执行：跨版本协商、故障注入（强杀/断连/重复/非法）、平台区分证据。
- Phase 2 出口包：兼容性矩阵结果、NOT VERIFIED/DEFERRED 清单、Phase 3 建议。
- 出口：WFM-P2-04 COMPLETION REVIEW + Phase 2 出口裁决。

每阶段沿用 Phase 1 门控：实现→双平台验证→送审→GPT 裁决→下一阶段。不跨级并行实施（P2-01 实施期间可做 P2-02 的测试设计，不写 P2-02 实现）。

## 10. 风险、未决项与测试策略

### 10.1 风险

| 风险 | 影响 | 缓解 |
|---|---|---|
| 引擎侧设施空白（无 Workshop/IPC/导入管线） | P2-01/P2-03 引擎侧工作量被低估，拖慢 Phase 2 | 两段式发现（文件注册表先行）；引擎侧最小面定义（发现+客户端+导入），Workshop 完整 UI 留 M7 |
| 引擎 M6/M7 排期与 Phase 2 引擎侧工作争抢 | 引擎主线（M5 收官→M6）与 Lab 集成并行冲突 | Phase 2 引擎侧工作以独立模块交付（新目录、新目标），不改 M5/M6 在途代码路径；集成点只用引擎既有公开面（asset_library/gltf_loader/result） |
| 协议过早冻结后发现语义缺口 | 主版本被迫升级，兼容成本 | P2-01 前以 C6 任务体系做语义预演；v1 方法集保持最小封闭集，扩展走能力协商而非改信封 |
| 双真相源漂移（引擎副本被当作可编辑资产） | 资产分叉、审计失效 | §5.3 引用记录只读规则 + 引擎侧导入副本只读标记 + 编辑动作强制跳转 WFM |
| 写锁语义在 GUI+引擎双开场景下体验差 | 用户困惑 | project_locked 错误附持有者信息；引擎 UI 明示「工程正被 Model Forge 编辑」而非静默失败 |
| Windows 引擎 GUI 后端缺失（WIN-NODE-005） | 引擎内入口 Windows 验证受限 | Phase 2 引擎内入口以拉起+回传为限，窗口内嵌验证等 WIN-NODE-005；不以 RDP 冒充真显示器验证（TD-M2-03 口径不变） |

### 10.2 未决项（全保留，不因 Phase 2 改变状态）

V3 GPU/真实低配 NOT VERIFIED；Linux GUI NOT VERIFIED；V-TOPO-05 DEFERRED；V-LOD-01 DEFERRED（LOD 开发须独立设计+数据模型+验证规则+测试，Phase 2 不塞占位实现）；Adobe 法线接缝/Curvature 知识页烘焙前必须完成；增量哈希扫描成本 OPEN；跨会话 Undo 持久化未实现；glTF 蒙皮节点变换规范符合性（C4 跟进项）仍需独立验证——建议在 P2-03 引擎导入 GLB 时顺带做引擎侧独立校验对照，但结论独立登记，不借 Phase 2 关闭。

### 10.3 测试策略

- 协议层：Schema 正反样本、握手协商矩阵（兼容/不兼容/能力交集为空）、错误码全覆盖、幂等重放、断连重连对账。
- 一致性：四入口同任务对照（计划/错误/审计结构等价断言）。
- 资产链：导出→引擎导入→引用→更新→superseded 全链；failed/许可/哈希不符/依赖缺失拒绝路径。
- 故障注入：WFM 强杀（任务中途）、引擎强杀、套接字断开、重复投递、锁争用。
- 平台：Linux + Windows（windows-test-host）双平台构建与测试计数一致；Windows 引擎侧 GUI 相关验证按 §8 平台表诚实标注。
- 回归：C1–C8 全套回归保留（含 C7 锁套件与五缺陷回归）；协议实现不得弱化既有验证门与审计语义。

## 11. 与既有设计的关系

- `docs/design/ASSET_EXCHANGE_PROTOCOL.md`（Phase 0）：资产包与 Manifest 规则继续有效；本文 §5 在其上补引擎导入与引用治理；其 §5 Plugin Manifest 草案由本文 §2.2 注册表设计正式化（字段以 `lab-registration.schema.json` 为准）。
- `docs/design/COMMAND_CAPABILITY_AND_AUDIT.md`（C5）：命令层不变；协议层是其远程投影，不新增写路径。
- `docs/design/AI_ACCESS_C6.md`（C6）：任务/计划/审计语义不变；协议 v1 把其对外语义正式化并扩展引擎发起面。
- ADR-0001..0004：继续有效；P2 新增 ADR-0005..0008（`docs/adr/ADR-0005-0008-P2.md`）。
- 引擎侧：本文只引用引擎既有公开面；引擎侧实现属引擎主线工作，须经引擎侧 GPT 门控（M6 设计评审）协调排期，WFM 仓库不预设引擎内部实现细节。
