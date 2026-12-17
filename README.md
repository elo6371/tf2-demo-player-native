# TF2 Demo Player Native (v0.1)

A standalone, Windows-native Team Fortress 2 demo (`.dem`) player, analyser, and Direct3D 11 renderer built with **C++17, Win32, Direct2D, and Direct3D 11** — with **zero Source engine runtime dependency**.

> **Official Release:** `v0.1` · GPL-3.0-only · No Valve source code or TF2 game assets included.

---

## Highlights in v0.1

- **<=3s Fast Demo Analysis & Compact `.analysis` Cache**: Scans demos directly for anomaly frames and logs.tf-style match stats (damage, healing, ubers, drops, kills/deaths, and projectile/hitscan accuracy) without preloading heavy playback assets. Only compact MSZIP-compressed `.analysis` data (KB-level) is retained on disk; clicking a previously analyzed demo reloads results immediately and lets you click **Play Demo** to rebuild full playback on demand.
- **4 Seamless UI Themes (Original / Morning / Night / Christmas)**: Switch themes live across both the Launcher Workspace and the 3D Player. The Christmas theme wraps the outermost window frame in an evergreen ivy vine with wired 5-color twinkling fairy lights and a top-left cartoon Santa-hat TF2 logo on both views without obstructing content.
- **Pop-Out Dual-Pane Window**: Left-click **Dual Pane** to open an always-on-top, resizable secondary viewport with full FreeCam (`WASD` + `Alt` cursor release), `Space` view switching, `Z/C/X` playback speed controls, and a right-click layout menu (Pop-out / Split / Close / Always-on-Top).
- **Full 9-Class Rendering, Animations & Cosmetics**: Skeletal skinning, 8-way movement blending, smooth weapon-switch transitions, complete 1P/3P attack and reload sequences across all 9 classes, toggleable player cosmetics (enabled by default), and Festive / Botkiller / Australium weapon support.
- **Map & Dynamic Entity Fidelity**: Multi-directory ETF2L/AFC `MapCatalog` (local maps, downloads, custom, Workshop, VPK) with BSP Pakfile Deflate/LZMA loading, automatic top-down minimap fallback, POV/SourceTV PVS culling, dynamic brush rendering, and aligned Y-up animated rolling doors (including `cp_gullywash_f9`).
- **Modular Native Architecture**: Clean C++17 / D3D11 / D2D codebase with `main.cpp` decomposed into focused lifecycle and rendering modules (~346-line entry point), zero-warning `/W4 /WX` builds, and automated UI/render self-tests.

## Quick Start (Portable Release)

1. Download `tf2-demo-player-native-v0.1-win64.zip` from [Releases](https://github.com/elo6371/tf2-demo-player-native/releases/latest).
2. Extract anywhere and double-click `tf2_demo_native.exe`.
3. On first launch, the player automatically locates your local `Team Fortress 2/tf` directory (or lets you point to it manually). Drag and drop any `.dem` file to analyze or play.

## Requirements

- **Runtime**: Windows 10/11 (x64), Direct3D 11 GPU, and a local **Team Fortress 2** installation (**no game files are bundled**).
- **Build from Source**: Visual Studio 2022 (C++ desktop workload), Windows 10/11 SDK, CMake 3.24+, and Git for Windows (Git Bash).

## Build from Source

```bash
bash build-cmake.sh                      # configure (first time) + build all targets
bash build-target.sh tf2_demo_native     # or build just the player
```

Output binary: `native/build-nmake/tf2_demo_native.exe`.

```bash
# Optional explicit CLI override:
native/build-nmake/tf2_demo_native.exe   --tf-root "C:/Program Files (x86)/Steam/steamapps/common/Team Fortress 2/tf"   --demo "path/to/your.dem"
```

References: [CLI Arguments](native/docs/cli-arguments.md) · [Supported HUD Formats](native/docs/hud-supported-formats.md)

## License

Copyright (C) 2026 elo6371 and contributors. Licensed under **GPL-3.0-only** — see [LICENSE](LICENSE) and [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md). No Valve source code or Team Fortress 2 game content is included. "Team Fortress", "TF2", "Source", and "Steam" are trademarks of Valve Corporation; this project is not affiliated with or endorsed by Valve.

---

## 中文介绍（v0.1 正式版）

**TF2 Demo Player Native** 是一款基于 **C++17 + Win32 + Direct2D + Direct3D 11** 开发的 Windows 原生《军团要塞 2》录像（`.dem`）播放器与分析工具，**完全不依赖 Source 引擎或启动游戏客户端**即可独立解析、分析并 3D 回放 POV 与 SourceTV 录像。

### 核心特性

- **极速 Demo 分析（≤3 秒）与极简缓存**：分析阶段仅提取异常帧（卡顿、瞬移、急转、疑似自瞄/扳机等）与 logs.tf 风格对局数据（伤害、治疗、Uber、掉 Uber、击杀/死亡与火箭/榴弹/粘弹/命中率统计）。磁盘仅保留 KB 级 MSZIP 压缩 `.analysis` 缓存（不写庞大 `.playback`），点击已分析过的录像即刻秒加载，点击「播放 DEMO」再按需加载完整回放画面。
- **四套主题无缝切换（原版 / 早上 / 晚上 / 圣诞节）**：工作区与播放器实时同步切换。圣诞节主题在窗口最外框环绕常青藤与电线串联的五色闪烁彩灯，并在工作区与播放器左上角均配有卡通圣诞帽 TF2 Logo，不遮挡任何界面内容。
- **独立弹出式双窗格**：左键点击「双窗格」直接弹出默认始终置顶、可自由缩放的独立副视角窗口，交互与全屏一致（`Space` 切视角、`WASD` 自由移动、按住 `Alt` 切出鼠标、`Z/C/X` 调速），右键可切换内置分屏或置顶状态。
- **全 9 兵种动作、饰品与地图高还原**：完整补齐 9 兵种第一/第三人称开火、装弹与切枪过渡动画；默认开启玩家饰品（可在设置中一键还原原版兵种外观），支持节日/机器人头/澳元素武器；内置多目录 ETF2L/AFC 地图索引（支持 BSP 内嵌资源 Deflate/LZMA 解压与自动小地图）、POV/STV 视野裁剪、动态刷体与 `cp_gullywash_f9` 卷帘门对齐修复。
- **清晰模块化架构**：`main.cpp` 已重构拆分至 ~346 行薄入口，各子系统（渲染、动画、会话、缓存、UI、双窗格、HUD）高内聚解耦，便于长期维护与二次开发。

### 快速使用

1. 前往 [Releases](https://github.com/elo6371/tf2-demo-player-native/releases/latest) 下载 `tf2-demo-player-native-v0.1-win64.zip` 并解压。
2. 双击 `tf2_demo_native.exe`，程序会自动识别本机 `Team Fortress 2/tf` 目录（**软件包不含任何游戏文件**）。
3. 拖入或打开任意 `.dem` 文件即可秒速分析对局与异常帧，并一键进入 3D 回放。
