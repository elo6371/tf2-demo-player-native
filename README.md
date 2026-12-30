# TF2 Demo Player Native (v0.1.7)

A standalone, Windows-native Team Fortress 2 demo (`.dem`) player built specifically for **6s (6v6) and Highlander (HL) competitive match review** — powered by C++17, Win32, Direct2D, and Direct3D 11, with **zero Source engine dependency**.

> **Official Release:** `v0.1.7` · GPL-3.0-only · No Valve source code or TF2 game assets included.

## Purpose

**TF2 Demo Player Native** is designed for players, teams, and casters who need to review **6s and Highlander (HL)** POV and SourceTV demos quickly without launching `tf2.exe`. Drop a `.dem` file to inspect match stats and anomaly frames in seconds, scrub timelines, switch viewpoints freely, and review team fights directly on your desktop.

## What's New in v0.1.7

- **In-Player Display & Quality Control Center**: Redesigned `680×524` DIP dual-column Direct2D + DirectWrite popover directly inside the workspace — adjust **Quality Preset, MSAA, Render Scale, Anisotropic Filtering, Model LOD, VSync, Hi-Res Trails, Extended Taunts, Taunt 3P Camera**, and overlay toggles on the fly (`playerSightLines` default ON, `stickyBlastRadius` default OFF).
- **Explosion Spheres & Grounded Sticky Blast Radius**: Team-colored (RED/BLU) fading explosion spheres synced to demo speed (including slow motion), plus optional translucent outer (`146 HU`) and 50% high-damage core (`73 HU`) range spheres displayed **only** for stickies resting on the ground.
- **Taunt, Viewmodel & Cosmetic Sync Fixes**:
  - Added lazy-loaded `scenes/scenes.image` (VSIF v2) taunt sequence lookup (`SceneTauntResolver`), accurate weapon hiding during taunts, and fixed 1P taunt camera lock & right-click artifacts.
  - Fixed melee/bow 1P & 3P orientation, cosmetic lag after fast-forward/seeking, and Scout Scattergun reload-lever flicker (content-exact bone/prop cache keys).
- **Playback, Timeline, Dual-Pane & Killfeed Fixes**:
  - Fixed dual-pane popout window blur & DPI rescaling (`WM_DPICHANGED`).
  - Restored missing turn-rate curve (`视角转速`) on cached quick-analysis opens (`DMAK` cache format).
  - Fixed returning from **Workspace → Launcher → Play Demo** failing to re-enter playback.
  - Fixed killfeed weapon icons disappearing after returning to Launcher and re-entering Workspace (or switching demos).
- **Demo History Management & Security Hardening**: Right-click recent demos to remove from history, move `.dem` to the Recycle Bin, or clear all history — guarded against UNC, device-prefix, and NTFS ADS paths.
- **Includes v0.1.6 Highlights**: Tactical Map drawing board (`M` + `Ctrl`), Sniper optical scope & charge bar, Medic UBER heal-target HUD, Highlights tab (Airshots / Multi-Kills / Uber Drops / Air Headshots), default 240Hz smooth playback, and ~1 GB memory / 30%–45% CPU frame-time reductions.

## Missing Competitive Maps?

No game files or maps are bundled with this software. If a demo requires a competitive map (`.bsp`) that you do not have installed locally, you can download it directly from our companion map archive:

