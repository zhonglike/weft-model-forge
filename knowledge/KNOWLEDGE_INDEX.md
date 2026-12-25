# Knowledge Index — WEFT MODEL FORGE 专业知识库

制度：知识库先行（裁决 §3）。未完成本知识库并通过 WFM-D0，不得开始专业功能实现（HF-01）。每条知识标注来源映射；原文事实与模型总结区分；来源登记见 `06_REFERENCES/SOURCE_REGISTER.md`。

## 结构

| 目录 | 内容 | 状态 |
|---|---|---|
| 00_OVERVIEW | 领域范围、术语表 | IMPLEMENTED |
| 01_FUNDAMENTALS | 几何/拓扑/UV/PBR/骨骼原理与数学 | IMPLEMENTED |
| 02_STANDARDS | glTF/OpenUSD 等格式与行业规范 | IMPLEMENTED |
| 03_WORKFLOWS | 专业工作流案例（9） | IMPLEMENTED |
| 04_QUALITY | 质量标准、常见失败案例（15） | IMPLEMENTED |
| 05_TOOLS | 工具与库对比、许可证结论 | IMPLEMENTED |
| 06_REFERENCES | 来源登记表（56 条） | IMPLEMENTED |
| 07_VALIDATION | 能力测试题、验证报告（首轮自测 12/12） | IMPLEMENTED |

## 门槛核对（2026-12-10 首轮）

- 有效来源 ≥30：56（KA 18 + KB 15 + KC 23）✅
- 权威/官方来源 ≥10：等级 1–3 共 36 条 ✅
- 工作流案例 ≥5：9（W1–W9）✅
- 失败案例 ≥10：15（F1–F15）✅
- 核心专业问题测试 ≥85%：首轮自测 12/12（E0 证据，待 Phase 1 实测复核）✅
- 关键规范 100% 可追溯：来源登记逐项映射，规范类结论锚定 KB-S01/KC-A1 ✅

## 使用规则

1. 作曲式类比：建模任务开始前按任务类型选读相关条目，转化约束，产出后按 04_QUALITY 自检。
2. 验证引擎每条规则引用条目 ID；设计文档判据引用条目 ID。
3. 新失败案例回填 04_QUALITY 并映射验证规则。
4. 条目变更升版本；资产 Manifest 记录所依据条目 ID+版本（ADR-0004）。
