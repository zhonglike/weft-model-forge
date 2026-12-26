# WEFT MODEL FORGE (3D Lab)

[![No Claude](https://raw.githubusercontent.com/CyberJoy1995/no-claude/main/badge.svg)](https://github.com/CyberJoy1995/no-claude) [![No Claude](https://noclaude.spacepixel.cn/badge/s/3.svg)](https://noclaude.spacepixel.cn/s/3) · [拒绝 Anthropic 训练声明](https://github.com/CyberJoy1995/no-claude/blob/v0.1.0-preview.1/NO-CLAUDE.md)

> **状态 / Status**：核心功能已完成并核对（2026-12-25，122 测试用例 / 1879 断言全过）。完整建模 GUI 与真实引擎内对接未完成，见下方「未完成」如实清单，不夸大。
> Core functionality is complete and verified (2026-12-25, 122 test cases / 1879 assertions passing). A full modeling GUI and in-engine integration are NOT done — see the honest list below.

AI 原生 3D 建模与结构化三维资产生产工具。独立原生应用（C++20），Shuttleforge Lab 家族成员。
An AI-native 3D modeling and structured 3D asset production tool. Standalone native app (C++20), part of the Shuttleforge Lab family.

## 功能 / Features

- **项目模型** `.wmfproj`：原子保存、`.bak` 崩溃恢复、schema 校验
- **几何内核**：图元、法线/切线、半边拓扑分析、焊接、挤出、骨骼权重归一
- **验证引擎**：拓扑/法线/UV/材质/骨骼权重/许可具名规则报告，导出必经验证门；deferred 规则如实标记，永不报 PASS
- **glTF 2.0 GLB** 导入/导出（往返容差标准冻结）+ **OBJ** 导入/导出（多边形、负索引、分组、usemtl；骨骼/PBR 不可表达项具名提示）
- **LOD 减面**：QEM（二次误差度量）边折叠真实现，输出采样实测几何误差（mean/max）
- **引擎集成 pack**：契约五步事务（Manifest 校验 → 哈希校验 → staging → validate_and_register → 引用落盘+原子切换），幂等、supersede、rollback、审计日志，落地本地资产库
- **命令层**：权限、幂等、单写者锁、哈希链审计；CLI / MCP / Skill 三入口统一协议
- **CPU 软件视口**：预览/选择/相机（真实 GPU 未验证）

## CLI

```bash
wmf-cli new hero.wmfproj
wmf-cli add hero.wmfproj sphere
wmf-cli validate hero.wmfproj        # also accepts .glb / .obj
wmf-cli export hero.wmfproj hero.glb
wmf-cli convert hero.glb hero.obj    # glb / obj / wmfproj interconvert
wmf-cli lod hero.glb hero_lod.glb --ratio 0.25
wmf-cli pack hero.glb ./library      # five-step engine import into a local asset library
wmf-cli pack-rollback ./library <source-asset-id> <engine-asset-id>
```

## 构建 / Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
./build/wmf_tests
```

依赖：nlohmann/json 3.11.3（MIT，头文件）、Catch2 3.7.1（BSL-1.0，仅测试），登记于 `third_party/`。ZIP/SHA-256/CRC32/glTF/OBJ/QEM 自研。

## 未完成 / Not done (honest list)

- 完整建模 GUI 编辑器（现有 CPU 软件预览 `wmf-view`）
- 真实引擎（Shuttleforge）内 `validate_and_register` 对接：pack 已按冻结契约实现五步并落地本地资产库，引擎侧真接口未接
- 真实 GPU / 低配硬件视口验证
- FBX / USD 格式
- 校验规则 V-TOPO-05、V-LOD-01 仍 deferred（LOD 生成已实现，LOD 链一致性校验未入规则集）
- Manifest `asset_id` 由 content_hash 派生，与契约稳定 ID 有差距（pack 层以稳定 `source_asset_id` 对账）

## 许可 / License

MITNC-1.1（MIT + NO CLAUDE，source-available，非 OSI 开源；禁止 Anthropic/Claude 使用），见 [LICENSE](LICENSE)。第三方依赖保持各自许可。
MITNC-1.1 (MIT + NO CLAUDE, source-available, not OSI open source; Anthropic/Claude excluded). Third-party dependencies keep their own licenses.
