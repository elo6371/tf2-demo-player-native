# TF2 Demo Player Native (v0.1.2)

A standalone, Windows-native Team Fortress 2 demo (`.dem`) player, analyser, and Direct3D 11 renderer written in **C++17, Win32, Direct2D, and Direct3D 11** — with **zero Source engine runtime dependency**.

> **Release:** `v0.1.2` (`versionCode=102`) · GPL-3.0-only · No Valve code or TF2 game assets included.

## Why This Project Exists (Design Purpose)

Replaying and reviewing TF2 demos inside the game client is slow when scrubbing timelines, comparing viewpoints, or inspecting match events. **TF2 Demo Player Native** is designed to provide a fast, self-contained desktop review tool that:

- **Decouples demo playback from `tf2.exe`**: Parses `.dem` network packets, string tables, entity baselines, and checkpoints natively on Windows.
- **Speeds up demo review**: Cuts load-to-first-frame time below 10 seconds on typical competitive POV/STV demos and provides instant timeline scrubbing with kill/anomaly markers.
- **Preserves visual & spatial fidelity**: Loads maps, props, materials, models, animations, cosmetics, and audio directly from your local TF2 installation so fights, sentry placements, projectiles, and player stances read clearly.
- **Supports multi-perspective & competitive/cheat inspection**: Offers dual-pane viewing, mode-aware broadcast HUDs, player outlines, and heuristic anomaly detection in one workspace.

## Features in v0.1.1

### What's New in v0.1.2
- **POV Demo & PVS Out-of-View Culling**: Authoritative POV recorder identification from `SVC_ServerInfo` `playerSlot` + `userinfo`, full `CmdInfo` first-person view & `m_hViewModel[0]` playback, `BackToPov` hotkey/button (`R`), per-entity `[enterTick, leaveTick)` PVS spans unified across 3D models/weapons/buildings/trajectories/FX/X-Ray/minimap, D2D top-center POV/out-of-PVS HUD pill banner, `[OOV]` roster badges, and motion-audit PVS re-entry reset.
- **ETF2L & AFC 6s/HL Map Support (`MapCatalog`)**: Multi-directory `.bsp` indexing (`tf/maps`, `tf/download/maps`, `tf/custom/*/maps`, Steam Workshop 440, VPK), version-family parsing & closest-version fallback with HUD notice, BSP Pakfile priority asset loading with Deflate + LZMA support, `StaticPropLump` v4–v11 compatibility, automatic BSP top-down minimap fallback (zero `NO BASEMAP`), and `--audit-maps-dir` batch verification.
- **Dynamic Brush & Timeline Fixes**: Added `m_angRotation[0..2]` scalar rotation decoding, originless `moveparent` ancestor matrix preservation, GPU constant-buffer dynamic brush rendering, `m_nRenderMode`/`m_clrRender`/`entityDormant`/`m_nBody` culling, and linear timeline click scrubbing (double-click / `Alt+click` to jump to round start).

### What's New in v0.1.1
- **Static Prop & Fence Geometry Fix (`model_loader`)**: Added VTX `StripHeader_t` (`TRILIST` / `TRISTRIP` unrolling), `mstudiomesh_t::vertexoffset` decoding, and VVD fixup pool reconstruction, eliminating criss-crossing torn triangles on multi-mesh props (such as `cp_snakewater_final1` chainlink fences).
- **Sub-Tick Playback, Camera Smoothing & Frame Pacing**: Extended fractional tick animation/gesture interpolation to POV demos, added 4-tick shortest-arc Catmull-Rom view smoothing, Win32 Raw Input (`WM_INPUT`) + exponential damping for FreeCam, DXGI `FRAME_LATENCY_WAITABLE_OBJECT` 1-frame pacing, 3 ms per-frame GPU texture upload budgeting, hot-path zero-alloc reuse, and `TF2_FRAME_PACING_LOG=1` telemetry.
- **Timeline Round Win/Loss Bars & Gaps**: Parsed `teamplay_round_start` / `active` / `win` / `stalemate` / `restart_round` into `RoundSegment` spans rendered as RED (`#e04c47`) / BLU (`#4a90e2`) / Grey (`#6b7280`) top bars with inter-round dark transition gaps, hover tooltips, and click-to-jump.

### Demo Parsing & Startup
- **POV & SourceTV `.dem` Support**: Full packet, entity-table, and archive/checkpoint recovery across long matches.
- **Automatic TF2 Discovery**: Double-clicking `tf2_demo_native.exe` automatically locates your `Team Fortress 2/tf` folder (saved `settings.ini`, adjacent `tf/`, `%STEAM_DIR%`, Steam registry & library folders). Falls back to `%LOCALAPPDATA%\TF2 Demo Player\settings.ini` when launched from read-only directories.
- **Missing-Map Guard**: Detects missing BSP maps upfront instead of loading into a broken void.
- **Fast First-Frame Pipeline**: Parallel BSP static prop / VTF decoding, shader precompilation, and entity pre-warming.

