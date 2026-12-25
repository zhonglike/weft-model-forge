# P2-03B 引擎集成契约（FROZEN）

- 契约版本：`wfm-engine-integration-contract-1.0.0` **FROZEN**
  （2026-12-14，WF-LAB-001 P2-03B APPROVED WITH CONDITIONS
  条件落实）。冻结后变更 = 新契约版本 + 重新送审；不得原地
  改语义。字段增删、状态机、失败语义、切换点均在冻结范围。
- 授权：WF-LAB-001（2026-12-14）P2-03A ACCEPTED、
  P2-03B APPROVED WITH CONDITIONS；**P2-03C/D NOT YET
  AUTHORIZED**，待引擎真实接口（见
  `P2_03_ENGINE_INTERFACE_GAPS.md`）就绪后另行授权。
- 依据：P2-03A 调查（引擎 `dfb6d79`）、P2-00 设计 §5、
  P2-01 协议 v1、P2-02 三入口统一（PASS/CLOSED）。
- 证据标记：本文全部为设计契约；mock 骨架与 mock 流程证据
  一律标记 **PREPARATORY / 模拟证据（mock_engine）**，不构成
  真实引擎集成声称，不构成 C/D 实现进度。

## 1. 真相源与只读副本

- WFM 工程（.wmfproj）是资产创作唯一真相源；引擎侧保存
  **只读导入副本** + 外部引用记录。副本禁止引擎内编辑；
  编辑动作跳转 WFM（协议任务或拉起 GUI），新版本以新
  content_hash 回流，旧引用 superseded 保留不删。
- 引擎 AssetId（SHA-256+kind+cook_version）与 WFM asset_id
  （UUID）并存映射，互不替换；content_hash 为对账锚点
  （同算法：SHA-256 规范源字节）。

## 2. 双 ID 生命周期（冻结）

### 2.1 标识定义

| 标识 | 归属 | 构成 | 不变性 |
|---|---|---|---|
| `source_lab_id` | Lab | 固定 `weft.model.forge` | 永不变 |
| `source_project_id` | WFM | 工程 UUID | 工程存续期不变；工程复制 = 新 ID |
| `source_asset_id` | WFM | Manifest `asset_id`（UUID） | 同一资产逻辑身份不变；内容变更不换 ID |
| `content_hash` | 双方锚点 | SHA-256（64 位小写 hex），规范源字节 | 内容版本身份；字节变必变 |
| `engine_asset_id` | 引擎 | SHA-256+kind+cook_version 内容寻址 | 同内容同 kind 同 cook_version 必同 ID |
| `manifest_ref` | 双方 | Manifest 文件引用（路径/URI + 其自身哈希校验） | 指向不可变导出包 |

资产**版本**的唯一键 = (`source_lab_id`, `source_asset_id`,
`content_hash`)；引擎登记唯一键 = `engine_asset_id`。
映射为多对一允许：一版本可因 cook_version 升级对应多个
`engine_asset_id`；同一 `engine_asset_id` 不得映射到两个
不同 `content_hash`。

### 2.2 生命周期状态机（外部引用记录）

```
exported ──导入五步──▶ staged ──登记+落盘──▶ active
active ──新版本切换──▶ superseded（保留，不删）
staged ──任一步失败/崩溃对账不一致──▶ aborted（清理暂存，不可见）
active/superseded ──显式退役──▶ retired（墓碑保留，场景引用须先解除）
```

- `exported`：仅 WFM 侧存在，引擎无记录。
- `staged`：引擎暂存区内，未登记、场景不可见（§4）。
- `active`：当前场景引用指向的版本；同一
  (`source_lab_id`, `source_asset_id`) 至多一条 active。
- `superseded`：被新 active 取代；记录与副本保留，可回滚
  切换回（回滚 = 再次原子切换，不新建记录）。
- `retired`：显式退役墓碑；ID 永不复用，记录永不物理删除
  （审计与历史场景解析依赖）。副本字节可按引擎资产 GC
  策略回收，但引用记录保留。
- 禁止迁移：superseded/retired 不得直接变 staged；重新导入
  同版本走幂等命中（§6），不产生新记录。

### 2.3 更新与回滚语义

新 content_hash 到达 = 新版本记录；旧 active 在切换点
（§5）之前保持有效。切换失败旧 active 不受影响。回滚到
superseded 版本与前进切换同为一次原子切换，审计字段
`switch_reason=rollback` 区分（§7）。

## 3. Manifest 五步导入（冻结，引擎侧待 C 实现）

顺序固定，任一步失败整包拒绝、零登记变更（对齐引擎
validate_and_register「失败零变更」语义）；失败具名错误码，
不猜测、不部分登记、不降级接受。

