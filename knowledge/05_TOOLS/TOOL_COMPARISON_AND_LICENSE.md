# 工具与库对比及许可证审查（05_TOOLS）

来源：KC-B1..B15、KC-C1..C3。判定四档：直接链接 / 动态链接+义务 / 进程隔离 / 仅研究参考。未确认项集成前逐项复核（HF-03/17）。

## 1. 许可证与架构兼容性矩阵

| 对象 | 许可证 | 判定 | 要点 |
|---|---|---|---|
| Assimp | BSD-3-Clause | 直接链接 | 保留声明可商用；测试模型目录（models-nonbsd）除外，不得随产品分发 |
| cgltf | MIT | 直接链接 | 单文件 C99 解析器零依赖；外部 buffer/图片自备加载；cgltf_write 许可未确认须查原文 |
| TinyGLTF | MIT | 直接链接 | header-only C++、自带图片加载与写出；第三方组件各自许可 |
| Draco | Apache-2.0 | 直接链接 | 含专利授权；再分发附许可与 NOTICE；对应 KHR_draco_mesh_compression |
| meshoptimizer | MIT | 直接链接 | 优化管线顺序固定（索引→缓存/overdraw/fetch→量化）；对应 EXT_meshopt_compression |
| Instant Meshes | BSD-3-Clause | 直接链接（适配层） | 场对齐重拓扑；本体维护状态未确认，按自维护 fork 预算评估 |
| libigl | MPL-2.0 主体；copyleft 分区更强 | 直接链接（限主目录） | MPL 文件修改须公开；`igl/copyleft/` 禁用；Eigen 许可未确认另查 |
| Open3D | MIT | 直接链接（核依赖后） | 点云/重建；传递依赖许可未确认 |
| OpenMesh | LGPLv3+模板例外（例外原文未确认） | 动态链接+义务 | 半边结构+Decimater/Subdivider/HoleFiller；履行 LGPL 义务；禁大面积内联模板后宣称无义务 |
| Open CASCADE | LGPL-2.1+例外，或商业许可 | 动态链接+义务 | BRep/STEP/布尔真 CAD 内核；专有应用须 LGPL 第 6 条声明；纯网格建模则过重不必引入 |
| OpenUSD | modified Apache（修改未确认） | 适配层链接（查原文后定） | 场景组合交换 |
| Blender | GPLv2-or-later 源码/GPLv3-or-later 二进制 | **进程隔离** | bpy 脚本发布须 GPL 兼容；作品产出归创作者；Cycles 为 Apache 2.0 例外。共存四条件：外部运行/不用源码与 API/为其产生数据/调用其处理数据 |
| MeshLab | GPL（v2-or-later 与 v3.0 说法不一，未确认） | 进程隔离/研究参考 | 底层 VCGLib 许可未确认 |
| Trimesh | MIT | 进程隔离（Python 工具） | 校验/修复工具或算法参考；软依赖各自许可另查 |
| TRELLIS/.2 | 代码+权重 MIT；依赖 nvdiffrast/nvdiffrec 非商业；训练数据未确认 | 研究参考（商用须隔离非商业依赖后另评） | 需 ≥24GB NVIDIA GPU（.2），不适合本地默认后端 |
| GET3D | NVIDIA Source Code License 非商业；权重许可未确认 | **仅研究参考** | 无条件生成、仅四类 ShapeNet 检查点；价值在方法论 |
| SAM2 | 权重/代码 Apache-2.0；SA-V 数据集未确认 | 进程隔离推理服务 | 分割上游（参考图抠图/多视角一致性），非 3D 生成 |

## 2. 选型结论（Phase 1 落地顺序）

1. 导入适配层：Assimp（广覆盖）+ cgltf 或 TinyGLTF（glTF 精确路径二选一：要写出选 TinyGLTF，要最小依赖选 cgltf+自研写出）+ Draco/meshoptimizer（压缩与导出优化，Draco 偏传输体积、meshopt 偏 GPU 效率）。
2. 几何处理：自研核心优先；算法适配层候选 OpenMesh（动态链接）或 libigl 主目录（目录级隔离+许可扫描）；重拓扑 Instant Meshes；点云 Open3D（先核传递依赖）；BRep 需求出现时再评估 OCCT。
3. 强 copyleft（Blender/MeshLab）：一律进程隔离，核心生成数据、外部进程处理、核心回收结果。
4. AI 生成：TRELLIS 商用前隔离非商业依赖并评估数据权利；GET3D 仅方法研究；SAM2 作分割上游服务。

## 3. 未确认清单（集成前复核，禁止编造）

glTF 规范版权/专利条款；OpenUSD modified Apache 修改内容；FBX SDK 现行完整协议；OpenMesh 例外原文；MeshLab 确切 GPL 版本与 VCGLib 许可；Open3D/Trimesh 软依赖/Eigen 传递许可；cgltf_write 许可；TRELLIS 官方 LICENSE 复核与训练数据许可；GET3D 权重许可；SAM2 SA-V 数据集许可与官方 LICENSE 复核；Instant Meshes 本体维护状态。
