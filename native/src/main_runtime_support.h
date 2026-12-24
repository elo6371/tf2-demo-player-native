#include "main_frame_prop_flags.h"
#include "free_cam_path.h"
#include "main_clip_tools.h"
#pragma once
// Modularized from main.cpp: runtime helper structs, path/asset/mesh/material helpers.
namespace {

// T105: the value-less diagnostics that used to be claimed from here live in
// native/src/main_cli.h (kValueLessFlagTable). See the call site in the argument
// loop's fall-through branch: the else-if chain cannot grow a branch (C1061), and
// a switch nobody parses is a measurement nobody took, so the value-less switches
// are matched by name in a callee and everything else keeps D-23's
// record-and-continue behaviour.
//
// `--entity-tint-mutation` is the negative control for the team-tint fix and
// `--world-tile-fill` asks for the per-material tile-fill ledger; both exist so a
// gate can show its claim going RED, so both have to be reachable from a command
// line without a branch of their own.


// T61: pick the sequence a player model plays for a drive state.
//
// The sequence table is the model's own; this does not invent one. The whole of
// the choice -- the needle lists, the two match modes, the one-frame-pose
// staircase and the return order -- lives in animation_sequence_match.h, because
// the probe (native/tools/model_pose_probe.cpp) has to reach the same answer as
// the product. A second copy of it here is how the two come to disagree, and a
// review of the first draft of this change named exactly that duplication.
//
// MOVING uses the T61.1 rules: a whole token (never a substring, so "walk" is
// not inside "airwalk"), and among the labels carrying the token, the one whose
// FIRST token is the needle wins -- run_PRIMARY is a cycle, while
// layer_AttackStandMelee_runS_arms merely mentions "run".
//
// IDLE uses the same token and primary-action rules: stand_PRIMARY is a generic
// standing cycle, while AttackStand_PRIMARY is an attack action, not idle.
//
// Returns -1 when the table has no such label; the caller then leaves the entity
// alone rather than forcing sequence 0, which on a player model is a stand pose
// and would read as "idle works" for the wrong reason.
std::int32_t choosePlayerAnimationSequence(
    const tf2::native::AnimationBinding& binding,
    bool moving,
    std::string* label) {
  const auto labelAt = [&binding](std::size_t index) -> const std::string& {
    return binding.anims.sequences[index].label;
  };
  // animDesc is an index into the animation descriptor table, not a
  // descriptor: a sequence with -1 or an out-of-range index carries no
  // frames and cannot pose anything.
  const auto frameCountAt = [&binding](std::size_t index) -> std::int32_t {
    const auto& sequence = binding.anims.sequences[index];
    if (sequence.animDesc < 0
        || static_cast<std::size_t>(sequence.animDesc) >= binding.anims.animations.size()) {
      return 0;
    }
    return binding.anims.animations[static_cast<std::size_t>(sequence.animDesc)].frameCount;
  };
  return tf2::native::chooseSequenceByNeedles(
      binding.anims.sequences.size(), labelAt, frameCountAt,
      moving ? tf2::native::kMovingNeedles : tf2::native::kIdleNeedles,
      moving ? tf2::native::kMovingNeedleCount : tf2::native::kIdleNeedleCount,
      tf2::native::SequenceMatchMode::WholeToken,
      label);
}

// T76: the TF2_NATIVE_TRACE checkpoint channel (TEMP DIAGNOSTIC, 2026-10-09
// entity-material wiring regression) moved to src/main_trace.cpp; its
// declarations are in main_internal.h.


// T51: the HUD row's own ids. Chosen above the base block (4110+) rather than
// interleaved with it, so a later base control cannot collide with one of these.
bool g_orbiting = false;
float g_workspaceChaseYawOffset = 0.0f;
float g_workspaceChasePitch = 0.0f;
bool g_workspaceFreeDrag = false;
bool g_workspaceCameraEnabled = false;
bool g_workspaceFollowOverride = false;
std::int32_t g_workspaceViewModelOwner = -1;
struct WorkspaceCameraPose {
  float eye[3]{};
  float pitch = 0.0f;
  float yaw = 0.0f;
  bool valid = false;
  std::int32_t entityIndex = -1;
  std::int32_t deathTick = -1;
  bool observedDead = false;
};
WorkspaceCameraPose g_workspaceFreeCamera;
WorkspaceCameraPose g_workspaceDeathCamera;
WorkspaceCameraPose g_povHoldCamera;
bool g_povDemoHasRecorderView = false;
bool g_povTargetLeftPvs = false;
bool g_povHeldTargetDead = false;
std::int32_t g_povDesiredTargetEntity = -1;
std::string g_povHeldTargetName;
tf2::native::DemoRecordingClassification g_recordingClassification;
std::size_t g_entityHistoryGapCount = 0;
std::chrono::steady_clock::time_point g_povWorkspaceOpenedAt;
bool g_povWorkspaceTimerStarted = false;
enum class WorkspaceDeathView { Killer = 1, Teammate, Hold };
WorkspaceDeathView g_workspaceDeathView = WorkspaceDeathView::Killer;
std::vector<tf2::native::D2dPlayerRow> g_workspacePlayerRows;
float g_workspaceDemoAngles[2]{};
POINT g_lastMouse{};

// T54: the logs panel's startup options. Parsed in the main argument loop and
// consumed once the window exists; the panel itself lives in logstf_panel.cpp
// so main.cpp only forwards messages to it.
tf2::native::LogsPanelOptions g_logsPanelOptions;
bool g_logsPanelArgumentRejected = false;

// Camera mode machine (T4). The controller owns the mode and the SPACE
// single/double classification; the per-scene-tick decision is
// decideCameraSceneAction and the counters below are what the trace reports
// and camera-ui-check.sh pins.
// T76: the controller object is defined in src/main_camera.cpp (main_camera.h).
bool g_debugCamera = false;
// D-33b: whether the last world upload had to be rebuilt at the baseline extent,
// set where the rebuild happens (inside reloadGpuResources) and read where the
// atlas budget line is traced (the frame loop, another scope). File scope for the
// same reason the debug camera is: the two places do not share a lambda body.
bool g_worldAtlasFellBack = false;
// D-33b: why the 512 refresh ran. The per-frame atlas line reports this rather than
// the retry plan's own verdict, which is usually WithinBudget and would hide the cause.
const char* g_worldAtlasFallbackReason = nullptr;
// T52: the overlay's toggle. One slot, one owner: main.cpp is the outline's
// owner and no other feature may change the flag while it holds the slot, which
// is what the class enforces rather than documents.
tf2::native::OverlayToggleState g_overlayToggle;
bool g_stackDamageNumbers = true;
// The overlay's OWN mesh source (2026-10-22). The entity pass uploads a mesh
// per drawn instance and the outline joins against those; measured on the
// reference recording it uploads 59 models and never one under "models/player",
// because a player without a demo model path becomes a MARKER in the world pass
// (setInstances draws=96 markers=32) rather than a body. So the overlay uploads
// the nine class models itself, under the exact key EntityModelResolver uses for
// its class fallback, and prefers the world pass's mesh whenever one exists.
std::vector<std::string> g_overlayBindMeshes;
// What the overlay paint produced, set where the paint runs and printed where
// the upload settles. File scope because those are two different blocks: the
// world paint lives in the resource-load block and the upload lives in
// reloadGpuResources. A reading that only lives inside the first one cannot be
// printed by the second.
std::size_t g_overlayPaintedModels = 0;
std::size_t g_overlayPaintedSlots = 0;
std::size_t g_staticPropPaintedModels = 0;
std::size_t g_staticPropPaintedSlots = 0;
std::size_t g_overlaySampledTicks = 0;
// G-2: the rowsHash the pose trace emitted for each entity on the frame being
// drawn, checked against the hash the renderer uploaded once the draw returns.
// A trace that measured a matrix the GPU never saw shows up as a mismatch
// instead of as a reading nobody can audit.
struct TracedRowsHash {
  std::int32_t entityIndex;
  std::uint32_t rowsHash;
  // A1d: the rows the overlay silhouette SHOULD have uploaded for this entity,
  // built from the same placement with the overlay's own rule. Checked against
  // the silhouette pass after the draw; 0 means this frame had no expectation.
  std::uint32_t overlayRowsHash;
};
std::vector<TracedRowsHash> g_tracedRowsHashes;
std::size_t g_overlayFramesWithList = 0;
// What the last built list contained, as scalars so the trace prints one line
// whatever the list size. `lastDisabled` is the one that makes "the toggle is
// off" a COUNT (every sampled player was refused because the overlay is off)
// rather than an absence of output.
struct OverlayStats {
  std::size_t lastSubmitted = 0;
  std::size_t lastRed = 0;
  std::size_t lastBlue = 0;
  std::size_t lastUnknown = 0;
  std::size_t lastNoMesh = 0;
  std::size_t lastNoOrigin = 0;
  std::size_t lastDisabled = 0;
  std::size_t lastSamples = 0;
  // Where the submitted silhouettes got their mesh. Both are printed and both
  // are asserted: submitted == poseWorld + poseBind is the claim that every
  // silhouette has a declared pose source, and poseBind is the number that goes
  // to 0 on the day the world pass draws player bodies -- the overlay's own
  // mesh upload retires itself instead of needing a patch.
  std::size_t lastPoseWorld = 0;
  std::size_t lastPoseBind = 0;
  // T52 A3b: items whose entity index matched no draw at all -- the silhouette
  // has no body behind it on this frame. Zero is the contract: the overlay's
  // sample set is filtered by the same corpse/camera rules the world pass
  // applies, so "an outline where the picture has nobody" is a red, not a pose
  // reading.
  std::size_t lastJoinMissed = 0;
};
OverlayStats outlineStats{};
// The tier is the performance dial; the product default is every tick.
tf2::native::OverlaySampleTier overlaySampleTier = tf2::native::OverlaySampleTier::EveryTick;
float g_debugCameraEye[3] = {0.0f, 0.0f, 0.0f};
float g_debugCameraPitch = 0.0f;
float g_debugCameraYaw = 0.0f;
// GATE-T62-2 R1 (2026-11-26): the Source chase camera. Nothing in this file
// computes or applies a chase pose unless --chase-camera was given, so a
// default-off run draws exactly the frames the product build draws.
bool g_chaseCamera = false;
float g_chaseCameraEye[3] = {0.0f, 0.0f, 0.0f};
float g_chaseCameraPitch = 0.0f;
float g_chaseCameraYaw = 0.0f;
bool g_chaseCameraHasPose = false;
tf2::native::ChaseCameraState g_chaseCameraState;
std::uint64_t g_chaseCameraFrames = 0;
// Test-only (GATE-T62-2 negative control N2): when > 0 both clamp ends of the
// distance become this number, so a known wall can be approached from a fixed
// distance. 0 (default) means the real 16/96 clamp ([S] c_baseplayer.h:61-62).
float g_chaseCameraDistanceOverride = 0.0f;
// A bare --chase-camera-distance is refused by name with a non-zero exit; a
// silent fall-through would make a malformed invocation look like a default run.
bool g_chaseCameraDistanceRejected = false;
// --debug-camera wins over --chase-camera at every write site. One predicate
// means "both flags given" can never make the trace say chase while the debug
// camera draws (the T84 class of defect: trace reports the request).
bool chaseCameraActive() { return g_chaseCamera && !g_debugCamera; }
// §17.3b: the entity the DRAW pose this frame came from, or -1 when no camera arm
// claimed one. A single writer publishes it; the frame states it to the hud: target
// line and stops guessing at draw time, where the per-frame camera arms only run
// while their own mode is selected.
std::int32_t g_hudPoseEntity = -1;
// F1 (2026-11-30 owner ruling): the map's collision world is built once from the
// same BSP bytes the pakfile reader gets, so the chase sweep can be graded
// against real brush geometry instead of trace=nullptr. Nothing outside the
// chase path reads it; a map whose collision lumps refuse to parse leaves it
// empty and the sweep falls back to "no data" (traced=0), never a fake clear.
tf2::native::CollisionWorld g_chaseCollisionWorld;
bool g_chaseCollisionReady = false;

// HullTraceFn -> traceCollisionWorldHull adapter. user is the CollisionWorld.
bool chaseCollisionTrace(const float origin[3], const float end[3], float hullHalf,
    float /*sweepStep*/, void* user, tf2::native::HullTraceResult& out) {
  const auto* world = static_cast<const tf2::native::CollisionWorld*>(user);
  if (!world) return false;
  tf2::native::CollisionTraceResult hit;
  if (!tf2::native::traceCollisionWorldHull(*world, origin, end, hullHalf,
      tf2::native::kMaskSolidCamera, hit)) return false;
  out.fraction = hit.fraction;
  out.endPosition[0] = hit.endPosition.x;
  out.endPosition[1] = hit.endPosition.y;
  out.endPosition[2] = hit.endPosition.z;
  out.normal[0] = hit.plane.normal[0];
  out.normal[1] = hit.plane.normal[1];
  out.normal[2] = hit.plane.normal[2];
  out.startSolid = hit.startSolid;
  return true;
}

// R1-d: the one place the diagnostic camera (debug or chase) is written, so the
// three previously duplicated if/else sites cannot drift apart. Debug wins.
void applyDiagnosticView(tf2::native::Renderer& renderer) {
  if (g_debugCamera) {
    renderer.setObserverDemoViewWorld(g_debugCameraEye[0], g_debugCameraEye[1],
      g_debugCameraEye[2], g_debugCameraPitch, g_debugCameraYaw);
  } else if (chaseCameraActive() && g_chaseCameraHasPose) {
    renderer.setObserverDemoViewWorld(g_chaseCameraEye[0], g_chaseCameraEye[1],
      g_chaseCameraEye[2], g_chaseCameraPitch, g_chaseCameraYaw);
  }
}
// T76: the last applied mode is defined in src/main_camera.cpp (it is written by
// jumpToCameraBookmark there and read by handleCameraAction, which T76 stage 4
// moved to the namespace block at the top of this file).

// T50. The camera director owns the freeze rule and the camera operations; the
// bookmark store owns the named positions. T76: both objects are defined in
// src/main_camera.cpp with the pose/bookmark functions, and T76 stage 4 moved
// the shared key table up to the namespace block at the top of this file so
// src/camera_script.cpp can name it; registerKeybinds and the window
// procedure's key arm stay here.
std::uint32_t g_cameraFollows = 0;       // scene ticks that followed an observe target
std::uint32_t g_cameraHoldsNoTarget = 0; // scene ticks with no target: camera held, never moved
std::uint32_t g_cameraFreezeFrames = 0;  // free-look scene ticks: nothing fed the camera
// Frames on which a pending camera MODE change reached the renderer. T93-B: the
// scene block below runs only when the demo clock moves, so a mode set while
// paused used to reach no frame at all and had no reading anywhere.
std::uint32_t g_cameraModeApplies = 0;
// The mode the FRAME loop last applied. Deliberately not g_lastAppliedCameraMode:
// the action handler writes that one on the keystroke (main.cpp:635, :646), so
// comparing against it would make a mode set while paused look already applied --
// the exact false green T85 defect B is about.
tf2::native::CameraMode g_frameAppliedCameraMode = tf2::native::CameraMode::FirstPerson;
// U4 step 3: the pane the pointer/keyboard spoke to last, and whether the frame
// is split at all. The window procedure needs both as file-scope state (the
// --pane-split flag itself is a local of main), and both are inert unless
// g_paneSplit is true -- which is what keeps the single-pane path the same code
// it was.
bool g_paneSplit = false;
tf2::native::PopoutDualPaneState g_popout;
bool g_workspaceSplitDrag = false;
float g_workspaceSplitFraction = 0.5f;
std::uint32_t g_activePane = 0;
// Pane 1's own camera mode, its applied-mode latch and its follow director. The
// pane starts in FreeLook (set where paneSplit is declared) so a split opens
// exactly as step 2b drew it: the second pane is an orbit pose until the user
// selects it and cycles.
tf2::native::CameraModeController g_pane1CameraMode;
tf2::native::CameraMode g_pane1ModeApplied = tf2::native::CameraMode::FreeLook;
std::uint32_t g_pane1ModeApplies = 0;
tf2::native::SpectateDirector g_pane1Director;
std::int32_t g_pane1PendingPick = -1;
std::int32_t g_pane1Target = -1;
bool g_pane1FollowPinned = false;
std::uint32_t g_pane1Commands = 0;
std::uint32_t g_pane1CommandRejected = 0;
// Pane 1's camera trace is printed on CHANGE of (mode, target, source): the same
// reason the relay's camera line is throttled -- a line per frame is what made a
// previous longest trace unreadable.
std::int32_t g_pane1TraceMode = -1;
std::int32_t g_pane1TraceTarget = -2;
std::int32_t g_pane1TraceSource = -1;
std::int32_t g_pane1TraceHidden = -2;
// Pane 1's pick is handed to its director at the frame the slot table exists, and
// the director's answer (manualPicks/manualRejected) only exists after its own
// update later in that frame. These three carry the handoff across that gap so the
// trace can say accepted=0 instead of leaving the run looking like a pick nobody
// made. Measured defect this exists for: adopting the pick before any snapshot
// existed spent it on the first empty update and left target1=-1 for the whole run.
std::int32_t g_pane1PickAwaiting = -1;
std::uint32_t g_pane1PickAcceptedBefore = 0;
std::uint32_t g_pane1PickRejectedBefore = 0;
// §17.4: pane 1's free-look pose. Pane 0's is g_workspaceFreeCamera above; a
// second pane needs a second accumulator, or the two panes would share one eye.
// valid=false means the pane has not engaged its free camera yet, so its orbit
// pose keeps drawing until a key or a left drag asks for the free one.
WorkspaceCameraPose g_pane1FreeCamera;
// Which pane the live left-drag free camera belongs to. g_lastMouse is shared
// because only one drag can be in flight at a time.
tf2::native::FreeCamMouseLockState g_freeCamLock;
std::int32_t g_fullscreenFreeTarget[2] = {-1, -1};
bool g_freeCameraSmoothEnabled = true;
float g_freeCameraSpeedScale = 1.0f;
tf2::native::main_internal::FreeCamPath g_freeCamPath;
std::filesystem::path g_activeDemoFilePath;
std::string g_activeMapName;
bool g_rawFreeLookActive = false;
tf2::native::FreeCameraDampedLook g_freeCameraDampedLook;
bool g_cameraSplineSmoothEnabled = true;

bool computeViewportScreenRect(HWND window, RECT& outScreenRect) {
  if (!window || !IsWindow(window)) return false;
  RECT client{};
  if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0) return false;
  RECT localRect = client;
  if (window != g_popout.window && !windowFullscreen() && g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace) {
    const auto layout = tf2::native::computeWorkspaceLayout(
      static_cast<unsigned>(client.right), static_cast<unsigned>(client.bottom),
      static_cast<float>(GetDpiForWindow(window)) / 96.0f, !g_launcherImport.skipAnalysis,
      g_d2dRuntime.workspacePlayerPanelWidth());
    if (layout.viewport.valid()) {
      localRect.left = (std::max)(client.left, static_cast<LONG>(std::floor(layout.viewport.x)) + 1);
      localRect.top = (std::max)(client.top, static_cast<LONG>(std::floor(layout.viewport.y)) + 1);
      localRect.right = (std::min)(client.right, static_cast<LONG>(std::ceil(layout.viewport.right())) - 1);
      localRect.bottom = (std::min)(client.bottom, static_cast<LONG>(std::ceil(layout.viewport.bottom())) - 1);
    }
  }
  if (localRect.right - localRect.left < 4 || localRect.bottom - localRect.top < 4) return false;
  POINT tl{localRect.left, localRect.top};
  POINT br{localRect.right, localRect.bottom};
  if (!ClientToScreen(window, &tl) || !ClientToScreen(window, &br)) return false;
  outScreenRect = RECT{tl.x, tl.y, br.x, br.y};
  return outScreenRect.right > outScreenRect.left && outScreenRect.bottom > outScreenRect.top;
}

