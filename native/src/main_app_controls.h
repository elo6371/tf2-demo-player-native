// Extracted from main.cpp: global app state, camera actions, keybinds, player switch & layout controls.
namespace tf2::native::main_internal {
tf2::native::Renderer* g_renderer = nullptr;
HWND g_uiHudPreview = nullptr;
HWND g_uiHudScale = nullptr;
HWND g_uiHudStatus = nullptr;
tf2::native::KeyBindTable g_keybinds;
// T76 stage 3 (2026-11-02): the window-control handles and the two flags that
// describe them, moved out of the anonymous namespace so src/main_ui.cpp can
// reach the same objects. Definitions stay in this translation unit, which
// keeps the initialisation order main.cpp already had; only the linkage
// changes, and the declarations live in main_internal.h.
tf2::native::NativeUiController* g_nativeUi = nullptr;
// D2D step 2 (owner 2026-12-03): inert on the scripted paths, which the mode
// gate keeps out of D2D. The mode is resolved before the window is sized, and
// since owner 2026-12-04 (D2D default) the resolved reason rides along so the
// trace can say whether a run asked for D2D or simply got it.
tf2::native::D2dShellRuntime g_d2dRuntime;
bool g_d2dShellMode = false;
const char* g_d2dShellModeReason = "d2d-default";
// D2D step 3 (owner 2026-12-03): the session the startup window re-opens into.
// Set once the product's DemoSession exists in wWinMain; the callbacks below
// only run after the window is shown, so the pointer is live by then. The roots
// are copies because the request's references must outlive the click.
DemoSession* g_d2dDemoSession = nullptr;
bool g_d2dRelaunchAudioDisabled = false;
bool g_d2dRelaunchLowMemory = false;
bool g_d2dBroadcastEnabled = false;
std::string g_demoBroadcaster;
std::vector<std::filesystem::path> g_d2dTfCandidates;
std::filesystem::path g_d2dRequestedTfRoot;
std::filesystem::path g_d2dFallbackTfRoot;
std::string g_resolvedMapName;
bool g_mapUsedFallbackVersion = false;
HWND g_uiStatus = nullptr;
HWND g_uiOpen = nullptr;
HWND g_uiCancel = nullptr;
HWND g_uiConfirm = nullptr;
HWND g_uiPlay = nullptr;
HWND g_uiStop = nullptr;
HWND g_uiBack = nullptr;
HWND g_uiForward = nullptr;
HWND g_uiReverse = nullptr;
HWND g_uiTimeline = nullptr;
// T50: the camera controls (contract section 3).
HWND g_uiCameraMode = nullptr;
HWND g_uiFreeFly = nullptr;
HWND g_uiResetToPlayer = nullptr;
HWND g_uiResetView = nullptr;
HWND g_uiBookmarkSave = nullptr;
HWND g_uiBookmarkName = nullptr;
HWND g_uiBookmarkDelete = nullptr;
HWND g_uiBookmarkList = nullptr;
HWND g_uiKeybindReset = nullptr;
// T51: the custom HUD row. Its own ids and its own planner (see native_ui.h);
// nothing here touches a rect the base planner produced.
HWND g_uiHudImport = nullptr;
HWND g_uiHudReset = nullptr;
// I3c (2026-11-24): the analysis result list. Defined here rather than as a local in
// main() because the window procedure answers a double-click in it, and the frame loop
// is where a queued click turns into a seek.
HWND g_uiResultsList = nullptr;
std::vector<tf2::native::UiResultRow> g_analysisResultRows;
int g_resultsSelectPending = -1;
int g_uiListClickCli = -1;
// Which bookmark slot the controls act on. 1-based, matching the store and the
// settings keys; the cycler walks 1..8 and wraps.
std::size_t g_uiBookmarkSlot = 1;
// T50/T51 shared hotkey table (native/include/keybinds.h, contract 1.2). T51
// registers its three actions into the ONE table rather than building a second
// one; at merge time T50's camera actions register into the same object. The
// table is a global because there is one window and one settings file.
// T76: the OBJECT is defined near the top of this file (namespace
// tf2::native::main_internal, declared in main_hud.h) so src/main_hud.cpp can
// reach the same table; only the loader stays here.
bool g_keybindsLoaded = false;
// True while a text field has focus. Set by the bookmark-name edit control's
// EN_SETFOCUS/EN_KILLFOCUS; read by shouldDispatchHotkey before every key.
bool g_textFieldFocused = false;
// T76 stage 4 (2026-11-13): the T50 camera-script driver moved to
// src/camera_script.cpp, and it names the key table, the pause controller, the
// review session and the hotkey dispatcher. As in stage 3 the objects and the
// two dispatchers stay DEFINED in this translation unit -- the same objects, in
// the same order among themselves -- and only their linkage changed; the
// declarations are in main_internal.h, following the pattern above.
//
// g_keyBinds stays here rather than moving into the camera module: the window
// procedure's key arm and registerKeybinds own it, and hud-check.sh's
// mutation-3 deletes a line out of registerKeybinds in THIS file.
tf2::native::PauseKeyController g_pauseKey;
tf2::native::KeyBindTable g_keyBinds = tf2::native::defaultKeyBindings();
// Which action a key edge dispatched, last one only. Reported in the summary so
// a run that pressed nothing and a run whose press found no binding are
// different readings.
std::string g_lastDispatchedAction;
std::uint32_t g_hotkeySuppressedByFocus = 0;
// The one session for this process. A global because the scripted step executor
// (runCameraScriptStep) and the window procedure both reach it, and because its
// lifetime must outlive the loop -- finish() is what closes the file.
std::unique_ptr<tf2::native::ReviewSession> g_reviewSession;

// One key edge, already classified by the window procedure. The action id drives
// the work, so a rebound key does the same thing as the default key.
bool handleCameraAction(const std::string& action, std::string& reason) {
  using namespace tf2::native;
  reason = "ok";
  if (action == camera_actions::kFreeFly) {
    // Free-fly is a MODE, not a one-shot: it leaves whatever feeds the camera
    // and holds the orbit where the user put it (CameraMode::FreeLook).
    const bool enabling = g_cameraMode.mode() != CameraMode::FreeLook;
    g_cameraMode.setMode(enabling ? CameraMode::FreeLook : CameraMode::FirstPerson);
    g_lastAppliedCameraMode = g_cameraMode.mode();
    g_cameraDirector.setFreeFly(enabling);
    if (g_renderer && enabling) g_renderer->clearObserverDemoView();
    reason = enabling ? "free-fly-on" : "free-fly-off";
    return true;
  }
  if (action == camera_actions::kResetToPlayer) {
    // "Back to the player": first-person, and the demo eye is adopted at the
    // next scene tick (the eye belongs to the tick, so applying it here would
    // be overwritten immediately).
    g_cameraMode.setMode(CameraMode::FirstPerson);
    g_lastAppliedCameraMode = CameraMode::FirstPerson;
    g_cameraDirector.setFreeFly(false);
    g_cameraDirector.requestResetToPlayer();
    reason = "reset-to-player";
    return true;
  }
  if (action == camera_actions::kResetView) {
    g_cameraDirector.resetView();
    syncDirectorPoseToRenderer(CameraMoveSource::Reset);
    reason = "reset-view";
    return true;
  }
  for (std::size_t slot = 1; slot <= kCameraBookmarkSlots; ++slot) {
    if (action == camera_actions::jumpBookmark(slot)) {
      std::string jumpReason;
      const bool ok = jumpToCameraBookmark(slot, jumpReason);
      reason = jumpReason;
      return ok;
    }
    if (action == camera_actions::saveBookmark(slot)) {
      const bool ok = saveCameraBookmark(slot, std::string());
      reason = ok ? "saved" : "refused";
      return ok;
    }
    if (action == camera_actions::deleteBookmark(slot)) {
      const bool ok = g_cameraBookmarks.remove(slot);
      reason = ok ? "deleted" : "empty";
      if (ok && g_renderer) g_renderer->clearCameraPreset(slot - 1);
      return ok;
    }
  }
  reason = "unhandled";
  return false;
}

// One key edge, from the window procedure or the acceptance driver. The focus
// rule is consulted FIRST, before the table: a text field owns every keystroke
// while it has focus, including keys that are also bound.
bool dispatchHotkey(unsigned vk, bool ctrl, bool alt, bool shift, bool character,
    std::string& action, std::string& result) {
  if (!tf2::native::shouldDispatchHotkey(g_textFieldFocused, character)) {
    ++g_hotkeySuppressedByFocus;
    // Both the product counter and the table's own count move, so the summary
    // line and the table cannot disagree about how often focus won.
    g_keyBinds.noteSuppressedByFocus();
    action.clear();
    // The message names the rule, not just the failure: a user who wonders why
    // F1 did nothing inside the name field gets "suppressed-by-focus" in the
    // trace rather than silence.
    result = "suppressed-by-focus";
    return false;
  }
  tf2::native::KeyChord chord;
  chord.vk = vk;
  chord.ctrl = ctrl;
  chord.alt = alt;
  chord.shift = shift;
  const auto dispatched = g_keyBinds.dispatch(chord);
  if (dispatched.result != tf2::native::KeyDispatchResult::Ok) {
    action.clear();
    // "unbound" is a legal state and is reported as one: there is no fallback
    // key table behind this, by design.
    result = "unbound";
    return false;
  }
  action = dispatched.action;
  g_lastDispatchedAction = action;
  std::string reason;
  handleCameraAction(action, reason);
  result = "ok:" + reason;
  return true;
}
}  // namespace tf2::native::main_internal

