# 数学基础（01_FUNDAMENTALS）

来源标注同 MESH_TOPOLOGY.md / UV_PBR_SKINNING.md。

## 1. 拓扑计数

- Euler 公式：简单闭合曲面 nV−nE+nT=2；亏格 g 时 nV−nE+nT=2−2g；三角形网格 nT:nE:nV≈2:3:1。用作拓扑自检与内存估算；多连通域逐域计算。

## 2. 法线与插值

- 面法线 N=(v1−v0)×(v2−v0)，方向由绕序决定。
- 顶点法线在三角形内重心坐标线性插值；同一共享顶点可有不同面角法线（硬边）。
- 法线加权平均：Face Area（大面权重大）或 Corner Angle（面角权重）。

## 3. QEM 二次误差

- 每顶点维护二次型 Q（10 个浮点），误差=v^T Q v（点到入射平面集距离平方和）；顶点对合并 Q̄=Q1+Q2；按收缩代价优先队列迭代。不保证拓扑保持，聚合产生非流形区。

## 4. 网格质量度量

- det J>0 为硬有效条件（≤0 反转/退化）；aspect ratio=最长/最短边，半径比 2r/R 同时惩罚针形与扁平帽形；等角 skewness 0 理想 1 退化；最大角远离 180° 是精度关键（Babuška-Aziz）；缩放 Jacobian/Knupp 逆条件数 q∈(0,1]。

## 5. BRDF（微表面）

- 镜面反射 = D·F·G/(4cosθl·cosθv)，h=(l+v)/‖l+v‖；分母为雅可比+投影，非经验修正。
- GGX：D=α²/(π((n·h)²(α²−1)+1)²)，α=roughness²，峰值 1/(πα²)。
- F0=mix(0.04, baseColor, metallic)；漫反射 Lambert×(1−F)(1−metallic)。
- 高度相关 Smith V 已含分母（f=D·V·F），与 G 形式二选一，禁止双重除法。

## 6. 线性混合蒙皮

- v̄=Σwi·Mi·Di⁻¹·vd；凸组合（wi≥0、Σwi=1）下可达集为各刚性变换位置的凸包；大角度扭转线性混合退化（candy-wrapper）。
- 量化权重（unorm8/16）反量化后每顶点和必须恰为 1.0。

## 7. UV 度量

- texel density=纹理像素数/表面积（px/m）；Stretch 双度量：Angle（面角比）与 Area（面积比）。
- ABF（角度保持）、LSCM（最小二乘共形）、SLIM（面积+角度扭曲最小化）。

## 8. 切线空间变换

- 解码：vB=sign×cross(vN,vT)；vNout=normalize(vNt.x·vT+vNt.y·vB+vNt.z·vN)；编码须为解码的精确逆变换。
