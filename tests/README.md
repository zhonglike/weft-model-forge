# Tests — Phase 0 说明

Phase 0 无代码，本目录冻结 Phase 1 自动化验收清单（见 `docs/design/MVP_SCOPE_AND_ACCEPTANCE.md` T-01..T-14）。Phase 1 起：

- 单元测试：Geometry Kernel 运算（焊接/挤出/法线/UV 度量）以解析预期与参考实现对照。
- 规则测试：validation/VALIDATION_RULES.md 每条规则至少一个构造样本（正例+反例）。
- 往返测试：项目往返哈希、导出再导入结构等价（独立解析器验证 .glb）。
- 工作流测试：固定题集九步流程端到端，产物过验证门且可人工接管。
- 性能基线：10 万三角形量级耗时记录（只记录不虚构达标）。

测试框架选型随 Phase 1 技术选型一并裁决（候选 Catch2，与主引擎一致）。
