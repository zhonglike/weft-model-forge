# P2-03A 引擎接入面调查（只读）

- 授权：WF-LAB-001（2026-12-14）P2-03A AUTHORIZED。
- 调查基线：引擎 ~/workspace/weftforge HEAD `dfb6d79`
  （M7 batch34 A，2026-12-14）；WFM `4e32f8a`。
- 方法：只读公开头文件/设计文档/目录结构，未改引擎任何文件，
  未跑引擎构建（不抢引擎资源）。与 P2-00 调查（引擎 `54ca5ae`，
  2026-12-10）对照增量。

## 1. 引擎现状（相对 P2-00 的变化）

里程碑 M0–M6 PASS/CLOSED（P2-00 时 M5 收官、M6 未启动）；
M7 UI Studio+游戏框架进行中（batch34，交付门 OPEN）；
M8 SKY 隔离原型。Win32 后端已落地（stage ⑥ 关闭，软件渲染
范围），P2-00 的 WIN-NODE-005 缺口已消解（真实 GPU 仍
NOT VERIFIED）。

## 2. 接入面逐项

| 面 | 现状 | 证据 |
|---|---|---|
| 资产地基 | **已实现（新增）**：内容寻址 AssetId（SHA-256+kind+cook_version）、AssetRegistry（许可注册表/预算门/staging→validate_and_register 验证门/依赖图拓扑 cook 序/增量 recook/商业隔离清单）、MigrationChain（失败不产半迁移） | `include/weftforge/assets/asset_foundation.h`（M6 stage1） |
| glTF 消费 | 已实现：load_gltf（.glb/.gltf→Scene+RHI 上传），不支持特性具名报告不静默丢 | `assets/gltf_loader.h` |
| 编辑器资产库 | 已实现：assets/ 扫描分类、ADR-0009 manifest 内容寻址注册、引用查询、哈希重定位 | `editor/asset_library.h` |
| 图像 I/O | 已实现 stb_image 适配 | `assets/image_io.h` |
| 核心插件 | 进程内注册表+语义版本 manifest+依赖解析+失败隔离；无稳定插件 ABI 声明不变 | `core/plugin.h` |
| Workshop / Lab 注册表 | **不存在**：M7 契约冻结明示「Plugin Registry / Workshop / Manifest / IPC-MCP-Skill-direct 真实状态呈现归后续任务；本批无假按钮、无空壳入口」 | `docs/design/M7_CONTRACT_FREEZE.md` 边界节 |
| IPC（命名管道/套接字） | **不存在**：引擎代码无跨进程通道（grep 仅命中无关词） | include/src/apps 全树检索 |
| 引擎 MCP/Skill/Direct 对外接入 | **不存在**（同上） | 同上 |
| 外部资产引用记录 | **不存在**：asset_foundation 有 source_path/license/generation/ai 标记，但无 source_lab_id/source_asset_id/manifest_ref/superseded 语义 | `asset_foundation.h` AssetMetadata |
| 导入管线（渲染 cook） | 部分：asset_foundation 提供 staging/验证/cook 序地基；LOD/HLOD/纹理压缩等实际 cook 变换未见公开面 | 同上 |

## 3. 缺口结论（P2-03C/D 前置）

1. **发现/拉起面缺失**：无 Lab 注册表、无 Workshop 入口、无进程
   启动管理——P2-00 两段式方案第一段（文件式注册表）仍需引擎侧新建。
2. **IPC 通道缺失**：WFM 侧协议端点（stdio+本地套接字，P2-01
   VERIFIED）无引擎对端；引擎需新建协议客户端。
3. **外部引用记录缺失**：引擎资产地基已具备内容寻址+验证门+
   许可/AI 标记，与 WFM Manifest 语义高度对齐（content_hash、
   license、ai_generated/commercial_isolation 均有对应位）；
   缺 source_lab/asset 映射与 superseded 历史。
4. **对齐利好**：引擎 AssetId=SHA-256 内容寻址与 WFM
   content_hash 同算法同语义；validate_and_register「失败零变更」
   与 WFM 事务/验证门同构；AI 标记+商业隔离位已预留，
   WFM 导出包可直接映射，无需引擎改元数据模式。

结论：P2-03B 契约可按现有引擎公开面设计（见
`P2_03B_INTEGRATION_CONTRACT.md`）；C/D 实现仍 CONDITIONAL，
待引擎侧排期新建发现/IPC/引用记录三面。
