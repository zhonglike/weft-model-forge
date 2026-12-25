# UV、PBR、烘焙与蒙皮原理（01_FUNDAMENTALS）

来源：KB-S01..S15（登记见 06_REFERENCES/SOURCE_REGISTER.md）。=来源明确陈述；=本库总结。

## 1. glTF 2.0 材质与蒙皮规范（交换基准，等级 1）

- 材质为 metallic-roughness PBR：base color、metalness 0–1、roughness 0 光滑–1 粗糙。金属时 base color=F0（法线入射反射率）；非金属时 base color=漫反射颜色，非金属 F0 固定 0.04。
- 通道打包：metallicRoughnessTexture 绿=roughness、蓝=metalness，必须线性；baseColorTexture RGB 必须 sRGB、alpha 线性；normalTexture 必须线性，切线空间 RGB→XYZ，蓝通道不应 ≤0.5，X/Y 乘 scale 后归一化。
- 蒙皮：JOINTS_n/WEIGHTS_n 成对，每对最多 4 影响（VEC4）；权重非负，非零权重关节索引必须唯一；unorm8/16 反量化后每顶点权重和必须恰为 1.0，浮点权重和应尽可能接近 1.0（规范给推荐 epsilon）。
- skin 必须有 joints；inverseBindMatrices 每关节一个 MAT4 float32、第四行 [0,0,0,1]；所有关节须有共同祖先；不支持 Bind Shape Matrix，须预乘进网格或逆绑定矩阵。
- 上述全部做成导出校验器硬规则（V-MAT-03/V-SKIN-01/02/04 的判据来源）。许可证：规范 AsciiDoc 源 SPDX CC-BY-4.0，另有 Khronos 条件性许可，引用时两者并存。

## 2. BRDF 与微表面理论

- 微表面镜面反射 = diffuse + D·F·G/(4cosθl·cosθv)，h=(l+v)/‖l+v‖。Disney Principled：1 颜色+10 标量参数，设计原则为直观、少参数、0–1 合理范围、任意组合稳健；metallic 为电介质/金属线性混合，金属无漫反射、镜面被 baseColor 染色；GGX≡Trowbridge-Reitz，α=roughness² 使粗糙度感知线性；Schlick Fresnel 足够。
- Cook-Torrance 分母来自法线密度到反射方向密度的雅可比+面积投影，非经验修正。GGX D=α²/(π((n·h)²(α²−1)+1)²)，峰值 1/(πα²)（roughness 0.1→约 3183，0.5→约 5.09，1.0→约 0.318）——低粗糙高光需 HDR+色调映射。直接用粗糙度作 α 是最常见 GGX 错误。高度相关 Smith V 已含分母（f=D·V·F），再除 4(n·l)(n·v) 是双重除法错误。F0=mix(0.04, baseColor, metallic)，漫反射 Lambert×(1−F)(1−metallic)。单次散射粗糙面丢能量：炉测试 roughness 0.5→约 0.92、1.0→约 0.31，需多重散射补偿（Kulla & Conty 2017）。
- glTF metallic-roughness 是 Principled 的简化子集（保留 baseColor/metallic/roughness，其余移入扩展）——跨 KB-S01/S02 对比结论。引擎侧实现须过数值校验与炉测试；α 重映射、V/G 分母二选一、F0 混合三点列代码审查清单。

## 3. PBR 制作数值（从业者区间，须标注性质）

- metallic 多为二值决策（金属 1.0/非金属 0.0，氧化金属/金属漆为例外）；base color 不得画入光影。roughness 参考：抛光金属约 0.1–0.3、磨损塑料约 0.5–0.7、粗糙混凝土约 0.8–0.95。AO 在 Painter 中主要驱动生成器/遮罩而非直接导出引擎；曲率标识边缘/凹陷供磨损遮罩。
- 数值区间为从业者归纳，非规范；入库作起始参考，材质验收以数值合法性（V-MAT-03）与视觉检查为准。引擎通道打包差异（ORM/mask map 等）须按目标引擎官方文档逐项复核，不当跨引擎标准。

## 4. UV 展开