### Direct3D 11 Rendering
- **BSP World & Dynamic Brushes**: World geometry, lightmaps, 3D skybox + skybox static props, and animated brush entities (doors, elevators, payload carts).
- **9-Class Character & Weapon Rendering**: Skeletal skinning, 8-way movement blending, foot/aim yaw orientation, crouch stance/eye-height tracking, sequence cross-fading, and gesture layers (firing, reload, Sniper zoom).
- **Cosmetics & Class Details**: `player_bodygroups` hiding/clipping prevention, first-person & third-person weapon attachments, Sentry pitch/yaw + Wrangler laser/shield alignment, and Spy cloak translucency.
- **Combat Aids**: Projectile trajectories, damage numbers, crosshair & vital readouts, and player outline toggle (`Q`).

### Review Workspace, Dual-Pane & HUD (Direct2D)
- **Built-in Demo Launcher & Analyser**: Drag-and-drop `.dem` files, browse recent demos, check integrity, and filter anomaly ticks.
- **Interactive Match Timeline**: Round segments, filtered kill/death feed (with fake-death filtering), UTF-8 player names, survival bars, tick scrubbing, and anomaly track markers (`DET-1` / `TL-2`: stutter, teleport, 180° flick).
- **Dual-Pane Mode**: Split viewport with independent hover, scroll-wheel, and click-to-switch player interaction in the second pane.
- **Auto Game-Mode Detection & Fullscreen Broadcast HUD**: Automatically identifies `5CP`, `KOTH`, and `Payload` maps, showing team HP/class/Uber sidebars, scores/timers, and payload progress.

### Audio & CLI
- **Spatial Audio**: WinMM audio mixing with Source sound-level distance attenuation.
- **CLI & Automation Support**: Supports `--tf-root`, `--demo`, `--version`, `--strict-args`, headless frame capture, and export workflows (see [native/docs/cli-arguments.md](native/docs/cli-arguments.md)).

## Requirements

- **Runtime**: Windows 10/11 (x64), Direct3D 11 GPU, and a local **Team Fortress 2** installation (**no game files are included**).
- **Build from Source**: Visual Studio 2022 (C++ desktop workload), Windows 10/11 SDK, CMake 3.24+, and Git for Windows (Git Bash).

## Quick Start (Prebuilt Release)

