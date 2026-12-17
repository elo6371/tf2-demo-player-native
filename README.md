# TF2 Demo Player Native (v0.1)

A standalone, Windows-native Team Fortress 2 demo (`.dem`) player built specifically for **6s (6v6) and Highlander (HL) competitive match review** — powered by C++17, Win32, Direct2D, and Direct3D 11, with **zero Source engine dependency**.

> **Official Release:** `v0.1` · GPL-3.0-only · No Valve source code or TF2 game assets included.

## Purpose

**TF2 Demo Player Native** is designed for players, teams, and casters who need to review **6s and Highlander (HL)** POV and SourceTV demos quickly without launching `tf2.exe`. Drop a `.dem` file to inspect match stats and anomaly frames in seconds, scrub timelines, switch viewpoints freely, and review team fights directly on your desktop.

## Missing Competitive Maps?

No game files or maps are bundled with this software. If a demo requires a competitive map (`.bsp`) that you do not have installed locally, you can download it directly from our companion map archive:

- **Competitive Map Archive (6s & HL):** [https://github.com/elo6371/tf2-comp-maps](https://github.com/elo6371/tf2-comp-maps)

Place downloaded `.bsp` files into your local `Team Fortress 2/tf/download/maps/` (or `Team Fortress 2/tf/maps/`) directory; the player will detect them automatically.

## Quick Start

1. Download `tf2-demo-player-native-v0.1-win64.zip` from [Releases](https://github.com/elo6371/tf2-demo-player-native/releases/latest).
2. Extract anywhere and double-click `tf2_demo_native.exe`.
3. On first launch, it automatically locates your local `Team Fortress 2/tf` folder (or lets you select it). Drag and drop any `.dem` file to start reviewing.

## Requirements

- **Runtime:** Windows 10/11 (x64), Direct3D 11 GPU, and a local **Team Fortress 2** installation.
- **Build from Source:** Visual Studio 2022 (C++ desktop workload), Windows 10/11 SDK, CMake 3.24+, and Git for Windows (Git Bash).

## Build from Source

```bash
bash build-cmake.sh                      # configure (first time) + build all targets
bash build-target.sh tf2_demo_native     # or build just the player
```

Output binary: `native/build-nmake/tf2_demo_native.exe`.

References: [CLI Arguments](native/docs/cli-arguments.md) · [Supported HUD Formats](native/docs/hud-supported-formats.md)

## License

Copyright (C) 2026 elo6371 and contributors. Licensed under **GPL-3.0-only** — see [LICENSE](LICENSE) and [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md). No Valve source code or Team Fortress 2 game content is included. "Team Fortress", "TF2", "Source", and "Steam" are trademarks of Valve Corporation; this project is not affiliated with or endorsed by Valve.

---

## 中文介绍（v0.1 正式版）

**TF2 Demo Player Native** 是一款基于 C++17、Win32、Direct2D 和 Direct3D 11 开发的 Windows 原生《军团要塞 2》录像（`.dem`）播放器，**核心用途是为 6s（6v6）与 Highlander（HL）竞技比赛提供高效复盘工具**，无需启动游戏客户端或依赖 Source 引擎。

### 缺少地图怎么办？

本软件不包含任何游戏本体文件或地图。如果复盘 6s / HL 录像时提示缺少对应版本的地图（`.bsp`），可以直接从配套竞技地图仓库下载：

- **TF2 竞技地图仓库（6s & HL）：** [https://github.com/elo6371/tf2-comp-maps](https://github.com/elo6371/tf2-comp-maps)

下载对应的 `.bsp` 文件后，放入本地 `Team Fortress 2/tf/download/maps/`（或 `Team Fortress 2/tf/maps/`）目录即可自动识别。

### 快速使用

1. 前往 [Releases](https://github.com/elo6371/tf2-demo-player-native/releases/latest) 下载 `tf2-demo-player-native-v0.1-win64.zip` 并解压。
2. 双击 `tf2_demo_native.exe`，程序会自动定位本机 `Team Fortress 2/tf` 目录。
3. 拖入或打开任意 6s / HL 的 POV 或 SourceTV `.dem` 文件即可开始复盘。

### 运行要求与协议

- **运行环境：** Windows 10/11 (x64)、支持 Direct3D 11 的显卡，以及本机已安装的《军团要塞 2》。
- **开源协议：** GPL-3.0-only（详见 [LICENSE](LICENSE) 与 [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)），不含任何 Valve 源码或游戏资产。
