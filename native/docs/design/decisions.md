# 决策记录

本文件记录**已经定下、照做、不用再问**的技术决定。它不记录任务与排期（见
交付 `handoff/G-ARCH-TRACK.md`），不复述所有者的产品规格（见
`docs/HANDOFF-2026-11-23.md` §8，本文只做索引，见 §5），也不把未定的事写进
正文（见 §6）。本文件自 2026-11-25 起记录；每条自带日期，正文不写"最后更新"
（git 有）。

## 写法

每条固定五行：

- **结论** —— 一句，可执行；不写"应该"。
- **依据** —— 可复核的 `file:line` 或门禁读数；不写"看代码"。
- **日期** —— `YYYY-MM-DD`。
- **影响面** —— 谁必须知道，改哪一层。
- **复核** —— 命令或读数；一条决定至少要有一个能跑出来的复核方式。

一个条目只写一个决定。被推翻时不删原条目：原文末尾加「（已被 D-xx 取代，
YYYY-MM-DD）」，新条目另写——"为什么当时这么定"永远可查。

路径一律相对仓库根；不在本仓库的文件（交付包、交接帖）在路径前注明「交付」。
参考树指 `D:/TF2_Native_Worktrees/_refs/TeamFortress2/tf2_src/`。

## 1. 坐标与空间

### D-01 世界空间与模型空间都是 Z 向上

- **结论**：世界空间 +Z 向上；A1 之后骨骼模型空间也是 Z-up。任何"把
  (x,y,z) 换成 (z,x,y) 再乘一遍"的尺子都是错的——A1 前后红绿必须用同一把尺子。
- **依据**：`native/src/bsp_map.cpp:1472-1473`（首次命中 oracle 不用 side bit 也
  得到同一结论：5381 个朝上表面里 5301 个的 side-aware 方向指向天空）；
  交付 `handoff/_redact/post6b.md:17-21`（A1 之后同 tick `anim: posebones`
  显示 head z=63.479、hip z=50.259；尺子重复置换导致 A1 绿变红；修法
  `10d02e35`，accept 树同款 `39281c8f`）；交付
  `handoff/v6/rootdiag-v6/native/tools/root_diagnosis.cpp:804`（`upMode` 缺省
  `z`，注释记 2026-11-24 裁决）。
- **日期**：2026-11-24（裁决）/ 2026-11-25（A1 之后尺子规则落地）。
- **影响面**：所有 pose / 截帧尺子、upright trace、小地图投影；动尺子的人先看
  这条。
- **复核**：交付 `t108-posegate/pose-invariant-check.sh:36,563`（缺省
  `--up z`；t113-accept 同款）；同 tick `anim: posebones` 的 head/hip z 应随
  身高变化，而不是水平量。

## 2. 动画

### D-02 T62 root 锁拆除（A1 合入后生效）

- **结论**：A1 合入后，解码器不再对 `bone.parent < 0` 做特殊处理（水平位移归零、
  旋转回 bind）；root 通道按普通骨骼解出。Source 的 `CalcAnimation` 没有 root
  特例。生效条件 = A1 合入。
- **依据**：参考树 `public/bone_setup.cpp:1036-1168`（主循环只有
  `boneFlags & boneMask` 与 `pweight > 0` 两个跳过条件，没有任何 parent<0 分支）；
  `native/docs/design/source-anim-map.md` 的 root 行（split）；
  `native/docs/design/animation-delta-audit-2026-11-24.md` M-1；现状
  `native/src/animation_decoder.cpp:342-349`；交付
  `handoff/v6/rootdiag-v6/native/tools/root_diagnosis.cpp:1787-1788`（F1 的
  meaning：root RAWPOS ignored = the T62 root lock）与 `:1822-1823`（F3：root
  not identity = the root is special-cased ahead of the delta rule）；原决策与当时
  就留的保留：`docs/BATCH-G1-2026-11-14.md:132,147`。
- **日期**：原决策 2026-11-14；拆除决定 2026-11-25，生效条件 = A1 合入。
- **影响面**：动画组（执行方）；rootdiag F1/F3 的 meaning 与期望；蹲/空中姿态
  截帧；任何以"root 不动"为前提的 fixture。
- **复核**：交付 `t108-posegate/pose-invariant-check.sh:555-568` 的
  `--root-diagnose-selftest --require-product` 仍须 `ROOTDIAG-SELFTEST=PASS` +
  `PRODUCT-FIXTURE=PASS`；F1/F3 的 meaning 与期望在同一次提交里更新（rootdiag
  侧）；九职业同 tick root local Z 前后对照（审计 §6 第 2 项）。

## 3. 渲染与 UI

### D-03 外壳用 Direct2D + DirectWrite 自绘

- **结论**：工作区外壳用 Direct2D + DirectWrite 自绘，TF2 棕黑配色，字体在运行时
  从用户的 TF2 目录读、不进仓库；取代原定的 Win32 菜单方案。