// T6.16: the free-camera viewport clip helper (computeViewportScreenRect, in the
// anonymous namespace below) reads the launcher's skip-analysis choice when it
// computes the workspace viewport. Declared here -- above that anonymous
// namespace -- so the helper can see it; the launcher import callbacks further
// down keep using this same object.
static LauncherImportState g_launcherImport;

#include "main_runtime_support.h"

namespace tf2::native::main_internal {
// ---------------------------------------------------------------------------
// T76 (2026-10-29): the T51 HUD block -- its state, the folder picker, the
// layout push and every hud: reading -- moved to src/main_hud.cpp. The hotkey
// table below stays here on purpose: hud-check.sh's mutation-3 deletes the
// registerDefault("hud.toggle", ...) line out of THIS file.



void registerKeybinds(const std::filesystem::path& settingsFile) {
  if (g_keybindsLoaded) return;
  // Camera bookmarks use g_keyBinds. The workspace offers match statistics
  // on F8 before dispatch reaches that camera table.
  g_keybinds.registerDefault("hud.toggle", tf2::native::parseChord("Shift+H"));
  g_keybinds.registerDefault("hud.outline", tf2::native::parseChord("Q"));
  g_keybinds.registerDefault("hud.preview", tf2::native::parseChord("Ctrl+P"));
  g_keybinds.registerDefault("hud.reset", tf2::native::parseChord("Ctrl+Shift+H"));
  // E11: the map-overview show/hide. 2026-11-17 用户拍板：小地图占 M，静音让位。
  // (The first choice for mute was F9 per the lead's earlier note, but F9 is the
  // camera free-fly default -- keybinds.cpp:399 -- and camera-ui-check pins it;
  // the ranked fallback table then picked Ctrl+M. F9 was never touched.)
  // Bare M now reaches this table and the dispatch above returns before the mute
  // branch, so one press cannot do both: this line is the only owner of bare M.
  g_keybinds.registerDefault("hud.overview", tf2::native::parseChord("M"));
  g_keybinds.registerDefault("hud.broadcast", tf2::native::parseChord("E"));
  g_keybinds.registerDefault("ui.matchStats", tf2::native::parseChord("F8"));
  g_keybinds.registerDefault("playback.slower", tf2::native::parseChord("Z"));
  g_keybinds.registerDefault("playback.resetSpeed", tf2::native::parseChord("C"));
  g_keybinds.registerDefault("playback.faster", tf2::native::parseChord("X"));
  // The user's file is applied ON TOP of the defaults, so an action absent from it
  // keeps its default and an action present with an empty value is unbound.
  if (!settingsFile.empty()) g_keybinds.loadFromSettings(settingsFile);
  g_keybindsLoaded = true;
  for (const char* action : {"hud.toggle", "hud.preview", "hud.reset", "hud.overview",
      "hud.outline", "hud.broadcast", "ui.matchStats"}) {
    const auto chord = g_keybinds.actionKey(action);
    traceFmt("hud: keys action=%s chord=%s bound=%d", action,
      tf2::native::formatChord(chord).c_str(), chord.bound() ? 1 : 0);
  }
  // The permanent reading of the 2026-11-17 key decision. It is a trace line and
  // not a help panel on purpose: the product has no user-visible key help for
  // these actions, and inventing one here would ship a text nobody asked for.
  traceFmt("hud: keys minimap=M mute=ctrl+m (mute moved off M 2026-11-17 by user)");
  // Why ctrl+m and not a lone key, as a reading rather than a comment only: the
  // lead's ranked table was walked in order and the first free entry won. Repo
  // search covered native/, tools, *.sh and docs (keys are also written as
  // parseChord("...") strings, which is how F9 was missed the first time):
  //   ctrl+m    chosen -- no reference anywhere before this change
  //   F9        camera.freeFly, keybinds.cpp:399; camera-ui-check pins it
  //   VK_OEM_5  free
  //   VK_PAUSE  free
  //   VK_INSERT name table only (keybinds.cpp:35), never bound
  //   VK_HOME   playback arm in this file (main.cpp:2570)
  //   VK_END    playback arm in this file (main.cpp:2581)
  //   VK_PRIOR  name table only (keybinds.cpp:37), never bound
  //   VK_NEXT   name table only (keybinds.cpp:37), never bound
  //   VK_DELETE reserved for the N16 splitview contract
  //             (docs/N16-SPLITVIEW-CONTRACT-2026-11-16.md:303), unbound on purpose
  traceFmt("hud: keys mute-candidates ctrl+m=chosen f9=camera.freeFly oem5=free "
      "pause=free insert=unused home=playback end=playback prior=unused next=unused "
      "delete=reserved-n16");
}

// I1 (2026-11-23): one request to watch the next / previous player, from the
// mouse (left = next, right = previous, as in TF2 spectating and CS2) or from a
// camera script. It reuses the N13 follow queue -- FollowAction::Next/Prev, the
// same validator, the same director hand-off and the same follow: trace lines
// --follow-action next|prev already produces -- so a click and a command-line
// action cannot disagree about who is "next". Refused, with the reason traced, in
// free-look / free-fly (the camera is the user's there, as agreed), while the map
// overview owns the mouse, and with no demo playing.
std::uint32_t g_playerSwitchRequests = 0;
std::uint32_t g_playerSwitchRefused = 0;

bool requestPlayerSwitch(bool next, const char* source, std::string* reasonOut) {
  using tf2::native::CameraMode;
  const char* reason = "queued";
  bool accepted = false;
  const CameraMode mode = (g_paneSplit && g_activePane == 1u) ? g_pane1CameraMode.mode() : g_cameraMode.mode();
  const std::uint32_t switchPane = (g_paneSplit && g_activePane == 1u) ? 1u : 0u;
  if (!g_playback.enabled) {
    reason = "no-demo";
  } else if (mode == CameraMode::FreeLook) {
    reason = "free-look";
  } else if (g_cameraDirector.freeFly()) {
    reason = "free-fly";
  } else if (tf2::native::mapOverviewOpen()) {
    reason = "overview-open";
  } else if (!followQueuePush(next ? tf2::native::FollowAction::Next : tf2::native::FollowAction::Prev, -1,
      static_cast<std::int32_t>(switchPane))) {
    reason = "queue-full";
  } else {
    accepted = true;
  }
  if (accepted) ++g_playerSwitchRequests; else ++g_playerSwitchRefused;
  traceFmt("input: player-switch dir=%s source=%s mode=%s pane=%u result=%s reason=%s requests=%u refused=%u",
    next ? "next" : "prev", source ? source : "-", tf2::native::cameraModeName(mode),
    switchPane, accepted ? "ok" : "refused", reason,
    static_cast<unsigned>(g_playerSwitchRequests), static_cast<unsigned>(g_playerSwitchRefused));
  if (reasonOut) *reasonOut = reason;
  return accepted;
}

bool requestFollowPlayerEntity(std::int32_t entity, const char* source) {
  bool ok = false;
  if (g_playback.enabled && entity >= 0) {
    ok = followQueuePush(tf2::native::FollowAction::Select, entity,
      static_cast<std::int32_t>((g_paneSplit && g_activePane == 1u) ? 1u : 0u));
  }
  traceFmt("ui: shell player-panel select entity=%d source=%s ok=%d",
    static_cast<int>(entity), source ? source : "-", ok ? 1 : 0);
  return ok;
}
}  // namespace tf2::native::main_internal

