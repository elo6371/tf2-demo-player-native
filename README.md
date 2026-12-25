# TF2 Demo Player Native (v0.1.5)

A standalone, Windows-native Team Fortress 2 demo (`.dem`) player built specifically for **6s (6v6) and Highlander (HL) competitive match review** — powered by C++17, Win32, Direct2D, and Direct3D 11, with **zero Source engine dependency**.

> **Official Release:** `v0.1.5` · GPL-3.0-only · No Valve source code or TF2 game assets included.

## Purpose

**TF2 Demo Player Native** is designed for players, teams, and casters who need to review **6s and Highlander (HL)** POV and SourceTV demos quickly without launching `tf2.exe`. Drop a `.dem` file to inspect match stats and anomaly frames in seconds, scrub timelines, switch viewpoints freely, and review team fights directly on your desktop.

## What's New in v0.1.5

- **Default 240Hz Smooth Playback**: Removed manual FPS caps in favor of a default 240Hz target with sub-tick first-person camera smoothing.
- **Teamfight FPS & Stability**: Major CPU optimizations for 24-player teamfights, plus security & memory hardening.
- **Dynamic Map Props & States**: Payload checkpoint signs, roll-up doors, and stage gates (e.g. `pl_upward`) now update accurately with match progress.
- **Review & Animation Fixes**: Instant spectate switching after seeking while observing a dead player; fixed Heavy third-person minigun upward-pitch bug; includes Highlights tab (Airshots, 15s Multi-Kills, Uber Drops, Air Headshots), green heal numbers, Timeline display toggles, and background Batch Demo Scanner with POV-first sorting.

## Missing Competitive Maps?

No game files or maps are bundled with this software. If a demo requires a competitive map (`.bsp`) that you do not have installed locally, you can download it directly from our companion map archive:

