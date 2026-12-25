# Validation Engine 规则集（Phase 0 定义，Phase 1 实现）

每条规则：ID / 检查内容 / 判据来源（知识条目，成文后回填 ID）/ 严重级 / 自动修复建议。无来源判据不得入集（HF-02）。

| ID | 检查 | 严重级 | 修复建议 |
|---|---|---|---|
| V-MESH-01 | 索引越界、空网格 | FAIL | 拒绝导入并报告位置 |
| V-MESH-02 | 退化面（零面积/重复索引） | FAIL | 删除退化面 |
| V-MESH-03 | 重复顶点（同位置未焊接） | WARNING | 按容差焊接（报告容差） |
| V-MESH-04 | 孤立顶点/孤立面 | WARNING | 删除或保留标记 |
| V-TOPO-01 | 非流形边（>2 面共享） | FAIL | 定位边，提示拆分/重拓扑 |
| V-TOPO-02 | 非流形顶点（扇形不连通） | FAIL | 定位顶点 |
| V-TOPO-03 | 边界环（开放网格） | WARNING（闭合用途 FAIL） | 补面或标记开放用途 |
| V-TOPO-04 | 面绕序不一致（法线翻转面） | FAIL | 按连通域统一绕序 |
| V-TOPO-05 | 自相交（抽样档/精确档） | WARNING/FAIL | 定位相交对 |
| V-NORM-01 | 顶点法线缺失或与面法线矛盾 | FAIL | 重算法线（保留硬边标记） |
| V-NORM-02 | 法线贴图存在但切线不可计算 | FAIL | 计算切线或移除贴图 |
| V-UV-01 | UV 集缺失（需贴图时） | FAIL | 生成基础展开 |
| V-UV-02 | UV 重叠（烘焙用途） | FAIL | 重排 UV 岛 |
| V-UV-03 | UV 拉伸超阈值 | WARNING | 局部重展开 |
| V-UV-04 | texel density 偏差超阈值 | WARNING | 按目标密度缩放 UV 岛 |
| V-MAT-01 | 纹理引用不可解析 | FAIL | 重新指派或移除通道 |
| V-MAT-02 | 色彩空间未标记 | WARNING | 按通道类型建议标记 |
| V-MAT-03 | PBR 参数越界（roughness/metallic ∉ [0,1] 等） | FAIL | 钳制并报告 |
| V-SKIN-01 | 权重未归一化（和 ≠1，容差外） | FAIL | 归一化 |
| V-SKIN-02 | 每顶点影响数超上限 | WARNING | 保留最大 N 影响并归一化 |
| V-SKIN-03 | 未绑定顶点（全零权重） | FAIL | 指派最近骨骼或标记刚性 |
| V-SKIN-04 | 骨骼层级环/孤立骨骼 | FAIL | 修复层级 |
| V-EDIT-01 | 项目往返哈希不一致 | FAIL | 定位丢失字段（缺陷级） |
| V-EXP-01 | 导出再导入结构不等价 | FAIL | 定位差异（缺陷级） |
| V-LOD-01 | LOD 三角形数非单调递减 | WARNING | 重生成该级 |
| V-LIC-01 | 资产许可证记录缺失/未审 | FAIL（导出门） | 补审查或移除素材 |

结论：任一 FAIL → validation_status=failed；仅 WARNING → passed_with_warnings；全过 → passed。报告 JSON 随交换包分发，含规则 ID、定位、判据来源条目。