- **Competitive Map Archive (6s & HL):** [https://github.com/elo6371/tf2-comp-maps](https://github.com/elo6371/tf2-comp-maps)

Place downloaded `.bsp` files into your local `Team Fortress 2/tf/download/maps/` (or `Team Fortress 2/tf/maps/`) directory; the player will detect them automatically.

## Quick Start

1. Download `tf2-demo-player-native-v0.1.7-win64.zip` from [Releases](https://github.com/elo6371/tf2-demo-player-native/releases/latest).
2. Extract anywhere and double-click `tf2_demo_native.exe`.
3. On first launch, it automatically locates your local `Team Fortress 2/tf` folder (or lets you select it). Click the top-right language button to cycle **English / 한국어 / 中文**.
4. Drag and drop any `.dem` file (or click **Open Demo**) to run quick analysis. Review anomalies, highlights, or **Match Stats** first, then click **Play Demo** to open the 3D workspace.

## Getting Started & Controls

| Category | Key / Action | Description |
| :--- | :--- | :--- |
| **Workflow** | Drag & Drop / **Open Demo** | Analyze a `.dem` file and show anomalies, highlights & match stats |
| **Workflow** | **Play Demo** / Click anomaly row | Load the 3D map and enter the playback workspace |
| **History** | Right-click recent demo | Remove from history, move `.dem` to Recycle Bin, or clear history |
| **Playback** | `Space` / `P` | Play / Pause (`Space` cycles camera in Fullscreen) |
| **Playback** | `←` / `→` | Seek backward / forward 5 seconds |
| **Playback** | `Z` / `C` / `X` | Slower / Reset speed (1x) / Faster (suppressed while Tactical Map is open) |
| **Playback** | `R` | Toggle reverse playback (or return to POV player) |
| **Review** | `U` / `Shift+U` | Jump to next / previous Uber deployment (2s lead-in) |
| **Review** | `J` / `Shift+J` | Jump to next kill / next death for the followed player |
| **Review** | `[` / `]` (`Shift+[` / `Shift+]`) | Previous / next anomaly (or round jump) |
| **Review** | `I` / `O` / `L` / `Shift+L` | Set A-B loop start / end / toggle loop / clear loop |
| **Review** | `K` / `Shift+K` | Toggle tick bookmark / jump to next bookmark |
| **Spectate** | `1`–`9` / `Shift+1`–`9` | Spectate RED / BLU player 1–9 (6s & HL; empty slots do nothing, or click right roster) |
| **Camera** | `F9` / `F10` / `Home` | Toggle Free Fly / Reset to player / Reset view |
| **Camera** | `W A S D` + Mouse (Free Cam) | Fly and look around in Free Camera |
| **Camera** | Hold `Alt` / `Esc` (Free Cam) | Hold `Alt` to temporarily release the mouse cursor; press `Esc` in Free Cam to unlock while keeping the view fixed |
| **Camera** | `F1`–`F8` / `Ctrl+F1`–`F8` | Jump to / save camera bookmark slots 1–8 |
| **Overlays** | `Q` / `M` / `E` | Toggle X-Ray outlines / Tactical Map / Broadcast HUD |
| **Tactical Map** | `Ctrl` + Drag / `1`–`4` / `B` / `Z` / `C` / Wheel | Draw, switch color/size, undo, clear, and zoom on the map overview (`0` resets) |
| **Panels** | `F8` / **Display** button | Open / close Match Stats (`logs.tf` style) or the Display & Quality panel |
| **Audio** | `Ctrl+M` / `Ctrl+[` / `Ctrl+]` | Mute / Volume down / Volume up |
| **Window** | `F11` or `Alt+Enter` | Toggle Fullscreen |
| **Settings** | `Ctrl+,` / `Esc` | Open Settings (language, theme, shortcuts, taunts) / Close overlay or release Free Cam cursor |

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

## 中文介绍（v0.1.7）

**TF2 Demo Player Native** 是一款基于 C++17、Win32、Direct2D 和 Direct3D 11 开发的 Windows 原生《军团要塞 2》录像（`.dem`）播放器，**核心用途是为 6s（6v6）与 Highlander（HL）竞技比赛提供高效复盘工具**，无需启动游戏客户端或依赖 Source 引擎。

### v0.1.7 核心更新亮点

- **播放器内「显示与画质控制」中心**：全新 `680×524` DIP 双栏 Direct2D + DirectWrite 浮窗，播放时可直接调整 **画质预设、MSAA 抗锯齿、渲染缩放、各向异性过滤、模型细节 (LOD)、垂直同步、高精度轨迹、扩展嘲讽、嘲讽自动第三人称** 及各类叠加层（默认开启玩家视线方向线，默认关闭粘弹爆炸范围）。
- **爆炸效果与地面粘弹爆炸范围**：红/蓝队渐变消失爆炸小球（随播放倍速和慢放同步衰减），可选显示仅针对**落地粘弹**的半透明范围球（外圈 `146 HU` + 50% 高伤核心 `73 HU`）。
- **嘲讽、武器视角与饰品同步修复**：
  - 通过 `scenes/scenes.image`（VSIF v2）按需解析真实嘲讽序列（`SceneTauntResolver`），修正嘲讽时武器隐藏逻辑与第一人称嘲讽锁定/右键异常。
  - 修复全兵种近战/弓箭第一与第三人称方向错误、快进后饰品模型滞后，以及 Scout 主武器换弹枪栓闪烁（内容精确键缓存）。
- **双窗格、时间轴、返回重进与击杀图标修复**：
  - 修复双窗格副窗口偶发模糊，补齐 `ResizeBuffers` 恢复与 `WM_DPICHANGED` 处理。
  - 修复缓存打开录像后缺失「视角转速」曲线（缓存升级为 `DMAK`）。
  - 修复「工作区 → 返回播放器 → 播放 Demo」无法重新进入播放的问题。
  - 修复返回播放器重进工作区或切换录像后击杀条武器图标消失的问题。
- **历史记录管理与安全加固**：支持右键从历史移除、将本地 `.dem` 移入回收站或清空历史记录，并严格拦截 UNC、设备路径与 NTFS ADS 风险路径。
- **包含 v0.1.6 全部能力**：战术地图画板（`M` + `Ctrl`）、狙击开镜光学滤镜与蓄力条、医生 UBER 治疗目标 HUD、精彩时刻标签页（空爆/多杀/Uber Drop/空中爆头）、默认 240Hz 平滑渲染及约 1 GB 内存下降与 30%–45% 稳态帧耗时优化。

### 缺少地图怎么办？

本软件不包含任何游戏本体文件或地图。如果复盘 6s / HL 录像时提示缺少对应版本的地图（`.bsp`），可以直接从配套竞技地图仓库下载：

- **TF2 竞技地图仓库（6s & HL）：** [https://github.com/elo6371/tf2-comp-maps](https://github.com/elo6371/tf2-comp-maps)

下载对应的 `.bsp` 文件后，放入本地 `Team Fortress 2/tf/download/maps/`（或 `Team Fortress 2/tf/maps/`）目录即可自动识别。

### 快速使用

1. 前往 [Releases](https://github.com/elo6371/tf2-demo-player-native/releases/latest) 下载 `tf2-demo-player-native-v0.1.7-win64.zip` 并解压。
2. 双击 `tf2_demo_native.exe`，程序会自动定位本机 `Team Fortress 2/tf` 目录（支持 中文 / English / 한국어 三语循环切换）。
3. 拖入或点击 **打开 Demo（Open Demo）** 即可快速分析异常帧、精彩时刻与对局数据；确认后点击 **播放 Demo（Play Demo）** 进入 3D 复盘工作区。

### 入门操作速查表

| 分类 | 按键 / 操作 | 功能说明 |
| :--- | :--- | :--- |
| **基本流程** | 拖入文件 / 点击 **打开 Demo** | 快速分析 `.dem` 录像，展示异常帧、精彩时刻与对局数据 |
| **基本流程** | 点击 **播放 Demo** / 点击异常行 | 加载 3D 地图并进入回放工作区（点异常行自动跳转） |
| **历史记录** | 右键最近录像条目 | 从历史移除、将 `.dem` 移入回收站或清空历史记录 |
| **播放控制** | `Space` / `P` | 播放 / 暂停（全屏模式下 `Space` 切换视角） |
| **播放控制** | `←` / `→` | 快退 / 快进 5 秒 |
| **播放控制** | `Z` / `C` / `X` | 减速 / 恢复 1x 常速 / 加速（战术地图开启时不误触） |
| **播放控制** | `R` | 切换倒放（POV 录像脱离主视角时按 `R` 回到主视角） |
| **复盘跳转** | `U` / `Shift+U` | 跳到下一次 / 上一次 Uber 释放前 2 秒 |
| **复盘跳转** | `J` / `Shift+J` | 跳到当前跟随玩家的下一次击杀 / 下一次阵亡 |
| **复盘跳转** | `[` / `]`（`Shift+[` / `Shift+]`） | 上一条 / 下一条异常（或切换回合） |
| **复盘跳转** | `I` / `O` / `L` / `Shift+L` | 设 A-B 循环起点 / 终点 / 开关循环 / 清除循环 |
| **复盘跳转** | `K` / `Shift+K` | 添加或移除时间书签 / 跳到下一个书签 |
| **视角与观战** | `1`–`9` / `Shift+1`–`9` | 观战 RED / BLU 1–9 号位玩家（适配 6s 与 HL；也可直接点右侧名单） |
| **视角与观战** | `F9` / `F10` / `Home` | 切换自由飞行 / 回到跟随玩家 / 重置视角 |
| **视角与观战** | `W A S D` + 鼠标（自由视角） | 自由飞行与转向 |
| **视角与观战** | 按住 `Alt` / `Esc`（自由视角） | 按住 `Alt` 临时切出鼠标指针；自由视角下按 `Esc` 释放鼠标并固定视角 |
| **视角与观战** | `F1`–`F8` / `Ctrl+F1`–`F8` | 跳转 / 保存 1–8 号镜头机位书签 |
| **叠加显示** | `Q` / `M` / `E` | 开关人物透视描边 / 2D 战术地图 / 转播 HUD |
| **战术地图** | `Ctrl` + 拖动 / `1`–`4` / `B` / `Z` / `C` / 滚轮 | 画线、切颜色/笔粗、撤销、清空、围绕鼠标缩放（`0` 复位） |
| **数据与画质** | `F8` / 顶栏 **显示** 按钮 | 打开/关闭对局数据面板（仿 `logs.tf`）或「显示与画质控制」浮窗 |
| **音频控制** | `Ctrl+M` / `Ctrl+[` / `Ctrl+]` | 静音 / 降低音量 / 提高音量 |
| **窗口模式** | `F11` 或 `Alt+Enter` | 切换全屏 / 窗口模式 |
| **设置与关闭** | `Ctrl+,` / `Esc` | 打开设置（语言、主题、快捷键、嘲讽）/ 关闭弹窗或释放自由视角鼠标 |

### 运行要求与协议

- **运行环境：** Windows 10/11 (x64)、支持 Direct3D 11 的显卡，以及本机已安装的《军团要塞 2》。
- **开源协议：** GPL-3.0-only（详见 [LICENSE](LICENSE) 与 [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)），不含任何 Valve 源码或游戏资产。

---

## 한국어 안내 (v0.1.7)

**TF2 Demo Player Native**는 C++17, Win32, Direct2D, Direct3D 11 기반으로 제작된 **《팀 포트리스 2(Team Fortress 2)》 6s / 하이랜더(HL) 경쟁전 복기 전용 Windows 네이티브 데모(`.dem`) 플레이어**입니다. `tf2.exe`를 실행하거나 Source 엔진에 의존하지 않고 독립 실행됩니다.

### v0.1.7 주요 업데이트

- **플레이어 내 「표시 및 화질 제어」 센터**: 작업 공간에서 바로 여는 `680×524` DIP 2단 Direct2D + DirectWrite 패널 — **화질 프리셋, MSAA, 렌더 스케일, 이방성 필터링, 모델 LOD, 수직 동기화, 고정밀 궤적, 확장 도발, 도발 3인칭 시점** 및 오버레이 옵션을 즉시 조정(`playerSightLines` 기본 ON, `stickyBlastRadius` 기본 OFF).
- **폭발 구체 & 바닥 점착 폭탄 폭발 범위**: 재생 속도(슬로모션 포함)에 맞춰 페이드되는 RED/BLU 폭발 구체와, 바닥에 놓인 점착 폭탄에만 표시되는 반투명 범위(`146 HU` 외곽 / `73 HU` 고피해 코어) 옵션 추가.
- **도발, 뷰모델 및 장식 동기화 수정**: `scenes/scenes.image` 기반 도발 시퀀스 해석(`SceneTauntResolver`), 도발 중 무기 숨김 및 1인칭 시점 버그 수정, 근접/활 1·3인칭 방향 수정, 빨리감기 후 장식 지연 및 스카웃 스캐터건 장전 레버 깜빡임 해결.
- **듀얼 창, 타임라인, 재진입 및 킬피드 아이콘 수정**: 보조 창 흐림 및 `WM_DPICHANGED` 수정, 캐시 열기 시 시선 회전 속도(`视角转速`) 곡선 복구(`DMAK`), 런처 복귀 후 **데모 재생** 재진입 수정, 재진입·데모 전환 시 킬피드 무기 아이콘 누락 수정.
- **기록 관리 및 보안 강화**: 최근 데모 우클릭으로 기록 삭제, 휴지통 이동, 전체 비우기 지원(UNC/장치 경로/NTFS ADS 차단).
- **v0.1.6 핵심 기능 포함**: 전술 맵 화판(`M` + `Ctrl`), 스나이퍼 광학 스코프 및 차지 바, 메딕 우버 치료 대상 HUD, 하이라이트 탭, 기본 240Hz 재생 및 약 1 GB 메모리 절감 / 30%–45% CPU 프레임 최적화.

### 로컬에 경쟁전 맵이 없는 경우

본 소프트웨어에는 게임 본체 파일이나 맵이 포함되어 있지 않습니다. 6s / HL 복기 중 필요한 경쟁전 맵(`.bsp`)이 로컬에 없는 경우 아래 경쟁전 맵 아카이브에서 다운로드할 수 있습니다:

- **TF2 경쟁전 맵 아카이브 (6s & HL):** [https://github.com/elo6371/tf2-comp-maps](https://github.com/elo6371/tf2-comp-maps)

다운로드한 `.bsp` 파일을 로컬 `Team Fortress 2/tf/download/maps/`(또는 `Team Fortress 2/tf/maps/`) 폴더에 넣으면 자동으로 인식됩니다.

### 빠른 시작

1. [Releases](https://github.com/elo6371/tf2-demo-player-native/releases/latest)에서 `tf2-demo-player-native-v0.1.7-win64.zip`을 다운로드해 압축을 해제합니다.
2. `tf2_demo_native.exe`를 실행하면 로컬 `Team Fortress 2/tf` 폴더를 자동으로 탐색합니다. 우측 상단(또는 작업 공간 좌측 하단) 언어 버튼으로 **한국어 / English / 中文**을 순환 전환할 수 있습니다.
3. `.dem` 파일을 끌어다 놓거나 **데모 열기(Open Demo)**로 분석한 뒤, **데모 재생(Play Demo)**을 눌러 3D 복기 작업 공간에 진입하세요.

### 주요 단축키 안내

| 분류 | 단축키 / 조작 | 기능 설명 |
| :--- | :--- | :--- |
| **기본 흐름** | 파일 드래그 / **데모 열기** | `.dem` 데모 빠른 분석, 이상 프레임·하이라이트·경기 통계 표시 |
| **기본 흐름** | **데모 재생** / 이상 항목 클릭 | 3D 맵 로드 및 리플레이 진입 |
| **기록 관리** | 최근 데모 우클릭 | 기록에서 제거, 휴지통으로 이동, 기록 전체 비우기 |
| **재생 제어** | `Space` / `P` | 재생 / 일시정지 (전체 화면 모드에서는 `Space`로 시점 전환) |
| **재생 제어** | `←` / `→` | 5초 뒤로 / 5초 앞으로 이동 |
| **재생 제어** | `Z` / `C` / `X` | 느리게 / 1× 기본 속도 / 빠르게 (전술 맵 열림 시 오작동 방지) |
| **재생 제어** | `R` | 역재생 전환 (POV 데모에서 녹화자 시점으로 복귀) |
| **복기 이동** | `U` / `Shift+U` | 다음 / 이전 우버 사용 시점 2초 전 이동 |
| **복기 이동** | `J` / `Shift+J` | 다음 킬 / 다음 데스 이동 |
| **복기 이동** | `[` / `]` (`Shift+[` / `Shift+]`) | 이전 / 다음 이상 구간 (`Shift` 조합 시 라운드 이동) |
| **복기 도구** | `I` / `O` / `L` / `Shift+L` | A-B 구간 반복 시작 / 끝 / 켜기·끄기 / 해제 |
| **복기 도구** | `K` / `Shift+K` | 틱 북마크 추가·삭제 / 다음 북마크 이동 |
| **관전 & 시점** | `1`–`9` / `Shift+1`–`9` | RED / BLU 1~9번 플레이어 관전 (우측 명단 직접 클릭 가능) |
| **관전 & 시점** | `F9` / `F10` / `Home` | 자유 비행 전환 / 플레이어 복귀 / 시점 초기화 |
| **관전 & 시점** | `W A S D` + 마우스 (자유 시점) | 자유 비행 및 시점 회전 |
| **마우스 해제** | `Alt` 길게 누르기 / `Esc` (자유 시점) | `Alt` 임시 해제 / `Esc`로 시점 고정 후 마우스 해제 |
| **카메라 북마크** | `F1`–`F8` / `Ctrl+F1`–`F8` | 1~8번 카메라 위치 이동 / 저장 |
| **오버레이** | `Q` / `M` / `E` | 팀 외곽선(투시) / 전술 맵 / 중계 HUD 전환 |
| **전술 맵** | `Ctrl` + 드래그 / `1`–`4` / `B` / `Z` / `C` / 휠 | 그리기, 색상·굵기, 실행 취소, 지우기, 확대·축소 (`0` 초기화) |
| **패널** | `F8` / **표시** 버튼 | 경기 통계 패널 (`logs.tf` 스타일) / 표시 및 화질 제어 패널 |
| **오디오 제어** | `Ctrl+M` / `Ctrl+[` / `Ctrl+]` | 음소거 / 볼륨 감소 / 볼륨 증가 |
| **창 모드** | `F11` 또는 `Alt+Enter` | 전체 화면 / 창 모드 전환 |
| **설정 & 닫기** | `Ctrl+,` / `Esc` | 설정 열기 (언어·테마·단축키·도발) / 오버레이 닫기 |

### 실행 환경 및 라이선스

- **실행 환경:** Windows 10/11 (x64), Direct3D 11 지원 GPU, 로컬 Team Fortress 2 설치 필요.
- **라이선스:** GPL-3.0-only (자세한 내용은 [LICENSE](LICENSE) 및 [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md) 참고). Valve 소스 코드나 TF2 게임 에셋은 포함되어 있지 않습니다.
