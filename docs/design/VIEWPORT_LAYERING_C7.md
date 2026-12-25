# P1-C7 视口分层设计（Viewport Layering）

状态：IMPLEMENTED（待 WFM-P1-C7 COMPLETION REVIEW 裁决）。授权依据：GPT WFM-P1-C6 裁决（`docs/reviews/WFM_P1_C6_VERDICT.md`）——C7 定位为分层、低承诺、可测量的视口分层，不是完整 Renderer。

## 1. 分层总览

| 层 | 内容 | 依赖 | 验收方式 |
| --- | --- | --- | --- |
| V0 Headless | `ViewSnapshot` 值语义快照 + `build_view_snapshot(const Project&)` | 仅 wmf_core 数据类型 | 自动化测试 + windows-test-host 无 GPU 运行 |
| V1 Preview | CPU 软件光栅预览 + 顶点/边/面选择 + 轨道相机 + 四种显示模式 | V0 快照 | Windows 真实窗口（windows-test-host 有头）+ 脚本化交互 |
| V2 Tiered | 按 Mesh 规模分档、增量（逐 Mesh 脏区）更新、按需渲染、成本测量 | V0/V1 | 基准测量（首次构建/增量/交互分开记录，含最差值） |
| V3 Real low-spec | 真实低配硬件结论 | 真实 GPU 硬件 | **NOT VERIFIED**（当前无真实 GPU 环境） |

## 2. Mesh Snapshot 与 Viewport Adapter

### 2.1 ViewSnapshot（`include/wmf/view.hpp`）

- 值语义深拷贝：位置/法线/UV 转 float 数组，索引、唯一无向边表、包围盒、材质基础色（仅显示用）。
- `project_hash` = 构建时 `project_content_hash`；每 Mesh 有 `content_hash`（规范字节 SHA-256）；`snapshot_hash` = SHA-256(project_hash + 各 Mesh hash)。
- 构建失败显式命名报错（索引越界、索引数非 3 倍数 → `CorruptData`），不伪造几何。
- 快照与 Project 完全解耦：构建后修改 Project 不影响已有快照（测试锁定）。

### 2.2 ViewportAdapter

- 所有入口取 `const Project&`：View 层在类型层面无法修改 Project、无法绕过 C5 命令层、无法成为 AI 写入口。模型编辑只能经注册命令完成，宿主随后调用 `refresh_from_project()`。
- 增量更新：逐 Mesh 比较 `content_hash`，未变 Mesh 字节级复用（`meshes_reused`），仅脏 Mesh 重建（`meshes_rebuilt`/`bytes_rebuilt` 报告）。
- 选择/相机/显示模式状态只存于 Adapter；`project_content_hash` 在任意视口操作后不变（测试锁定）。
- 刷新后选择失效（Mesh/面/顶点不存在）时选择被清空，绝不静默重映射到错误几何。
- 拾取：帧缓冲保存 face id 缓冲（mesh+face），顶点/边拾取用投影缓存做最近邻；选择高亮只影响呈现。

### 2.3 CPU 软件路径（明确标注）

- 后端字符串恒为 `cpu_software`，出现在所有 `RenderStats`、CLI 输出与交互日志中；任何证据不得将其表述为 Vulkan/GPU 路径。
- 光栅化：透视投影 + 重心填充 + 1/z 深度插值；平面着色（面法线·光照）、法线可视化、UV 棋盘、线框四种模式。
- 真实 GPU 路径在 P1-C7 不存在：V3 需真实硬件后另行立项，当前状态 NOT VERIFIED。

## 3. V2 分档与降级（可见降级）

| 档 | 总面数 | 分辨率比例 | 降级项（全部记录在 `degradation_notes`） |
| --- | --- | --- | --- |
| 0 | ≤50k | 1.00 | 无 |
| 1 | ≤200k | 0.75 | 渲染分辨率 0.75 |
| 2 | ≤1M | 0.50 | 分辨率 0.50；实体模式边叠加关闭 |
| 3 | >1M | 0.35 | 分辨率 0.35；边叠加关闭；仅平面着色 |

