# WEFT MODEL FORGE — ROADMAP

## 阶段门控（WF-TOOLCHAIN-ARCH-001 定版）

| 阶段 | 门控 | 必须交付 | 状态 |
|---|---|---|---|
| Phase 0 | WFM-D0 设计门 | 专业知识库（≥30 来源/≥10 权威）、架构、依赖与许可证审查、MVP 范围、验收标准、资产交换协议设计 | VERIFIED（条件 PASS） |
| Phase 1 | MVP 门 | 独立原生应用、可编辑工作流（创建 Mesh/编辑拓扑/UV/材质）、项目保存重开、导入导出、基础 AI 操作（L1 + 基础 L2） | EXIT APPROVED（2026-12-10，MVP Engineering Complete） |
| Phase 2 | 集成门 | 引擎接入（Workshop 入口）、统一协议、MCP/Skill/应用直连、兼容性测试 | AUTHORIZED WITH GATES（P2-00 APPROVED WITH CONDITIONS；P2-01 PASS/CLOSED；P2-02 实施中；P2-03 协调延期） |
| Phase 3 | 生产门 | 稳定性、性能、质量、许可证、正式发行 | PLANNED |

## Phase 0 任务（WF-LAB-001）

1. 继承 §15.1 规划，建立仓库与治理文件。✅
2. 3D 建模专业知识库（knowledge/ 七大类 + 来源登记 + 质量验收证据）。
3. 技术选型调研（Blender/OpenMesh/Open3D/Assimp/OpenUSD 等逐项许可审查）。
4. 原生应用架构设计（C++20、独立进程/IPC、三接入共用能力层）。
5. AI 建模工作流与质量验证系统设计（Knowledge-Grounded Production）。
6. 项目格式、资产格式、Asset Exchange Protocol 接口设计。
7. MVP 范围与自动化验收测试定义；HF-01..18 适配。
8. windows-test-host 落地与资源消耗报告。
9. WFM-D0 设计包提交 GPT 评审（Lab 家族对话）。

## Phase 1 展望（D0 通过后细化）

- 自研建模核心（Mesh 数据结构、拓扑编辑、UV、材质、保存导出闭环）。
- 知识驱动生产闭环：需求与规范 → AI 生成/人工编辑 → 自动化检查 → 专业质量检查 → 可编辑资产 + 验证报告。
- 专家模块逐步落地（Geometry/Shape/Material/UV/Rigging/Quality）。

## Phase 1 检查点进度

| 检查点 | 内容 | 状态 |
|---|---|---|
| P1-C1 | 项目模型（.wmfproj） | VERIFIED/CLOSED |
| P1-C2 | 几何内核 | VERIFIED/CLOSED |
| P1-C3 | 验证引擎（vrules-1.0.0；V-TOPO-05/V-LOD-01 DEFERRED） | VERIFIED/CLOSED |
| P1-C4 | glTF 导入导出（容差冻结） | VERIFIED/CLOSED |
| P1-C5 | 命令能力层 + 审计 | VERIFIED/CLOSED |
| P1-C6 | AI 接入最小闭环 | VERIFIED/CLOSED |
| P1-C7 | 低配视口分层（V0 快照 / V1 CPU 预览 / V2 分级增量；V3 NOT VERIFIED） | VERIFIED/CLOSED |
| P1-C8 | MVP 集成（T-01..T-14） | VERIFIED/CLOSED（Phase 1 EXIT APPROVED） |

## Phase 2 检查点进度（WEFTFORGE Engine Integration）

| 检查点 | 内容 | 状态 |
|---|---|---|
| P2-00 | 研究与设计（架构/协议/ADR/Schema/兼容矩阵） | APPROVED WITH CONDITIONS（2026-12-10 裁决，P2-03 协调延期至引擎 M6/M7） |
| P2-01 | 协议与独立接入地基 | VERIFIED（PASS/CLOSED，WFM-P2-01 裁决 2026-12-10；mock_engine 证据范围保留） |
| P2-02 | MCP / Skill / Direct 统一 | IMPLEMENTED + TESTING（验收批次已执行：E1–E10 PASS、Linux 115/1825 CTest 6/6、缺陷 D1–D4 已修复；Windows 第 3 轮证据待 SSH 回收） |
| P2-03 | 引擎资产集成 | PLANNED（P2-02 通过后） |
| P2-04 | 跨版本与故障兼容验收（Phase 2 出口） | PLANNED |

## 硬失败（摘要，详见 docs/design/HARD_FAILURE_ADAPTATION.md）

HF-01 未完成知识库便实现专业功能 = HOLD；HF-05 产出不可编辑 = FAIL；HF-11 截图冒充运行测试 = FAIL；HF-13 直接耦合引擎内部数据库 = FAIL。
