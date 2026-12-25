# P2-01 设计基线：协议地基（Protocol Foundation）

状态：P2-01 实施基线（依据 `docs/reviews/WFM_P2_00_VERDICT.md`：P2-00 APPROVED WITH CONDITIONS、P2-01 AUTHORIZED）
基线：weft-model-forge `5add1e3`；协议 `weft.lab.protocol` v1.0.0（本阶段冻结）
上位设计：`docs/design/P2_00_ENGINE_INTEGRATION_DESIGN.md`；ADR-0005..0008 继续有效。

本文把 P2-00 裁决的七条补充条件、两个定版点与三条治理约束落为可实施、可测试的规范。P2-01 只做 WFM 侧协议地基与 `mock_engine` 客户端验证；真实引擎集成（P2-03）依赖引擎主线 M6/M7 排期，本阶段不宣称任何真实引擎集成结论。

## 1. 协议版本与能力版本分离（治理约束 1）

- 协议版本：语义化 `1.0.0`。主版本=破坏性变更，次版本=向后兼容新增（可选字段/新方法/新能力/新错误码），修订=澄清勘误。
- 能力标识独立版本化，形式 `name@N`（N 为正整数能力版本；无后缀等价 `@1`）。能力集示例：`task.execute@1`、`asset.export.glb@1`。
- 协商：双方在 `protocol.hello` 中声明协议区间 `[min,max]` 与能力集（name+version）。协商版本=区间交集最高版本；交集为空 → `incompatible_protocol`（details 含双方区间），不创建会话、不执行任何任务。有效能力集 = 双方共同声明的能力名交集，每项有效版本 = min(客户端版本, 服务端版本)。协商响应回传有效能力集（含版本），双方据此得到一致集合。
- 方法→必需能力映射（冻结表，见 §4）。调用有效集外能力的方法 → `capability_not_negotiated`（details 含缺失能力标识与协商上下文），拒绝执行并记录拒绝审计事件；不自动降级、不写虚假执行记录。
- 错误码区分（定版）：`incompatible_protocol`（版本不兼容）≠ `schema_violation`（请求格式/参数错误）≠ `capability_not_negotiated`（能力未协商）≠ `permission_denied`（能力已协商但权限不足）≠ `idempotency_conflict`（同键异内容）。

## 2. 传输与一致性（补充条件 1、2）

两种传输共享同一协议引擎（`wmf::protocol::ProtocolServer::handle_message`），语义、错误结构、权限规则、审计关联完全一致；传输层只负责字节搬运与连接认证。

### 2.1 stdio 传输

行分隔 JSON 信封（每行一条完整信封）。进程由调用方拉起（`wmf-protocol --stdio`），信任模型=拉起者即调用方，不要求连接令牌。stdin EOF 语义：停止接收新请求；已提交任务继续执行至终态（有界等待，默认 120 s，超时后持久化状态并退出，任务按重启恢复规则处置）；随后进程退出 0。客户端断开不等于任务取消。

### 2.2 本地套接字传输（Unix domain socket / Windows named pipe）

- 端点：POSIX 为 Unix socket 文件（运行时目录内，目录 0700、socket 0600）；Windows 为 named pipe（安全描述符仅授予当前用户，SDDL `D:P(A;;GA;;;OW)`）。
- 端点所有权与发现：服务端启动时在运行时目录原子发布端点文件 `endpoint-<pid>.json`（pid、传输类型、端点路径/管道名、协议区间、连接令牌、启动时间）。端点文件 0600（POSIX）。正常退出时删除自身端点文件。
- 连接认证：套接字连接的第一条消息必须是 `protocol.hello` 且 params 含 `connection_token` 与端点文件一致；令牌为每次启动随机生成（256-bit 随机源哈希），仅防误连/串话与同机其他用户误连，不作远程身份宣称。令牌错误/缺失 → `permission_denied` 并关闭连接，不创建会话。未在握手截止（10 s）内完成 hello 的连接被关闭（`timeout` 语义）。
- 异常退出清理：启动扫描与发现扫描时，对端点文件做进程身份校验（pid 存活检查）；pid 已死的端点文件视为过期并删除。连接中断（客户端进程死亡/断网式断连）只关闭该连接，会话保留至超时（默认 300 s 无活动过期），任务继续执行（§5）。
- 运行时目录：`--runtime-dir` 参数指定；默认 POSIX `$XDG_RUNTIME_DIR/weft-model-forge`（无则 `/tmp/weft-model-forge-<uid>`），Windows `%LOCALAPPDATA%/weftforge/run`。测试一律显式指定临时目录。