void resetFreeCamLookState(bool keepDrag) {
  g_workspaceFreeDrag = keepDrag;
  g_rawFreeLookActive = false;
  g_freeCameraDampedLook.reset();
}

bool isFreeCamPaneInFreeLook(std::uint32_t pane) {
  const auto activeMode = (g_paneSplit && pane == 1u)
    ? g_pane1CameraMode.mode() : g_cameraMode.mode();
  return activeMode == tf2::native::CameraMode::FreeLook;
}

void engageFreeCamMouseLock(HWND window, std::uint32_t pane) {
  g_freeCamLock.engage(window, pane, g_textFieldFocused, windowFullscreen(),
    computeViewportScreenRect, resetFreeCamLookState);
}

void releaseFreeCamMouseLock(HWND window) {
  g_freeCamLock.release(window, resetFreeCamLookState);
}

void suspendFreeCamMouseLockForAlt(HWND window) {
  g_freeCamLock.suspendForAlt(window, resetFreeCamLookState);
}

void resumeFreeCamMouseLockAfterAlt(HWND window) {
  g_freeCamLock.resumeAfterAlt(window, g_workspaceSplitDrag, g_textFieldFocused,
    isFreeCamPaneInFreeLook, computeViewportScreenRect, resetFreeCamLookState);
}

void releaseFullscreenFreeCapture(HWND window) {
  if (!g_freeCamLock.hasAnyCaptureState()) return;
  releaseFreeCamMouseLock(window);
}

// U4 step 3: one SPACE edge, routed to whichever pane is active. Pane 0's body is
// the pre-existing path unchanged; pane 1 has its own controller and its own
// demo-view latch. Returns true when the active pane's mode moved, so the caller
// updates the UI exactly like the single-pane arm always did.
// The three mode names --pane-mode accepts. Spelled here rather than reusing an
// index, so a typo on the command line is a rejected flag and not a mode.
bool paneCameraModeFromName(const wchar_t* name, tf2::native::CameraMode& out) {
  if (wcscmp(name, L"first") == 0) { out = tf2::native::CameraMode::FirstPerson; return true; }
  if (wcscmp(name, L"third") == 0) { out = tf2::native::CameraMode::ThirdPerson; return true; }
  if (wcscmp(name, L"free") == 0) { out = tf2::native::CameraMode::FreeLook; return true; }
  return false;
}

