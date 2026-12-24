# CA-04 / CA-05 / FP-6 第一人称数学模块与渲染管线核查笔记（2026-11-27，t121 版）

- **工作树**：`D:/TF2_Native_Worktrees/t121-viewmodel-bob`（`task/viewmodel-bob`，HEAD `82c0d390`）；`native/src/main.cpp` **0 改动**
- **设计依据**：`D:/TF2_Native_Delivery/handoff/2026-11-26/CA04-05-FP6-DESIGN.md`
- **本版（t121）相对 t108 初稿的更新**：① 模块已注册进 CMake 构建图（初稿只有源码，没有任何 target 编译它）；② `[S]` 行号按 t121 工作树实读重校，初稿引用的 t108 行号已失效；③ 渲染器行号按 t121 重读（初稿是 t108 的编号）。

---

## 1. 交付文件与注册位置

| 文件 | 用途 | 构建图里的位置 |
|---|---|---|
| `native/include/viewmodel_bob.h` | CA-04 FOV 转换与迁移、FP-6 Bob/Lag 状态、确定性 tick 快进接口 | 只被下两项包含，不单独占 target |
| `native/src/viewmodel_bob.cpp` | Source 等价实现（`CalcViewModelBobHelper` / `AddViewModelBobHelper` / `CalcViewModelLag` / `AngleVectors`） | `tf2_core` 成员：`native/cmake/tf2-libraries.cmake:86-95`（登记行 `:95`） |
| `native/tools/viewmodel_bob_test.cpp` | 独立单元测试（34 项 check） | `viewmodel_bob_probe`：`native/cmake/tf2-probes-viewmodel.cmake:100-105`；`/W4 /WX` 由 `native/CMakeLists.txt:99-113` 的 `TF2_WX_DEFAULT_TARGETS` 给出 |

为什么进 `tf2_core` 而不是给自己开一个库：产品（`native/src/native_renderer_viewmodel.cpp` 拿到接线后）与探针必须跑**同一份** FOV 转换，否则 54° 会变成两个互相独立、日后各自漂移的数字；放进 `tf2_core` 同时让它落在该库既有的 `/W4 /WX` 集合里（`native/cmake/tf2-libraries.cmake:141`）。模块是纯函数：不碰 D3D、不碰文件、不读墙钟（时间由调用方以 demo tick 传入），所以不需要设备就能断言。

`viewmodel_bob.cpp` 现在**没有任何消费者**（`main.cpp` 归 F，接线任务未做）：静态库的未被引用成员不会进 exe，但"字节不变"这句话要由 D-82 的一次性树编译来证，不在本笔记里下结论。

---

## 2. `[S]` 对照依据与行号核验（以本次实读为准）

`[S]` = `D:/TF2_Native_Worktrees/_refs/TeamFortress2/tf2_src`

| 项 | `[S]` 源码 | 实现落点 | 核对结论 |
|---|---|---|---|
| Demo VM FOV 默认 54 | `game/client/tf/clientmode_tf.cpp:622`（ConVar `viewmodel_fov_demo` = "54"）、`:626-627`（`IsPlayingDemo()` 分支）；`:629` 是非 demo 分支 | `viewmodel_bob.h:13` `kDemoViewModelFov43` | 任务书给的 `622-627` 正确；初稿写 `621-630` 也覆盖同一段，本次统一为 `622,626-627` |
| 4:3 基准水平 FOV → 垂直角 | `game/client/view.cpp:1127`（`aspectRatio = GetScreenAspectRatio() * 0.75f`）、`:1136`（`viewEye.fovViewmodel = ScaleFOVByWidthRatio(...)`）；缩放定义 `view.cpp:1000-1007` | `viewmodel_bob.h:30` / `viewmodel_bob.cpp:55`，复用 `world_fov.h:11-17` | 任务书给的 `:1136` 正确。语义要点：`:1136` 用的是**未受限**的 `aspectRatio`（`:1132` 的 1.85 上限只作用于主视角 `:1135`），而 `ScaleFOVByWidthRatio` 是把 `tan(fov/2)` 乘上该比例 —— **只放大水平角，垂直角恒等于 4:3 下的值**。所以 54 恒等于 41.82812° 垂直（精确值 41.82812169855287，float32 计算得 41.828117；探针钉在 1e-3），转换只做一次、不随窗口宽高比再乘一遍 |
| `cl_bobcycle=0.8` / `cl_bobup=0.5` | `game/shared/tf/tf_weaponbase.cpp:4270-4271` | `viewmodel_bob.h:45-50` | 对上 |
| 除零钳制 | `tf_weaponbase.cpp:4285-4294` | `viewmodel_bob.cpp:98-115` 区段 | 对上（源码 <0 才钳，实现按 <=0 钳，等价） |
| speed 斜坡与 `bob_offset` | `tf_weaponbase.cpp:4298`（frametime 为 0 早退）、`:4305-4319` | `viewmodel_bob.cpp:98` | 对上（`dt*320` 先钳、再 ±320、`RemapVal(speed,0,320,0,1)`、`bobTime += dt*bob_offset`） |
| bob 波形 | `tf_weaponbase.cpp:4323-4338`（vertical）、`:4341-4355`（lateral） | `viewmodel_bob.cpp:29` `computeBobWave` | 对上（两段 `M_PI` 映射、`speed*0.005f`、`*0.3+*0.7*sin`、`clamp(-7,4)`；只有周期不同：vertical 用 `flBobCycle`，lateral 用 `flBobCycle*2`） |
| bob 应用 | `tf_weaponbase.cpp:4364-4385`（`:4374` 前向 VectorMA 0.4、`:4377` z 0.1、`:4380-4382` ROLL 0.5 / PITCH -0.4 / YAW -0.3、`:4384` 右向 VectorMA 0.2） | `viewmodel_bob.cpp:137` | 对上 |
| bob/lag 的调用顺序 | `game/shared/baseviewmodel_shared.cpp:402`（武器的 `AddViewmodelBob`）、`:409`（`AddViewModelBob`）、`:413`（`CalcViewModelLag`）；基类虚函数定义 `:467` | `viewmodel_bob.h:45-51,104-108` | **与任务书有出入**：任务书写的 `404-413` 里 `:404` 是 `#if defined(CSTRIKE_DLL)` 分支内的 lag 调用，TF 走的是 `:413`；`:467` 是 `CBaseViewModel::CalcViewModelLag`，TF 的覆盖在 `tf_viewmodel.cpp:85`。本模块按 TF 路径引用 `:402/:409/:413/:467` |
| `cl_wpn_sway_interp` 默认 0.0 / `sway_scale` 5.0 | `game/shared/tf/tf_viewmodel.cpp:65-66` | `viewmodel_bob.h:104-108` | 对上（`:64` 注释说明 0.0 是"暂时关掉，因为有 timing bug"→ 实现把 0.0 当真正的关，不做零幅 lag） |
| lag 摆位 | `tf_viewmodel.cpp:93-96`（<=0 早退）、`:103-107`（记历史并插值回退）、`:111-113`（`-angleDiff` 的前向）、`:116-117`（`*= cl_wpn_sway_scale` 后 `origin += forward*x + right*-y + up*z`） | `viewmodel_bob.cpp:163` | **与任务书有出入**：任务书写的 `72-116` 在该文件里横跨两个函数 —— `:72-83` `CTFViewModel::AddViewModelBob`（只给副手模型 `ViewModelIndex()==1` 加 bob）与 `:85-119` `CTFViewModel::CalcViewModelLag`（本模块实现的回摆）。注释按实际拆成两段引用 |
| `AngleVectors` 符号约定 | `mathlib/mathlib_base.cpp:919-959`（函数入口 919，公式 934-958） | `viewmodel_bob.cpp:65` | 对上（`right.x = -sr*sp*cy + -cr*-sy` 等，实现保留同一写法） |