### 2.3 双传输一致性验收

同一脚本化场景分别经 stdio 与套接字执行，业务结果（任务终态、项目哈希、错误码、审计结构）必须一致；进程级驱动（`tools/p201_protocol_driver.py`，`mock_engine`）双通道对照断言。

## 3. 文件式注册表（补充条件 3）

- 位置：注册表目录（`--registry-dir`；默认用户级 `weftforge/labs/`），每 Lab 一份 `<lab_id>.json`（Schema `lab-registration.schema.json` v1 冻结）。
- 原子写入：写 `<lab_id>.json.tmp-<pid>` → flush → rename 覆盖；读者只读正式文件，永不见半写内容。
- 路径安全：`install_path` 与 `entrypoint.protocol_executable` 必须是绝对路径；规范化后含 `..` 组件或相对路径 → 条目判 `broken`（reason=path_safety）。可执行文件必须存在且为普通文件，否则 `broken`（reason=executable_missing）。
- 过期记录：注册为安装级记录，不随进程过期；「过期」指可执行文件缺失/版本不可解析/协议区间为空 → `broken` 并附原因。进程身份校验适用于运行时端点文件（§2.2），注册表不承载 pid。
- 发现分类：`available`（校验通过且协议区间与查询方有交集）/ `incompatible`（区间无交集，附双方区间）/ `broken`（Schema 不合法/路径不安全/可执行缺失，附原因）。无注册文件即未安装（查询结果不含该 Lab），禁止假可用。

## 4. 方法集与能力映射（封闭集，v1 冻结）

| 方法 | 必需能力 | 权限下限 | 写 |
|---|---|---|---|
| `protocol.hello` | —（握手） | 无 | 否 |
| `lab.capabilities` | `lab.capabilities@1` | read_only | 否 |
| `project.create` | `project.lifecycle@1` | edit | 是 |
| `project.open` | `project.lifecycle@1` | read_only（write 模式需 edit） | 绑定 |
| `project.close` | `project.lifecycle@1` | read_only | 否 |
| `project.info` | `project.query@1` | read_only | 否 |
| `task.plan` | `task.plan@1` | read_only | 否 |
| `task.dry_run` | `task.plan@1` | read_only | 审计 |
| `task.execute` | `task.execute@1` | edit | 是 |
| `task.status` | `task.query@1` | read_only | 否 |
| `task.cancel` | `task.cancel@1` | edit | 状态 |
| `command.execute` | `command.execute@1` | 按命令 descriptor | 是 |
| `asset.validate` | `asset.validate@1` | read_only | 否 |
| `asset.export` | `asset.export.glb@1` | edit | 文件 |
| `asset.import` | `asset.import.glb@1` | edit | 是 |
| `asset.list` | `asset.query@1` | read_only | 否 |
| `asset.get` | `asset.query@1` | read_only | 否 |
| `audit.query` | `audit.query@1` | read_only | 否 |
| `event.subscribe` | `event.progress@1` | read_only | 否 |

未知方法 → `unknown_method`。信封层未知扩展字段忽略（前向兼容）；方法 params 严格白名单校验（未知字段 → `schema_violation`，与 C5/C6 注入防线一致）。会话权限上限在 hello 时由客户端声明、服务端按自身策略封顶（默认上限 edit；admin 上限仅当 hello 声明 admin 且传输已认证——stdio 拉起或令牌通过）。单请求权限 = min(会话上限, 请求 actor 权限声明)；命令级权限再与 descriptor 下限比较。admin 命令仍需 `explicit_admin_authorization: true` 双满足（C6 规则不变）。

`asset.import` 的写路径：新增注册命令 `import_glb`（注册表 14→15），经 C5 管线执行（schema/权限/事务/验证门/审计）；协议层不另开写路径。`asset.export`/`asset.validate` 为只读操作（不改工程），导出动作以审计事件入链。

## 5. 任务、取消与恢复（补充条件 5、6）

### 5.1 任务生命周期

