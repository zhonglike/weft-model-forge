# 领域范围（DOMAIN_SCOPE）

## 领域定义

游戏级 3D 资产生产：从需求到可编辑、可验证、可导出进引擎运行的模型资产。覆盖几何建模、拓扑、UV、PBR 材质、骨骼绑定与蒙皮、LOD、碰撞体、格式交换与质量验证。

## 范围内

- 多边形网格建模与拓扑编辑（四边面优先的游戏拓扑）。
- UV 展开与纹理烘焙（高低模流程）。
- PBR 金属-粗糙度材质（与 glTF 对齐）。
- 骨骼绑定、蒙皮权重、机械关节。
- 网格简化与 LOD、碰撞简化几何。
- glTF 2.0 交换、USD 互操作评估、常见格式导入。
- AI 辅助建模工作流与质量验证。

## 范围外（其他 Lab 或引擎域）

- 二维概念美术与图层绘画 → WEFT ART STUDIO。
- 材质节点图专业编辑 → WEFT MATERIAL LAB（本 Lab 只做材质指派与参数编辑）。
- 动画制作（关键帧/动作）→ WEFT ANIMATION LAB（本 Lab 只做绑定与权重）。
- 场景/关卡组织 → WEFT LEVEL LAB；运行时渲染与物理 → 引擎主线。
- CAD 精密建模（NURBS 工程曲面为 Open CASCADE 域，仅作互操作研究，不作核心）。

## 与引擎的契约面

Model Asset Manifest / Mesh Exchange / Skeleton Schema / Material Reference；资产 ID 不绑定生产软件；验证结论随资产走。