- **依据**：`docs/UI-SHELL-DESIGN-2026-11-22.md:269`（"需要自绘 UI（Direct2D +
  DirectWrite），这部分取代 §1 的 Win32 菜单方案"）；
  `docs/HANDOFF-2026-11-23.md:226`（技术选型与字体来源）、`:476`（还没做的
  部分）；交付 `handoff/_redact/post6b.md:6`（D2D 接管 + 十次 resize
  `selftest checks=127 fail=0`）。
- **日期**：2026-11-22（设计定稿）/ 2026-11-23（交接确认）/ UI-01 落地。
- **影响面**：UI 组；UI 门禁的 fixture 仍固定 1280×720，产品默认窗口
  1920×1080（§8）。
- **复核**：UI probe 的 resize 自测量；三个 UI 像素门禁
  （`HUD` / `HUD-TEXT` / `MINIMAP-HUD`）。

### D-04 alpha-test 阈值取材质声明，用 0.05 档位扫描

- **结论**：cutout 阈值取材质 VMT 的 `$alphatest` 声明值
  （`METAL/METALTRUSS001` = 0.2000、`METAL/METALGRATE011A` = 0.5500），不再硬编码
  0.5；测量方法是同一 tick 强制档位扫描 0.20/0.30/0.40/0.45/0.50/0.55（步长
  0.05），判定规则"采样 alpha ≥ r 则该像素画出来"。
- **依据**：`docs/ALPHATEST-REFERENCE-2026-11-21.md:86-129`（1140 个差异像素在五
  档下全单调；默认帧与强制 0.20 档整帧相同 `2ddade35…`；强制 0.50 档与修改前
  整帧相同）。
- **日期**：2026-11-21。
- **影响面**：世界材质 pin、像素门禁的期望值。
- **复核**：材质门禁的 pin 值；同 tick 强制档位抓帧 md5。

## 4. 门禁与证据

### D-05 门禁只读：只认无条件打印的输出行，缺行 = NOT-VERIFIED

- **结论**：门禁消费的每个读数必须**无条件**打印成一行（`KEY=VALUE` 形状），
  断言只认那一行；行缺失时判 NOT-VERIFIED，既不判 PASS 也不判 FAIL；门禁不得
  改写源码做变异——变异改用运行时开关或探针注入（G-6 收口）。
- **依据**：`docs/GATE-DESIGN-TRAPS.md:34-36`（"for every reading your assertion
  consumes, print the reading unconditionally (not only on success), then assert
  on that line. If the line is absent, the assertion must say NOT-VERIFIED, not
  PASS and not FAIL."）；`docs/T93-GATE-CALIBRATION.md:5,15-26`（校准标准是
  "同一条新断言在修前二进制上仍然红"，不是"改到能过"）。
- **日期**：2026-11-15（traps 成文）/ 2026-11-15…21（T93 校准）。
- **影响面**：所有门禁作者；G-6 的改造清单。
- **复核**：任一门禁的 NOT-VERIFIED 分支；`--mutation` 在 pre 二进制上必须仍红。

## 5. 与交接 §8 对照

§8（`docs/HANDOFF-2026-11-23.md:266-277`）是所有者的产品决定，本文件不复制其
内容，只说明归属：

| §8 条目 | 归属 |
|---|---|
| 回复中文；trace / 开关 / 按键 / ini 键英文 | §8，本文件不重复 |
| 许可证 GPL-3.0-only；公开仓库只推软件本体 | §8 + 交付流程，本文件不重复 |
| 界面流程（启动小窗 → 分析 → 工作区）、按键、全屏 Esc、HUD 自动打开 | §8 为权威；外壳技术选型见 **D-03** |
| 产品默认 1920×1080；门禁固定 1280×720 | §8 为权威；影响 **D-03** 的复核 |
| 异常三类（卡顿/瞬移/急转）、医生行 Uber、m10 保持红 | §8，本文件不重复 |
| 不用 Codex、验证由所有者本机执行 | §8，本文件不重复 |

## 6. 待裁决

以下不是决定，只是已经量到、还没定方案的事；定案后升格为正式条目。

- **aim yaw 轴没有配置驱动**（审计 B-1）：`native/src/main_cli.h:108` 把
  `--aim-layer-heading` 缺省设为 `view`，`native/src/main.cpp:15458-15462`
  于是 `aimDegrees` 恒为 0；posegrid 模式又硬编码 1.0（`main.cpp:15466`），而
  `pose.aimYaw` 被钉在 0（`main.cpp:15706-15708`）。
- **`sequenceDelta` 并入通道 fallback**（审计 M-2）：
  `native/src/animation_decoder.cpp:320,339`；Source 只看通道 0x10 一位。
- **aim 网格混合方式**：本树是 4 角 bilinear（`native/src/animation_binding.cpp:777-869`），
  Source 是 3-way 重心（参考树 `public/bone_setup.cpp:1847-1927`）。
- **blend weight 契约**（审计 M-3）：`native/src/animation_binding.cpp:1181,1187,1226`
  与 `native/include/animation_binding.h:285-292` 不一致。
- **action clip 无进出场过渡**（审计 M-4）：`native/src/main.cpp:15760-15767`、
  `native/src/animation_binding.cpp:712-741`。