bool cycleActivePaneCameraMode(std::uint32_t nowMs) {
  using namespace tf2::native;
  if (g_paneSplit && g_activePane == 1u) {
    if (!g_pane1CameraMode.spacePress(nowMs)) return false;
    if (g_pane1CameraMode.mode() != CameraMode::FirstPerson && g_renderer) {
      // Leaving first person releases the pane's demo eye at once, for the same
      // reason pane 0 does: an orbit fighting a stale eye for one frame.
      g_renderer->clearPaneCameraDemoView(1u);
      g_pane1ModeApplied = g_pane1CameraMode.mode();
    }
    return true;
  }
  if (!g_cameraMode.spacePress(nowMs)) return false;
  if (!g_workspaceCameraEnabled && g_cameraMode.mode() != CameraMode::FirstPerson && g_renderer) {
    // Leaving first-person must release the demo eye immediately, not at the next
    // scene tick, or the orbit would fight a stale observer view for one frame.
    g_renderer->clearObserverDemoView();
    g_lastAppliedCameraMode = g_cameraMode.mode();
  }
  return true;
}
// T80: did the scene tick that is being drawn give the camera a real eye? False
// means the demo's own view was missing or implausible (SourceTV reports
// eye=0,0,0), so the spectate relay's focus is the only thing that can place the
// camera, and it is applied at a distance in MAP units rather than at the
// shipped orbit's fraction of the map.
bool g_cameraDemoViewUsable = false;
// T80: how far the relayed target is watched from, in map units. 260 is roughly
// three player heights: close enough to read the pose and the weapon, far enough
// that the near plane never cuts into the model. It is a product constant, not a
// gate constant -- the gate asserts the focus, which is unchanged.
constexpr float kSpectateOrbitWorldUnits = 260.0f;
// T81: the spectator camera the relay places when the demo names no eye.
// TF2's eye height is 64 units above the origin (VEC_VIEW); the camera stands a
// little higher and 200 units behind so the watched player's body, weapon and
// the ground they are standing on are all in frame. These are framing constants,
// not measurement thresholds: no gate asserts them, the gates assert the focus.
constexpr float kSpectatorEyeHeight = 68.0f;
// T81: the camera stands AT the watched player's eye, not behind them. Behind is
// what a third-person spectator camera does, and it was the first version of this
// change -- but at 200 units the eye lands inside the wall the player is standing
// next to on roughly every tick of a real match (measured on koth_ashville and
// pl_upward: the frame is then filled with the inside of a building and the player
// is occluded). The player's own eye is a position the demo itself guarantees is
// outside geometry, because the player is looking from it.
constexpr float kSpectatorBackUnits = 0.0f;
// T81: placed-once-per-change trace so a long run does not print a line a frame.
float g_spectateCameraLastEye[3] = {0.0f, 0.0f, 0.0f};
bool g_spectateCameraEyePrinted = false;
// T81: the entity whose eye the relay camera is standing in, or -1. Its own model
// is removed from the submitted set for the same reason a first-person game hides
// the player's body: the camera is inside it, and a rendered head at the near
// plane is not a picture. This is a CAMERA rule, not a corpse rule -- it is
// independent of m_lifeState and it applies to a living player.
std::int32_t g_spectateCameraHiddenEntity = -1;
// U4 step 3: the body PANE 1's camera stands inside. The relay's rule (T81) hides one
// body for the whole frame; with a second pane there is a second candidate, and the
// model instance list is built before the pane camera block decides, so this is the
// answer the NEXT frame's filter uses -- the same one-frame lag the pane-0 rule has
// had since T81. Both are unioned into one hide set: the list is frame-global, so a
// body hidden for either pane is out of the picture for both. That is a documented
// cost of one shared instance list, not a claim that the panes hide independently.
std::int32_t g_pane1CameraHiddenEntity = -1;
std::uint32_t g_spectateCameraHiddenInstances = 0;
// task-30 diagnostic arm: put the observed player body back in the frame WITHOUT
// moving the camera, so an A/B changes exactly one thing -- whether that body is
// submitted -- and a pixel difference can be blamed on visibility, not projection.
// Default off; off means the frame a build without this switch draws, byte for byte.
bool g_worldShowOwnBody = false;

// N12-A: the demo's eye is the origin PLUS m_vecViewOffset[2].
//
// The cmdinfo viewOrigin a demo packet carries is the player's FOOT origin: the
// oracle's dem_packet decode measured viewOrigin - m_vecOrigin == (0,0,0) on
// every comparable tick (N12-ORACLE/README.md:22-24). The 6/6 axis agreement
// recorded before this change therefore proves the cmdinfo chain parses
// correctly and, in the same measurement, that the camera was standing on the
// player's feet. The offset is a real netprop and not a per-class table:
// 75.000072 on a Sniper, 68.000065 on a Demoman, 45.000043 crouched, all read
// out of the demo's own property stream.
//
// Read it in two steps, exactly like m_vecOrigin (entity_model.cpp:87-91): the
// vector's z lands in the scalar sibling "m_vecViewOffset[2]" and its value is
// in that Float's .x field. Reading "m_vecViewOffset" as one whole vector
// returns z = 0 forever -- the state this fix exists to remove -- so the
// negative control for this change is a trace line whose offsetZ is 0 on a
// living player.
using tf2::native::readIntSlot;
using tf2::native::readMapIntFast;
using tf2::native::readClrRenderRgba;
using tf2::native::readDynamicBrushAngles;
using tf2::native::readDynamicBrushModelIndex;
using tf2::native::parseDynamicBrushModelToken;
using tf2::native::serverClassMatchesDynamicBrush;
using tf2::native::dynamicBrushRotationRows;
using tf2::native::composeDynamicBrushPose;
using tf2::native::camera_eye::EyeOffsetReading;
using tf2::native::camera_eye::readEyeOffsetZ;
using tf2::native::camera_eye::kCameraEyeBackfillMaxTicks;
using tf2::native::camera_eye::CameraEyeRow;
using tf2::native::camera_eye::lookupCameraEyeRow;
using tf2::native::camera_eye::PovEye;
using tf2::native::camera_eye::filterGameplayFxOutOfPvs;
using tf2::native::camera_eye::RelayEye;
using tf2::native::camera_eye::relayTargetHasPose;
CameraEyeStats g_cameraPovEyeStats;
CameraEyeStats g_cameraRelayEyeStats;
PovEye g_scenePovEye;
std::int32_t g_sceneResolvedServerTick = -1;
std::int32_t g_sceneRequestedServerTick = -1;
RelayEye g_sceneRelayEye;

EyeOffsetReading readFollowEyeOffset(const tf2::native::EntityState& state,
                                     const tf2::native::DemoNetworkSummary& summary,
                                     std::int32_t entity) {
  return tf2::native::camera_eye::readFollowEyeOffset(
    state, summary, static_cast<std::uint16_t>(entity), g_sceneResolvedServerTick, g_sceneRequestedServerTick);
}

RelayEye resolveRelayEye(const tf2::native::EntityState& row,
                         const tf2::native::CameraTickSample* cameraRow,
                         const CameraEyeRow& lookup,
                         const char* rowReject,
                         const EyeOffsetReading& snapshotOffset) {
  return tf2::native::camera_eye::resolveRelayEye(
    row, cameraRow, lookup, rowReject, snapshotOffset, g_sceneResolvedServerTick, g_cameraRelayEyeStats);
}

PovEye resolvePovEye(const std::vector<tf2::native::EntityState>& states,
                     std::uint32_t viewEntity,
                     bool viewEntityKnown,
                     const tf2::native::DemoViewSample& view,
                     const tf2::native::DemoNetworkSummary& summary,
                     std::int32_t sceneServerTick) {
  return tf2::native::camera_eye::resolvePovEye(
    states, viewEntity, viewEntityKnown, view, summary, sceneServerTick, g_cameraPovEyeStats);
}

bool placeSpectatorView(tf2::native::Renderer& renderer,
                        const std::vector<tf2::native::EntityState>& states,
                        std::int32_t targetIndex,
                        const float focus[3],
                        float outEye[3],
                        float outAngles[2],
                        const tf2::native::DemoNetworkSummary& summary,
                        std::int32_t sceneServerTick) {
  tf2::native::camera_eye::SpectatorViewContext<CameraEyeStats> ctx{
    g_cameraRelayEyeStats, g_sceneRelayEye,
    g_sceneResolvedServerTick, g_sceneRequestedServerTick,
    g_worldShowOwnBody, g_spectateCameraHiddenEntity,
    g_spectateCameraEyePrinted, g_spectateCameraLastEye,
    &tf2::native::main_internal::traceFmt
  };
  return tf2::native::camera_eye::placeSpectatorView(
    renderer, states, targetIndex, focus, outEye, outAngles, summary, sceneServerTick, ctx);
}

tf2::native::SpectateDirector g_spectateDirector;
std::int32_t g_spectateManualTarget = -1;
std::uint32_t g_spectateArgumentRejected = 0;
std::int32_t g_spectateLastTarget = -2;
std::int32_t g_spectateLastTransitioning = -1;

// ---------------------------------------------------------------------------
// N13 step 1 (2026-11-15): the follow command's own state.
//
// A follow command is the user SAYING which player to watch. The relay director
// answers the same question every frame and has to, or a death would freeze the
// camera on a corpse. The two must not share one variable: a handover would
// silently un-pin the user, and a pin that OUTRANKS the director is step 2's
// precedence rule, not this change. So the pin lives here, the director is
// untouched, and step 1 changes no camera behaviour. The only thing a command
// hands the relay is a pickManual() request, through a variable of its own,
// because two writers on g_spectateManualTarget could not be told apart in a
// trace (design section 7).
//
// What is new in the trace is the follow: line: what the pin is, what happened
// to it, and -- when it was refused -- that nothing was applied. A run that
// issued no follow command prints no follow: line at all, and no existing line
// changes: that is this step's A8 guardrail.
// ---------------------------------------------------------------------------
tf2::native::FollowTarget g_followTarget;
tf2::native::FollowState g_followState = tf2::native::FollowState::Unset;
tf2::native::FollowReason g_followLastReason = tf2::native::FollowReason::None;
// True when this frame has a snapshot the director would accept. Both the command
// path and the trace read it rather than re-deriving it, so "there is nothing to
// follow yet" cannot mean two different things in one frame.
bool g_followSnapshotReady = false;
// N13 step 1 (revision 2): the argument scan QUEUES commands instead of latching
// one. A gate has to drive sequences -- "select 7, select 7" for A2, "select 7,
// next" for A3 -- and a single latch can only hold the last flag written, so argv
// order was already lost before the first frame ran. The queue is bounded because
// this is a command line, not a script engine: past the bound an item is dropped and
// counted, so an overflowing run is visible instead of silently truncated.
struct FollowQueuedCommand {
  tf2::native::FollowAction action = tf2::native::FollowAction::None;
  std::int32_t entity = -1;
  // §17.4: the pane the command was issued for. -1 keeps the pre-§17.4 meaning
  // -- "the pane selected when the snapshot is ready" -- so command-line runs
  // that never name a pane behave exactly as before; a switch requests the pane
  // it was made on, so a selection change between request and drain cannot move
  // the command to the other pane.
  std::int32_t pane = -1;
};
constexpr std::size_t kFollowQueueMax = 16;
FollowQueuedCommand g_followQueue[kFollowQueueMax];
std::size_t g_followQueueHead = 0;
std::size_t g_followQueueCount = 0;
std::uint32_t g_followQueueOverflows = 0;

