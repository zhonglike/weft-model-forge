# 格式与行业规范（02_STANDARDS）

来源：KC-A1..A5、KB-S01、KC-B11/B12。许可证结论见 05_TOOLS/LICENSE_REVIEW.md。

## 1. glTF 2.0（交换基准，等级 1）

- 当前版本 2.0，规范文本 2.0.1 维护；扩展登记于 Khronos 扩展注册表，支持清单须逐项对照注册表状态（ratified/RC/archived）。
- 材质 metallic-roughness 基准；通道打包与色彩空间、蒙皮 JOINTS/WEIGHTS 约束见 01_FUNDAMENTALS/UV_PBR_SKINNING.md §1。
- 已批准 KHR_materials_*：anisotropy、clearcoat、dispersion、emissive_strength、ior、iridescence、sheen、specular、transmission、unlit、variants、volume；pbrSpecularGlossiness 已归档（被 specular+ior 取代）。KHR_draco_mesh_compression 已批准；EXT_meshopt_compression 已批准，KHR_meshopt_compression 为 RC；diffuse_transmission/retroreflection 为 RC，未批准前不作默认导出。
- 压缩类扩展（Draco/meshopt/KHR_mesh_quantization）通常列入 extensionsRequired：不认识的读者必须拒绝文件——导入器须实现「拒绝而非静默降级」。
- 规范文本版权/专利条款本次未确认（KC-A1 页面未载明），引用规范时以规范 front page 为准；格式实现库许可证与规范分开审查。

## 2. OpenUSD（专业互操作候选）

- 核心价值在组合引擎（subLayers/references/payload/VariantSets/inherits/specializes、非破坏性 override、多人分层）；UsdGeom 定义 OpenSubdiv 兼容网格/变换/曲线/点/NURBS/primvars；Hydra 为成像框架（scene/render delegate 可混搭）；定位可嵌入子系统+插件发现。许可为 modified Apache（修改细节未确认，集成前查 LICENSE 原文）。
- USD 适合场景装配/变体/协作分层交换，非运行时交付格式；引入走适配层对接官方 C++ 库，核心场景图自研（ADR-0002）。

## 3. 兼容格式（导入面）

| 格式 | 能力 | 限制 | 本项目定位 |
|---|---|---|---|
| OBJ | 顶点/面/UV/法线+外部.mtl | 无单位/骨骼/动画；贴图易丢 | 静态网格导入 |
| STL | 三角面+面法线 | 无颜色/材质/单位（工具默认毫米） | 打印/兜底交换导入 |
| PLY | 逐顶点属性+面 | 无材质/贴图/单位 | 扫描/点云导入 |
| FBX | 骨骼/蒙皮/blend shape/动画齐全 | Autodesk 专有封闭格式 | 可选导出（Assimp 路线优先） |

来源 KC-A4（从业者指南，选型参考）。

## 4. FBX 许可边界

- Autodesk 法务口径（2017）：仅 SDK 运行时文件可随商业应用再分发；SDK 本体（头文件/lib/工具）不得再分发；商业应用须按协议 1.1.5 致谢；发布需 SDK 编译的源码时指向官方下载与版本，源码包不含 SDK 任何部分。现行 SDK 完整协议文本未确认。
- FBX 支持做可选适配层（构建机单独下载 SDK、产物只带运行时、仓库不含 SDK），或走 Assimp 开源读写规避 SDK 分发问题；两条路线保真度差异须文档标明。

## 5. 交换基准约定（本项目）

右手系、Y-up、米（glTF 约定）；导入导出坐标/单位转换显式记录于 Asset Manifest；extensionsRequired 未知扩展→拒绝导入并报告（不静默降级）。
