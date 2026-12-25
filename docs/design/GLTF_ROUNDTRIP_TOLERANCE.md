# glTF 往返容差标准（P1-C4-A 补齐版，已冻结）

- 标准版本：`glTF-roundtrip-tolerance-1.0.0`
- 状态：**frozen**（WFM P1-C4 裁决 APPROVED，2026-12-10，见 `docs/reviews/WFM_P1_C4_VERDICT.md`；冻结数值与送审候选一致，C4-D 往返结论直接转正）
- 适用：WEFT MODEL FORGE 导出 `.glb` → 再导入的语义等价判定（T-08），及外部 glTF 2.0 GLB 导入的接受/拒绝判定。
- 代码绑定：`include/wmf/gltf_io.hpp` 中 `kToleranceVersion` 与 `ToleranceSet`；比较实现 `compare_projects` 逐字段输出 max_error 与 tolerance，测试引用同一版本字符串。

## 1. 三类一致性（不得混用）

| 类别 | 定义 | 本标准采用 |
|---|---|---|
| 字节级一致性 | 重新打包后文件逐字节相同 | **不要求**（glTF 允许等价排布；内容哈希仅作文件身份，不作等价判据） |
| 语义级一致性 | 几何/拓扑/材质/骨骼含义符合下表 | **主判据** |
| 容差内一致性 | 浮点表示误差在下表数值内 | 语义级的一部分；容差只覆盖 float32 存储量化，**不得掩盖数据损失**（计数/拓扑/引用类字段一律精确） |

## 2. 字段矩阵（比较方法与容差）

数值依据：核心模型内部为 double，glTF 存储为 float32；float32 在量级 ~1 处的量化步长 ≈ 6e-8，位置量级可达 1e3（步长 ≈ 6e-5）。容差取「存储量化可解释的最小上界 + 归一化重算余量」，不取宽松值。

| 字段 | 比较方法 | 容差 | 依据 |
|---|---|---|---|
| mesh 数 / 顶点数 / 面数 | 精确相等 | 0 | 结构字段，任何差异都是数据损失 |
| 索引拓扑（indices 序列） | 精确相等（逐元素） | 0 | 导出不重排顶点；重排即拓扑变化 |
| POSITION | 逐分量绝对误差 max | ≤ 1e-6（量级 ≤1 参考；大坐标场景按 float32 量化步长复核，见 §5） | float32 存储往返 |
| NORMAL | 归一化后逐分量绝对误差 max **且** 夹角 max | ≤ 1e-5 且 ≤ 0.1° | 归一化重算余量；角度判据防分量误差掩盖方向漂移 |
| TANGENT xyz | 归一化后逐分量绝对误差 max | ≤ 1e-5 | 同 NORMAL |
| TANGENT w（手性） | 符号精确 | w ∈ {-1,+1} 不变 | 手性翻转 = 法线贴图镜像错误 |
| TEXCOORD_0 | 逐分量绝对误差 max | ≤ 1e-6 | float32 存储往返 |
| JOINTS_0 | 精确相等（逐元素） | 0 | 骨骼索引是离散引用 |
| WEIGHTS_0 | 逐分量绝对误差 max；归一化状态不变（和与 1 的偏差 ≤1e-4，V-SKIN-01） | ≤ 1e-6 | float32 存储往返 |
| 材质标量 metallic/roughness/baseColorFactor | 逐分量绝对误差 max | ≤ 1e-6 | JSON 数字往返（double 精度文本） |
| 材质纹理引用 | 字符串精确相等（引用名） | 0 | Phase 1 纹理为引用级携带（见 §4） |
| 骨骼层级（名称/父子） | 精确相等 | 0 | 离散结构 |
| 骨骼 translation | 逐分量绝对误差 max | ≤ 1e-6 | JSON 数字往返 |
| mesh→material 引用 | 精确相等 | 0 | 离散引用 |
| 验证状态 | 再导入后 `validate_project` status 字符串相等 | 0 | 往返不得改变质量结论 |

## 3. 异常与扩展判定（导入侧）