### 2.1 与 `clampViewModelFov` 的一致性

`native/include/native_renderer.h:46-48` 把 ViewModel FOV 钳在 `[40, 120]`；`viewmodel_bob.h:34` `migrateViewModelFovToDemoDefault` 只把 80/90 迁到 54、其余原样返回，两者 40..120 的往返口径一致（迁移不会把合法用户值推出钳制区间）。

---

## 3. `native_renderer_viewmodel.cpp` 现状核查（t121 行号，CA-04 / CA-05）

1. **CA-04：水平角被当作垂直角直传投影**
   - Arms pass `:647-648`、Weapon body pass `:971-972` 都把 `viewModelState_.fov` / `viewModelWeaponState_.fov` 直接 `XMConvertToRadians` 后交给 `XMMatrixPerspectiveFovLH`；这两个值在 `:460-463` / `:1083-1086` 只过了一道 `clampViewModelFov`（`[40,120]`，`include/native_renderer.h:46-48`），没有任何"4:3 水平 → 垂直"的转换。
   - **接线契约**：两处改为先 `resolveViewModelVerticalFov(fov43, verticalDeg)`，再把 `verticalDeg` 传进 `XMMatrixPerspectiveFovLH`。
2. **CA-05：自定构图代替真实摆位**
   - `:566-567` `distance = radius * 2.2f`；`:581-582` `kViewModelFramingNdcX = 0.40f` / `NdcY = -0.62f`；`:587` `framingTanHalfFov`；`:592-594` 反解出 camera-space 的 `rightOffset`/`downOffset`，再在 `:595-602` 把网格中心搬到 `eye + forward*distance + 偏移`。这套构图掩盖了"眼睛 + bob + lag"的真实摆放。
   - **接线契约**：先把 bob/lag 应用到 eye-origin 得到 ViewModel 原点，再用它替换构图偏移；武器 pass 继续沿骨骼链（`:964-974` 的世界矩阵与 `viewModelArmsWorld_`）。
3. **Depth / Stencil 与 Near/Far**
   - Arms pass `:720-727` 在绘制前 `ClearDepthStencilView(depthStencilView_.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0)` 并按 U4 计数 `++paneDepthClears_`；整个文件里这是**唯一**的 `ClearDepthStencilView`，即 weapon body pass 不再清第二次，两段共享同一深度关系（武器不会抹掉手臂）。
   - near/far：arms `:645-646` `nearPlane = max(radius*0.05f, 0.01f)`、`farPlane = distance + radius*4.0f`；weapon `:969-970` 同式。改成 `eye-origin` 摆位后模型原点贴近眼睛，需换成固定小近平面（如 0.5~1.0）与足够远的远平面（如 4096），否则近裁剪切掉模型近端；`:720` 的单次清深度要保留，防止手臂穿墙。

---

## 4. 边界与未做

- 本笔记对应的改动**未编译、未运行**（task-3 只做注册与文档；34/34 是注册前的自测结论，需在 D-82 一次性树编译里复现）。
- 未提交：提交材料（`git status`、`git diff --stat`、建议提交信息、C 审 `[S]` 表）在 `D:/TF2_Native_Delivery/handoff/2026-11-27/D-VMBOB-CMAKE-2230.md`。
- `main.cpp` 的接线（调用 `resolveViewModelVerticalFov`、把 bob/lag 挂到 eye-origin）仍属 CA-04/CA-05 接线任务，归 F；本模块只提供纯函数。