Download the portable release `.zip` from [Releases](https://github.com/elo6371/tf2-demo-player-native/releases), extract it anywhere, and double-click `tf2_demo_native.exe`. It will automatically locate your local TF2 `tf` folder on first launch.

## Build from Source

```bash
bash build-cmake.sh                      # configure (first time) + build all targets
bash build-target.sh tf2_demo_native     # or build just the player
```

The player binary is written to `native/build-nmake/tf2_demo_native.exe`.

Command-line arguments: [native/docs/cli-arguments.md](native/docs/cli-arguments.md) · HUD formats: [native/docs/hud-supported-formats.md](native/docs/hud-supported-formats.md)

```bash
# Explicit root / demo override:
native/build-nmake/tf2_demo_native.exe \
  --tf-root "C:/Program Files (x86)/Steam/steamapps/common/Team Fortress 2/tf" \
  --demo "path/to/your.dem"
```

## License

Copyright (C) 2026 elo6371 and contributors.

This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 3 (GPL-3.0-only). See [LICENSE](LICENSE).

Third-party components: [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md). No Valve source code and no Team Fortress 2 game content are included. "Team Fortress", "TF2", "Source" and "Steam" are trademarks of Valve Corporation; this project is not affiliated with or endorsed by Valve.

---

## 中文说明（v0.1.2 发布版）

**TF2 Demo Player Native** 是一个不依赖 Source 引擎（无需启动 `tf2.exe`）的 Windows 原生《军团要塞 2》录像（`.dem`）播放器、复盘工作台与 Direct3D 11 渲染器，基于 **C++17 + Win32 + Direct2D + Direct3D 11** 从零开发。

### 软件设计目的
- **脱离游戏本体快速复盘**：内置原生 `.dem` 协议与实体表解析，无需启动庞大的 TF2 客户端即可直接打开 POV 与 SourceTV 录像。
- **高效拖动与问题定位**：将常见对局从打开到首帧的加载压缩至 10 秒内，配合可视化时间轴、回合分段、击杀回放与异常检测标记，快速定位卡顿、瞬移或可疑视角（急转等）时刻。
- **还原对局视觉与空间信息**：直接读取本机 TF2 安装目录中的地图、模型、动作、饰品与音效，准确呈现第一/第三人称动作、武器挂接、步哨朝向与多视角对比。

### v0.1.2 已有功能与本次更新
- **v0.1.2 新增功能与修复**：
  - **POV Demo 完整播放与 PVS 视野外剔除系统**：解析 `SVC_ServerInfo` `playerSlot` 结合 `userinfo` 精确锁定 POV 录制者实体，默认第一人称跟随录制者 `CmdInfo` 视角与 `m_hViewModel[0]` 手臂武器动画；构建全周期 `inPvs` 区间状态机并在 3D 模型/饰品/特效/透视轮廓/2D 小地图同步剔除 PVS 外实体；新增 D2D 视口顶部胶囊提示条、玩家列表 `[视野外]` 灰显徽标、离视野目标视角暂停与 `返回录制者视角 (R)` 快捷操作，并修复跨 PVS 重进导致的伪瞬移异常检测。
  - **多版本竞技地图与小地图全兼容（ETF2L & AFC 6s/HL）**：新增 `MapCatalog` 统一扫描 `tf/maps`、`tf/download/maps`、`tf/custom/*/maps`、`workshop/content/440` 与官方 VPK，支持版本号解析与同家族相近版本自动回退提示；确立 `BSP Pakfile → custom → download → VPK` 资产优先级并补齐 Pakfile Deflate 解压与 `StaticPropLump v4–v11` 解析；通用化 2D 小地图版本匹配并支持 BSP 自动俯视底图兜底，彻底消除 `NO BASEMAP`。
  - **动态笔刷渲染与时间轴交互修复**：补齐 `m_angRotation[0..2]` 分量读取与无 origin 父实体矩阵链，改用 GPU 常量缓冲绘制动态门/电梯，补齐 `entityDormant` / `RenderMode` / `clrRender` 剔除；修复时间轴点击强制吸附回合起点问题（单击线性跳转，双击/`Alt+单击` 回合条跳至回合起点）。
- **v0.1.1 新增修复与优化**：
  - **地图静态道具乱块修复**：`model_loader` 补全 VTX `StripHeader_t`（支持 `TRISTRIP` 条带展开）、MDL `mesh.vertexoffset` 与 VVD fixup 池重建，彻底消除 `cp_snakewater_final1` 铁丝网栅栏等多子网格静态道具的交叉撕裂三角片。
  - **播放流畅度与视角平滑**：POV 与 STV 统一启用小数 tick 动画/手势插值；新增基于最短弧展开的 4-tick Catmull-Rom 视角平滑、自由视角 `WM_INPUT` 原始鼠标输入与指数阻尼、DXGI `WaitableObject` 1 帧低延迟呈现、3 ms 每帧纹理上传预算、热路径零堆分配及 `TF2_FRAME_PACING_LOG=1` 指标监控。
  - **时间轴回合胜负条与断口**：时间轴总览条与「回合」轨顶边显示 RED（`#e04c47`）/ BLU（`#4a90e2`）/ 平局未决（`#6b7280`）胜负色条，回合结束至下回合开打之间留空断口并叠加暗色过渡竖带，支持悬停提示与点击跳转。
- **录像解析与自动配置**：支持 POV / SourceTV 录像解析及检查点断档恢复；首次双击 `tf2_demo_native.exe` 自动探测本地 Steam / TF2 `tf` 目录（支持写入 `settings.ini` 及只读目录 `%LOCALAPPDATA%` 回退），缺少本地 BSP 地图时主动拦截提示。
- **Direct3D 11 场景与角色渲染**：支持 BSP 世界与光图、3D 天空盒及天空静态道具、动态笔刷（门/电梯/推车运动与旋转）；9 兵种骨骼动画、8 向移动混合、脚部/瞄准朝向、蹲姿高度还原、序列交叉淡化、开火/换弹/狙击开镜手势、饰品 `bodygroups` 遮挡隐藏、第一/第三人称武器挂接、步哨俯仰/偏航与 Wrangler 激光/护盾对齐、Spy 隐身半透明渲染，以及弹道轨迹、伤害数字与透视轮廓（`Q` 键开关）。
- **复盘工作台与模式识别 HUD**：内置拖拽打开与近期录像分析列表；Direct2D 时间轴支持回合划分、假死过滤后的击杀/死亡分边展示、UTF-8 中文玩家名与兵种图标、滚轮缩放跳转、异常轨标记（`DET-1` / `TL-2`）；支持**双窗格分屏**与副窗鼠标悬停/滚轮/左键独立切人；自动识别 `5CP` / `KOTH` / `Payload`（推车）模式并渲染对应的全屏转播 HUD（双方血量/兵种/Uber/比分/推车进度条）。
- **空间音频与命令行支持**：支持基于 Source 声级衰减曲线的 WinMM 空间音频混音，以及离屏抓帧、严格参数检查等 CLI 选项。

### 构建与运行
- **直接运行**：前往 GitHub [Releases](https://github.com/elo6371/tf2-demo-player-native/releases) 下载 `v0.1.2` 便携压缩包，解压后双击 `tf2_demo_native.exe` 即可自动配置并运行（本仓库及发布包**不含任何 TF2 游戏文件**，需本机已安装 TF2）。
- **源码编译**（需 VS2022 C++ 桌面组件、Windows SDK、CMake 3.24+、Git Bash）：运行 `bash build-cmake.sh`（或 `bash build-target.sh tf2_demo_native`），产物位于 `native/build-nmake/tf2_demo_native.exe`。
- **开源协议**：GPL-3.0-only（见 [LICENSE](LICENSE)）；第三方声明见 [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)。
不含任何 Valve 源码，与 Valve 无关联。
