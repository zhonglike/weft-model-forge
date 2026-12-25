# 验证规则知识条目索引（04_QUALITY）

每条验证规则与命令描述符引用的 `KB-*` 知识条目在此登记锚点：条目 ID → 判据摘要 → 知识库依据章节 → 来源登记。Manifest 的 `knowledge_refs` 必须能在此索引中定位（T-11 知识追溯）；条目内容为本库对已读来源的总结，来源原文登记见 `06_REFERENCES/SOURCE_REGISTER.md`。

## KB-TOPO-01 网格完整性（索引/退化/孤立顶点）

- 判据：索引不越界、无零面积退化面、无孤立顶点、无重复索引面。
- 依据：`01_FUNDAMENTALS/MESH_TOPOLOGY.md` §1 网格数据结构、§9 网格质量度量；失败案例 F1/F2（`COMMON_FAILURES.md`）。
- 来源：KA 几何/拓扑域登记源（SOURCE_REGISTER KA 组）。

## KB-TOPO-02 拓扑编辑保持流形（挤出/移动/平移）

- 判据：编辑操作后流形性与法线一致性保持；挤出生成新面绕序向外；顶点移动保持焊接组一致。
- 依据：`01_FUNDAMENTALS/MESH_TOPOLOGY.md` §2 流形与拓扑有效性、§3 修复管线顺序。
- 来源：KA 组。

## KB-TOPO-03 焊接与重复顶点合并

- 判据：容差内重复顶点合并后属性计数一致；焊接不得静默摧毁 UV 接缝（接缝盒焊接被 V-UV-02 拦截即源于此条）。
- 依据：`01_FUNDAMENTALS/MESH_TOPOLOGY.md` §3 修复管线顺序（先合并重复顶点、删零面积面）。
- 来源：KA 组。

## KB-TOPO-04 绕序与法线一致性

- 判据：共享边两面绕序相反（法线一致向外）；不一致面定位报告。
- 依据：`01_FUNDAMENTALS/MESH_TOPOLOGY.md` §2、§4 法线系统；失败案例 F4 法线翻转。
- 来源：KA 组。

## KB-TOPO-05 N-gon 与非平面面专项检查（DEFERRED）

- 判据：>4 边面共面性与三角化风险；当前规则 V-TOPO-05 为 DEFERRED，不计 PASS。
- 依据：`01_FUNDAMENTALS/MESH_TOPOLOGY.md` §6 N-gon 定性：条件合法；失败案例 F3。
- 来源：KA 组。

## KB-TOPO-06 流形边/顶点扇完整性

- 判据：每边恰两面（闭合用途）、每顶点单扇；非流形边/顶点定位到边/顶点级。
- 依据：`01_FUNDAMENTALS/MESH_TOPOLOGY.md` §2 流形与拓扑有效性；失败案例 F1。
- 来源：KA 组。

## KB-NORM-01 顶点法线存在与一致性

- 判据：顶点法线存在、单位化、与面法线不矛盾（点积不为负）；硬边与光滑法线分层处理。
- 依据：`01_FUNDAMENTALS/MESH_TOPOLOGY.md` §4 法线系统（两层）。
- 来源：KA 组。

## KB-NORM-02 切线空间完整性

- 判据：有法线贴图时切线必须存在或可计算；切线含 handedness；烘焙与渲染统一 MikkTSpace。
- 依据：`01_FUNDAMENTALS/UV_PBR_SKINNING.md` §6 切线空间法线图；硬边集合 ⊆ UV 接缝集合。
- 来源：KB-S07 等（SOURCE_REGISTER KB 组）。

## KB-UV-01 UV 集存在性

- 判据：带纹理材质的网格必须有完整 UV 集；缺失即 BLOCKER。
- 依据：`01_FUNDAMENTALS/UV_PBR_SKINNING.md` §4 UV 展开。
- 来源：KB 组。

## KB-UV-02 UV 重叠

- 判据：烘焙用途零容忍重叠；非共享顶点 UV 三角形对重叠计数为 0。
- 依据：`01_FUNDAMENTALS/UV_PBR_SKINNING.md` §4、§5 烘焙；`04_QUALITY/QUALITY_CRITERIA.md` UV 标准。
- 来源：KB 组。

## KB-UV-03 拉伸与 texel density 方差

- 判据：面积比（3D 面积/UV 面积）方差比 >16 给警告；texel density 以 1024px 参考纹理计（sqrt(UV 面积/3D 面积)×1024）。
- 依据：`01_FUNDAMENTALS/UV_PBR_SKINNING.md` §4 UV 展开、§8 PBR 创作指南数值（texel density 白边成因）。
- 来源：KB-S16 等。

## KB-PBR-01 PBR 通道合法性

- 判据：metallic/roughness ∈ [0,1]；baseColorFactor 合法；金属度二值化倾向（非金属 F0=0.04）。
- 依据：`01_FUNDAMENTALS/UV_PBR_SKINNING.md` §2 BRDF 与微表面理论、§8 PBR 创作指南数值。
- 来源：KB-S01/S02、KB-S16。

## KB-PBR-02 纹理引用与色彩空间标记

- 判据：纹理引用可解析；颜色图 sRGB、法线/AO 必须 Non-Color；未标记给警告；法线图用 PNG 不用 JPEG。
- 依据：`01_FUNDAMENTALS/UV_PBR_SKINNING.md` §1 glTF 材质规范、§6 切线空间法线图（KB-S07）。
- 来源：KB 组。

## KB-SKIN-01 权重归一化与未绑定顶点

- 判据：每顶点权重和 =1（容差 1e-4）；零权重顶点为未绑定 BLOCKER；关节索引在骨骼范围内。
- 依据：`01_FUNDAMENTALS/UV_PBR_SKINNING.md` §7 骨骼绑定与蒙皮权重、§1 glTF 蒙皮规范。
- 来源：KB 组。

## KB-SKIN-02 每顶点影响数上限

- 判据：每顶点影响骨骼数 ≤4（glTF JOINTS_0/WEIGHTS_0 四通道）；超限检出。
- 依据：`01_FUNDAMENTALS/UV_PBR_SKINNING.md` §1、§7。
- 来源：KB 组。

## KB-LOD-01 LOD 三角形预算与单调递减（DEFERRED）

- 判据：LOD 链三角形数单调递减、误差在预算内、材质/UV 继承完整；当前规则 V-LOD-01 为 DEFERRED，不计 PASS；Phase 1 只交付三角形预算报告。
- 依据：`01_FUNDAMENTALS/MESH_TOPOLOGY.md` §8 简化与 LOD（QEM）。
- 来源：KA 组。

## KB-LIC-01 第三方素材许可证门

- 判据：资产来源与许可证记录齐全；未审素材（UNVERIFIED）不得进入可再分发产物；商业可用性结论逐项登记（HF-03/04）。
- 依据：`02_STANDARDS` 格式与许可边界、`05_TOOLS` 许可四级矩阵；`third_party/LICENSE_MATRIX.md` 执行记录。
- 来源：KC 格式/许可域登记源（SOURCE_REGISTER KC 组）。