#include "main_d2d_callbacks.h"

namespace tf2::native::main_internal {

bool toggleProductFullscreen(const char* source) {
  if (!g_productWindow) return false;
  // Owner 2026-12-03: the launcher (D2D startup) stage does not support
  // fullscreen -- F11/Alt+Enter/menu must be ignored there. Fullscreen stays a
  // workspace/playback action (S1). The arm is central so every caller obeys it.
  if (g_d2dShellMode && g_d2dRuntime.enabled()
      && g_d2dRuntime.stage() == tf2::native::ShellStage::Startup) {
    traceFmt("window: fullscreen refused source=%s reason=launcher",
      source ? source : "-");
    return false;
  }
  const bool wanted = !windowFullscreen();
  const bool applied = setWindowFullscreen(g_productWindow, wanted, g_windowSizePinned, source);
  if (applied && !wanted) releaseFullscreenFreeCapture(g_productWindow);
  // The reading the gate pins: what was asked, whether it happened, and the state
  // the product is in now. A refused toggle and a toggle that happened stay
  // different lines even though both leave the window in the same place.
  traceFmt("window: fullscreen toggle source=%s wanted=%d applied=%d fullscreen=%d",
    source ? source : "-", wanted ? 1 : 0, applied ? 1 : 0, windowFullscreen() ? 1 : 0);
  return applied;
}

// N16 (2026-11-23): picture in picture's layout, scriptable for the same reason
// the fullscreen toggle above is -- a gate has to prove the inset rectangles
// without a synthetic mouse click. --pane-layout and the camera script's
// 'pane-layout' step both end here, so the value the renderer holds is written in
// exactly one place and the trace names which source set it.
bool setPaneLayoutNamed(const char* name, const char* source, std::string* applied) {
  if (!name || !name[0]) return false;
  PaneLayout layout = PaneLayout::Split;
  if (std::strcmp(name, "pip") == 0) {
    layout = PaneLayout::Pip;
  } else if (std::strcmp(name, "split") != 0 && std::strcmp(name, "side") != 0) {
    return false;
  }
  if (!g_renderer) return false;
  g_renderer->setPaneLayout(layout);
  const std::string now = paneLayoutName(g_renderer->paneLayout());
  if (applied) *applied = now;
  // Reported in the state the product is in, and with whether a split is
  // composing two panes at all: a layout on a single-pane run changes no pixel,
  // and the line says so instead of implying the inset exists.
  traceFmt("paneLayout: layout=%s source=%s split=%d",
    now.c_str(), source ? source : "-", g_paneSplit ? 1 : 0);
  return true;
}

inline bool g_returnToLauncherRequested = false;
inline std::uint64_t g_demoSessionGeneration = 0;

}  // namespace tf2::native::main_internal