`accepted → planning → preflight → executing → (succeeded|failed|rejected|cancelled)`；`task.plan`/`task.dry_run` 的任务记录终态为 `not_executed`。`task.execute` 异步：提交即返回 `task_id` 与 `accepted` 状态，工作线程串行执行（单工程单执行者）。进度事件 `task.progress` 在每步完成后发出（current_step/total_steps/command_id/elapsed_ms），只报告已完成步，不预估百分比。

执行原子性（继承 C6）：计划任一步失败 → 整计划回滚至执行前快照，状态 `failed`，审计含回滚事件。执行前快照（工程 JSON）持久化于协议状态目录，支撑崩溃恢复。

### 5.2 取消语义（P2-01 定版）

- 取消确认点 = 步骤边界。单步命令执行中为不可取消阶段（命令事务不可中断）；取消请求在当前步结束后生效。
- `accepted`（未开始）任务取消 → 立即 `cancelled`，永不执行，工程哈希不变。
- `executing` 任务取消 → 置取消标志，工作线程在下个步骤边界停止，整计划回滚至执行前快照（与失败同一原子性不变量：任务要么全应用、要么全不应用），状态 `cancelled`，`completed_steps` 记录回滚前已执行步（信息性），`rolled_back: true`，审计记取消+回滚事件。
- 终态任务取消 → 返回其终态状态（幂等，不报错、不改状态）。
- 客户端断开/会话过期不取消任务；重连后以 `task_id` 查询。`task.cancel` 响应返回取消请求受理后的当前状态（含 `cancel_requested: true`），终态以 `task.status` 为准。

### 5.3 重启恢复规则

协议状态（任务记录、幂等记录、协议审计）持久化于 `<project>.protocol/` 目录（state.json 原子写 + snapshots/）。服务端在以写模式打开工程（取得写锁）时执行恢复：

| 崩溃时状态 | 恢复处置 |
|---|---|
| `accepted` | 可恢复：重新入队执行（从未产生副作用） |
| `planning`/`preflight` | 可恢复：回到 `accepted` 重新规划（规划无副作用；已写审计事件保留，重新规划生成新 plan_id 并关联原 task_id） |
| `executing` | 不可续跑：以执行前快照回滚工程文件，任务置 `failed`（error=`internal_error`，message 明示重启回滚），审计记恢复事件；幂等记录更新为该终态结果（重放返回失败结果，不重复执行） |
| 终态 | 仅查询，不处置 |

防重复执行：恢复回滚后工程哈希回到执行前值；幂等记录跨重启保留，同键重放返回原终态结果。恢复只在写锁持有者执行；只读打开不做恢复处置（报告状态原样，`recovery_pending: true` 标注）。

## 6. 幂等（定版点 2）

- 适用：写方法 `task.execute`、`command.execute`、`asset.export`、`asset.import`、`project.create` 必须携带信封 `idempotency_key`（缺失 → `schema_violation`）。
- 作用域：`(actor.id, project_id)`。`project_id` = 工程文件规范化绝对路径的 SHA-256（作用域隔离用途；工程内容哈希另行记录于任务记录）。
- 请求指纹：规范化请求哈希 = SHA-256(method + canonical params JSON)。同作用域同键同指纹 → 返回原结果（任务类返回原 task_id 与当前状态，`deduplicated: true`），不重复执行；同键异指纹 → `idempotency_conflict`（details 含作用域与原任务 ID），拒绝并记录拒绝审计事件。
- 保留期：终态完整结果保留 30 天（自终态时刻）；非终态不清除；清理仅删幂等结果载荷，不动审计链与任务终态记录的审计引用；30 天后同键视为新请求。时钟可注入（测试用），生产用系统 UTC。
- 持久化：幂等记录随协议状态原子落盘，跨重启有效。幂等与审计分离：幂等清理不影响审计链完整性（治理约束 2）。

## 7. 单写锁作用域（补充条件 4）