// §19.2 (2026-12-08): the ONE zoom reading in the frame, shared by the two
// consumers that must not disagree about it.
//
// The scope view and the crosshair have read this since T77: the visibility row
// track carries a zoomed flag per tick next to the alive/hidden one, and the row
// is the answer for the tick the bodies were drawn at. That read used to live in
// the HUD block, four thousand lines after the per-body drive, which is why the
// gesture layer could not see it -- and a zoomed sniper therefore played the
// plain attack clip while the scope overlay said he was looking down it.
//
// The body it is about is decided HERE and only here, with the same predicate and
// the same fallback the HUD arm has always used, so the crosshair and the scope
// keep exactly the answers they had: the demo eye's player when the eye is
// usable, else whatever body the camera is standing inside
// (g_spectateCameraHiddenEntity, which the relay fallback may clear later in the
// frame). The gesture layer does NOT call this: it reads TF_COND_ZOOMED off the
// body being drawn, which is the per-entity form of the same bit
// ([S] tf_playeranimstate.cpp:920) and is right for a body the single camera
// sample is not about.
bool spectateZoomedBody(std::int32_t& body, const tf2::native::DemoNetworkSummary& summary,
                        std::int32_t sceneTick) {
  body = -1;
  if (!(g_followSnapshotReady && g_cliFirstPerson && !g_debugCamera && !chaseCameraActive()
        && g_cameraMode.mode() == tf2::native::CameraMode::FirstPerson)) {
    return false;
  }
  const auto target = g_cameraDemoViewUsable && g_scenePovEye.offsetApplied
    ? static_cast<std::int32_t>(g_scenePovEye.entityIndex) : g_spectateCameraHiddenEntity;
  const auto limit = summary.playerVisibilityLimitTick;
  if (!(target > 0 && (limit < 0 || sceneTick < limit))) return false;
  const auto found = summary.playerVisibility.find(static_cast<std::uint16_t>(target));
  if (found == summary.playerVisibility.end()) return false;
  const auto& rows = found->second;
  const auto after = std::upper_bound(rows.begin(), rows.end(), sceneTick,
    [](std::int32_t tick, const tf2::native::PlayerVisibilitySample& row) { return tick < row.tick; });
  if (after == rows.begin()) return false;
  // T81: the row's zoomed flag is only ever true for a body that is NOT hidden
  // (demo_header_entity.cpp:740), so a hidden body reads as "not zoomed" -- the
  // same answer the HUD has drawn from since the flag was added.
  body = target;
  return (after - 1)->zoomed;
}

// Declared here because followQueuePush counts an overflow on it; the single
// definition is in the counter block below.
extern std::uint32_t g_followArgumentRejected;

// Append one command, in the order its flag appeared on the command line.
// Overflow is counted both where every unusable argument is counted
// (followArgumentRejected) and on its own counter: "the command line asked for 17
// commands" is not the same reading as "one of them did not parse".
bool followQueuePush(tf2::native::FollowAction action, std::int32_t entity,
    std::int32_t pane = -1) {
  if (g_followQueueCount >= kFollowQueueMax) {
    ++g_followArgumentRejected;
    ++g_followQueueOverflows;
    return false;
  }
  FollowQueuedCommand& slot = g_followQueue[(g_followQueueHead + g_followQueueCount) % kFollowQueueMax];
  slot.action = action;
  slot.entity = entity;
  slot.pane = pane;
  ++g_followQueueCount;
  return true;
}

// Take the OLDEST queued command. The frame site calls this at most once per
// frame and only when the snapshot is ready -- that is what "one command per
// frame, held until it can be applied" means: five flags in one argv spread over
// five frames, and each prints its own follow: line.
bool followQueuePop(tf2::native::FollowAction& action, std::int32_t& entity,
    std::int32_t& pane) {
  if (g_followQueueCount == 0) return false;
  action = g_followQueue[g_followQueueHead].action;
  entity = g_followQueue[g_followQueueHead].entity;
  pane = g_followQueue[g_followQueueHead].pane;
  g_followQueue[g_followQueueHead] = FollowQueuedCommand();
  g_followQueueHead = (g_followQueueHead + 1) % kFollowQueueMax;
  --g_followQueueCount;
  return true;
}
// The pick a successful command asks the director to adopt. Separate from
// g_spectateManualTarget so a --spectate-target run and a --follow-target run can
// never overwrite each other's hand-off.
std::int32_t g_followPendingEntity = -1;
// One command's print intent, set by handleFollowAction and consumed by
// followPublishTrace. A refusal prints even though nothing changed: "the command
// was refused" is a reading no state comparison can express.
bool g_followCommandRefused = false;
std::int32_t g_followCommandEntity = -1;
tf2::native::FollowReason g_followCommandReason = tf2::native::FollowReason::None;
// Latched so the director-refused line prints once on the transition into "the
// pin is not what the relay is watching", never per frame (design section 5.1).
bool g_followDirectorRefused = false;
// The tuple the follow: line last printed. A line that repeats an unchanged tuple
// is exactly the per-frame print the design forbids.
struct FollowPrintKey {
  std::int32_t target = -2;
  std::uint32_t serial = 0;
  tf2::native::SpectateSource source = tf2::native::SpectateSource::None;
  bool pinned = false;
  bool valid = false;
  tf2::native::FollowState state = tf2::native::FollowState::Unset;
  bool nameKnown = false;
};
bool followPrintKeyEqual(const FollowPrintKey& left, const FollowPrintKey& right) {
  return left.target == right.target && left.serial == right.serial
    && left.source == right.source && left.pinned == right.pinned
    && left.valid == right.valid && left.state == right.state
    && left.nameKnown == right.nameKnown;
}
// A5 (section 9.2, the per-item review): the machine itself lives beside the strip's
// composer (timeline_hud.h) so the probe drives the same states without a window; here it
// is only instantiated and ticked. The offset converts a server tick -- which is what an
// anomaly and the strip's axis are written in -- to the playback tick the ledger moves,
// the same conversion the playhead uses.
tf2::native::TimelineReviewMachine g_timelineReview;
std::int32_t g_timelineReviewOffset = 0;
bool g_timelineReviewOpenedByArgument = false;

FollowPrintKey g_followPrintKey;
bool g_followHavePrintKey = false;
// The counters of design section 5.1, one name each. The reject reasons are
// bucketed so the summary can print every one of them, zeros included: a gate
// asserts no-slot=0, it does not infer it from a missing line.
std::uint32_t g_followPicks = 0;
std::uint32_t g_followIdempotent = 0;
std::uint32_t g_followRejects = 0;
std::uint32_t g_followFallbacks = 0;
std::uint32_t g_followPinnedDeaths = 0;
std::uint32_t g_followNameMissing = 0;
std::uint32_t g_followArgumentRejected = 0;
// index-out-of-range, no-slot, not-observable, is-observer, dead, no-candidates,
// no-pov-eye -- followRejectBucket()'s order, which the summary repeats.
std::uint32_t g_followRejectByBucket[7] = {0, 0, 0, 0, 0, 0, 0};
// N13 step 2a (2026-11-22): --follow-sticky. Without it (the default) a pin that
// dies is released for good, exactly as before. With it, the death still releases
// the pin -- the director's "the dead are not drawn" rule is not overridden -- but
// the entity is remembered, and the first frame that sees the SAME entity alive
// and observable again re-pins it through the ordinary one-shot pick path. Any new
// follow command, unfollow, or the slot disappearing forgets it. Every line below
// is reached only when g_followSticky is true, so a run without the switch prints
// the same follow: lines and frames as before.
bool g_followSticky = false;
bool g_followStickyAwaitRespawn = false;
std::int32_t g_followStickyEntity = -1;
std::uint32_t g_followStickyRepins = 0;

// --first-person on (2026-11-22, docs/WORKPLAN-2026-11-22.md P3). The first-person
// pass draws in every single-pane frame once it is enabled (native_renderer_frame.cpp,
// "the single-pane path keeps drawing unconditionally"), which is right for the
// gates that ask for it with --viewmodel and wrong for a viewer who presses Space:
// arms and a gun floating in front of a third-person or free-look camera. Under
// --first-person the pass is held back on every frame whose camera is not standing
// inside a player, and given back, with the newest state the scene produced, on the
// first frame that is. "Standing inside a player" is the decision the world pass
// already makes for hiding that player's own body (g_spectateCameraHiddenEntity,
// written by the eye-resolution block and by the relay), so the two can never
// disagree about where the camera is. Nothing here runs without the switch.
bool g_firstPersonSuppressed = false;
tf2::native::ViewModelDrawState g_firstPersonHeldState;
std::uint32_t g_firstPersonSuppressions = 0;
std::uint32_t g_firstPersonRestores = 0;
constexpr const char* kFirstPersonHeldReason =
  "--first-person: the camera is not standing inside a player";

void firstPersonGate(tf2::native::Renderer& renderer) {
  if (!tf2::native::main_internal::g_cliFirstPerson) return;
  // An explicit --viewmodel (or env override) wins over the implicit default
  // --first-person=on so diagnostic captures like --outline --viewmodel work
  // under --debug-camera unless --first-person on was explicitly requested.
  if (tf2::native::main_internal::g_cliExplicitViewModel
      && !tf2::native::main_internal::g_cliFirstPersonGiven) {
    return;
  }
  const bool standsInPlayer = !g_debugCamera
    && !g_povTargetLeftPvs
    && g_cameraMode.mode() == tf2::native::CameraMode::FirstPerson
    && g_spectateCameraHiddenEntity >= 0
    && (!g_workspaceCameraEnabled || g_workspaceViewModelOwner == g_spectateCameraHiddenEntity);
  const tf2::native::ViewModelDrawState& current = renderer.viewModelState();
  if (!standsInPlayer) {
    // Whatever the scene put there since the last frame is the state to give back
    // later; our own placeholder is the only state that is not.
    if (!g_firstPersonSuppressed || current.reason != kFirstPersonHeldReason) {
      g_firstPersonHeldState = current;
    }
    if (!g_firstPersonSuppressed) {
      g_firstPersonSuppressed = true;
      ++g_firstPersonSuppressions;
      traceFmt("viewmodel: first-person hold suppressions=%u mode=%d debugCam=%d hidden=%d",
        static_cast<unsigned>(g_firstPersonSuppressions),
        static_cast<int>(g_cameraMode.mode()), g_debugCamera ? 1 : 0,
        static_cast<int>(g_spectateCameraHiddenEntity));
    }
    if (current.enabled || current.reason != kFirstPersonHeldReason) {
      tf2::native::ViewModelDrawState held = g_firstPersonHeldState;
      held.enabled = false;
      held.reason = kFirstPersonHeldReason;
      renderer.setViewModelState(held);
    }
  } else if (g_firstPersonSuppressed) {
    g_firstPersonSuppressed = false;
    ++g_firstPersonRestores;
    renderer.setViewModelState(g_firstPersonHeldState);
    traceFmt("viewmodel: first-person release restores=%u entity=%d enabled=%d",
      static_cast<unsigned>(g_firstPersonRestores),
      static_cast<int>(g_spectateCameraHiddenEntity), g_firstPersonHeldState.enabled ? 1 : 0);
  }
}