- Unwrap 沿 seam 切开展平：Angle Based（ABF）二维表示较好；Conformal（LSCM）精度通常较低但简单物体性能更好；Minimum Stretch（SLIM）同时最小化面积与角度扭曲，Importance Weights 可手动分配 UV 面积。Margin 控制 island 间隙（Fraction 模式：1024 纹理 Margin=1/1024 时每 island 周围 1px、间距 ≥2px）。Smart UV Project 按面间角度沿锐边切割，适合机械/建筑；Lightmap Pack 每面单独放置、扭曲大，不适合手动贴图。
- texel density=每米表面纹理像素数；起始参考：背景 256–512 px/m、标准道具 1024 px/m、主角 2048+ px/m，同一项目统一一个数值。Stretch overlay：Angle 类型比较面角、Area 类型比较面积，蓝小红大。红色拉伸区应加接缝而非挪顶点。接缝放自然断裂与隐藏处（腋下/腿内侧/箱体底部/头后），不必闭合环。Pack margin 经验：每 256px 纹理留 1px（1K:4px、2K:8px、4K:16px）。重叠 island 对烘焙致命，对平铺/镜像可有意，导出前 Select Overlap 区分。
- 分工：算法负责展平与打包，接缝位置需规则/人工确认。UV 验收门：重叠检查（V-UV-02）、拉伸双度量（V-UV-03）、密度直方图（V-UV-04）。

## 5. 烘焙：cage、射线距离、AO/曲率

- cage 三种生成：Distance based（沿法线均匀膨胀，Frontal/Rear distances 调整）、Automatic experimental（贴合不自交）、Custom file（自制 cage，顶点数须与基础网格相同）。cage 与几何相交处出红斑且一般导致伪影。烘焙后查 Baking Log 并可跳转参数定位。
- Dilation width 控制烘焙信息超出 UV island 边界的延伸，Apply diffusion 扩散边缘——防 mipmap 渗色/接缝露底。Match By mesh name 按后缀配对防串扰。AO：Secondary rays 越多越好越慢；Min/Max occluder distance 界定有效遮挡；Spread angle 越大越易被非垂直几何遮挡。Curvature 由 Secondary rays 与 Sampling radius 决定。Ignore backface 减伪影但可能边缘出错。
- 实测：高模凸台高 0.111m，Extrusion=0.02 时凸台/铆钉/边框顶部漏采出空洞，0.15 全覆盖；extrusion 过大射线先命中其他部位，须略高于最高细节+Max Ray Distance 限距；非平面形状单值不够需自制 cage。AO 1024²/128 采样 12s vs 法线烘焙 0.4s；4 采样满噪点。法线图不能伪造轮廓（72 三角低模边缘仍是 24 边轮廓）。
- 烘焙面板标准 UX：cage 相交检测+红斑可视化+日志跳转参数+「细节高度 vs extrusion」余量报告，而非只给距离数值。

## 6. 切线空间法线图

- 切线空间是编码：解码变换必须是编码变换的精确逆，否则着色接缝。历史实现无标准且有顺序依赖（面/顶点序、索引变化、退化图元移除都会改变切线空间）。Mikkelsen 实现（MikkTSpace）设计目标为跨应用韧性：索引/面序/顶点序变化后仍生成相同切线空间，支持三角与四边面。解码：vB=sign×cross(vN,vT)，vNout=normalize(vNt.x·vT+vNt.y·vB+vNt.z·vN)，插值后不归一化。mikktspace 返回未索引切线空间，须 welder 生成新索引表。四边面拆分对角线不一致会在切线框变化大处出问题，烘焙前三角化保证一致但丢四边面信息。
- 硬边两侧面在 UV 相连时竞争边缘像素产生接缝——法则：硬边处必须在 UV 拆 island。切线空间不一致使法线图某些角度严重错误，解法 Mikk 切线空间或 handplane 转换。法线图做 gamma 会改数值，须 linear/raw。绿通道 OpenGL（正绿）vs DirectX（负绿），凹凸反转翻绿通道。8-bit 量化在梯度丰富处色带，解法：低模贴近高模/16-bit/抖动/专用压缩+引擎标记法线图。
- Godot/Unity/glTF 用 OpenGL Y+，Unreal 用 DirectX Y-（厂商页表述，须以目标引擎官方文档复核）。烘焙 7 步：低模贴合高模轮廓+无重叠 UV+三角化→同位置应用变换→硬边只放 UV 接缝→设 cage/距离→切线空间烘法线+同分辨率烘 AO/颜色→查黑斑波纹→引擎标记法线图。黑斑=射线未命中；圆柱波纹=低模边数太少；部件互印移开烘焙。
- 工具规则：自动校验「硬边集合 ⊆ UV 接缝集合」；烘焙与渲染统一 MikkTSpace；导出预设按目标引擎锁定绿通道与色彩空间；色彩空间：颜色图 sRGB、法线/AO 必须 Non-Color（KB-S07：sRGB 读法线使平坦区偏离中性 (128,128,255)）；法线图用 PNG 不用 JPEG。

