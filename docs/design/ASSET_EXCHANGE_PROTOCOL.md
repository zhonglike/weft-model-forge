# 项目格式、资产格式与 Asset Exchange Protocol（Phase 0 设计）

状态：DRAFT（WFM-D0 送审稿）｜ 依据：裁决 §6.2/6.4；glTF 2.0 为交换基准（调研 C 细化）

## 1. 项目格式 `.wmfproj`

- 容器：ZIP + 版本化 JSON 清单（与 Music Lab `.wmlproj` 同型治理：原子保存、缺失源显式报错不静默替代、来源与许可证随项目记录）。
- 内容：场景/对象层级、Mesh 编辑态数据（含拓扑关系与全部属性层）、材质图、骨骼与权重、碰撞体、LOD 链、编辑历史检查点（撤销链的持久化边界）、知识库引用记录（本项目生产时依据的条目 ID 与版本，支撑可追溯）。
- 版本：`wfm.project.v1` 起，迁移链显式（旧版打开走迁移并报告；迁移失败安全中止不损坏原文件）。
- 往返门：保存→重开→数据哈希一致为自动化测试（HF-07）。

## 2. 资产交换包（引擎消费面）

- 几何载体：glTF 2.0（.glb 二进制优先）为基准交换格式；USD 作为专业管线互操作候选（调研 C 结论后定级）。OBJ/STL/PLY 为导入兼容面，不作交换基准。
- 随包文件：`asset-manifest.json`（下节 Schema）+ 纹理文件 + 验证报告（JSON）+ 许可证摘要。
- 坐标/单位：交换基准右手系、Y-up、米；导入导出转换显式记录于 Manifest（source_coordinate_system / conversion_applied）。

## 3. Asset Manifest Schema（v1 草案，机器可读版见 schemas/asset-manifest.schema.json）

必填：asset_id（UUID，不绑定生产软件）、asset_type、name、format、format_version、producer（软件名+版本，仅记录不作准入条件）、created_at、license（SPDX 标识或 custom 引用）、validation_status（passed/passed_with_warnings/failed）、validation_report_ref、dependencies[]（纹理/子资产的 asset_id+相对路径+哈希）、compatibility（协议版本范围）、content_hash（SHA-256）。
可选：triangle_count、lod_chain[]、skeleton_ref、material_refs[]、collision_ref、import_settings、export_settings、knowledge_refs[]（生产依据的知识条目）、provenance（AI 生成/人工编辑/混合 + 工具链记录）。

准入规则：引擎按协议版本与 validation_status 消费资产；validation_status=failed 的包引擎必须拒绝以「正式资产」导入（可显式以草案导入并警告）。

## 4. Model Asset Manifest 扩展字段（Model Forge 专属）

mesh_stats（顶点/面/四边面率/流形结论）、uv_stats（UV 集数/重叠结论/texel density）、material_model（metallic-roughness 基准）、skeleton（骨骼数/最大影响数）、lod（级别数/各级三角形数）、collision（类型/三角形数）。Skeleton Schema 与 Material Reference 独立版本化（skeleton_schema_version / material_schema_version）。

## 5. Plugin Manifest 注册（裁决 §6.2）

plugin_id `weft.model.forge`；capabilities：asset.read / asset.write / project.open / project.export / mesh.validate；protocols：ipc / mcp / skill / direct；asset_exchange_version 与 api_version 独立版本化。Workshop 入口状态机：未规划不显示 → Phase 0 批准显示「规划中」→ MVP 开发中显示进度 → 已安装不兼容显示原因 → 未安装显示安装入口 → 可用正常启动 → 启动失败显示错误与日志（HF-16）。

## 6. 版本与兼容

- 协议版本语义化：破坏性变更升主版本；引擎与 Lab 各自声明支持范围，握手时取交集，无交集显式报错不静默降级。
- Schema 变更必须附迁移说明与往返测试（HF-14：无 API 版本管理 = HOLD）。
