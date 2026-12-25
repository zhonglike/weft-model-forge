# 硬失败清单 HF-01..18 — Model Forge 适配

依据：裁决 §8 全家族硬失败清单。本文件逐项给出 Model Forge 的触发条件与执行点。

| 编号 | 条件（裁决原文要点） | Model Forge 执行点 |
|---|---|---|
| HF-01 | 未完成领域知识库便开始专业功能实现 → HOLD | Phase 1 开工门：knowledge/ 通过 WFM-D0 评审后才写建模功能代码；Phase 0 只写文档与验证规则定义 |
| HF-02 | 关键专业规范没有来源 → HOLD | 每条验证规则与设计判据标注知识条目 ID；无来源判据不得进入规则集 |
| HF-03 | 第三方许可证未审查 → HOLD | DEPENDENCIES.md 状态非「已审通过」者禁止进入构建；资产级许可证记录进 Manifest |
| HF-04 | 非商业许可误判为商业可用 → FAIL | 许可证审查双人复核口径：代码/权重/训练数据/资产四分开；NC 类权重禁用（同 Music Lab DiffSinger 先例） |
| HF-05 | 产出不可编辑 → FAIL | 一切 AI 产出必须落入自研核心可编辑数据；T-10 验收含人工接管修改 |
| HF-06 | 无法导出标准资产 → FAIL | glTF 2.0 导出 + 独立解析器验证（T-08） |
| HF-07 | 无法保存重开 → FAIL | .wmfproj 往返哈希测试（T-01/T-14） |
| HF-08 | AI 输出没有质量验证 → FAIL | Validation Engine 为导出必经门；FAIL 标记进 Manifest（T-09） |
| HF-09 | 声称完成但没有实际构建证据 → FAIL | 报告附 Build ID/提交/构建日志；Phase 0 明确标注无构建产物 |
| HF-10 | 声称通过但没有真实测试 → FAIL | T-01..T-14 逐项附测试输出；未跑项标 NOT VERIFIED |
| HF-11 | 截图冒充运行测试 → FAIL | 截图仅作界面证据；质量结论只认验证报告与测试输出 |
| HF-12 | 伪造 GPU/性能/兼容性测试 → FAIL | windows-test-host 无 GPU：视口与渲染结论 NOT VERIFIED，本地真 GPU 补测 |
| HF-13 | 直接耦合引擎内部数据库 → FAIL | 只经 Asset Exchange/IPC/MCP 协议；架构评审检查依赖方向 |
| HF-14 | 没有 API 版本管理 → HOLD | 协议/项目格式/Schema 全部版本化 + 迁移说明 |
| HF-15 | MCP 工具没有权限控制 → FAIL | MCP 工具注册带能力声明与权限级别；写操作需显式授权档 |
| HF-16 | 引擎入口点击无响应 → FAIL | Workshop 入口状态机全状态有行为（见协议文档 §5） |
| HF-17 | 依赖不明来源二进制 → HOLD | 依赖登记含来源+SHA-256；无来源二进制禁止入库 |
| HF-18 | 服务器资源超限影响其他项目 → HOLD | windows-test-host 资源预算（≤8GB/单构建/串行重型测试）；开工前查负载 |

## 证据等级（E0–E5）

E0 设计文档 / E1 源代码 / E2 编译成功 / E3 自动化测试通过 / E4 实际工作流测试 / E5 专业质量验收。本项目一切状态宣称标注等级；Phase 0 全部产出为 E0。
