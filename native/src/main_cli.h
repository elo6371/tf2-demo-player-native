#pragma once

// G1 Phase B Round 1 (B1): table-driven CLI dispatch skeleton for C2.
// Migrates parseFeatureArgument (main.cpp:3665-3864, 32 flags) and
// claimValueLessSwitch (main.cpp:312-331, 3 flags) with zero behavior change.
// Header-only in B1 to keep the patch within 2 files and avoid CMake churn.

#include "animation_binding.h"
#include "audio_player.h"
#include "minimap.h"
#include "native_renderer.h"
#include "settings_store.h"

#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <windows.h>

namespace tf2::native::main_internal {

enum class FlagArity : std::uint8_t {
  Zero,
  One,
};

struct CliParseEnv {
  PersistentSettings& persistent;
  bool& logsOpenAtStartup;
  std::string& logsUrl;
  std::string& logsUrl2;
  int& logsWidth;
  std::string& logsUserData;
  std::string& logsScript;
  int& logsPumpMs;
  bool& logsMeasureFrames;
  bool& logsArgumentRejected;
  double& playbackSpeed;
  bool& playbackSpeedRejected;
  bool& outlineRequested;
  bool& outlineGiven;
  OverlayDepthMode& outlineDepthMode;
  bool& outlineDepthGiven;
  bool& outlineArgumentRejected;
  bool& outlineVertexExtent;
  std::filesystem::path& cameraScriptPath;
  bool& cameraScriptRejected;
  std::filesystem::path& hudRoot;
  std::string& hudLayout;
  int& hudScale;
  bool& hudScaleGiven;
  bool& hudConfigRequested;
  bool& hudArgumentRejected;
  bool& hudOnGiven;
  bool& hudOn;
  bool& hudOffCli;
  bool& hudLiveCli;
  bool& hudMinimapCli;
  bool& hudBroadcastCli;
  bool& hudResetRequested;
  bool& hudApplyRequested;
  bool& hudTextTest;
  bool& entityTintMutation;
  bool& worldTileFillTrace;
  bool& entityBindPoseMutation;
  bool& playerAnimationEnabled;
  AnimationBlendMode& animationBlendMode;
  bool& animationBlendModeSpecified;
  bool& animationBlendArgumentRejected;
  std::string (*narrowAscii)(const wchar_t*);
};

using FlagHandler = bool (*)(CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i);

// 2026-11-22 (docs/WORKPLAN-2026-11-22.md P3): switches whose state main.cpp
// reads after parsing. They live here, as inline variables beside the rows that
// set them, because CliParseEnv is a list of references into main()'s locals and
// these have no local to point at. Every one defaults to "off", which is the
// byte-identical run.
//
// --first-person on|off: open the first-person pass (arms + weapon body, drawn
// from the ViewModel entity's own model) and apply its animation, without the
// placeholder --viewmodel path; the pass is held back on frames whose camera is
// not standing inside a player (third person, free look, --debug-camera).
inline bool g_cliFirstPerson = true;
inline bool g_cliFirstPersonGiven = false;
inline bool g_cliExplicitViewModel = false;
// A3b (2026-11-23, docs/UI-SHELL-DESIGN-2026-11-22.md section 9 line 238):
// --hud-timeline-focus <index> opens the per-tick row on one exception before the first
// frame. A gate has no pointer to click with, so this is how the row gets photographed;
// the interactive doors are PgUp/PgDn and a click on a cell.
inline int g_cliHudTimelineFocus = -1;
// A4 (section 9.2 items 1 and 3): --hud-timeline-entity <id> pins the player the presence
// bar and the turn-rate curve describe, so a gate can photograph one player's layers
// without driving the spectator. Negative (the default) follows whatever the camera
// actually follows, which is the product's own behaviour.
inline int g_cliHudTimelineEntity = -1;
// A5 (section 9.2, 逐条复查): --hud-review <index> opens the review PARKED on one item
// before the first frame, without touching the transport. A gate has no keyboard to press
// F12 with, and a capture that has to be pixel-compared against a control must not let the
// review move the clock -- which is why this is openAt() and not start().
inline int g_cliHudReview = -1;
// --aim-layer-heading view|velocity: what the legacy blend's aim-layer weight is
// measured against. The body is drawn at view yaw, so `view` is the consistent
// default and keeps velocity direction from adding a false torso twist. `velocity`
// remains an explicit compatibility mode for A/B checks.
inline bool g_cliAimHeadingView = true;
// A11: draw a player body at its FEET yaw (the Source render yaw) instead of
// the eye yaw, and let the body_yaw pose parameter carry the eye-feet offset.
// Off by default keeps every existing frame pin byte-identical; on is the A11
// reading and needs --animation-blend posegrid to reach the pose grid.
inline bool g_cliFootOrientation = true;
// A12: feed the demo's CTEPlayerAnimEvent values through the pure gesture
// slot state machine (attack/reload/grenade/jump/custom/flinch) and let the
// top active slot drive the action layer. Default on per the 2026-12-02 17:48
// owner override; --gesture-layer off keeps the pre-flip picture.
inline bool g_cliGestureLayer = true;
// A16 (2026-12-02 owner ruling): draw the wearables (hats, badges, campaign
// items) a player body is dressed with. ON by default -- the owner asked for a
// toggle, not for the feature to be hidden. `--cosmetics off` is the opt-out
// and keeps the pre-A16 picture (the switch this tree carried before this task
// defaulted off, so its OFF captures are the existing pins); `--cosmetics on`
// is an alias of the historical `basic`. The settings file's `cosmetics` key
// (default true) supplies the startup value when no switch is passed.
inline bool g_cliCosmetics = true;
inline bool g_cliHalloweenCosmetics = true;
// A13: play weapon switch holster/deploy animation on m_hWeapon change using
// sequence frameCount/fps from AnimationBinding::anims; --switch-animation off
// keeps findViewModelAnimationInput's direct sequence/cycle path.
inline bool g_cliSwitchAnimation = true;
// A8: feed the pose grid Source's movement rule instead of the historic
// circular scaling. On, move_x/move_y are the 9-way box-edge parameters
// ([S] multiplayer_animstate.cpp:1516-1599) and an interior 2x2 lookup uses the
// 3-way triangle ([S] public/bone_setup.cpp:1845-1922). Off (the default) keeps
// the old circular parameters and the four-corner bilinear blend, so every pin
// stays byte-identical. Only has an effect with --animation-blend posegrid.
inline bool g_cliMoveBlendSource = false;
inline std::filesystem::path g_cliAuditMapsDir;
inline bool g_cliAuditMapsDirRejected = false;
inline bool g_cliMoveBlendGiven = false;
// A15: hitscan bullet tracer toggle (default on). Recorded here as well as on
// env.persistent.render so a `--quality` preset earlier or later on argv can
// be overridden cleanly via main.cpp's flag-applied cluster.
inline bool g_cliBulletTracerGiven = false;
inline bool g_cliBulletTracer = true;
// P4 (2026-11-22) --gameplay-fx on|off: heal beams, flamethrower flames and
// airblast, Ubercharge / Kritzkrieg / Quick-Fix / Vaccinator looks on bodies and
// in first person, all read from the recording's entity state
// (gameplay_effects.h). Off (the default) submits nothing and leaves every frame
// byte-identical.
// --gameplay-fx-parts beam,flame,kritz,uber,fp,cloak: which of them (default: all).
// --gameplay-fx-uber-source medigun|cond|both: where "ubered" comes from
// (default medigun -- the condition-bit numbering is an assumption until
// demo_open_probe --scan --fx-census confirms it on a recording).
constexpr unsigned kGameplayFxPartBeam = 1u;
constexpr unsigned kGameplayFxPartFlame = 2u;
constexpr unsigned kGameplayFxPartKritz = 4u;
constexpr unsigned kGameplayFxPartUber = 8u;
constexpr unsigned kGameplayFxPartFirstPerson = 16u;
constexpr unsigned kGameplayFxPartCloak = 32u;
constexpr unsigned kGameplayFxPartAll = 63u;
inline bool g_cliGameplayFx = true;
inline unsigned g_cliGameplayFxParts = kGameplayFxPartAll;
inline int g_cliGameplayFxUberSource = 0;
// CA-02c (task-24): single-point entity interpolation. Off by default; when on,
// the product retains the entity transform rows, builds the bracket index and
// writes ONE interpolated pose per entity per scene tick before any consumer.
// --entity-interp-trace prints the bracket it used. Off is structural: no
// retention, no index, no property reads or writes.
inline bool g_cliEntityInterp = false;
inline bool g_cliEntityInterpSpecified = false;
inline bool g_cliEntityInterpTrace = false;
// Explicit opt-in switches (identical in interactive & headless modes) kept off
// by default until item-by-item A/B acceptance approves pixel baseline updates.
inline bool g_cliProjectileModels = false;
inline bool g_cliProjectileModelsGiven = false;
inline bool g_cliDeathVisibility = false;
inline bool g_cliDeathVisibilityGiven = false;
inline bool g_cliHideRagdolls = false;
inline bool g_cliHideRagdollsGiven = false;
inline bool g_cliViewModelOffhand = true;

inline bool parseOnOffCliFlag(const char* name, bool& target, LPWSTR* arguments,
    int argumentCount, int& i) {
  if (i + 1 >= argumentCount) return false;
  const std::wstring value = arguments[i + 1];
  if (value == L"on" || value == L"off") {
    target = (value == L"on");
    ++i;
    return true;
  }
  std::fprintf(stderr, "%s: expected on or off\n", name);
  std::fflush(stderr);
  return false;
}
// S1 (2026-11-23) --fullscreen on|off: start in borderless fullscreen (Alt+Enter
// and Esc toggle it at run time). Refused, with a trace line, under --window-size.
// --fullscreen-selftest N (1..100): N enter/exit cycles before the first frame,
// each checked against the monitor rect and the original rect/style; one
// "window: fullscreen-selftest ... status=" line. The window ends where it began,
// so a capture taken after it must equal one taken without it.
inline bool g_cliFullscreen = false;
inline int g_cliFullscreenSelfTest = 0;
// g_cliUiShell and g_cliUiShellRejected live in main_internal.h so main_ui.cpp
// does not have to pull in the CLI parse table.
// F0 (2026-11-23) --hud-font-test: draw the DirectWrite text card (main_hud.cpp
// hudApplyFontTest) instead of any HUD, and print one "hud: font-test" line.
// --hud-font-family <name>: put a font family in front of the built-in list
// (Bahnschrift SemiCondensed, Bahnschrift, Segoe UI). A family the system does
// not have is skipped, which the font-test line shows as the family it used.
inline bool g_cliHudFontTest = false;
// LT-1 (Clean-Matte): the state main.cpp reads after parsing. It lives here for
// the same reason the row above does -- the switch's fields have to be written
// after `--quality`, which can replace the whole RenderSettings, so the handler
// can only record the request. `Given` is separate from `CleanMatte` so "the
// switch was not passed" and "the switch was passed as default" stay
// distinguishable, exactly as every on|off pair in main.cpp keeps them apart.
inline bool g_cliLightingPresetGiven = false;
inline bool g_cliLightingPresetCleanMatte = false;
inline bool g_cliLightingPresetDa = false;
inline int g_cliLightingPresetRejected = 0;
// LT-3 (diffuse warp, task-45): the --model-lightwarp switch's state. Same
// split as the LT-1 block above -- the handler can only record the request,
// because `--quality` may replace the whole RenderSettings after this runs, so
// main.cpp applies it to persistent.render in the flag-applied cluster.
// `Given` is separate from `Requested` so the capture line can tell "the
// switch was not passed" from "the switch was passed as off".
inline bool g_cliModelLightwarpGiven = false;
inline bool g_cliModelLightwarpRequested = false;
// Counted rather than returned from the handler, for the reason LT-1's
// --lighting-preset counter gives: this table's handler return value means
// "did anything consume this argument", and a false there sends the whole
// argv[i] down the D-23 unrecognized path, which would report a valid switch
// with a bad value as an unknown switch. main.cpp turns a non-zero count into
// exit 13 instead.
inline int g_cliModelLightwarpRejected = 0;
// LT-2 (BSP worldlights, task-37): the --worldlights-bsp switch. Same Given /
// Requested / Rejected split as LT-3: the handler records the request, main.cpp
// applies it after `--quality`, and a bad value is counted so main.cpp exits 13
// instead of the parser reporting a valid switch as unknown.
inline bool g_cliWorldLightsBspGiven = false;
inline bool g_cliWorldLightsBspRequested = false;
inline int g_cliWorldLightsBspRejected = 0;
inline bool g_cliModelWorldLightsGiven = false;
inline bool g_cliModelWorldLightsRequested = false;
inline int g_cliModelWorldLightsRejected = 0;
// LT-4 (ambient cube smoothing / dark boost, task-37): the --ambient-smooth and
// --ambient-boost switches' state. Same split and the same reason as the LT-3
// block above -- the handler only records the request, because `--quality` may
// replace the whole RenderSettings after this runs, so main.cpp applies it to
// persistent.render in the flag-applied cluster. Given is kept apart from
// Requested for each switch so the capture line can tell "the switch was not
// passed" (smooth=0 boost=0) from "the switch was passed as off".
//
// ONE rejection counter for both flags because they share one value parser and
// rejection path; the switches themselves are independent (lightingParams.w is
// now a bitmask: bit0 smooth, bit1 boost).
inline bool g_cliAmbientSmoothGiven = false;
inline bool g_cliAmbientSmoothRequested = false;
inline bool g_cliAmbientBoostGiven = false;
inline bool g_cliAmbientBoostRequested = false;
inline int g_cliAmbientRejected = 0;
// CA-03 (world lightmap overbright encode, task-53): the --world-lightmap-encode
// switch. Same Given / Requested / Rejected split and the same reason as the
// LT-3 block above -- the handler can only record the request because
// `--quality` may replace the whole RenderSettings after this runs, so main.cpp
// applies it to persistent.render in the flag-applied cluster. Given stays
// apart from Requested so the capture line can tell "the switch was not passed"
// (the linear arm) from "the switch was passed as linear". Requested == true
// means the gamma arm.
inline bool g_cliWorldLightmapEncodeGiven = false;
inline bool g_cliWorldLightmapEncodeRequested = false;
// Counted rather than returned, for the reason LT-3's counter gives: a false
// here sends argv[i] down the D-23 unrecognized path, which would report a
// valid switch with a bad value as an unknown switch. main.cpp turns a
// non-zero count into exit 13.
inline int g_cliWorldLightmapEncodeRejected = 0;
// Proposed capture line for F to wire beside the LT-3 reading (main.cpp:14357).
// `switch` is what argv asked for; `atlas` is what the parser actually packed
// (BspMap::lightmapGammaEncoded, native/include/bsp_map.h), so a gamma switch
// over a bsp with no lightmap face reads as switch=gamma atlas=linear instead
// of claiming an encode that never ran:
//   traceFmt("gpu: world lightmap encode switch=%s atlas=%s",
//     g_cliWorldLightmapEncodeGiven
//       ? (g_cliWorldLightmapEncodeRequested ? "gamma" : "linear") : "default",
//     displayMap.lightmapGammaEncoded ? "gamma" : "linear");

struct FlagSpec {
  const wchar_t* name;
  FlagArity arity;
  FlagHandler handler;
};

// Table for parseFeatureArgument (32 unique flags, preserving A-class vs B-class
// missing-argument semantics and verbatim stderr strings).
inline const FlagSpec kFeatureFlagTable[] = {
  {L"--projectile-trajectory", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    // T53: off unless this flag or the settings file says otherwise.
    env.persistent.render.projectileTrajectory = true;
    return true;
  }},
  {L"--trajectory-player", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    // T53: "all" is -1; a number is an entity index. A gate runs both, so the
    // difference between the two filters is a captured pair of frames.
    const std::wstring value = arguments[++i];
    env.persistent.render.selectedPlayerEntity = value == L"all"
        ? -1 : static_cast<std::int32_t>(std::wcstol(value.c_str(), nullptr, 10));
    return true;
  }},
  {L"--trajectory-linger-ms", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    env.persistent.render.trajectoryLingerMs = static_cast<int>(std::wcstol(arguments[++i], nullptr, 10));
    return true;
  }},
  {L"--trajectory-quality", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[++i];
    env.persistent.render.trajectoryQuality = value == L"low"
        ? RenderSettings::TrajectoryQuality::Low : RenderSettings::TrajectoryQuality::High;
    return true;
  }},
  {L"--logstf-open", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    env.logsOpenAtStartup = true;
    return true;
  }},
  {L"--logstf-url", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    env.logsUrl = env.narrowAscii(arguments[++i]);
    env.logsOpenAtStartup = true;
    return true;
  }},
  {L"--logstf-url2", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    env.logsUrl2 = env.narrowAscii(arguments[++i]);
    return true;
  }},
  {L"--logstf-width", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    wchar_t* end = nullptr;
    const long parsed = std::wcstol(arguments[++i], &end, 10);
    if (end && *end == L'\0' && parsed > 0) env.logsWidth = static_cast<int>(parsed);
    else env.logsArgumentRejected = true;
    return true;
  }},
  {L"--logstf-user-data", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    env.logsUserData = env.narrowAscii(arguments[++i]);
    return true;
  }},
  {L"--logstf-script", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    env.logsScript = env.narrowAscii(arguments[++i]);
    env.logsOpenAtStartup = true;
    return true;
  }},
  {L"--logstf-pump-ms", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    wchar_t* end = nullptr;
    const long parsed = std::wcstol(arguments[++i], &end, 10);
    if (end && *end == L'\0' && parsed > 0) env.logsPumpMs = static_cast<int>(parsed);
    else env.logsArgumentRejected = true;
    return true;
  }},
  {L"--logstf-measure", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    env.logsMeasureFrames = true;
    return true;
  }},
  {L"--playback-speed", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) {
      env.playbackSpeedRejected = true;
      return true;
    }
    wchar_t* end = nullptr;
    const double parsed = std::wcstod(arguments[++i], &end);
    if (end && *end == L'\0' && parsed > 0.0) env.playbackSpeed = parsed;
    else env.playbackSpeedRejected = true;
    return true;
  }},
  {L"--animation-blend", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    // T105-n17 Step 2/3: which sampler the player body uses. Refused rather
    // than defaulted on a typo, so "the gate asked for posegrid" and "the gate
    // asked for nothing" cannot read the same in the trace.
    if (i + 1 >= argumentCount) {
      env.animationBlendArgumentRejected = true;
      return true;
    }
    const std::wstring value = arguments[++i];
    env.animationBlendModeSpecified = true;
    if (value == L"posegrid") {
      env.animationBlendMode = AnimationBlendMode::PoseGrid;
      // The grid is filled by the driven clock, so asking for the sampler
      // without that path would silently sample nothing.
      env.playerAnimationEnabled = true;
    } else if (value == L"legacy") {
      env.animationBlendMode = AnimationBlendMode::Legacy;
    } else {
      env.animationBlendArgumentRejected = true;
    }
    return true;
  }},
  // A11: draw the body at its feet yaw and feed the eye-feet offset to the
  // body_yaw/body_pitch pose parameters. Refused on a typo, like every other
  // switch that a gate needs to distinguish "asked for" from "left alone".
  {L"--foot-orientation", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"on") { g_cliFootOrientation = true; ++i; return true; }
    if (value == L"off") { g_cliFootOrientation = false; ++i; return true; }
    std::fprintf(stderr, "--foot-orientation: expected on or off\n");
    std::fflush(stderr);
    return false;
  }},
  // A12: TE-event driven gesture slots. Refused on a typo, like the switch
  // above, so "asked for the gesture layer" and "left it alone" cannot read
  // the same in a gate.
  {L"--gesture-layer", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"on") { g_cliGestureLayer = true; ++i; return true; }
    if (value == L"off") { g_cliGestureLayer = false; ++i; return true; }
    std::fprintf(stderr, "--gesture-layer: expected on or off\n");
    std::fflush(stderr);
    return false;
  }},
  // A13: weapon switch holster/deploy animation. Refused on a typo so a gate
  // can distinguish "asked for on/off" from "left at default".
  {L"--switch-animation", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"on") { g_cliSwitchAnimation = true; ++i; return true; }
    if (value == L"off") { g_cliSwitchAnimation = false; ++i; return true; }
    std::fprintf(stderr, "--switch-animation: expected on or off\n");
    std::fflush(stderr);
    return false;
  }},
  // A8: the movement-blend rule. `source` = 9-way box-edge parameters plus the
  // 3-way triangle; `legacy` = the historic circular parameters and bilinear
  // corners. Refused on a typo so a gate can tell "asked for source" from
  // "asked for nothing".
  {L"--move-blend", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"source") { g_cliMoveBlendSource = true; g_cliMoveBlendGiven = true; ++i; return true; }
    if (value == L"legacy") { g_cliMoveBlendSource = false; g_cliMoveBlendGiven = true; ++i; return true; }
    std::fprintf(stderr, "--move-blend: expected source or legacy\n");
    std::fflush(stderr);
    return false;
  }},
  // A15: hitscan bullet tracer toggle (default on).
  {L"--bullet-tracer", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"on") {
      g_cliBulletTracerGiven = true;
      g_cliBulletTracer = true;
      env.persistent.render.bulletTracer = true;
      ++i;
      return true;
    }
    if (value == L"off") {
      g_cliBulletTracerGiven = true;
      g_cliBulletTracer = false;
      env.persistent.render.bulletTracer = false;
      ++i;
      return true;
    }
    std::fprintf(stderr, "--bullet-tracer: expected on or off\n");
    std::fflush(stderr);
    return false;
  }},
  {L"--burning-vignette", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"on") { env.persistent.render.burningVignette = true; ++i; return true; }
    if (value == L"off") { env.persistent.render.burningVignette = false; ++i; return true; }
    std::fprintf(stderr, "--burning-vignette: expected on or off\n");
    std::fflush(stderr);
    return false;
  }},
  {L"--crit-text", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"on") { env.persistent.render.critHitText = true; ++i; return true; }
    if (value == L"off") { env.persistent.render.critHitText = false; ++i; return true; }
    std::fprintf(stderr, "--crit-text: expected on or off\n");
    std::fflush(stderr);
    return false;
  }},
  {L"--outline", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) {
      env.outlineArgumentRejected = true;
      return true;
    }
    const std::wstring value = arguments[++i];
    if (value == L"on") {
      env.outlineRequested = true;
      env.outlineGiven = true;
    } else if (value == L"off") {
      env.outlineRequested = false;
      env.outlineGiven = true;
    } else {
      env.outlineArgumentRejected = true;
    }
    return true;
  }},
  {L"--outline-depth", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) {
      env.outlineArgumentRejected = true;
      return true;
    }
    const std::wstring value = arguments[++i];
    if (value == L"xray") {
      env.outlineDepthMode = OverlayDepthMode::XRay;
      env.outlineDepthGiven = true;
    } else if (value == L"tested") {
      env.outlineDepthMode = OverlayDepthMode::DepthTested;
      env.outlineDepthGiven = true;
    } else {
      env.outlineArgumentRejected = true;
    }
    return true;
  }},
  {L"--outline-vertex-extent", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    // T52 (2026-10-23): publish each silhouette's region from the vertices the
    // draw consumes instead of from the entity AABB. Off by default: it
    // transforms every vertex of every silhouette every frame.
    env.outlineVertexExtent = true;
    return true;
  }},
  {L"--camera-script", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) {
      env.cameraScriptRejected = true;
      return true;
    }
    // T50: the scripted acceptance driver (see runCameraScriptStep). A file of
    // steps, each reported as `camera: accept`; the run quits when the script
    // says so, with the exit code carrying the failure count.
    env.cameraScriptPath = arguments[++i];
    return true;
  }},
  {L"--hud-root", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) {
      env.hudArgumentRejected = true;
      return true;
    }
    env.hudRoot = arguments[++i];
    if (env.hudRoot.empty()) env.hudArgumentRejected = true;
    return true;
  }},
  {L"--hud-layout", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) {
      env.hudArgumentRejected = true;
      return true;
    }
    // The document path is stored narrow because that is what HudSettings and
    // the [hud] settings file carry. A wide value that does not round-trip to
    // UTF-8 is refused rather than transliterated.
    if (!tf2::native::wideToUtf8(arguments[++i], env.hudLayout) || env.hudLayout.empty()) {
      env.hudArgumentRejected = true;
    }
    return true;
  }},
  {L"--hud-scale", FlagArity::One, [](CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) {
      env.hudArgumentRejected = true;
      return true;
    }
    wchar_t* end = nullptr;
    const long parsed = std::wcstol(arguments[++i], &end, 10);
    if (end && *end == L'\0' && parsed >= 50 && parsed <= 200) {
      env.hudScale = static_cast<int>(parsed);
      env.hudScaleGiven = true;
      env.hudConfigRequested = true;
    } else {
      env.hudArgumentRejected = true;
    }
    return true;
  }},
  {L"--hud-on", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    env.hudOnGiven = true;
    env.hudOn = true;
    env.hudConfigRequested = true;
    return true;
  }},
  {L"--hud-off", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    env.hudOnGiven = true;
    env.hudOn = false;
    env.hudConfigRequested = true;
    env.hudOffCli = true;
    return true;
  }},
  {L"--hud-live", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    // T97: draw the live readout on an evidence frame too. The capture path
    // suppresses it by default so that the pixel gates keep measuring what they
    // were written to measure; this flag is how a gate asks for it.
    env.hudLiveCli = true;
    return true;
  }},
  {L"--hud-timeline-focus", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments,
      int argumentCount, int& i) {
    // A3b: which exception the per-tick row is unfolded around, by index in the list the
    // scan built (blocks first, then hints). Out of range parks the row, which is the
    // same state as never passing the flag.
    if (i + 1 >= argumentCount) return false;
    const long parsed = std::wcstol(arguments[++i], nullptr, 10);
    g_cliHudTimelineFocus = parsed < 0 ? -1 : static_cast<int>(parsed);
    return true;
  }},
  {L"--hud-timeline-entity", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments,
      int argumentCount, int& i) {
    // A4: which player the follow-only layers describe. Painting one player's bar and
    // curve is how a gate gets a reading out of a run whose spectator never settles on
    // that player; a negative id means "follow the camera", the default.
    if (i + 1 >= argumentCount) return false;
    const long parsed = std::wcstol(arguments[++i], nullptr, 10);
    g_cliHudTimelineEntity = parsed < 0 ? -1 : static_cast<int>(parsed);
    return true;
  }},
  {L"--hud-review", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments,
      int argumentCount, int& i) {
    // A5: which item the banner is parked on in the first frame. Out of range parks the
    // banner, the same state as never passing the flag.
    if (i + 1 >= argumentCount) return false;
    const long parsed = std::wcstol(arguments[++i], nullptr, 10);
    g_cliHudReview = parsed < 0 ? -1 : static_cast<int>(parsed);
    return true;
  }},
  {L"--overview-open", FlagArity::Zero, [](CliParseEnv&, LPWSTR*, int, int&) {
    // E11: the map-overview screen, on from launch. The hotkey is the
    // interactive door; this one is the door every gate uses, because a gate
    // must not depend on a WM_KEYDOWN reaching the window it captured.
    tf2::native::mapOverviewSetOpen(true);
    return true;
  }},
  {L"--overview-root", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    // The demos.tf basemap package (images/*.png + boundaries.json). A different
    // machine passes its own root; the panel names the reason when a map or file
    // is missing instead of drawing a guessed rectangle.
    std::string overviewRoot;
    if (!tf2::native::wideToUtf8(arguments[++i], overviewRoot) || overviewRoot.empty()) {
      std::fprintf(stderr, "--overview-root: bad path\n");
      std::fflush(stderr);
      return false;
    }
    tf2::native::basemapSetRoot(overviewRoot);
    return true;
  }},
  {L"--overview-image", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    std::string overviewImage;
    if (!tf2::native::wideToUtf8(arguments[++i], overviewImage) || overviewImage.empty()) {
      std::fprintf(stderr, "--overview-image: bad path\n");
      std::fflush(stderr);
      return false;
    }
    tf2::native::mapOverviewSetImageOverride(overviewImage);
    tf2::native::mapOverviewSetOpen(true);
    return true;
  }},
  {L"--overview-hide", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    tf2::native::mapOverviewSetHiddenEntity(_wtoi(arguments[++i]));
    return true;
  }},
  {L"--hud-minimap", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    env.hudMinimapCli = true;
    return true;
  }},
  // H1 (2026-11-23, UI shell design section 7): --hud-broadcast draws the spectator
  // overlay -- the top bar with both scores and the round clock, the two rosters with
  // class, health and Medic Gun charge, and the followed player's box -- and publishes
  // its geometry and every placed row as `broadcast:` trace lines. Off in every run
  // that does not pass it, which is every run the existing pixel gates make, so a
  // launch without the switch stays byte-identical.
  {L"--hud-broadcast", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    env.hudBroadcastCli = true;
    return true;
  }},
  // 2026-11-22: where an untabulated map's minimap rectangle comes from.
  // `table` (the default, also when the switch is absent) keeps the 7-row table
  // as the only source, so every existing run is byte-identical; `bsp` derives a
  // rectangle from the floor geometry for maps the table lacks (no control
  // points). Any other value is refused rather than guessed.
  {L"--hud-minimap-bounds", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    // The value is checked before it is consumed: a refused value leaves the
    // switch itself unclaimed, so D-23 records it and --strict-args refuses it.
    const std::wstring value = arguments[i + 1];
    if (value == L"table") { tf2::native::minimapHudSetBoundsFromFloor(false); ++i; return true; }
    if (value == L"bsp") { tf2::native::minimapHudSetBoundsFromFloor(true); ++i; return true; }
    std::fprintf(stderr, "--hud-minimap-bounds: expected table or bsp\n");
    std::fflush(stderr);
    return false;
  }},
  // 2026-11-22: the minimap panel starts below the native UI's status line when
  // the two would overlap (docs/N15-DPI-LAYOUT-2026-11-15.md: 156x28 px at 1x).
  // Value-less: it either moves the panel or it does not.
  {L"--hud-minimap-avoid-status", FlagArity::Zero, [](CliParseEnv&, LPWSTR*, int, int&) {
    tf2::native::minimapHudSetAvoidStatus(true);
    return true;
  }},
  // The value is checked before it is consumed in all three rows below: a refused
  // value leaves the switch unclaimed, so D-23 records it and --strict-args refuses.
  {L"--first-person", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"on") { g_cliFirstPerson = true; g_cliFirstPersonGiven = true; ++i; return true; }
    if (value == L"off") { g_cliFirstPerson = false; g_cliFirstPersonGiven = true; ++i; return true; }
    std::fprintf(stderr, "--first-person: expected on or off\n");
    std::fflush(stderr);
    return false;
  }},
  {L"--aim-layer-heading", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"view") { g_cliAimHeadingView = true; ++i; return true; }
    if (value == L"velocity") { g_cliAimHeadingView = false; ++i; return true; }
    std::fprintf(stderr, "--aim-layer-heading: expected view or velocity\n");
    std::fflush(stderr);
    return false;
  }},
  // --audio-device-recover on|off: when the chosen output device stops existing
  // (unplugged, disabled), fall back to the default device for that sound instead
  // of going silent for the rest of the run. Off keeps today's behaviour.
  {L"--audio-device-recover", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"on") { tf2::native::setAudioDeviceRecover(true); ++i; return true; }
    if (value == L"off") { tf2::native::setAudioDeviceRecover(false); ++i; return true; }
    std::fprintf(stderr, "--audio-device-recover: expected on or off\n");
    std::fflush(stderr);
    return false;
  }},
  // P4 (2026-11-22): the gameplay-effects switches (see g_cliGameplayFx above).
  {L"--gameplay-fx", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"on") { g_cliGameplayFx = true; ++i; return true; }
    if (value == L"off") { g_cliGameplayFx = false; ++i; return true; }
    std::fprintf(stderr, "--gameplay-fx: expected on or off\n");
    std::fflush(stderr);
    return false;
  }},
  {L"--gameplay-fx-parts", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    unsigned parts = 0u;
    std::size_t start = 0;
    while (start <= value.size()) {
      const std::size_t comma = value.find(L',', start);
      const std::wstring part = value.substr(start, comma == std::wstring::npos ? std::wstring::npos : comma - start);
      if (part == L"beam") parts |= kGameplayFxPartBeam;
      else if (part == L"flame") parts |= kGameplayFxPartFlame;
      else if (part == L"kritz") parts |= kGameplayFxPartKritz;
      else if (part == L"uber") parts |= kGameplayFxPartUber;
      else if (part == L"fp") parts |= kGameplayFxPartFirstPerson;
      else if (part == L"cloak") parts |= kGameplayFxPartCloak;
      else if (part == L"all") parts |= kGameplayFxPartAll;
      else if (part == L"none") parts |= 0u;
      else {
        std::fprintf(stderr, "--gameplay-fx-parts: unknown part (expected beam,flame,kritz,uber,fp,cloak,all,none)\n");
        std::fflush(stderr);
        return false;
      }
      if (comma == std::wstring::npos) break;
      start = comma + 1;
    }
    g_cliGameplayFxParts = parts;
    ++i;
    return true;
  }},
  {L"--gameplay-fx-uber-source", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"medigun") { g_cliGameplayFxUberSource = 0; ++i; return true; }
    if (value == L"cond") { g_cliGameplayFxUberSource = 1; ++i; return true; }
    if (value == L"both") { g_cliGameplayFxUberSource = 2; ++i; return true; }
    std::fprintf(stderr, "--gameplay-fx-uber-source: expected medigun, cond or both\n");
    std::fflush(stderr);
    return false;
  }},
  {L"--fullscreen", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"on") { g_cliFullscreen = true; ++i; return true; }
    if (value == L"off") { g_cliFullscreen = false; ++i; return true; }
    std::fprintf(stderr, "--fullscreen: expected on or off\n");
    std::fflush(stderr);
    return false;
  }},
  {L"--ui-shell", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) { ++g_cliUiShellRejected; return true; }
    const std::wstring value = arguments[i + 1];
    if (value == L"on") { g_cliUiShell = true; ++i; return true; }
    if (value == L"off") { g_cliUiShell = false; ++i; return true; }
    std::fprintf(stderr, "--ui-shell: expected on or off\n");
    std::fflush(stderr);
    ++g_cliUiShellRejected;
    ++i;
    return true;
  }},
  // D2D step 2 (owner 2026-12-03): Direct2D startup shell, opt-in then, the
  // default since owner 2026-12-04. "off" still works and is now the shortest way
  // to ask for the Win32 shell; --ui-shell-legacy names the same shell so A/B
  // stays explicit.
  {L"--ui-shell-d2d", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) { ++g_cliUiShellD2dRejected; return true; }
    const std::wstring value = arguments[i + 1];
    if (value == L"on") { g_cliUiShellD2d = true; ++i; return true; }
    if (value == L"off") { g_cliUiShellD2d = false; ++i; return true; }
    std::fprintf(stderr, "--ui-shell-d2d: expected on or off\n");
    std::fflush(stderr);
    ++g_cliUiShellD2dRejected;
    ++i;
    return true;
  }},
  {L"--ui-shell-legacy", FlagArity::Zero, [](CliParseEnv&, LPWSTR*, int, int&) {
    g_cliUiShellLegacy = true;
    return true;
  }},
  {L"--ui-shell-panel", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) { ++g_cliUiShellRejected; return true; }
    const std::wstring value = arguments[i + 1];
    if (value == L"on") { g_cliUiShellPlayerPanel = true; ++i; return true; }
    if (value == L"off") { g_cliUiShellPlayerPanel = false; ++i; return true; }
    std::fprintf(stderr, "--ui-shell-panel: expected on or off\n");
    std::fflush(stderr);
    ++g_cliUiShellRejected;
    ++i;
    return true;
  }},
  {L"--ui-shell-select-player", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const long parsed = std::wcstol(arguments[++i], nullptr, 10);
    g_cliUiShellSelectPlayer = parsed < 0 ? -1 : static_cast<int>(parsed);
    return true;
  }},
  {L"--hud-font-test", FlagArity::Zero, [](CliParseEnv&, LPWSTR*, int, int&) {
    g_cliHudFontTest = true;
    return true;
  }},
  {L"--hud-font-family", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value.empty() || value.size() > 64) {
      std::fprintf(stderr, "--hud-font-family: expected a family name (1..64 characters)\n");
      std::fflush(stderr);
      return false;
    }
    tf2::native::hudTextSetPreferredFamily(value);
    ++i;
    return true;
  }},
  {L"--fullscreen-selftest", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    wchar_t* end = nullptr;
    const long parsed = std::wcstol(arguments[i + 1], &end, 10);
    if (end && *end == L'\0' && parsed >= 1 && parsed <= 100) {
      g_cliFullscreenSelfTest = static_cast<int>(parsed);
      ++i;
      return true;
    }
    std::fprintf(stderr, "--fullscreen-selftest: expected a cycle count 1..100\n");
    std::fflush(stderr);
    return false;
  }},
  {L"--hud-reset", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    env.hudResetRequested = true;
    env.hudConfigRequested = true;
    return true;
  }},
  {L"--hud-apply", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    env.hudApplyRequested = true;
    return true;
  }},
  // The environment is unused on purpose: the arm is a renderer setting, so
  // the handler writes the globals and main.cpp applies them after the
  // settings file has had its say. Named away because /WX turns the unused
  // parameter into C4100 and the table's FlagHandler signature into C2220.
  {L"--model-lightwarp", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[++i];
    // `Given` is written only for a value this switch understands, so a
    // rejected value cannot leave the switch looking passed-as-off to the
    // capture line.
    if (value == L"on") {
      g_cliModelLightwarpGiven = true;
      g_cliModelLightwarpRequested = true;
    } else if (value == L"off") {
      g_cliModelLightwarpGiven = true;
      g_cliModelLightwarpRequested = false;
    } else {
      ++g_cliModelLightwarpRejected;
    }
    return true;
  }},
  // LT-2: the BSP worldlights arm. Same on/off split and the same counter
  // reason as --model-lightwarp above; main.cpp turns the counter into exit 13.
  {L"--worldlights-bsp", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[++i];
    if (value == L"on") {
      g_cliWorldLightsBspGiven = true;
      g_cliWorldLightsBspRequested = true;
    } else if (value == L"off") {
      g_cliWorldLightsBspGiven = true;
      g_cliWorldLightsBspRequested = false;
    } else {
      ++g_cliWorldLightsBspRejected;
    }
    return true;
  }},
  {L"--model-worldlights", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[++i];
    if (value == L"on") {
      g_cliModelWorldLightsGiven = true;
      g_cliModelWorldLightsRequested = true;
    } else if (value == L"off") {
      g_cliModelWorldLightsGiven = true;
      g_cliModelWorldLightsRequested = false;
    } else {
      ++g_cliModelWorldLightsRejected;
    }
    return true;
  }},
  // LT-4: the two halves of the ambient-cube arm. Written without parameter
  // names for the reason --model-lightwarp above states (/WX C4100 -> C2220),
  // and the return value is always true: this table's handler return means "did
  // anything consume this argument", so a false would send the whole token down
  // the D-23 unrecognized path and report a valid switch with a bad value as an
  // unknown switch. A bad value increments the counter and main.cpp exits 13.
  {L"--ambient-smooth", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[++i];
    if (value == L"on") {
      g_cliAmbientSmoothGiven = true;
      g_cliAmbientSmoothRequested = true;
    } else if (value == L"off") {
      g_cliAmbientSmoothGiven = true;
      g_cliAmbientSmoothRequested = false;
    } else {
      ++g_cliAmbientRejected;
    }
    return true;
  }},
  {L"--ambient-boost", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[++i];
    if (value == L"on") {
      g_cliAmbientBoostGiven = true;
      g_cliAmbientBoostRequested = true;
    } else if (value == L"off") {
      g_cliAmbientBoostGiven = true;
      g_cliAmbientBoostRequested = false;
    } else {
      ++g_cliAmbientRejected;
    }
    return true;
  }},
  // CA-03: the world lightmap storage encoding. `linear` is the arm every
  // pinned capture on this tree was taken with (the atlas byte is the linear
  // luxel clamped to [0,1]); `gamma` is the overbright 2.0 arm (the same luxel
  // mapped through 0..2 and a 1/2.2 encode). Written without parameter names
  // and always returning true for the reasons the --model-lightwarp entry
  // above states (/WX C4100, D-23 unrecognized path).
  {L"--world-lightmap-encode", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[++i];
    if (value == L"linear") {
      g_cliWorldLightmapEncodeGiven = true;
      g_cliWorldLightmapEncodeRequested = false;
    } else if (value == L"gamma") {
      g_cliWorldLightmapEncodeGiven = true;
      g_cliWorldLightmapEncodeRequested = true;
    } else {
      ++g_cliWorldLightmapEncodeRejected;
    }
    return true;
  }},
  {L"--hud-text-test", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    env.hudTextTest = true;
    return true;
  }},
  // LT-1 (Clean-Matte): one switch, one preset name. The value is parsed here and
  // APPLIED in main.cpp after the argument loop, for the reason the texture knobs
  // state at main.cpp:4602-4606: `--quality` assigns the whole RenderSettings from
  // a preset, so a handler that wrote the fields inline would lose to a
  // `--quality` that came later on the same command line. `default` is the off
  // value: without it there is no way to express "clean-matte, then undo it", and
  // two runs in one process could not be told apart by their argv alone.
  {L"--lighting-preset", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[++i];
    if (value == L"da") {
      g_cliLightingPresetGiven = true;
      g_cliLightingPresetCleanMatte = true;
      g_cliLightingPresetDa = true;
    } else if (value == L"clean-matte") {
      g_cliLightingPresetGiven = true;
      g_cliLightingPresetCleanMatte = true;
      g_cliLightingPresetDa = false;
    } else if (value == L"default") {
      g_cliLightingPresetGiven = true;
      g_cliLightingPresetCleanMatte = false;
      g_cliLightingPresetDa = false;
    } else {
      // Counted, not silently ignored: a typo that fell back to `default` would
      // draw the ordinary frame and read as "clean-matte changes nothing".
      ++g_cliLightingPresetRejected;
    }
    return true;
  }},
  // CA-02c: single-point entity interpolation (see the globals above).
  {L"--entity-interp", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) return false;
    const std::wstring value = arguments[i + 1];
    if (value == L"on" || value == L"off") {
      g_cliEntityInterp = value == L"on";
      g_cliEntityInterpSpecified = true;
      ++i;
      return true;
    }
    std::fprintf(stderr, "--entity-interp: expected on or off\n");
    std::fflush(stderr);
    return false;
  }},
  {L"--entity-interp-trace", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    return parseOnOffCliFlag("--entity-interp-trace", g_cliEntityInterpTrace, arguments, argumentCount, i);
  }},
  {L"--projectile-models", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (!parseOnOffCliFlag("--projectile-models", g_cliProjectileModels, arguments, argumentCount, i)) return false;
    g_cliProjectileModelsGiven = true;
    return true;
  }},
  {L"--death-visibility", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (!parseOnOffCliFlag("--death-visibility", g_cliDeathVisibility, arguments, argumentCount, i)) return false;
    g_cliDeathVisibilityGiven = true;
    return true;
  }},
  {L"--hide-ragdolls", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (!parseOnOffCliFlag("--hide-ragdolls", g_cliHideRagdolls, arguments, argumentCount, i)) return false;
    g_cliHideRagdollsGiven = true;
    return true;
  }},
  {L"--viewmodel-offhand", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    return parseOnOffCliFlag("--viewmodel-offhand", g_cliViewModelOffhand, arguments, argumentCount, i);
  }},
  {L"--audit-maps-dir", FlagArity::One, [](CliParseEnv&, LPWSTR* arguments, int argumentCount, int& i) {
    if (i + 1 >= argumentCount) {
      g_cliAuditMapsDirRejected = true;
      return false;
    }
    const std::wstring value = arguments[i + 1];
    if (value.empty()) {
      g_cliAuditMapsDirRejected = true;
      return false;
    }
    g_cliAuditMapsDir = std::filesystem::path(value);
    ++i;
    return true;
  }},
};