## 7. 骨骼绑定与蒙皮权重

- LBS：v̄=Σwi·Mi·Di⁻¹·vd；凸组合下单顶点可达位置为各刚性变换位置的凸包（两影响=线段、三影响=三角形）；负权重使组合仿射但经验上不良，该系统不用。经典失败：手腕扭转近 180° 的 candy-wrapper 塌陷，肘/肩/膝收缩。权重与变形位置是隐式关系，单姿势调好可能毁另一姿势。
- Weight Painting 即 skinning，编写 Vertex Groups（组名须与骨骼名完全一致）；Armature Modifier 置于 Subdivision 之上（先变形少顶点）。Automatic Weights 是快速起点但不完美（转脖子围巾串扰示例）。Auto-Normalize 保证权重和恰为 1.0。验收用测试动画：每骨骼全活动范围旋转打关键帧、多角度环绕观察。
- 自动绑定：示例姿势法输出骨架/关节/LBS 权重；传统分步法误差从根向叶累积；带关节约束与权重平滑正则的优化+冗余骨骼剪枝更稳健；权重稀疏约束产生蒙皮断裂，平滑约束处理之。
- 权重验收不看静态姿势，以测试动画多姿势为准；导出校验：权重和（量化恰为 1、浮点按规范 epsilon）、非零关节唯一、影响数超限裁剪策略显式。AI 自动绑定走「过估计+剪枝+平滑」路线。

## 8. PBR 创作指南数值（KB-S16，Allegorithmic PBR Guide Vol.2 补读 2026-12-10）

- 工作流：Metal/Roughness 与 Specular/Glossiness 表达同一物理数据、实现方式不同；glTF 采用 Metal/Roughness。Substance 工具链用 GGX BRDF 且不做 roughness 重映射；能量守恒由着色器处理，Metal/Roughness 工作流下作者无法打破能量守恒（metallic 掩码控制漫反射/镜面平衡）。
- 介电 F0：默认 0.04（4%），覆盖多数常见介电材料；specularLevel 可调范围 0.0–0.08。F0、金属反射率、albedo 亮度范围均源自实测数据。
- Base Color（sRGB）：介电区=反射色，金属区=反射率；不应含光照信息（微遮蔽除外）；暗值不低于 30 sRGB（宽容）–50 sRGB（严格），亮值不高于 240 sRGB；裸金属反射率 70–100%，映射 sRGB 180–255。
- Metallic（线性灰度）：本质是掩码，0=非金属、1=裸金属；创作应近二值化，裸金属区 235–255 sRGB；氧化/锈蚀/涂漆/污垢层按介电处理（metallic 降低，且 base color 反射率同步降低）；灰值过渡仅用于氧化/污垢混合。
- Roughness（线性灰度）：0=光滑、1=粗糙；创作自由度最高（「讲表面故事」），无对错；法线图细节通常应在 roughness 中呼应。
- Texel density 与白边：Metal/Roughness 在金属/介电过渡区因纹理插值产生白边伪影（Spec/Gloss 为黑边）；文档分辨率与 UV texel density 直接决定伪影可见度，UV 须提供足够密度。→ 本仓 V-UV-03 texel density 方差检查的判据来源之一。
- 验证规则映射：V-MAT-03（参数越界）扩展候选——base color 亮度出 [30,240] sRGB 区间给 WARNING；metallic 中间灰值（0.05–0.95）大面积出现给 INFO 提示（二值化创作指南）。Phase 1 C3 先落地越界 BLOCKER，亮度/二值化提示登记为 vrules-1.1 候选。