| 步 | 动作 | 校验/输入 | 失败语义 |
|---|---|---|---|
| 1 | Manifest 先行校验 | 协议/资产交换版本范围、必填字段（asset-manifest v1 schema）、`validation_status`（`failed` 拒绝正式导入，T-09 语义；`passed_with_warnings` 接受并原样记录）、license 可解析、ai_generated/commercial_isolation 标记映射至引擎 AssetMetadata 对应位 | 具名拒绝（版本不兼容/校验失败/许可不可解析），零变更，未入暂存 |
| 2 | 哈希校验 | GLB 与 `dependencies[]` 逐个 SHA-256 比对 Manifest `content_hash`/依赖哈希；`manifest_ref` 自身哈希一致 | `asset_corrupt` 具名拒绝，零变更 |
| 3 | staging 事务 | 副本与依赖写入暂存事务区（§4），事务记录 PREPARED | 写失败整事务 ABORTED，暂存清理，零登记 |
| 4 | validate_and_register | 经引擎资产地基验证门登记（预算门/依赖解析/许可门），不设绕过路径 | 验证门拒绝 = 整包拒绝，事务 ABORTED，零登记变更 |
| 5 | 引用记录落盘 + 原子切换 | 外部引用记录（§7 字段）持久化后，于切换点把 active 指向新记录，旧 active 转 superseded（§5） | 落盘前失败旧 active 不变；切换点后失败按 §5 恢复对账 |

五步为一个逻辑事务：对外可见性只有「未导入」与「已导入
（active）」两态，中间态仅暂存区与事务记录可见。

## 4. staging 事务（冻结）

- 暂存区与正式资产库物理隔离（独立目录/命名空间）；暂存
  内容场景不可见、不可被引用解析命中。
- 事务记录字段：`txn_id`（UUID）、`state`
  （PREPARED/COMMITTED/ABORTED）、版本唯一键（§2.1）、
  `engine_asset_id`（登记后填）、暂存路径清单+逐文件哈希、
  `created_at`/`updated_at`（UTC ISO-8601）。
- 写入纪律：文件先写临时名 → fsync 文件 → rename 就位 →
  fsync 目录；事务记录同纪律更新。禁止原地覆盖正式副本。
- 提交点 = §3 步 5 引用记录落盘且切换完成，事务转
  COMMITTED；此前任何失败/崩溃，恢复时事务按 ABORTED
  处理并清理暂存（§5）。
- 暂存清理只删本事务清单内路径；清理失败保留事务记录并
  具名报告，不静默、不误删正式资产。
- 并发：同一版本唯一键的导入事务串行化（第二事务幂等
  等待/命中，§6）；不同资产可并行，active 切换按
  `source_asset_id` 串行。

## 5. 原子切换与崩溃恢复（冻结）

- **切换点**：active 指针（引用记录的 active 标记/索引）
  的单次原子更新（rename 原子替换或等价单写者事务），
  且在新引用记录与副本均已 fsync 落盘之后。切换点前旧
  active 有效；切换点后新 active 有效；不存在双 active
  或无 active 的可观察中间态（首次导入除外：无旧 active）。
- 崩溃窗口与恢复对账（引擎重启时，场景加载前执行）：

| 崩溃点 | 恢复动作 |
|---|---|
| 步 1–2（校验期） | 无暂存无记录，视为未导入 |
| 步 3（staging 写中） | 事务 PREPARED 且未登记 → ABORTED，清理暂存 |
| 步 4（登记中/后、引用未落盘） | 以 content_hash 对账：登记存在但引用记录缺失 → 视为未导入，登记回滚或隔离不可见，暂存清理 |
| 步 5 落盘后、切换点前 | 新记录存在但非 active，旧 active 保持；新记录保留为 staged 完成态，可由重试幂等完成切换（§6），不得自动切换 |
| 切换点后、ack 前 | 新 active 已生效；重试幂等命中返回已导入结果，不重复切换 |
| 切换中（原子更新未完成） | 按原子更新语义取旧或新一侧完整状态，再按上两行对账；禁止拼凑半状态 |

- 对账锚点恒为 `content_hash` + 版本唯一键；引用记录与
  副本哈希不一致 = 未导入/损坏，具名报告并隔离，不可见、
  不猜测修复。
- WFM 进程崩溃（任务中）：工程处最后已提交状态；引擎以
  task_id + audit 对账终态（§6、§7）。

## 6. 幂等（冻结）

两层幂等，互不替代：

1. **任务层**（引擎→WFM，P2-01 已实现面）：写请求必带
   `idempotency_key`；作用域 = (`actor_id`, `project_id`)；
   同键同请求指纹（request_hash）返回原任务/原结果并标
   `deduplicated=true`；同键异指纹具名
   `idempotency_conflict`；终态记录保留 30 天（与 P2-01
   `kIdempotencyRetentionDays` 一致）；超时不等于失败，以
   task_id 查询终态；断连重连以 task.status + audit.query
   对账，不重放写请求。
