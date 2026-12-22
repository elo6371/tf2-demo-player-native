# TF2 Demo Player Native (v0.1.3)

A standalone, Windows-native Team Fortress 2 demo (`.dem`) player built specifically for **6s (6v6) and Highlander (HL) competitive match review** — powered by C++17, Win32, Direct2D, and Direct3D 11, with **zero Source engine dependency**.

> **Official Release:** `v0.1.3` · GPL-3.0-only · No Valve source code or TF2 game assets included.

## Purpose

**TF2 Demo Player Native** is designed for players, teams, and casters who need to review **6s and Highlander (HL)** POV and SourceTV demos quickly without launching `tf2.exe`. Drop a `.dem` file to inspect match stats and anomaly frames in seconds, scrub timelines, switch viewpoints freely, and review team fights directly on your desktop.

## Missing Competitive Maps?

No game files or maps are bundled with this software. If a demo requires a competitive map (`.bsp`) that you do not have installed locally, you can download it directly from our companion map archive:

- **Competitive Map Archive (6s & HL):** [https://github.com/elo6371/tf2-comp-maps](https://github.com/elo6371/tf2-comp-maps)

Place downloaded `.bsp` files into your local `Team Fortress 2/tf/download/maps/` (or `Team Fortress 2/tf/maps/`) directory; the player will detect them automatically.

## Quick Start

1. Download `tf2-demo-player-native-v0.1.3-win64.zip` from [Releases](https://github.com/elo6371/tf2-demo-player-native/releases/latest).
2. Extract anywhere and double-click `tf2_demo_native.exe`.
3. On first launch, it automatically locates your local `Team Fortress 2/tf` folder (or lets you select it).
4. Drag and drop any `.dem` file (or click **Open Demo**) to run quick analysis. Review anomalies or **Match Stats** first, then click **Play Demo** to open the 3D workspace.

## Getting Started & Controls

| Category | Key / Action | Description |
| :--- | :--- | :--- |
| **Workflow** | Drag & Drop / **Open Demo** | Analyze a `.dem` file and show anomalies & match stats |
| **Workflow** | **Play Demo** / Click anomaly row | Load the 3D map and enter the playback workspace |
| **Playback** | `Space` / `P` | Play / Pause (`Space` cycles camera in Fullscreen) |
| **Playback** | `←` / `→` | Seek backward / forward 5 seconds |
| **Playback** | `Z` / `C` / `X` | Slower / Reset speed (1x) / Faster |
| **Playback** | `R` | Toggle reverse playback (or return to POV player) |
| **Review** | `U` / `Shift+U` | Jump to next / previous Uber deployment (2s lead-in) |
| **Review** | `[` / `]` (`Shift+[` / `Shift+]`) | Previous / next anomaly (or round jump) |
| **Review** | `I` / `O` / `L` / `Shift+L` | Set A-B loop start / end / toggle loop / clear loop |
| **Review** | `K` / `Shift+K` | Toggle tick bookmark / jump to next bookmark |
| **Spectate** | `1`–`9` / `Shift+1`–`9` | Spectate RED / BLU player 1–9 (6s & HL; empty slots do nothing, or click right roster) |
| **Camera** | `F9` / `F10` / `Home` | Toggle Free Fly / Reset to player / Reset view |
| **Camera** | `W A S D` + Mouse (Free Cam) | Fly and look around in Free Camera |
| **Camera** | Hold `Alt` / `Esc` (Free Cam) | Hold `Alt` to temporarily release and show the mouse cursor; press `Esc` in Free Cam to unlock the cursor while keeping the view fixed |
| **Camera** | `F1`–`F8` / `Ctrl+F1`–`F8` | Jump to / save camera bookmark slots 1–8 |
| **Overlays** | `Q` / `M` / `E` | Toggle X-Ray outlines / 2D Map Overview / Broadcast HUD |
| **Panels** | `F8` | Open / close Match Stats (`logs.tf`-style scoreboard) |
| **Audio** | `Ctrl+M` / `Ctrl+[` / `Ctrl+]` | Mute / Volume down / Volume up |
| **Window** | `F11` or `Alt+Enter` | Toggle Fullscreen |
| **Settings** | `Ctrl+,` / `Esc` | Open Settings (language, theme, shortcuts) / Close analysis overlay or release Free Cam cursor |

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

## 中文介绍（v0.1.3）

**TF2 Demo Player Native** 是一款基于 C++17、Win32、Direct2D 和 Direct3D 11 开发的 Windows 原生《军团要塞 2》录像（`.dem`）播放器，**核心用途是为 6s（6v6）与 Highlander（HL）竞技比赛提供高效复盘工具**，无需启动游戏客户端或依赖 Source 引擎。

### 缺少地图怎么办？

本软件不包含任何游戏本体文件或地图。如果复盘 6s / HL 录像时提示缺少对应版本的地图（`.bsp`），可以直接从配套竞技地图仓库下载：

- **TF2 竞技地图仓库（6s & HL）：** [https://github.com/elo6371/tf2-comp-maps](https://github.com/elo6371/tf2-comp-maps)

下载对应的 `.bsp` 文件后，放入本地 `Team Fortress 2/tf/download/maps/`（或 `Team Fortress 2/tf/maps/`）目录即可自动识别。

### 快速使用

1. 前往 [Releases](https://github.com/elo6371/tf2-demo-player-native/releases/latest) 下载 `tf2-demo-player-native-v0.1.3-win64.zip` 并解压。
2. 双击 `tf2_demo_native.exe`，程序会自动定位本机 `Team Fortress 2/tf` 目录（默认英文界面，可在右上角切换中文）。
3. 拖入或点击 **Open Demo（打开 Demo）** 即可快速分析异常帧与对局数据；确认后点击 **Play Demo（播放 Demo）** 进入 3D 复盘工作区。

### 入门操作速查表

| 分类 | 按键 / 操作 | 功能说明 |
| :--- | :--- | :--- |
| **基本流程** | 拖入文件 / 点击 **打开 Demo** | 快速分析 `.dem` 录像，展示异常帧与对局数据 |
| **基本流程** | 点击 **播放 Demo** / 点击异常行 | 加载 3D 地图并进入回放工作区（点异常行自动跳转） |
| **播放控制** | `Space` / `P` | 播放 / 暂停（全屏模式下 `Space` 切换视角） |
| **播放控制** | `←` / `→` | 快退 / 快进 5 秒 |
| **播放控制** | `Z` / `C` / `X` | 减速 / 恢复 1x 常速 / 加速 |
| **播放控制** | `R` | 切换倒放（POV 录像脱离主视角时按 `R` 回到主视角） |
| **复盘跳转** | `U` / `Shift+U` | 跳到下一次 / 上一次 Uber 释放前 2 秒 |
| **复盘跳转** | `[` / `]`（`Shift+[` / `Shift+]`） | 上一条 / 下一条异常（或切换回合） |
| **复盘跳转** | `I` / `O` / `L` / `Shift+L` | 设 A-B 循环起点 / 终点 / 开关循环 / 清除循环 |
| **复盘跳转** | `K` / `Shift+K` | 添加或移除时间书签 / 跳到下一个书签 |
| **视角与观战** | `1`–`9` / `Shift+1`–`9` | 观战 RED / BLU 1–9 号位玩家（适配 6s 与 HL，6s 中空位无反应；也可直接点右侧名单） |
| **视角与观战** | `F9` / `F10` / `Home` | 切换自由飞行 / 回到跟随玩家 / 重置视角 |
| **视角与观战** | `W A S D` + 鼠标（自由视角） | 自由飞行与转向 |
| **视角与观战** | 按住 `Alt` / `Esc`（自由视角） | 按住 `Alt` 可临时切出鼠标指针（松开恢复视角控制）；自由视角下按 `Esc` 直接释放鼠标并保持视角固定 |
| **视角与观战** | `F1`–`F8` / `Ctrl+F1`–`F8` | 跳转 / 保存 1–8 号镜头机位书签 |
| **叠加显示** | `Q` / `M` / `E` | 开关人物透视描边 / 2D 战术地图总览 / 转播 HUD |
| **数据面板** | `F8` | 打开 / 关闭对局数据面板（仿 `logs.tf` 排版） |
| **音频控制** | `Ctrl+M` / `Ctrl+[` / `Ctrl+]` | 静音 / 降低音量 / 提高音量 |
| **窗口模式** | `F11` 或 `Alt+Enter` | 切换全屏 / 窗口模式 |
| **设置与关闭** | `Ctrl+,` / `Esc` | 打开设置（语言、主题、自定义快捷键）/ 关闭分析弹窗或释放自由视角鼠标 |

### 运行要求与协议

- **运行环境：** Windows 10/11 (x64)、支持 Direct3D 11 的显卡，以及本机已安装的《军团要塞 2》。
- **开源协议：** GPL-3.0-only（详见 [LICENSE](LICENSE) 与 [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)），不含任何 Valve 源码或游戏资产。
