# P2-03 引擎缺失接口清单（跟踪）

- 依据：P2-03A 调查（引擎 `dfb6d79` 只读，2026-12-14，
  ACCEPTED）；契约 `wfm-engine-integration-contract-1.0.0`
  FROZEN（`P2_03B_INTEGRATION_CONTRACT.md`）。
- 治理：P2-03C/D **NOT YET AUTHORIZED**。本清单只跟踪，
  不授权 WFM 侧改引擎、不授权以 mock 冒充真实接口。
  每项「解除判据」全部满足且经裁决另行授权后，C 才可启动
  对应部分；D 另需真实全链证据。
- 复查方式：引擎新基线到达时只读复查公开头文件/设计文档，
  更新状态与证据指针；状态变更记录日期与引擎 HEAD。

| ID | 缺失接口 | 契约条款 | 现状（引擎 dfb6d79） | 解除判据 | 阻塞 |
|---|---|---|---|---|---|
| ENG-GAP-01 | Lab 注册表发现（文件式 lab-registration.json 扫描/校验/状态分类） | §10 | 不存在；M7 契约冻结明示归后续任务 | 引擎公开注册表格式+扫描实现+状态分类测试；无真实可执行文件不显示可用 | C |
| ENG-GAP-02 | Workshop 入口与 Lab 拉起/进程管理 | §10 | 不存在（无假按钮，正确缺席） | 真实入口呈现注册表状态；拉起 WFM 可执行文件并管理生命周期；失败具名呈现 | C |
| ENG-GAP-03 | IPC 协议客户端（stdio 子进程或本地套接字，P2-01 协议 v1 对端） | §6/§8 | 不存在；WFM 侧端点已 VERIFIED，无引擎对端 | 引擎以 actor.kind=engine 完成握手/能力协商/任务/幂等/断连对账的真实调用证据 | C |
| ENG-GAP-04 | 外部引用记录存储（§7.1 字段、状态机 §2.2、墓碑保留） | §2/§7 | 不存在；AssetMetadata 有 source_path/license/ai 标记，无 source_lab/asset/manifest_ref/superseded 语义 | 记录落盘+查询+状态迁移实现，字段与冻结契约逐项对齐 | C |
| ENG-GAP-05 | staging 事务与原子切换 API（§4/§5：隔离暂存、事务记录、切换点、崩溃对账） | §3–§5 | 部分：asset_foundation 有 staging→validate_and_register 验证门地基；事务记录/切换点/恢复对账公开面未见 | 五步导入可经公开 API 完整执行；强杀恢复对账证据（D 阶段） | C（API）/D（证据） |
| ENG-GAP-06 | 导入幂等与审计引用存储（§6 导入层、§7.2 audit_ref） | §6/§7 | 不存在（引擎侧）；WFM 任务层幂等与审计链已实现 | 同版本重复导入命中既有记录；audit_ref 落盘可回查 WFM 链 | C |
| ENG-GAP-07 | 实际 cook 变换公开面（LOD/HLOD/纹理压缩等） | §3 步 4 | 部分：cook 序/增量 recook 地基有，变换未见公开面 | 变换管线公开面+cook_version 语义与契约 §2.1 对齐；非 C 启动硬前置，可后置 | D（部分） |

## 已对齐面（非缺口，记录防回归）

内容寻址 AssetId 与 content_hash 同算法同语义；
validate_and_register「失败零变更」；许可注册表/预算门/
依赖图；ai_generated/commercial_isolation 标记位；
load_gltf 具名报告不支持特性；编辑器资产库扫描/引用查询。
复查时若对齐面变化，更新本节并评估契约版本影响（冻结
契约变更 = 新版本 + 重新送审）。