| 情形 | 判定 | 错误分类 |
|---|---|---|
| 未知 `extensionsRequired`（Phase 1 无已批准必需扩展） | **拒绝**，列出扩展名，不静默降级、不产生半成品项目 | `UnsupportedExtension` |
| 未知 `extensionsUsed` 非必需 | 忽略并在导入报告登记（语义不保留，报告明示） | —（notes） |
| 截断 / 坏魔数 / chunk 越界 / JSON 解析失败 | 拒绝 | `CorruptData` |
| 顶点索引越界 / accessor、bufferView、scene、node、material 引用越界 | 拒绝 | `InvalidIndex` |
| 缺 POSITION / 场景无 mesh | 拒绝 | `MissingAttribute` |
| float 数据含 NaN/Inf | 拒绝，定位到元素 | `NonFiniteData` |
| 非 TRIANGLES primitive / sparse accessor / 外部 buffer / 非 2.0 | 拒绝 | `UnsupportedFeature` |
| 旋转/矩阵关节节点、带变换的 skinned node | 拒绝（Phase 1 骨骼为 translation-only，核心 Bone 模型边界） | `UnsupportedFeature` |
| 许可证来源 | 自有导出在 `asset.extras.wmf` 携带 license_spdx/commercial_use，导入恢复；外部资产无此字段 → `unverified` + unreviewed 登记（V-LIC-01 拦截），不假定已审 | —（验证层） |
| 缺 NORMAL / 缺 UV | 导入成功，验证引擎报错（V-NORM-01 / V-UV-01），不静默补造 | —（验证层） |
| 非索引几何 | 导入成功，生成顺序索引 | — |
| 未 skinned node 的 TRS/matrix 变换 | 烘焙进顶点数据（位置/法线/切线），报告明示 | —（notes） |
| inverseBindMatrices | 不存储（translation-only 骨骼），导出时由平移链重算，报告明示 | —（notes） |

## 4. Phase 1 范围边界（明确判定）

- **LOD**：不纳入当前往返范围（核心模型无 LOD 链；V-LOD-01 后置）。含 LOD 扩展的资产按 §3 扩展规则处理。
- **纹理像素**：Phase 1 为引用级携带——导入记录纹理引用名（uri 文件名 / image name / `embedded_image_<i>`），不解码像素；导出写 `images[].uri` 引用。像素级往返不在本标准 1.0.0 范围，Manifest 依赖与报告中明示。色彩空间按 glTF 规范固定（baseColor sRGB、metallicRoughness/normal linear），导入标记 `color_space_marked=true`。
- **多 primitive mesh**：导入拆为多个核心 Mesh（名称 `name#i`），导出每核心 Mesh 一个 primitive；往返语义在核心模型层比较，不要求 primitive 分组复原。
- **动画**：不在 Phase 1 范围；含 animations 的资产导入时忽略动画并在报告登记（骨骼静态结构仍导入）。
- **导出门禁**（ADR-0003）：导出必经 Validation Engine；BLOCKER 存在时 Manifest `validation_status=failed`、`qualified=false`；测试导出 `export_settings.test_export=true` 且 `qualified=false`，不存在绕过路径。

## 5. 大坐标位置容差复核规则

POSITION 容差 1e-6 以坐标量级 ≤ 8 为参考。量级更大时，float32 量化步长按 `2^(floor(log2(|v|))-23)` 增长；比较报告同时输出 max_error 与坐标量级，量级 > 8 的样本按量化步长×4 复核并在报告注明。此规则防止用固定小容差误判大场景，也防止用大容差掩盖小场景数据损失。

## 6. 样本集（C4-A 交付，随冻结申请提交）

| 样本 | 构造 | 期望 |
|---|---|---|
| 正常往返 | 盒体+材质（PBR 标量+纹理引用）+2 骨骼蒙皮网格，导出→再导入 | 全部字段在容差内，验证状态一致 |
| 边界内 | 正常样本位置注入 0.9×容差扰动后比较 | PASS |
| 边界外 | 正常样本位置注入 1.1×容差扰动后比较 | FAIL（position 字段超限） |
| 超容差失败 | 权重扰动 1e-3 后比较 | FAIL（weights 字段超限） |
| 未知必需扩展 | 手工构造含 `extensionsRequired:["KHR_draco_mesh_compression"]` 的 GLB | 拒绝 `UnsupportedExtension`，列名 |
| 截断 GLB | 正常 GLB 截去尾部 | 拒绝 `CorruptData` |
| 索引越界 | 构造 index ≥ vertex_count 的 GLB | 拒绝 `InvalidIndex` |
| NaN 位置 | 构造 POSITION 含 NaN 的 GLB | 拒绝 `NonFiniteData` |
| 缺 POSITION | 构造无 POSITION 的 primitive | 拒绝 `MissingAttribute` |

样本由 `tests/test_gltf.cpp` 程序化构造并断言，证据输出至 `docs/evidence/p1/c4/`。

## 7. 冻结程序与冻结后变更规则

1. 本文件完整正文 + 样本证据随 WFM-P1-C4 COMPLETION REVIEW 提交，GPT 已批准冻结（2026-12-10），状态 `frozen`，版本号 `glTF-roundtrip-tolerance-1.0.0` 生效；冻结数值与候选一致，C4-D 往返结论直接转正。
2. 冻结后禁止原地修改语义：字段容差数值、判定语义、字段矩阵、异常分类、大坐标策略任一实质变化必须升级版本并重新执行 C4-D。
3. 仅错别字、排版或不改变语义的注释可作勘误，但必须记录，不得悄悄改变冻结含义。