降级只改变呈现成本：所有面仍参与光栅化（`triangles_drawn + triangles_culled == total_faces`，测试锁定），不删面、不改法线、不降低验证标准。降级后丢失的显示能力在 `RenderStats::degradation_notes` 中逐项明示。

按需渲染：`render_if_dirty()` 在无脏标记时直接返回 false 且不做任何渲染工作；空闲/最小化窗口不产生持续 CPU 占用（1000–2000 次空闲调用零重绘，测试与交互日志双证）。Windows 宿主的 16ms 定时器只检查脏标记，最小化时跳过渲染。

## 4. 宿主（wmf-view）

- `--headless <project|sample> <outdir>`：脚本化交互（初始帧→轨道→缩放→拾取选面→选顶点→选边→四种模式→空闲检查），输出 PPM/BMP 帧、`v0_snapshot.json`、`interaction_log.json`；全程校验 project hash 不变。
- `--smoke`（Windows）：真实 Win32 窗口中执行同一脚本，经消息泵驱动，BitBlt 截取窗口截图 + 帧缓冲 BMP + 日志后退出。
- `--gui`（Windows）：拖动轨道、滚轮缩放、点击拾取（Ctrl=顶点、Alt=边）、键 1–4 切模式、R 复位视角。Linux 无 GUI 宿主，`--gui/--smoke` 明确报 NOT VERIFIED 并以退出码 3 结束，不伪装。
- CLI：`wmf-cli view-snapshot`（V0 JSON）、`view-render`（单帧 PPM + 统计）、`view-bench`（多规模测量 JSON）。

## 5. 跨进程审计锁异常恢复（C6 裁决后续覆盖项）

`apps/common/audit_lock.hpp` 升级：

- 持锁者写入所有者记录（pid、唯一 token、获取时间）。
- 竞争者发现所有者 pid 已死亡时，原子 rename 抢占残留锁（仅一个竞争者胜出）后重试。
- 所有者记录缺失（mkdir 与写记录之间崩溃）时，仅当目录 mtime 超过 5 秒宽限期才视为残留。
- `release()` 仅当 token 仍匹配时删除锁目录：被抢占的旧持锁者迟到释放不会删除继任者的锁。
- 残留锁处理不触碰审计侧车本身；链完整性仍由 `load_audit_json` 在获锁后 fail-closed 校验。
- 测试覆盖：竞争超时 fail-closed、崩溃残留恢复、宽限期、token 安全释放、异常退出后链恢复、双线程互斥（最大同时持锁 = 1）。

## 6. 测量口径

`wmf-cli view-bench` 对 grid 8/32/100/224/500（128 → 500,000 面）分别记录：快照构建 ms、首帧渲染 ms、交互（轨道+渲染 ×10）平均与最差 ms、增量更新构建 ms 与重建/复用 Mesh 数及字节数、档位与分辨率比例、快照字节数。环境（CPU/内存/OS）在证据汇总中单独记录。所有数字为 CPU 软件路径在当前机器上的实测，不作低配达标结论。

## 7. 红线落实对照

| 红线 | 落实 |
| --- | --- |
| View 不得直接修改 Project | 全部接口 `const Project&`；无写路径 |
| 不得绕 C5 命令系统/验证门 | 编辑只能经命令层；视口只读快照 |
| 不得成为 AI 隐藏写入口 | 视口不暴露任何写 API；AI 仍走 C6 受控闭环 |
| Renderer 不得成为第二真相源 | 快照是派生值拷贝，带 project_hash 绑定；真相源恒为 Project |
| 选择/相机/显示状态不污染模型哈希 | 状态只存 Adapter；测试断言 hash 不变 |
| UI 失败不损坏项目数据 | 视口无写路径；构建失败命名报错、旧快照保留 |
| 无 GPU 明确降级路径 | CPU 路径 + 分档降级 + notes 明示 |
| 性能优化不改变几何语义 | 降级仅分辨率/叠加/着色；面数守恒测试 |
| 不得冒充 GPU/低配证据 | backend 恒 `cpu_software`；V3 NOT VERIFIED |
| V-TOPO-05/V-LOD-01 继续 DEFERRED | 未计入任何 PASS |