// Table for claimValueLessSwitch (3 flags from main.cpp:312-331). Each exists so a
// gate can show its claim going RED, so each has to be reachable from a command
// line without a branch of its own: --entity-tint-mutation is the negative
// control for the team-tint fix, --world-tile-fill asks for the per-material
// tile-fill ledger, and --entity-bind-pose-mutation withholds the bone matrices
// for the wedge the scout draws over its own chest (value-less on purpose -- it
// either withholds them or it does not, and a value would suggest a middle
// setting that would leave the reader unable to say which picture they saw).
inline const FlagSpec kValueLessFlagTable[] = {
  {L"--entity-tint-mutation", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    env.entityTintMutation = true;
    return true;
  }},
  {L"--entity-bind-pose-mutation", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    env.entityBindPoseMutation = true;
    return true;
  }},
  {L"--world-tile-fill", FlagArity::Zero, [](CliParseEnv& env, LPWSTR*, int, int&) {
    env.worldTileFillTrace = true;
    return true;
  }},
  // Task-9: --world-keep-map-winding is parsed by the pre-scan at main.cpp:3621,
  // because the else-if chain is at MSVC's block-nesting limit and cannot grow an
  // "else if" for it. Parsed is not claimed: the T105 refusal at main.cpp:4741
  // rejects any unclaimed "--" switch with exit 13, so the switch that turns the
  // displacement reversal off could not be used at all -- the run that asks for
  // "winding as stored" stopped before it drew. This row claims the name; the
  // pre-scan above still does the parsing, so the handler has nothing left to do.
  {L"--world-keep-map-winding", FlagArity::Zero, [](CliParseEnv&, LPWSTR*, int, int&) {
    return true;
  }},
  // Task-9: the counterpart of the switch above. The displacement reversal that
  // the keep switch turns off is now the default, so restoring the old rule needs
  // its own name; the pre-scan at main.cpp:3622 parses it and this row only claims
  // it for the T105 refusal, exactly like the row above.
  {L"--world-flip-disp-winding", FlagArity::Zero, [](CliParseEnv&, LPWSTR*, int, int&) {
    return true;
  }},
  // D-21 Step 28 (2026-12-01): both switches are PARSED by the pre-scan in
  // main.cpp beside the two rows above (C1061). These rows only CLAIM the names,
  // because an unclaimed "--" switch is refused before the frame that needs it
  // (the T105 refusal the rows above exist for). The handlers have nothing to do.
  {L"--world-hole-classify", FlagArity::Zero, [](CliParseEnv&, LPWSTR*, int, int&) {
    return true;
  }},
  {L"--world-prop-id", FlagArity::Zero, [](CliParseEnv&, LPWSTR*, int, int&) {
    return true;
  }},
};

inline bool dispatchFeatureSwitch(CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i) {
  for (const auto& spec : kFeatureFlagTable) {
    if (std::wcscmp(arguments[i], spec.name) == 0) {
      return spec.handler(env, arguments, argumentCount, i);
    }
  }
  return false;
}

// An unclaimed switch is recorded here rather than returned: the call site sits
// at MSVC's block-nesting limit (C1061), so it cannot gain an `if` block of its
// own, and D-23's record-and-continue is the one behaviour it must keep.
inline void dispatchValueLessSwitch(CliParseEnv& env, LPWSTR* arguments, int argumentCount, int& i,
    std::vector<std::wstring>& unrecognized) {
  for (const auto& spec : kValueLessFlagTable) {
    if (std::wcscmp(arguments[i], spec.name) == 0) {
      spec.handler(env, arguments, argumentCount, i);
      return;
    }
  }
  unrecognized.push_back(arguments[i]);
}

}  // namespace tf2::native::main_internal