// GATE-T62-2 R1 (2026-11-26): one frame of the Source chase camera, from the
// arithmetic in chase_camera.h to the pose the renderer draws with. Called once
// per scene tick while --chase-camera is on (and --debug-camera is not), then
// re-stated before the draw next to the debug camera, because the pose sync
// between the scene tick and the draw can clear the demo view.
void applyChaseCamera(tf2::native::Renderer& renderer, const float targetEye[3],
    bool targetResolved, float pitch, float yaw, std::int32_t tick,
    std::int32_t viewEntity, std::int32_t viewClass, const char* viewClassSrc) {
  // (0,0,0) is finite and the arithmetic would happily place a camera there, so
  // an unresolved target is refused by provenance before any number is read
  // (pose-gate review 2026-11-26). A stale pose is cleared with it.
  if (!targetResolved || !targetEye) {
    g_chaseCameraHasPose = false;
    traceFmt("chase: tick=%d refused=no-target", tick);
    return;
  }
  tf2::native::ChaseCameraConfig config;
  // Test-only override: min == max forces the sweep distance whatever the
  // target does, which is what N2 needs against a known wall.
  if (g_chaseCameraDistanceOverride > 0.0f) {
    config.minDistance = g_chaseCameraDistanceOverride;
    config.maxDistance = g_chaseCameraDistanceOverride;
  }
  tf2::native::ChaseCameraView view;
  // A player target always animates, so [S] c_baseplayer.cpp:1541-1544 resets
  // the distance to the maximum and the growth rate never shows; the state is
  // still carried so R1.1 measures the same distance this point used.
  // F1 (owner ruling 2026-11-30): the sweep runs against the map's real brush
  // geometry; dt is the fixed demo tick step (SpectateDirector::kTickRate), never
  // the wall clock. With no collision world the adapter is absent and the sweep
  // reports traced=0 rather than a fake clear.
  const float chaseDeltaSeconds =
    1.0f / static_cast<float>(tf2::native::SpectateDirector::kTickRate);
  tf2::native::chaseCameraView(g_chaseCameraState, config, targetEye, pitch, yaw,
    g_chaseCollisionReady ? &chaseCollisionTrace : nullptr,
    g_chaseCollisionReady ? static_cast<void*>(&g_chaseCollisionWorld) : nullptr,
    chaseDeltaSeconds, view);
  // valid covers the target/forward/viewpoint failures; the finite check below
  // is the second gate, so a future arithmetic change cannot slip a NaN into
  // the renderer by forgetting to clear the flag (lead review P2, 2026-11-26).
  if (!view.valid) {
    g_chaseCameraHasPose = false;
    traceFmt("chase: tick=%d refused=invalid-view", tick);
    return;
  }
  if (!std::isfinite(view.eye[0]) || !std::isfinite(view.eye[1])
      || !std::isfinite(view.eye[2])) {
    g_chaseCameraHasPose = false;
    traceFmt("chase: tick=%d refused=non-finite eye", tick);
    return;
  }
  g_chaseCameraEye[0] = view.eye[0];
  g_chaseCameraEye[1] = view.eye[1];
  g_chaseCameraEye[2] = view.eye[2];
  g_chaseCameraPitch = view.pitch;
  g_chaseCameraYaw = view.yaw;
  g_chaseCameraHasPose = true;
  ++g_chaseCameraFrames;
  renderer.setObserverDemoViewWorld(g_chaseCameraEye[0], g_chaseCameraEye[1],
    g_chaseCameraEye[2], g_chaseCameraPitch, g_chaseCameraYaw);
  traceFmt("chase: tick=%d dist=%.3f distWanted=%.3f distApplied=%.3f hit=%d"
           " frac=%.4f traced=%d distanceOverride=%.1f pitch=%.4f yaw=%.4f"
           " eye=%.3f,%.3f,%.3f target=%.3f,%.3f,%.3f frames=%llu"
           " viewEntity=%d class=%d classSrc=%s",
    tick, view.distance, view.wantedDistance, view.distance,
    view.blocked ? 1 : 0, view.fraction, view.traced ? 1 : 0,
    g_chaseCameraDistanceOverride, view.pitch, view.yaw,
    g_chaseCameraEye[0], g_chaseCameraEye[1], g_chaseCameraEye[2],
    targetEye[0], targetEye[1], targetEye[2],
    static_cast<unsigned long long>(g_chaseCameraFrames), viewEntity,
    viewClass, viewClassSrc ? viewClassSrc : "unresolved");
}

// P4 (2026-11-22) --gameplay-fx: the reading of the newest scene tick, kept so
// the per-frame first-person glow and the per-scene draw list read the same
// answer. Nothing here runs without the switch.
tf2::native::GameplayFxReading g_gameplayFxReading;
bool g_gameplayFxReadingValid = false;
std::string g_gameplayFxLastReadingLine;
std::string g_gameplayFxLastListLine;
std::string g_gameplayFxLastTintLine;
std::map<std::int32_t, bool> g_gameplayFxChargeState;
std::size_t g_gameplayFxChargeLines = 0;

void gameplayFxTraceReading() {
  const auto& r = g_gameplayFxReading;
  char line[384];
  std::snprintf(line, sizeof(line),
    "fx: reading valid=%d tick=%d source=%d players=%zu mediguns=%zu flamethrowers=%zu beams=%zu charged=%zu "
    "flames=%zu airblasts=%zu uber=%zu kritz=%zu medigunOnly=%zu condOnly=%zu",
    g_gameplayFxReadingValid ? 1 : 0, static_cast<int>(r.tick), static_cast<int>(r.source),
    r.players.size(), r.mediguns.size(), r.flamethrowers.size(), r.healingBeams, r.chargesReleased,
    r.flamesFiring, r.airblasts, r.uberPlayers, r.kritzPlayers, r.medigunOnly, r.condOnly);
  // The tick is part of the line, so compare without it: print on a change of
  // state, not on every tick.
  const std::string text = line;
  const std::size_t tickAt = text.find(" tick=");
  const std::size_t cut = text.find(" source=");
  const std::string key = (tickAt == std::string::npos || cut == std::string::npos)
    ? text : text.substr(0, tickAt) + text.substr(cut);
  if (key != g_gameplayFxLastReadingLine) {
    g_gameplayFxLastReadingLine = key;
    traceFmt("%s", line);
  }
  // One line per charge edge, so "when did the uber start, who got it, which
  // medigun kind" is a reading. Capped: a long match has a few hundred charges.
  for (const auto& gun : r.mediguns) {
    bool& was = g_gameplayFxChargeState[gun.entity];
    if (gun.chargeRelease != was && g_gameplayFxChargeLines < 512u) {
      ++g_gameplayFxChargeLines;
      traceFmt("fx: charge %s tick=%d medigun=%d owner=%d target=%d healing=%d item=%lld kind=%s level=%s",
        gun.chargeRelease ? "start" : "end", static_cast<int>(r.tick), static_cast<int>(gun.entity),
        static_cast<int>(gun.owner), static_cast<int>(gun.target), gun.healing ? 1 : 0,
        static_cast<long long>(gun.itemDefinitionIndex), tf2::native::medigunChargeKindName(gun.kind),
        gun.hasChargeLevel ? std::to_string(gun.chargeLevel).c_str() : "?");
    }
    was = gun.chargeRelease;
  }
}