2. **导入层**（引擎侧，待 C）：自然幂等键 = 版本唯一键 +
   `cook_version`。同键重复导入：已 active → 直接返回既有
   `engine_asset_id` 与引用记录，不重登记、不重切换；
   staged 完成态 → 完成切换后返回；aborted → 允许全新
   事务重试。同 `source_asset_id` 不同 `content_hash` =
   新版本（§2.3），不是幂等冲突。导入幂等记录与引用记录
   同寿命（不设 30 天过期；retired 后重复导入同版本 =
   具名拒绝 `asset_retired`，复活须显式操作并审计）。

## 7. 审计字段（冻结）

WFM 审计链为唯一审计真相；引擎保存审计引用，不复制审计
内容为第二真相。争议时以 WFM 审计链为准。

### 7.1 外部引用记录字段（引擎落盘，步 5）

| 字段 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `engine_asset_id` | string | 是 | §2.1 |
| `source_lab_id` | string | 是 | 固定 `weft.model.forge` |
| `source_asset_id` | UUID string | 是 | Manifest `asset_id` |
| `source_project_id` | string | 是 | WFM 工程 ID |
| `content_hash` | 64-hex string | 是 | 对账锚点 |
| `manifest_ref` | string | 是 | Manifest 引用 |
| `kind` / `cook_version` | string | 是 | engine_asset_id 构成要素，显式记录 |
| `validation_status` | enum | 是 | passed/passed_with_warnings（failed 不入记录） |
| `license_id` | string | 是 | 步 1 解析结果 |
| `ai_generated` / `commercial_isolation` | bool | 是 | 映射自 Manifest 标记 |
| `state` | enum | 是 | staged/active/superseded/retired（§2.2） |
| `supersedes` | engine_asset_id | 否 | 被本记录取代的旧 active |
| `imported_at` / `switched_at` | UTC ISO-8601 | 是/切换后 | 落盘/切换时刻 |
| `switch_reason` | enum | 切换时 | import/update/rollback/retire |
| `audit_ref` | object | 是 | §7.2，导出动作审计引用 |
| `txn_id` | UUID string | 是 | §4 staging 事务 |

### 7.2 审计引用字段（audit_ref）

| 字段 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `seq` | uint64 | 是 | WFM 审计链序号（导出动作） |
| `chain_head` | string | 是 | 该时刻审计链头哈希 |
| `request_id` | string | 否 | 协议请求 ID（无协议上下文时缺省） |
| `task_id` | string | 否 | 协议任务 ID |
| `actor_id` / `actor_kind` | string | 否 | 发起者（如 engine） |

与 P2-01 已实现面一致：协议 `audit_ref={seq, chain_head}`，
入口层 `audit_seq`/`audit_chain_head`；audit.query 按
request_id/task_id/actor 查询。引擎侧只存引用，校验时回
WFM 查链；链头不符具名报告，不自行修复。

## 8. 任务契约（引擎→WFM）

- 引擎以 Direct 客户端身份走 P2-01 协议 v1（stdio 子进程
  或本地套接字），actor.kind=engine，会话权限上限 edit，
  admin 双授权不变。方法集封闭集不变，不新增写路径。
- 写请求幂等/超时/断连语义见 §6 任务层。
- 导出回流：asset.export 结果（路径+content_hash+asset_id）
  触发 §3 五步导入；哈希对账不一致时引擎拒绝并具名报错，
  不猜测中间状态。

## 9. 失败与回滚汇总

| 失败点 | 语义 |
|---|---|
| WFM 任务失败/拒绝 | 整计划回滚（C6 原子性），引擎资产库零变更 |
| 导出失败 | 源工程不破坏；引擎不登记 |
| 导入任一步失败 | 整包拒绝，引用记录不落盘（步 5 前），副本不入资产库，旧 active 不变 |
| 引擎进程崩溃（导入中） | §5 崩溃窗口表对账 |
| WFM 进程崩溃（任务中） | 工程处最后已提交状态；引擎以 task_id+audit 对账终态 |
| 引用更新中途失败 | 旧引用保持有效，新引用不切换（切换点在引用记录落盘后） |

## 10. 发现与拉起（引擎侧待建面，C 前置）

文件式 Lab 注册表（P2-00 §2.2 第一段）：用户级目录
lab-registration.json（lab_id/版本/可执行文件/协议版本
范围/能力声明）；引擎扫描→校验→状态分类（可用/不兼容/
未安装/损坏），无真实可执行文件不得显示「可用」（无假
按钮）。Workshop UI（M7 后续）只做呈现，不改注册语义。
缺失接口跟踪见 `P2_03_ENGINE_INTERFACE_GAPS.md`。

## 11. 验收映射（D，NOT YET AUTHORIZED）

mock 阶段（**PREPARATORY / 模拟证据**）：以 mock_engine
消费者骨架验证 §3 拒绝路径（failed/许可/哈希不符/依赖
缺失）、§6 幂等、断连对账、superseded 切换——结论只记
模拟证据，不升级为真实集成证据，不构成 C/D 进度。
真实阶段（待引擎接口 + 另行授权）：引擎导入全链、更新
回流、双进程强杀对账、双平台；单次成功调用不替代兼容性
验收（红线 6）。