- 作用域：单个工程文件。同一时刻至多一个写会话（跨进程+跨会话统一）。
- 机制：复用 C7 跨进程审计锁的锁目录格式（`<project>.audit.json.lockdir`，owner 记录 pid/token/时间戳、死 pid 原子打破、ownerless 宽限 30 s、token 安全释放），协议核心内实现同格式锁，与 wmf-cli/wmf-mcp 的 `apps/common/audit_lock.hpp` 互斥互通（同一锁目录）。
- 写会话在 `project.open(mode=write)` 时取得锁，`project.close`/会话过期/进程退出时释放。第二个写打开 → `project_locked`（details.lock_holder 含持有者 actor/session/pid 可公开信息）。
- 只读并发规则：只读会话不受写锁限制，各自加载工程副本；只读会话的写方法 → `permission_denied`。只读副本可能滞后于写者最新提交，`project.info` 回传内容哈希供调用方察觉滞后；只读打开不执行恢复处置（§5.3）。

## 8. 资产副本规则（补充条件 7）

- 来源哈希：`asset.export` 结果含 `content_hash`（GLB 字节 SHA-256）与 `asset_id`（Manifest 同值）；`asset.import` 可带 `expected_content_hash`，不符 → `asset_corrupt` 拒绝，工程不变。
- 导入校验：Manifest 先行语义在协议层的对应物 = 导入前校验（文件存在、哈希、GLB 结构分类错误具名）；导入经 `import_glb` 命令的验证门（Required）与许可门（V-LIC-01），拦截 → `validation_blocked`/`license_blocked` 附规则 ID，工程回滚不变。
- 正式导出拦截：工程验证 failed 时 `asset.export`（非 test）→ `validation_blocked`，不写文件；`test_export: true` 写出文件且 Manifest `qualified=false`。
- 引用失效：`asset.get` 以 asset_id 查询当前工程资产；工程内容变化后旧 asset_id（内容派生）失效 → `asset_not_found` 并附当前 asset_id 提示。引擎侧引用记录与 superseded 治理属 P2-03（引擎侧），P2-01 只保证 WFM 侧引用语义可判定。
- 版本关系：资产版本以 content_hash 标识；同 asset_id 必同内容（内容寻址派生），内容变化即新 asset_id；`asset.list` 回传当前版本与三角形计数。

## 9. 审计关联

- 工程审计链（C5 哈希链）为唯一工程审计真相：命令执行、任务计划/执行/回滚/取消、导出/导入动作经 CommandLayer 入链（actor 含 engine 种类，新增 `ActorKind::Engine`）。
- 协议审计（服务端级，哈希链 JSON 记录于协议状态）：hello 协商结果、能力/权限/幂等拒绝、锁冲突、恢复处置、幂等重放。`audit.query` 支持 `scope: project|protocol`，回传记录与链验证结果；错误体 `audit_ref` 指向对应记录 seq。
- 拒绝事件：`capability_not_negotiated` 等协议层拒绝在工程已绑定时同时以 `record_event` 入工程审计链（outcome=rejected，command=`protocol.<method>`），未绑定时仅入协议审计。

## 10. 超时

- 握手截止 10 s（套接字）；会话空闲过期 300 s（过期后请求 → `precondition_failed` 提示重新 hello；任务不受影响）。
- 请求级超时由调用方掌控：`task.execute` 立即返回 task_id，长任务以 `task.status`/事件跟踪，不占用请求超时；同步 `command.execute` 无服务端抢占（命令事务不可中断），长工作应走任务通道。`timeout` 错误码用于握手截止与锁等待超时场景。

## 11. 测试清单（验收语义映射）

进程内测试 `tests/test_protocol.cpp`（[p201]，`mock_engine` 标注）+ 进程级驱动 `tools/p201_protocol_driver.py`（CTest `p201_protocol_process`，`mock_engine`）：协商成功一致/失败不执行、能力未协商拒绝、权限拒绝不入命令层、Schema 严格/信封宽容、未知方法、任务全生命周期+进度事件、幂等同键同内容/异内容冲突/作用域隔离/超时重试/30 天保留（注入时钟）、取消三态、断连续跑+重连查询、重启恢复三类、写锁冲突+只读并发+死锁打破、注册表发现三分类+路径安全+原子写、端点过期清理+令牌认证、资产导出拦截/哈希校验/导入门、审计查询与链验证、双传输结果一致。证据目录 `docs/evidence/p2/p201/`。

## 12. 非目标（P2-01 明确不做）

真实引擎集成（P2-03）；MCP/Skill/Direct 语义统一改造（P2-02，本阶段三入口保持 C6 行为）；Workshop UI；远程/TCP 传输；资产市场；LOD/烘焙/V3 等既有未决项状态不变。