// The first-person half of the uber / crit look: the arms and the weapon body
// glow in the team colour while the player the camera stands in is ubered (both)
// or crit-boosted (weapon only). Runs after firstPersonGate, every frame, and
// only writes when the wanted overlay differs from the state's, so a state the
// scene or the gate just set keeps everything else it carries.
void gameplayFxFirstPerson(tf2::native::Renderer& renderer) {
  namespace mi = tf2::native::main_internal;
  if (!mi::g_cliGameplayFx || (mi::g_cliGameplayFxParts & mi::kGameplayFxPartFirstPerson) == 0u) return;
  float arms[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  float weapon[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  const std::int32_t pov = g_spectateCameraHiddenEntity;
  if (g_gameplayFxReadingValid && pov >= 0) {
    if (const tf2::native::FxPlayer* player = g_gameplayFxReading.player(pov)) {
      tf2::native::FxPlayer filtered = *player;
      if ((mi::g_cliGameplayFxParts & mi::kGameplayFxPartUber) == 0u) filtered.uber = false;
      if ((mi::g_cliGameplayFxParts & mi::kGameplayFxPartKritz) == 0u) filtered.kritz = false;
      tf2::native::firstPersonFxOverlay(filtered, g_gameplayFxReading.tick, arms, weapon);
    }
  }
  const auto same = [](const float* a, const float* b) {
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
  };
  if (!same(renderer.viewModelState().effectOverlay, arms)) {
    tf2::native::ViewModelDrawState next = renderer.viewModelState();
    for (int i = 0; i < 4; ++i) next.effectOverlay[i] = arms[i];
    renderer.setViewModelState(next);
  }
  if (!same(renderer.viewModelWeaponState().effectOverlay, weapon)) {
    tf2::native::ViewModelDrawState next = renderer.viewModelWeaponState();
    for (int i = 0; i < 4; ++i) next.effectOverlay[i] = weapon[i];
    renderer.setViewModelWeaponState(next);
  }
}

// N13 step 1: the two --follow-* flags, consumed BEFORE the argument ladder for the
// reason the flags above it already give: that ladder sits at MSVC's block-nesting
// limit (C1061), and four more rungs put it over the top. Consuming them here is
// behaviour-preserving by construction -- argv is still read left to right; each
// flag still queues exactly the command it queued in the ladder; a spelling only
// these branches match cannot observe where in the loop it was tested; and no other
// branch in the loop reads or writes either name.
bool followConsumeArgument(LPWSTR* arguments, int argumentCount, int& i) {
  if (wcscmp(arguments[i], L"--follow-target") == 0) {
    if (i + 1 < argumentCount) {
      wchar_t* end = nullptr;
      const long parsed = std::wcstol(arguments[++i], &end, 10);
      // The same 0..2047 entity range --spectate-target accepts, refused rather
      // than clamped when it does not parse: "the gate asked for player 5" and
      // "the gate asked for nothing" must not read the same in the trace. This
      // does NOT write g_spectateManualTarget: the follow command has its own
      // hand-off, and two writers could not be told apart in a trace.
      if (end && *end == L'\0' && parsed >= 0 && parsed <= 2047) {
        // Naming a target is asking to watch it: one Select item, queued where
        // the flag appeared, so argv order is the command order.
        followQueuePush(tf2::native::FollowAction::Select, static_cast<std::int32_t>(parsed));
      } else {
        ++g_followArgumentRejected;
      }
    } else {
      ++g_followArgumentRejected;
    }
    return true;
  }
  if (wcscmp(arguments[i], L"--follow-action") == 0) {
    // Compared in wide characters, like every other value in this scan. An
    // unknown action is COUNTED, not defaulted to select: a misspelled action
    // that silently followed somebody would be the worse of the two failures.
    if (i + 1 < argumentCount) {
      const wchar_t* value = arguments[++i];
      tf2::native::FollowAction action = tf2::native::FollowAction::None;
      if (wcscmp(value, L"select") == 0) {
        action = tf2::native::FollowAction::Select;
      } else if (wcscmp(value, L"next") == 0) {
        action = tf2::native::FollowAction::Next;
      } else if (wcscmp(value, L"prev") == 0) {
        action = tf2::native::FollowAction::Prev;
      } else if (wcscmp(value, L"unfollow") == 0) {
        action = tf2::native::FollowAction::Unfollow;
      } else if (wcscmp(value, L"back-to-pov") == 0 || wcscmp(value, L"backToPov") == 0) {
        action = tf2::native::FollowAction::BackToPov;
      }
      if (action != tf2::native::FollowAction::None) {
        // Queued with entity -1. A bare select therefore reaches the validator
        // with no target and refuses as index-out-of-range -- observable and
        // counted, never silently paired with some other flag.
        followQueuePush(action, -1);
      } else {
        ++g_followArgumentRejected;
      }
    } else {
      ++g_followArgumentRejected;
    }
    return true;
  }
  if (wcscmp(arguments[i], L"--follow-sticky") == 0) {
    // Value-less on purpose: either the pin is re-acquired after a respawn or it
    // is not, and a value would suggest a middle setting.
    g_followSticky = true;
    return true;
  }
  return false;
}

// Which summary bucket a refusal lands in; 7 for a token that is not a refusal
// (the printer only asks for refusals, so 7 is only ever a guard).
std::size_t followRejectBucket(tf2::native::FollowReason reason) {
  using tf2::native::FollowReason;
  switch (reason) {
    case FollowReason::IndexOutOfRange: return 0;
    case FollowReason::NoSlot: return 1;
    case FollowReason::NotObservable: return 2;
    case FollowReason::IsObserver: return 3;
    case FollowReason::Dead: return 4;
    case FollowReason::NoCandidates: return 5;
    case FollowReason::NoPovEye: return 6;
    default: return 7;
  }
}

// The same linear scan the director uses (spectate_target.cpp:322). One row per
// entity, and a command must not answer a different question than the frames
// that follow it -- two lookups is how a command and a camera come to disagree.
const tf2::native::SpectateSlot* followSlotAt(
    const std::vector<tf2::native::SpectateSlot>& slots, std::int32_t entityIndex) {
  if (entityIndex < 0) return nullptr;
  for (const tf2::native::SpectateSlot& slot : slots) {
    if (slot.entityIndex == entityIndex) return &slot;
  }
  return nullptr;
}

// N13 step 1: there is no serial source yet. SpectateSlot
// (include/spectate_target.h:53) and EntityState (include/demo_header.h:111)
// carry no CBaseHandle, and the only decoded handle the product has is the
// camera's own m_hObserverTarget. 0 therefore means UNKNOWN, and the reuse gate
// reads it as unverifiable rather than as evidence of reuse: a gate that fired on
// missing data would un-pin every user on the first frame. Filling this in needs
// a per-entity handle in the snapshot and belongs to a later step.
std::uint32_t followSlotSerial(const tf2::native::SpectateSlot& /*slot*/) {
  return 0;
}

// N13 step 1 revision 2: WHICH CAMERA OWNS THIS FRAME, as the follow line reports
// it. "The pin was accepted" and "the picture moved to the pin" are two readings,
// and a step-1 run can have the first without the second: a POV demo publishes its
// own eye (g_cameraDemoViewUsable) and the pin cannot outrank it until step 2. Without
// this field such a run reads as "following works" in the trace.
//
// The relay branch repeats the three readings the placement guard itself uses
// (main.cpp, the !g_debugCamera && !g_cameraDemoViewUsable && FirstPerson guard)
// rather than calling into the camera: no camera function is invoked here and no
// camera state is written. "unknown" covers the camera paths this step does not name:
// a snapshot-ready frame whose mode is not FirstPerson (free look, a mode the relay
// will not place) is neither the demo's eye nor the relay, and saying so is better
// than calling it relay.
const char* followCameraEffectName(bool snapshotReady) {
  if (!snapshotReady) return "no-snapshot";
  if (g_cameraDemoViewUsable) return "pov-eye-wins";
  if (!g_debugCamera && g_cameraMode.mode() == tf2::native::CameraMode::FirstPerson) {
    return "relay";
  }
  return "unknown";
}

// The four gates of design section 3, in order: index range, slot present,
// observable (which is where the spectator/team-1 refusal lives), alive. The
// second gate is what makes out-of-range and no-slot different readings: past the
// end of the entity table is a stale pin, a gap inside it is a snapshot that
// skipped a row. Every caller refuses on the returned reason and leaves the pin
// untouched, so "refused" and "dropped" are never reachable from one command.
tf2::native::FollowState followValidate(
    const std::vector<tf2::native::SpectateSlot>& slots, std::int32_t entityIndex,
    tf2::native::FollowReason& reason) {
  using tf2::native::FollowReason;
  using tf2::native::FollowState;
  reason = FollowReason::None;
  // gate 1: the entity table's own range.
  if (entityIndex < 0 || static_cast<std::size_t>(entityIndex) >= slots.size()) {
    reason = FollowReason::IndexOutOfRange;
    return FollowState::GoneIndexOutOfRange;
  }
  // gate 2: the row exists.
  const tf2::native::SpectateSlot* slot = followSlotAt(slots, entityIndex);
  if (slot == nullptr) {
    reason = FollowReason::NoSlot;
    return FollowState::GoneNoSlot;
  }
  // gate 3: a camera-side slot is not somebody to watch. The team boundary is
  // slotObservable's own (spectate_target.cpp:50), so observer and not-observable
  // cannot come to mean different players.
  if (!slot->isPlayer) {
    reason = FollowReason::NotObservable;
    return FollowState::GoneNotObservable;
  }
  if (slot->hasTeam && slot->team < 2) {
    reason = FollowReason::IsObserver;
    return FollowState::Observer;
  }
  if (!tf2::native::slotObservable(*slot)) {
    reason = FollowReason::NotObservable;
    return FollowState::GoneNotObservable;
  }
  // gate 4: a dead player is not a target. slotAlive also refuses a row that
  // carries no evidence of life, which is the same denial the relay makes.
  if (!tf2::native::slotAlive(*slot)) {
    reason = FollowReason::Dead;
    return FollowState::Dead;
  }
  return FollowState::Ok;
}

// A refusal: counted, bucketed, named, and remembered so this frame's trace can
// say the command was refused even though no state moved.
bool followRefuse(tf2::native::FollowReason reason, std::int32_t entity, std::string& out) {
  ++g_followRejects;
  const std::size_t bucket = followRejectBucket(reason);
  if (bucket < 7) ++g_followRejectByBucket[bucket];
  g_followCommandRefused = true;
  g_followCommandEntity = entity;
  g_followCommandReason = reason;
  g_followLastReason = reason;
  out = tf2::native::followReasonName(reason);
  return false;
}

// One follow command. True when it was applied or already was the case, false on
// a refusal with reason naming it. Counters move in both cases -- a refusal
// nobody counted is a command that vanished -- and the PRINT decision is the
// caller's: an idempotent success changes no state and prints nothing, which is
// A2 (two selects print one line).
bool handleFollowAction(tf2::native::FollowAction action, std::int32_t entity,
    const std::vector<tf2::native::SpectateSlot>& slots, std::string& reason) {
  using tf2::native::FollowAction;
  using tf2::native::FollowReason;
  using tf2::native::FollowState;
  using tf2::native::SpectateSource;
  reason = "ok";
  g_followCommandRefused = false;
  g_followCommandEntity = -1;
  g_followCommandReason = FollowReason::None;
  ++g_followPicks;
  if (action == FollowAction::Unfollow) {
    // Not following is a no-op SUCCESS with its own reason, not a refusal: the
    // user asked for a state the product is already in.
    if (!g_followTarget.valid || !g_followTarget.pinned) {
      ++g_followIdempotent;
      g_followLastReason = FollowReason::NotFollowing;
      reason = "not-following";
      return true;
    }
    // Only this and backToPov clear the identity: they are the user saying
    // "nobody". A lost target keeps the identity so the line can still name it.
    g_followTarget = tf2::native::FollowTarget();
    g_followState = FollowState::Unset;
    g_followDirectorRefused = false;
    g_followLastReason = FollowReason::Ok;
    reason = "unfollow";
    return true;
  }
  if (action == FollowAction::BackToPov) {
    if (!g_cameraDemoViewUsable && !g_povDemoHasRecorderView
        && g_recordingClassification.kind != tf2::native::DemoRecordingKind::Pov) {
      // No demo eye means there is no POV to go back to. Refusing is the only
      // answer that does not quietly pick a different camera instead.
      return followRefuse(FollowReason::NoPovEye, entity, reason);
    }
    g_workspaceFollowOverride = false;
    g_povTargetLeftPvs = false;
    g_povHeldTargetDead = false;
    g_povHoldCamera.valid = false;
    g_povDesiredTargetEntity = -1;
    g_povHeldTargetName.clear();
    // Clear death-camera lock and pending manual pick so returning to POV actually switches.
    g_workspaceDeathCamera.valid = false;
    g_workspaceDeathCamera.observedDead = false;
    g_spectateManualTarget = -1;
    if (g_povDemoHasRecorderView) g_cameraDemoViewUsable = true;
    g_followTarget = tf2::native::FollowTarget();
    g_followState = FollowState::Unset;
    g_followDirectorRefused = false;
    // The action F10 dispatches, not a second copy of what it does (main.cpp:213):
    // "back to POV" must not drift from "reset to player".
    std::string cameraReason;
    const bool applied = handleCameraAction(tf2::native::camera_actions::kResetToPlayer, cameraReason);
    g_followLastReason = FollowReason::Ok;
    reason = applied ? "back-to-pov" : cameraReason;
    return applied;
  }
  // select / next / prev share everything once the identity is chosen.
  std::int32_t wanted = entity;
  if (action == FollowAction::Next || action == FollowAction::Prev) {
    std::vector<std::int32_t> candidates;
    for (const tf2::native::SpectateSlot& slot : slots) {
      if (slot.entityIndex < 0) continue;
      if (!tf2::native::slotObservable(slot) || !tf2::native::slotAlive(slot)) continue;
      candidates.push_back(slot.entityIndex);
    }
    if (candidates.empty()) return followRefuse(FollowReason::NoCandidates, entity, reason);
    // Ascending entity index, wrapping: the order pickStable() walks
    // (spectate_target.cpp:334), so next agrees with what a handover would have
    // chosen. Two orders in one product is how the camera and the command come to
    // disagree.
    std::sort(candidates.begin(), candidates.end());
    const std::int32_t from = (g_followTarget.valid && g_followTarget.pinned
        && g_followState == FollowState::Ok) ? g_followTarget.entityIndex
      : g_spectateDirector.targetIndex();
    wanted = -1;
    if (action == FollowAction::Next) {
      for (const std::int32_t candidate : candidates) {
        if (from < 0 || candidate > from) { wanted = candidate; break; }
      }
      if (wanted < 0) wanted = candidates.front();
    } else {
      for (const std::int32_t candidate : candidates) {
        if (from >= 0 && candidate < from) wanted = candidate;
      }
      if (wanted < 0) wanted = candidates.back();
    }
  }
  FollowReason why = FollowReason::None;
  const FollowState state = followValidate(slots, wanted, why);
  if (state != FollowState::Ok) return followRefuse(why, wanted, reason);
  // Idempotent select: success, counted, and silent (A2).
  if (g_followTarget.valid && g_followTarget.pinned
      && g_followTarget.entityIndex == wanted && g_followState == FollowState::Ok) {
    ++g_followIdempotent;
    g_followLastReason = FollowReason::AlreadyFollowing;
    reason = "already-following";
    return true;
  }
  g_followTarget.entityIndex = wanted;
  // 0 = unknown today (followSlotSerial); written from the slot the day a source
  // exists, so the reconciliation gate has something real to compare.
  const tf2::native::SpectateSlot* pinnedSlot = followSlotAt(slots, wanted);
  g_followTarget.serial = pinnedSlot != nullptr ? followSlotSerial(*pinnedSlot) : 0;
  g_followTarget.source = SpectateSource::Manual;
  g_followTarget.pinned = true;
  g_followTarget.valid = true;
  g_followState = FollowState::Ok;
  g_followDirectorRefused = false;
  g_followLastReason = FollowReason::Ok;
  // The director adopts the pick through the same one-shot path its own manual
  // pick uses; the relay's decision is never written directly.
  g_followPendingEntity = wanted;
  if (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
      && wanted > 0 && wanted != g_recordingClassification.recorderEntityIndex) {
    g_povDesiredTargetEntity = wanted;
    g_povHeldTargetDead = false;
  }
  reason = "ok";
  return true;
}

// U4 step 3: the same command vocabulary, applied to pane 1. It is a separate
// function rather than a pane parameter on handleFollowAction because pane 0's
// path has to stay byte for byte what it was: its counters, its trace lines and
// its pin state belong to the pane that owns the relay, and a shared function
// with a pane switch inside would put that ownership up for reinterpretation.
bool handlePane1FollowAction(tf2::native::FollowAction action, std::int32_t entity,
                             const std::vector<tf2::native::SpectateSlot>& slots,
                             std::string& reason) {
  using namespace tf2::native;
  ++g_pane1Commands;
  if (action == FollowAction::Select) {
    FollowReason why = FollowReason::None;
    const FollowState state = followValidate(slots, entity, why);
    if (state != FollowState::Ok) {
      ++g_pane1CommandRejected;
      reason = followReasonName(why);
      return false;
    }
    if (g_pane1Target == entity && g_pane1FollowPinned) {
      reason = "already-following";
      return true;
    }
    g_pane1Target = entity;
    g_pane1PendingPick = entity;
    g_pane1FollowPinned = true;
    reason = "ok";
    return true;
  }
  if (action == FollowAction::Unfollow) {
    g_pane1FollowPinned = false;
    g_pane1PendingPick = -1;
    g_pane1Target = -1;
    reason = "unfollow";
    return true;
  }
  // Next/prev walk the same candidate order and the same predicate as pane 0's
  // handler, but around pane 1's own target: the two panes cannot drag each
  // other's picks along.
  std::vector<std::int32_t> candidates;
  for (const SpectateSlot& slot : slots) {
    if (slot.entityIndex < 0) continue;
    if (!slotObservable(slot) || !slotAlive(slot)) continue;
    candidates.push_back(slot.entityIndex);
  }
  if (candidates.empty()) {
    ++g_pane1CommandRejected;
    reason = followReasonName(FollowReason::NoCandidates);
    return false;
  }
  std::sort(candidates.begin(), candidates.end());
  std::int32_t wanted = -1;
  const std::int32_t from = g_pane1FollowPinned ? g_pane1Target : -1;
  if (action == FollowAction::Next) {
    for (const std::int32_t candidate : candidates) {
      if (from < 0 || candidate > from) { wanted = candidate; break; }
    }
    if (wanted < 0) wanted = candidates.front();
  } else {
    for (const std::int32_t candidate : candidates) {
      if (from >= 0 && candidate < from) wanted = candidate;
    }
    if (wanted < 0) wanted = candidates.back();
  }
  g_pane1Target = wanted;
  g_pane1PendingPick = wanted;
  g_pane1FollowPinned = true;
  reason = "ok";
  return true;
}

// design section 6.2: the pin's own state machine, run on this frame's slots
// before the director is asked to decide (the call site is after the scene block
// built the slots and before the director's update()), so the state this frame
// prints describes the snapshot this frame draws.
//
// DRIFT, deliberate: the design gates no-snapshot on resolvedTick<0. Here the
// evidence is snapshotReady instead, because a scene can resolve to a snapshot
// with no server tick at all (g_sceneResolvedServerTick is -1 for exactly that
// case, main.cpp:865-869) and the slots are still perfectly usable -- gating on
// the tick would report no-snapshot for a frame that has one.
void followReconcile(const std::vector<tf2::native::SpectateSlot>& slots, bool snapshotReady) {
  using tf2::native::FollowState;
  if (!g_followTarget.valid) {
    // Unfollow / back-to-pov / never followed: nothing to re-acquire.
    g_followStickyAwaitRespawn = false;
    g_followStickyEntity = -1;
    g_followState = FollowState::Unset;
    return;
  }
  // A snapshot that did not resolve is not evidence about anybody: the pin
  // survives it untouched (design section 6.2, first clause).
  if (!snapshotReady) {
    g_followState = FollowState::NoSnapshot;
    return;
  }
  const std::int32_t index = g_followTarget.entityIndex;
  // A remembered entity that is no longer the one this pin names was replaced by
  // a later command; that command, not the memory, decides what is followed.
  if (g_followStickyAwaitRespawn && g_followStickyEntity != index) {
    g_followStickyAwaitRespawn = false;
    g_followStickyEntity = -1;
  }
  if (index < 0 || static_cast<std::size_t>(index) >= slots.size()) {
    g_followStickyAwaitRespawn = false;
    g_followTarget.pinned = false;
    g_followState = FollowState::GoneIndexOutOfRange;
    return;
  }
  const tf2::native::SpectateSlot* slot = followSlotAt(slots, index);
  if (slot == nullptr) {
    g_followStickyAwaitRespawn = false;
    g_followTarget.pinned = false;
    g_followState = FollowState::GoneNoSlot;
    return;
  }
  // Only a KNOWN serial can contradict a known one; see followSlotSerial. The
  // branch is coded and unreachable in this step, which the report says out loud.
  const std::uint32_t serial = followSlotSerial(*slot);
  if (g_followTarget.serial != 0 && serial != 0 && serial != g_followTarget.serial) {
    g_followStickyAwaitRespawn = false;
    g_followTarget.pinned = false;
    g_followState = FollowState::GoneIndexReused;
    return;
  }
  if (slot->isPlayer && slot->hasTeam && slot->team < 2) {
    g_followStickyAwaitRespawn = false;
    g_followTarget.pinned = false;
    g_followState = FollowState::Observer;
    return;
  }
  if (!slot->isPlayer || !tf2::native::slotObservable(*slot)) {
    g_followStickyAwaitRespawn = false;
    g_followTarget.pinned = false;
    g_followState = FollowState::GoneNotObservable;
    return;
  }
  if (!tf2::native::slotAlive(*slot)) {
    // A pin that dies is a different reading from a pin that was never alive: the
    // counter is what says "your player died" instead of "your command was wrong".
    if (g_followTarget.pinned) ++g_followPinnedDeaths;
    if (g_followSticky && g_followTarget.pinned) {
      g_followStickyAwaitRespawn = true;
      g_followStickyEntity = index;
    }
    g_followTarget.pinned = false;
    g_followState = FollowState::Dead;
    return;
  }
  if (g_followStickyAwaitRespawn && !g_followTarget.pinned) {
    // The remembered entity is alive and observable again: re-pin it through the
    // same one-shot hand-off a select uses (adopted at the pickManual site later
    // in this frame), never by writing the director's decision directly.
    g_followStickyAwaitRespawn = false;
    g_followStickyEntity = -1;
    g_followTarget.pinned = true;
    g_followTarget.source = tf2::native::SpectateSource::Manual;
    g_followPendingEntity = index;
    ++g_followStickyRepins;
    traceFmt("follow: sticky repin entity=%d repins=%u deaths=%u",
      static_cast<int>(index), static_cast<unsigned>(g_followStickyRepins),
      static_cast<unsigned>(g_followPinnedDeaths));
  }
  g_followState = FollowState::Ok;
}

// design section 5.1: one line, fixed field order, printed when the tuple it
// describes changed or when a command ran (success or refusal), and never
// otherwise -- a line per frame makes the trace a frame counter and hides the
// transitions it exists to show. The name comes through hudFollowResolveName,
// the HUD readout's own resolution (main_hud.cpp), so the pinned player's name
// and the readout's name cannot disagree.
//
// force/forceReason exist for the one cause that is not a command: a pin the
// relay declined (step 1 cannot outrank it). That line reuses this shape with
// state=unchanged on purpose: the pin's state did not move, and no field is added
// for a cause the design already names in reason=.
void followPublishTrace(const tf2::native::DemoNetworkSummary& summary,
    std::int32_t resolvedTick, bool force, tf2::native::FollowReason forceReason,
    const char* cameraEffect, int pinAccepted) {
  const bool refused = g_followCommandRefused || force;
  const std::int32_t nameEntity = g_followCommandRefused ? g_followCommandEntity
    : g_followTarget.entityIndex;
  const tf2::native::main_internal::FollowNameInfo name =
    hudFollowResolveName(summary, nameEntity, resolvedTick);
  FollowPrintKey key;
  key.target = g_followTarget.entityIndex;
  key.serial = g_followTarget.serial;
  key.source = g_followTarget.source;
  key.pinned = g_followTarget.pinned;
  key.valid = g_followTarget.valid;
  key.state = g_followState;
  key.nameKnown = name.known;
  const bool keyChanged = !g_followHavePrintKey || !followPrintKeyEqual(key, g_followPrintKey);
  const bool neverFollowed = !g_followHavePrintKey && !g_followTarget.valid
    && g_followState == tf2::native::FollowState::Unset;
  if (neverFollowed && !refused) return;
  bool printed = false;
  if (refused) {
    if (!name.known) ++g_followNameMissing;
    const tf2::native::FollowReason why = g_followCommandRefused ? g_followCommandReason
      : forceReason;
    traceFmt("follow: target=%d serial=%u src=%s pinned=%d valid=%d state=%s reason=%s"
      " nameKnown=%d nameSource=%s nameReason=%s name=\"%s\" tick=%d cameraEffect=%s"
      " pinAccepted=%d",
      static_cast<int>(g_followCommandRefused ? g_followCommandEntity : g_followTarget.entityIndex),
      static_cast<unsigned>(g_followTarget.serial),
      tf2::native::spectateSourceName(g_followTarget.source),
      g_followTarget.pinned ? 1 : 0, g_followTarget.valid ? 1 : 0,
      tf2::native::kFollowStateUnchanged, tf2::native::followReasonName(why),
      name.known ? 1 : 0, name.source.c_str(), name.reason.c_str(),
      name.display.c_str(), static_cast<int>(resolvedTick), cameraEffect, pinAccepted);
    printed = true;
  }
  if (keyChanged && (g_followHavePrintKey || !printed)) {
    if (!name.known && !refused) ++g_followNameMissing;
    traceFmt("follow: target=%d serial=%u src=%s pinned=%d valid=%d state=%s reason=%s"
      " nameKnown=%d nameSource=%s nameReason=%s name=\"%s\" tick=%d cameraEffect=%s"
      " pinAccepted=%d",
      static_cast<int>(g_followTarget.entityIndex),
      static_cast<unsigned>(g_followTarget.serial),
      tf2::native::spectateSourceName(g_followTarget.source),
      g_followTarget.pinned ? 1 : 0, g_followTarget.valid ? 1 : 0,
      tf2::native::followStateName(g_followState),
      tf2::native::followReasonName(g_followLastReason),
      name.known ? 1 : 0, name.source.c_str(), name.reason.c_str(),
      name.display.c_str(), static_cast<int>(resolvedTick), cameraEffect, pinAccepted);
    printed = true;
  }
  if (!printed) return;
  g_followPrintKey = key;
  g_followHavePrintKey = true;
  g_followCommandRefused = false;
  g_followCommandEntity = -1;
  g_followCommandReason = tf2::native::FollowReason::None;
}

// T66: --spectate-pause-at <playback tick> stops the demo once, keeps rendering
// for --spectate-pause-seconds, then resumes. The pause is not the point: the
// requirement says the handover must keep moving while the demo clock is frozen,
// and a trace that only prints on tick changes cannot show that at all.
std::int32_t g_spectatePauseAtTick = -1;
double g_spectatePauseSeconds = 2.0;
bool g_spectatePauseFired = false;
double g_spectatePauseStartedAt = 0.0;
// The last handover progress this run printed. A handover that is only ever
// sampled at its two ends cannot be told apart from an instant cut, which is
// exactly the defect the gate has to be able to see, so the middle of the
// transition is published in steps of 0.05.
double g_spectateLastProgress = -1.0;
// Diagnostic switch: hides nothing, so a capture with it on and one with it off
// differ ONLY by the corpses. That is the negative control the pixel evidence
// needs -- "the body is gone" is proven by "the same frame drawn without the
// rule still has it", not by a silhouette somebody eyeballed.
bool g_spectateShowCorpses = false;
// How many submitted instances the corpse rule actually removed. A rule that
// hides nothing and a rule that hides what the camera cannot see leave the same
// picture, and only this counter tells them apart.
std::uint32_t g_spectateHiddenInstances = 0;



// T76 (2026-10-30): PlaybackState, g_playback, g_playbackControl and
// applyPlaybackRequest moved to src/playback_state.cpp. The loop's view keeps
// the same spelling through the using-directive above; this was a move, not a
// rewrite.
constexpr double kTargetFrameSeconds = 1.0 / 120.0;

// ---------------------------------------------------------------------------
// T76 (2026-10-30): the T50 camera pose and bookmark layer --
// syncDirectorPoseToRenderer, syncRendererPoseToDirector, cameraModeToken,
// saveCameraBookmark, jumpToCameraBookmark -- and the director/bookmark state it
// owns moved to src/main_camera.cpp (declarations: main_camera.h). This was a
// move, not a rewrite: the pose the trace prints is still read from the same
// renderer reading, and the two lines camera-ui-check.sh's T50-M2/M2b mutations
// patch by exact text are still inside jumpToCameraBookmark, by the same text,
// in the new file.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// T71/T72: the ports the review session borrows from the running player.
//
// Every method here is a read of state the player already owns, or a REQUEST
// through the same path the keyboard and --camera-script take. The session never
// writes g_playback itself: a restored workspace that edited the transport
// directly could report a tick the renderer never drew.
// ---------------------------------------------------------------------------
class ProductReviewPorts final : public tf2::native::ReviewSessionPorts {
 public:
  std::int32_t tick() const override { return g_playback.tick; }
  double speed() const override { return g_playback.speed; }
  bool paused() const override { return g_playback.paused; }
  bool reverse() const override { return g_playback.reverse; }
  bool seek(std::int32_t tick) override {
    tf2::native::PlaybackRequest request;
    request.kind = tf2::native::PlaybackRequestKind::JumpTicks;
    request.tick = tick;
    request.source = "workspace";
    return requestAccepted(request);
  }
  bool setSpeed(double speed) override {
    tf2::native::PlaybackRequest request;
    request.kind = tf2::native::PlaybackRequestKind::SetSpeed;
    request.speed = speed;
    request.source = "workspace";
    return requestAccepted(request);
  }
  void setPaused(bool paused) override {
    tf2::native::PlaybackRequest request;
    request.kind = tf2::native::PlaybackRequestKind::SetPaused;
    request.paused = paused;
    request.source = "workspace";
    applyPlaybackRequest(request);
    g_pauseKey.paused = paused;
    g_cameraDirector.setPaused(paused);
  }
  tf2::native::WorkspaceCameraRef cameraNow() const override {
    tf2::native::WorkspaceCameraRef camera;
    if (!g_renderer) { camera.cameraReason = "no-renderer"; return camera; }
    const auto reading = g_renderer->orbitPose();
    if (!reading.valid) { camera.cameraReason = "no-pose"; return camera; }
    camera.pose.focusX = reading.focusX;
    camera.pose.focusY = reading.focusY;
    camera.pose.focusZ = reading.focusZ;
    camera.pose.yaw = reading.yaw;
    camera.pose.pitch = reading.pitch;
    camera.pose.distance = reading.distance;
    camera.pose.valid = true;
    // The fov the last frame was drawn through, read from the same place the
    // orbit fields come from: a bookmark is the whole camera, not just its pose.
    camera.fov = reading.fovDegrees;
    camera.mode = cameraModeToken(g_cameraMode.mode());
    camera.cameraTick = g_playback.tick;
    camera.cameraReason = "read-back-from-renderer";
    camera.valid = true;
    return camera;
  }
  bool applyCamera(const tf2::native::WorkspaceCameraRef& camera) override {
    if (!camera.pose.valid || !g_renderer) return false;
    if (!g_renderer->setOrbitPose(camera.pose.focusX, camera.pose.focusY,
        camera.pose.focusZ, camera.pose.yaw, camera.pose.pitch,
        camera.pose.distance)) {
      return false;
    }
    g_renderer->setWorldFov(camera.fov);
    g_renderer->clearObserverDemoView();
    syncRendererPoseToDirector(tf2::native::CameraMoveSource::Bookmark);
    if (camera.mode == "first-person") g_cameraMode.setMode(tf2::native::CameraMode::FirstPerson);
    else if (camera.mode == "third-person") g_cameraMode.setMode(tf2::native::CameraMode::ThirdPerson);
    else if (camera.mode == "free-look") g_cameraMode.setMode(tf2::native::CameraMode::FreeLook);
    g_lastAppliedCameraMode = g_cameraMode.mode();
    return true;
  }

 private:
  // Applied and SameTick are both "the transport now stands where the file
  // asked"; a clamp or a refusal is a different answer and must not be reported
  // as a restored workspace.
  static bool requestAccepted(const tf2::native::PlaybackRequest& request) {
    const tf2::native::PlaybackResult result = applyPlaybackRequest(request);
    return result.status == tf2::native::PlaybackRequestStatus::Applied ||
           result.status == tf2::native::PlaybackRequestStatus::SameTick;
  }
};


// Creates the session and binds it to the demo that is open. The event lookup is
// the decoded T68 table, so the bookmark-add-event step can only bookmark an
// event that exists in the demo instead of a tick the caller hoped for.
void beginReviewSession(const std::filesystem::path& workspacePath,
    const std::filesystem::path& demoPath, const std::string& demoHash,
    std::int32_t endTick, const std::vector<tf2::native::DemoGameEvent>& events) {
  static ProductReviewPorts ports;
  const auto lookup = [&events](std::int32_t tick,
      std::vector<tf2::native::ReviewEventInput>& out) {
    for (const tf2::native::DemoGameEvent& event : events) {
      if (event.tick != tick) continue;
      tf2::native::ReviewEventInput input;
      input.name = event.name;
      input.eventId = event.eventId;
      input.tick = event.tick;
      input.packetOrdinal = event.packetOrdinal;
      input.messageBit = event.messageBit;
      input.identityReason = "decoded-from-demo";
      out.push_back(std::move(input));
    }
    return !out.empty();
  };
  const auto trace = [](const std::string& line) { traceFmt("review: %s", line.c_str()); };
  // The T50 numbered slots: a workspace carries all of them, not only the camera
  // the user is standing in. Unsaved slots stay in the list with saved=0 so a
  // reopen cannot shift a slot number onto somebody else's bookmark.
  const auto captureEnv = [](tf2::native::WorkspaceDocument& document) {
    document.camera.slots.clear();
    for (std::size_t slot = 1; slot <= tf2::native::kCameraBookmarkSlots; ++slot) {
      tf2::native::WorkspaceCameraSlot record;
      record.slot = static_cast<int>(slot);
      if (g_cameraBookmarks.saved(slot)) {
        const tf2::native::CameraBookmark& bookmark = g_cameraBookmarks.at(slot);
        record.saved = true;
        record.name = bookmark.name;
        record.pose = bookmark.pose;
        record.fov = bookmark.fov;
        record.mode = bookmark.mode;
        record.tick = bookmark.tick;
      }
      document.camera.slots.push_back(std::move(record));
    }
  };
  const auto applyEnv = [](const tf2::native::WorkspaceDocument& document) {
    for (const tf2::native::WorkspaceCameraSlot& record : document.camera.slots) {
      if (!record.saved || record.slot < 1 ||
          record.slot > static_cast<int>(tf2::native::kCameraBookmarkSlots)) {
        continue;
      }
      const std::size_t slot = static_cast<std::size_t>(record.slot);
      if (g_cameraBookmarks.save(slot, record.name, record.pose, record.mode, record.tick,
                                 record.fov) &&
          g_renderer) {
        g_renderer->saveCameraPreset(slot - 1);
      }
    }
  };
  g_reviewSession =
      std::make_unique<tf2::native::ReviewSession>(ports, trace, lookup, captureEnv, applyEnv);
  g_reviewSession->setPath(workspacePath);
  g_reviewSession->begin(demoPath, demoHash, endTick);
}




// ---------------------------------------------------------------------------
// T50: the scripted camera acceptance driver.
//
// The pause/bookmark contract has claims a human cannot check and a single-run
// capture cannot express: "the tick was fixed WHILE the camera moved", "the
// pose came back exactly", "two jumps to the same bookmark draw the same
// frame". Each of those needs a sequence of operations inside one process, at a
// known tick, with the readings printed as they happen. So the product grows a
// script mode: a text file of steps, executed by the main loop, each one
// reporting `camera: ...` to the trace.
//
// It is a TEST-ONLY path. `--camera-script` is the only way in, the default
// product run takes none of it, and every step reports itself so a gate can
// tell "the step did nothing" from "the step was never run".
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// T76 stage 4 (2026-11-13): the camera-script driver -- the step struct, its
// thirteen state objects and the five functions (splitWords, loadCameraScript,
// cameraScriptReport, cameraSnapshot, runCameraScriptStep) -- moved to
// src/camera_script.cpp; the declarations are in camera_script.h.
//
// This was a move, not a rewrite. Every "camera: ..." line the gates read is
// emitted from the same text it was emitted from before, and the three call
// sites in wWinMain still say the same thing: loadCameraScript(cameraScriptPath),
// runCameraScriptStep() and cameraSnapshot(g_scriptCaptureLabel). The exit code
// is still the same g_cameraScriptExitCode read before the WM_QUIT return.
// ---------------------------------------------------------------------------









bool chooseDemoFile(HWND owner, std::filesystem::path& result) {
  std::wstring buffer(32768, L'\0');
  std::wstring initialDir;
  if (g_nativeUi) {
    const auto tfRoot = g_nativeUi->snapshot(false).tfRoot;
    if (!tfRoot.empty()) {
      std::error_code ec;
      const auto demosDir = tfRoot / L"demos";
      if (std::filesystem::is_directory(demosDir, ec)) {
        initialDir = demosDir.wstring();
      } else if (std::filesystem::is_directory(tfRoot, ec)) {
        initialDir = tfRoot.wstring();
      }
    }
  }
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = owner;
  dialog.lpstrFilter = L"Demo files (*.dem)\0*.dem\0All files (*.*)\0*.*\0\0";
  dialog.lpstrFile = buffer.data();
  dialog.nMaxFile = static_cast<DWORD>(buffer.size());
  if (!initialDir.empty()) dialog.lpstrInitialDir = initialDir.c_str();
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  if (!GetOpenFileNameW(&dialog)) return false;
  result = std::filesystem::path(buffer.c_str());
  return true;
}

}  // namespace
