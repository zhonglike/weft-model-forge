# WEFT MODEL FORGE — STATE

- 项目：WEFT MODEL FORGE（weft-model-forge），WF-LAB-001
- 立项裁决：WF-TOOLCHAIN-ARCH-001 APPROVED（2026-12-10）；WFM-D0 条件 PASS（2026-12-10）
- 当前阶段：Phase 1，P1-C6 已关闭（GPT 裁决 PASS/CLOSED），P1-C7 完成待 WFM-P1-C7 COMPLETION REVIEW 裁决（Linux+Windows 均已验证）
- 继承来源：WEFTFORGE 功能规划 §15.1
- 运行驻地：本机 ~/workspace/weft-model-forge（主仓）；windows-test-host C:\weft-model-forge（分支线驻地，同步后保留）
- 恢复顺序：docs/STATE.md → state/project_state.json → docs/reviews/ 最新裁决 → docs/reports/ 最新送审报告 → knowledge/KNOWLEDGE_INDEX.md

## 检查点状态

| 检查点 | 状态 | 备注 |
|---|---|---|
| P1-C1 项目模型 | VERIFIED | WFM P1-C1..C3 裁决 PASS |
| P1-C2 几何内核 | VERIFIED | 同上 |
| P1-C3 验证引擎 | VERIFIED | 同上；vrules-1.0.0 子集批准，V-TOPO-05/V-LOD-01 DEFERRED |
| P1-C4 glTF 导入导出 | PASS / CLOSED | glTF-roundtrip-tolerance-1.0.0 FROZEN（WFM P1-C4 裁决） |
| P1-C5 命令能力层+审计 | VERIFIED/CLOSED | GPT P1-C5 裁决关闭；Windows 待办关闭；低配/GPU NOT VERIFIED |
| P1-C6 AI 接入最小闭环 | VERIFIED/CLOSED | GPT P1-C6 裁决关闭（docs/reviews/WFM_P1_C6_VERDICT.md）；C2 几何缺陷修复披露接受，不重开 C2 |
| P1-C7 低配视口分层 | TESTING | V0 值语义快照 + V1 CPU 软件预览/选择/相机 + V2 分级/增量/按需渲染已实现；Linux+Windows 68 用例/923 断言全过（windows-test-host 干净构建、CTest 1/1、GUI 冒烟窗口截图）；V3 真实低配/GPU NOT VERIFIED；设计见 docs/design/VIEWPORT_LAYERING_C7.md，送审报告 docs/reports/WFM_P1_C7_COMPLETION_REVIEW.md |
| P1-C8 MVP 集成 | PLANNED | T-01..T-14 出口材料 |

## 平台待办（独立，不随检查点关闭自动通过）

- windows-test-host Windows 构建与测试：已实测通过（2026-12-10，干净重建，44 用例/580 断言；SSH 曾于 06:26 CST 超时、06:46 恢复，记录 docs/evidence/p1/c5/windows-test-host_retry_2026-12-10.txt；汇总 docs/evidence/p1/c5/windows_summary.txt，证据副本 ~/workspace/weft-model-forge-evidence/c5-windows/）。
- 低配测量：仅 V0 前置数据（服务器 VM 无真实 GPU）；真实 GPU 与 Iris Xe 级低配结论 NOT VERIFIED（V3 前）。

## 红线

- HF-01：知识库未完成不得实现专业功能（已过 WFM-D0）。
- 不套壳、不静态 GLB 冒充可编辑系统、未审许可不引入依赖。
- 验证门不可绕过：导出必经 Validation Engine（ADR-0003）；命令变更必经命令层验证门（P1-C5）。
- deferred 规则永不报 PASS；VM 性能数据不作低配硬件结论。
- 不触碰引擎主线与 Music Lab 仓库；windows-test-host 只用自有目录。

## 2026-12-25 完成与开源（所有者定版）
- OBJ 导入/导出、QEM LOD 减面+实测误差、convert/lod/pack/pack-rollback CLI、引擎集成契约五步落地本地资产库（幂等/supersede/rollback/审计）。
- 全量测试 122 用例/1879 断言全过；CLI 端到端样本核对通过。核对表 docs/reports/COMPLETION_20261225.md。
- 开源 MITNC-1.1：github.com/zhonglike/weft-model-forge（发布集排除 build/evidence/reports/reviews 内部材料）。Music Lab 不开源。
- 未完成如实：完整 GUI、真实引擎内对接、真实 GPU、FBX/USD、V-TOPO-05/V-LOD-01 deferred。
