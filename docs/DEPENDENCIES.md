# DEPENDENCIES — WEFT MODEL FORGE

Phase 0 无代码依赖。候选组件审查状态（详见 knowledge/05_TOOLS/TOOL_COMPARISON_AND_LICENSE.md）；「已审通过」前禁止进入构建（HF-03/HF-17）。

| 组件 | 用途 | 许可证 | 判定 | 状态 |
|---|---|---|---|---|
| Assimp | 格式导入适配层 | BSD-3-Clause | 直接链接 | 已审（KC-B4），Phase 1 引入时登记版本/SHA-256 |
| cgltf | glTF 解析 | MIT | 直接链接 | 已审（KC-B11）；cgltf_write 许可待查原文 |
| TinyGLTF | glTF 读写 | MIT | 直接链接 | 已审（KC-B12），与 cgltf 二选一 |
| Draco | 网格压缩 | Apache-2.0 | 直接链接 | 已审（KC-B13） |
| meshoptimizer | 导出优化/压缩 | MIT | 直接链接 | 已审（KC-B14） |
| Instant Meshes | 重拓扑 | BSD-3-Clause | 直接链接（适配层） | 已审（KC-B10）；维护状态待确认 |
| libigl | 几何处理算法 | MPL-2.0（copyleft 分区禁用） | 直接链接（限主目录） | 已审（KC-B15）；Eigen 许可待查 |
| Open3D | 点云/重建 | MIT | 直接链接 | 已审（KC-B5）；传递依赖待查 |
| OpenMesh | 拓扑层候选 | LGPLv3+例外 | 动态链接+义务 | 例外原文待查（KC-B3） |
| Open CASCADE | BRep/CAD（按需） | LGPL-2.1+例外/商业许可 | 动态链接+义务 | 已审（KC-B9），需求出现时评估 |
| OpenUSD | 场景交换 | modified Apache | 适配层链接 | 修改条款待查原文（KC-A3） |
| Blender | 外部互操作工具 | GPL | 进程隔离 | 已审（KC-B1/B2），不链接不内嵌 |
| MeshLab | 外部修复参考 | GPL（版本待确认） | 进程隔离/研究参考 | 待查官方 LICENSE（KC-B8） |
| Trimesh | 校验工具（Python） | MIT | 进程隔离 | 已审（KC-B7） |
| SAM2 | 分割上游服务 | Apache-2.0（权重/代码） | 进程隔离服务 | 已审（KC-C3）；SA-V 数据集待查 |
| TRELLIS | AI 生成研究 | MIT（代码+权重）；依赖非商业 | 研究参考 | 商用前隔离非商业依赖（KC-C1） |
| GET3D | AI 生成研究 | NVIDIA 非商业 | 仅研究参考 | 禁止商用集成（KC-C2） |

规则：
- 记录来源、版本、SHA-256、许可证、商业使用限制、平台支持；引入时逐项登记。
- 代码/模型权重/训练数据/预训练资产许可证分别审查（§15.1 定版）。
- 自有代码 Apache-2.0；第三方经适配层接入，自研核心不依赖未审组件。