- **Competitive Map Archive (6s & HL):** [https://github.com/elo6371/tf2-comp-maps](https://github.com/elo6371/tf2-comp-maps)

Place downloaded `.bsp` files into your local `Team Fortress 2/tf/download/maps/` (or `Team Fortress 2/tf/maps/`) directory; the player will detect them automatically.

## Quick Start

1. Download `tf2-demo-player-native-v0.1.5-win64.zip` from [Releases](https://github.com/elo6371/tf2-demo-player-native/releases/latest).
2. Extract anywhere and double-click `tf2_demo_native.exe`.
3. On first launch, it automatically locates your local `Team Fortress 2/tf` folder (or lets you select it). Click the top-right language button to cycle **English / 한국어 / 中文**.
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

## 中文介绍（v0.1.5）

**TF2 Demo Player Native** 是一款基于 C++17、Win32、Direct2D 和 Direct3D 11 开发的 Windows 原生《军团要塞 2》录像（`.dem`）播放器，**核心用途是为 6s（6v6）与 Highlander（HL）竞技比赛提供高效复盘工具**，无需启动游戏客户端或依赖 Source 引擎。

### v0.1.5 核心更新亮点

- **默认 240Hz 流畅渲染**：移除繁琐帧数选项，默认 240Hz 配合第一人称亚 tick 平滑插值。
- **团战帧数与稳定性大幅提升**：深度优化多人团战 CPU 热点并完成底层内存与安全加固。
- **地图动态机关同步**：推车指示牌、卷帘门、阶段门（如 `pl_upward`）随对局进度实时变化。
- **复盘与动画修复**：修复观察阵亡玩家跳转时间轴后无法切视角、修复 Heavy 第三人称机枪莫名抬头；集成精彩时刻标签页（空爆/15秒多杀/Uber Drop/空中爆头）、绿色加血飘字、时间轴显示开关与后台批量 Demo 扫描库。

### 缺少地图怎么办？

本软件不包含任何游戏本体文件或地图。如果复盘 6s / HL 录像时提示缺少对应版本的地图（`.bsp`），可以直接从配套竞技地图仓库下载：

- **TF2 竞技地图仓库（6s & HL）：** [https://github.com/elo6371/tf2-comp-maps](https://github.com/elo6371/tf2-comp-maps)

下载对应的 `.bsp` 文件后，放入本地 `Team Fortress 2/tf/download/maps/`（或 `Team Fortress 2/tf/maps/`）目录即可自动识别。

### 快速使用

1. 前往 [Releases](https://github.com/elo6371/tf2-demo-player-native/releases/latest) 下载 `tf2-demo-player-native-v0.1.5-win64.zip` 并解压。
2. 双击 `tf2_demo_native.exe`，程序会自动定位本机 `Team Fortress 2/tf` 目录（支持 中文 / English / 한국어 三语循环切换，可在右上角或工作区左下角一键切换）。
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

---

## 한국어 안내 (v0.1.5)

**TF2 Demo Player Native**는 C++17, Win32, Direct2D, Direct3D 11 기반으로 제작된 **《팀 포트리스 2(Team Fortress 2)》 6s / 하이랜더(HL) 경쟁전 복기 전용 Windows 네이티브 데모(`.dem`) 플레이어**입니다. `tf2.exe`를 실행하거나 Source 엔진에 의존하지 않고 독립 실행되며, `.dem` 파일을 끌어다 놓는 것만으로 경기 통계·이상 프레임 분석과 3D 리플레이 복기를 즉시 진행할 수 있습니다.

### v0.1.5 주요 업데이트

- **기본 240Hz 부드러운 재생**: 수동 프레임 제한을 제거하고 기본 240Hz 및 1인칭 서브틱 스무딩 적용.
- **한타 프레임 및 안정성 대폭 개선**: 24인 한타 구간 CPU 병목 최적화 및 메모리/보안 강화.
- **동적 맵 오브젝트 동기화**: `pl_upward` 등 페이로드 표지판·셔터·게이트 상태 변화 정확히 반영.
- **복기 및 애니메이션 수정**: 사망 플레이어 관전 중 타임라인 이동 시 시점 전환 불가 수정, 헤비 3인칭 조준 상향 버그 수정, 하이라이트 탭·초록색 힐 수치·타임라인 표시 토글·배치 데모 스캐너 포함.

### 로컬에 경쟁전 맵이 없는 경우

본 소프트웨어에는 게임 본체 파일이나 맵이 포함되어 있지 않습니다. 6s / HL 복기 중 필요한 경쟁전 맵(`.bsp`)이 로컬에 없는 경우 아래 경쟁전 맵 아카이브에서 다운로드할 수 있습니다:

- **TF2 경쟁전 맵 아카이브 (6s & HL):** [https://github.com/elo6371/tf2-comp-maps](https://github.com/elo6371/tf2-comp-maps)

다운로드한 `.bsp` 파일을 로컬 `Team Fortress 2/tf/download/maps/`(또는 `Team Fortress 2/tf/maps/`) 폴더에 넣으면 자동으로 인식됩니다.

### 빠른 시작

1. [Releases](https://github.com/elo6371/tf2-demo-player-native/releases/latest)에서 `tf2-demo-player-native-v0.1.5-win64.zip`을 다운로드해 압축을 해제합니다.
2. `tf2_demo_native.exe`를 실행하면 로컬 `Team Fortress 2/tf` 폴더를 자동으로 탐색합니다. 우측 상단(또는 작업 공간 좌측 하단) 언어 버튼으로 **한국어 / English / 中文**을 순환 전환할 수 있습니다.
3. `.dem` 파일을 창에 끌어다 놓거나 **열기(Open Demo)**로 불러와 이상 항목과 경기 통계를 확인한 뒤, **데모 재생(Play Demo)**을 눌러 3D 복기 작업 공간에 진입하세요.

### 주요 단축키 안내

| 분류 | 단축키 / 조작 | 기능 설명 |
| :--- | :--- | :--- |
| **기본 흐름** | 파일 드래그 / **데모 열기** | `.dem` 데모 빠른 분석, 이상 프레임 및 경기 통계 표시 |
| **기본 흐름** | **데모 재생** / 이상 항목 클릭 | 3D 맵 로드 및 리플레이 진입 (이상 항목 클릭 시 해당 시점 2초 전으로 이동) |
| **재생 제어** | `Space` / `P` | 재생 / 일시정지 (전체 화면 모드에서는 `Space`로 시점 전환) |
| **재생 제어** | `←` / `→` | 5초 뒤로 / 5초 앞으로 이동 |
| **재생 제어** | `Z` / `C` / `X` | 느리게 / 1× 기본 속도 복원 / 빠르게 |
| **재생 제어** | `R` | 역재생 전환 (POV 데모에서 다른 시점 관전 시 녹화자 시점으로 복귀) |
| **복기 이동** | `U` / `Shift+U` | 다음 / 이전 우버 사용 시점 2초 전으로 이동 |
| **복기 이동** | `[` / `]` (`Shift+[` / `Shift+]`) | 이전 / 다음 이상 구간 이동 (`Shift` 조합 시 라운드 이동) |
| **복기 도구** | `I` / `O` / `L` / `Shift+L` | A-B 구간 반복 시작 / 끝 설정 / 반복 켜기·끄기 / 해제 |
| **복기 도구** | `K` / `Shift+K` | 틱 북마크 추가·삭제 / 다음 북마크로 이동 |
| **관전 & 시점** | `1`–`9` / `Shift+1`–`9` | RED / BLU 1~9번 플레이어 관전 (6s·HL 대응, 우측 명단 직접 클릭 가능) |
| **관전 & 시점** | `F9` / `F10` / `Home` | 자유 비행 전환 / 플레이어 복귀 / 시점 초기화 |
| **관전 & 시점** | `W A S D` + 마우스 (자유 시점) | 자유 비행 및 시점 회전 |
| **마우스 해제** | `Alt` 길게 누르기 / `Esc` (자유 시점) | `Alt`를 누르는 동안 마우스 커서 임시 해제(떼면 복귀); 자유 시점에서 `Esc`로 시점을 고정한 채 마우스 즉시 해제 |
| **카메라 북마크** | `F1`–`F8` / `Ctrl+F1`–`F8` | 1~8번 카메라 위치 이동 / 저장 |
| **오버레이** | `Q` / `M` / `E` | 팀 외곽선(투시) / 2D 전술 미니맵 / 중계 HUD 전환 |
| **경기 통계** | `F8` | 경기 통계 패널 열기 / 닫기 (`logs.tf` 스타일) |
| **오디오 제어** | `Ctrl+M` / `Ctrl+[` / `Ctrl+]` | 음소거 / 볼륨 감소 / 볼륨 증가 |
| **창 모드** | `F11` 또는 `Alt+Enter` | 전체 화면 / 창 모드 전환 |
| **설정 & 닫기** | `Ctrl+,` / `Esc` | 설정 열기 (언어·테마·단축키) / 분석 오버레이 닫기 또는 자유 시점 마우스 해제 |

### 실행 환경 및 라이선스

- **실행 환경:** Windows 10/11 (x64), Direct3D 11 지원 GPU, 로컬 Team Fortress 2 설치 필요.
- **라이선스:** GPL-3.0-only (자세한 내용은 [LICENSE](LICENSE) 및 [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md) 참고). Valve 소스 코드나 TF2 게임 에셋은 포함되어 있지 않습니다.
