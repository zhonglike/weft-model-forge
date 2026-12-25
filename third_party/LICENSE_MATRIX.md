# Third-Party License Matrix — WEFT MODEL FORGE

治理规则（WFM-D0 裁决 WF-LAB-001-GATE-D0-001 附加条件 1）：
- 每组件必须标 `integration_mode`，未标明不得进入依赖图（构建系统以本表为准，CMake 中出现的第三方目标必须能在此表定位）。
- 许可证未确认的第三方禁止链接进产品；引入前查原文并在此登记（来源 URL/版本/SHA-256/查证日期）。
- 分级：L-A = Phase 1 直接依赖（引入前查原文，本表登记后方可入图）；L-B = Phase 1 候选未引入（引入前查原文）；L-C = 后续 Phase 候选；L-D = 仅研究参考/商用禁止。

## L-A：Phase 1 直接依赖（已查原文）

| 组件 | 版本 | 许可证 | integration_mode | SHA-256（文件） | 用途 | 查证 |
|---|---|---|---|---|---|---|
| nlohmann/json | 3.11.3 | MIT | header-only 链接（核心适配层：JSON 序列化） | json.hpp `9bea4c8066ef4a1c206b2be5a36302f8926f7fdc6087af5d20b417d0cf103ea6` | 项目/Manifest/glTF JSON | 2026-12-10，文件头 MIT 声明核对；LICENSES/nlohmann-json-MIT.txt |
| Catch2 | 3.7.1 | BSL-1.0 | 测试专用（不进产品二进制） | catch_amalgamated.hpp `91d47e2ddfb2949df22ff582d6c292554184da743e11d3811dcdd06b5b0a159b`；.cpp `450fc5f213a87668f0f48c91a2afa4f4226186fef453d36e6fa3bc184ccdb9ba` | 自动化测试 | 2026-12-10，SPDX 标识核对；LICENSES/Catch2-BSL-1.0.txt |
| glTF 2.0 规范 | 2.0.1 | Khronos 规范（实现自研） | 规范实现（自研编解码，不链接第三方 glTF 库） | —（规范文本不入仓） | .glb 交换格式 | 2026-12-10，规范为公开标准；专利/版权条款按 Khronos 规范许可，独立实现不受限；登记为「规范实现」而非代码依赖 |

自研实现说明：ZIP 容器、SHA-256、CRC32、glTF 编解码均为本仓自研代码，不引入 miniz/zlib/cgltf 等第三方实现（cgltf_write 许可未确认，见 L-B）。

## L-B：Phase 1 候选，未引入（引入前查原文）

| 组件 | 未确认项 | integration_mode（预定） | 引入前动作 |
|---|---|---|---|
| cgltf / cgltf_write | cgltf_write 许可未确认 | 链接（适配层） | 查 cgltf 仓库 LICENSE 原文；本仓 Phase 1 已自研编解码，预计不引入 |
| OpenMesh | LGPLv3 模板例外原文未确认 | 动态链接+义务 | 查例外原文；半边结构已自研，预计不引入 |
| Eigen（libigl 传递依赖） | 传递许可未确认 | 链接（限主目录） | 查 Eigen MPL-2.0 原文与 libigl 目录级隔离 |
| Instant Meshes | 本体维护状态未确认 | 链接（适配层，自维护 fork 预算） | 查仓库活跃度与 BSD-3 原文 |
| Open3D | 传递依赖许可未确认 | 链接（核依赖后） | 逐项核传递依赖 |

## L-C：后续 Phase 候选

| 组件 | 未确认项 | integration_mode（预定） | 备注 |
|---|---|---|---|
| OpenUSD | modified Apache 修改内容未确认 | 适配层链接（查原文后定） | Phase 2 评估 |
| FBX SDK | 现行完整协议未确认 | 进程外可选 | Autodesk 许可限制 |
| MeshLab / VCGLib | GPL 版本与 VCGLib 许可未确认 | 进程隔离 | 强 copyleft |
| OCCT | LGPL+例外 | 动态链接+义务 | BRep 需求出现时评估 |
| SAM2 | SA-V 数据集许可未确认 | 进程隔离推理服务 | 分割上游，非 3D 生成 |

## L-D：仅研究参考 / 商用禁止

| 组件 | 状态 | integration_mode |
|---|---|---|
| GET3D | NVIDIA Source Code License 非商业；权重许可未确认 | research-only |
| TRELLIS / TRELLIS.2 | 依赖 nvdiffrast/nvdiffrec 非商业；训练数据未确认 | research-only（商用须隔离非商业依赖后另评） |
| Blender | GPL | process-isolation（互操作参考，不链接） |

## 11 类未确认项分级汇总（WFM-D0 登记项）

1. glTF 规范版权/专利条款 → L-A（规范实现，已登记处理方式）
2. OpenUSD modified Apache 修改内容 → L-C
3. FBX SDK 现行完整协议 → L-C
4. OpenMesh 例外原文 → L-B
5. MeshLab 确切 GPL 版本与 VCGLib 许可 → L-C
6. Open3D/Trimesh 软依赖/Eigen 传递许可 → L-B
7. cgltf_write 许可 → L-B
8. TRELLIS 官方 LICENSE 复核与训练数据许可 → L-D
9. GET3D 权重许可 → L-D
10. SAM2 SA-V 数据集许可与官方 LICENSE 复核 → L-C
11. Instant Meshes 本体维护状态 → L-B
