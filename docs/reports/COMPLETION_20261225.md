# WEFT MODEL FORGE 完成核对报告（2026-12-25）

所有者定版：3D Lab 做完、核对功能无误、开源 MITNC-1.1。Music Lab 不开源、不沾。

## 完成定义与核对表

| 功能 | 状态 | 证据 |
|---|---|---|
| 项目模型 .wmfproj（原子保存/.bak 恢复/schema） | VERIFIED | 既有测试 test_project + T-14 崩溃恢复驱动 |
| 几何内核（图元/法线/半边拓扑/焊接/挤出/切线/权重归一） | VERIFIED | test_geometry |
| 验证引擎（拓扑/法线/UV/材质/骨骼权重/许可具名规则） | VERIFIED | test_validation；deferred 规则 V-TOPO-05、V-LOD-01 如实保留不报 PASS |
| glTF GLB 导入/导出（容差标准冻结、往返对比） | VERIFIED | test_gltf + T-08 独立解析驱动 |
| OBJ 导入/导出（多边形扇三角、负索引、o/g 分组、usemtl） | VERIFIED | test_model_ops（2026-12-25 新增）；骨骼/PBR 不可表达项具名 notes 不静默丢 |
| LOD 减面（QEM 边折叠真实现 + 采样点到面实测误差） | VERIFIED | test_model_ops：球体减半、error_max 有界、确定性双跑一致、拓扑无越界/退化面 |
| 转换 CLI convert（glb/obj/wmfproj 互转） | VERIFIED | CLI 实跑样本（见下） |
| LOD CLI lod --ratio | VERIFIED | CLI 实跑样本 |
| 校验 CLI validate（wmfproj/glb/obj） | VERIFIED | CLI 实跑样本 |
| 引擎集成 pack 五步（Manifest 校验→哈希→staging 事务→validate_and_register→引用落盘+原子切换） | VERIFIED（本地资产库） | test_model_ops：导入/幂等命中/supersede/rollback/校验失败零登记；staging 清理、references.json 原子 rename、audit.jsonl 审计字段 |
| 命令层+审计链+权限+幂等（P1-C5/P2-01/P2-02 三入口统一） | VERIFIED | test_commands/test_protocol/test_entry_unification |
| AI 接入最小闭环（P1-C6） | VERIFIED | test_ai_access |
| CPU 软件视口预览/选择/相机（P1-C7 V0–V2） | VERIFIED（CPU） | test_view；真实 GPU/低配硬件 NOT_VERIFIED |
| 真实引擎（Shuttleforge）内导入对接 | NOT_VERIFIED | pack 落地为本地资产库实现契约五步；引擎侧 validate_and_register 真接口未接，mock_engine 标记如实保留 |
| GUI 编辑器完整形态 | NOT_VERIFIED | 有 wmf-view 软件预览；完整建模 GUI 未做，不冒充 |
| FBX/USD 等格式 | 未实现 | 不在完成定义内，明示 |

## 如实边界

- `source_asset_id` 由项目名+schema 稳定派生；工程改名 = 新资产身份（契约要求工程 UUID，当前数据模型无 UUID 字段，登记为已知差距）。
- Manifest `asset_id` 仍由 content_hash 派生（既有实现），与契约「内容变更不换 ID」有差距；pack 层以 source_asset_id 为稳定身份对账，manifest 内字段差距明示不掩盖。
- LOD 放置点取中点/端点候选的真 QEM 代价最优（非完整 3x3 求解最优点），误差为采样实测值。
- V-LOD-01 校验规则仍 deferred：LOD 生成已实现，但 LOD 链一致性校验规则未入 vrules，不报 PASS。

## 开源

MITNC-1.1（source-available，非 OSI，禁 Anthropic/Claude）。发布集：源码/测试/工具/设计文档/知识库/schema/skill；排除 build*/、docs/evidence、docs/reports、docs/reviews 内部材料、权重（无）、密钥（扫描无命中）。
