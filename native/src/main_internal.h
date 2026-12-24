#pragma once

// T76 (2026-10-29): declarations for the code split out of main.cpp.
//
// WHY THIS HEADER EXISTS
//   main.cpp was 11,291 lines and every one of its helpers lived in one
//   anonymous namespace: internal linkage, no declaration anywhere, no way to
//   move a function out without re-typing its signature in the caller. T76 moves
//   the low-risk, self-contained pieces into their own translation units; the
//   declarations they need in order to stay callable from main.cpp are here.
//
// WHAT THIS IS NOT
//   Not a public header, not a contract, not included by any other target.
//   Nothing in it is exported and no gate parses it. The product's external
//   contract -- command line switches, trace text, exit codes -- is unchanged by
//   the move and is asserted by the gates, not by this file.
//
// WHY THE CALL SITES KEEP THEIR OLD SPELLING
//   main.cpp includes this header and adds one `using namespace
//   tf2::native::main_internal;` after its includes. That is the whole change on
//   the calling side: a call written `traceFmt("mode: summary ...")` compiles
//   exactly as before. Renaming every call site would have made the move
//   unprovable as pure motion and produced a larger diff than the code moved.

#include <Windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "camera_bookmarks.h"
#include "demo_header.h"
#include "demo_match_timeline.h"
#include "demo_tick_audit.h"
#include "entity_interp_view.h"
#include "entity_model.h"
#include "keybinds.h"
#include "native_ui.h"
#include "install_lifecycle.h"
#include "playback_hud.h"
#include "playback_state.h"
#include "target_identity.h"
#include "ui_shell.h"

namespace tf2::native {
class ReviewSession;
class Renderer;
class AudioEventScheduler;
class SoundEventTimeline;
class SpectateDirector;
class ItemSchema;
class AssetStoreChain;
class VpkArchive;
struct GameplayFxReading;
struct AssetRoot;
struct PersistentSettings;
class TimelineReviewMachine;
}  // namespace tf2::native

namespace tf2::native::main_internal {

// ------------------------------------------------------------------- trace
// TEMP DIAGNOSTIC -- entity-material wiring regression, 2026-10-09 (moved out
// of main.cpp:236-318). Nothing opens the trace file unless TF2_NATIVE_TRACE
// names one, so every other run is byte-for-byte unaffected.
bool traceActive();
double traceNowMs();
void traceCheckpoint(const char* what);
void traceFmt(const char* format, ...);
void openTrace();
void installCrashHandler();

// ------------------------------------------------ renderer self-test (N24 P1)
// Moved out of main.cpp by N24 phase 1 (2026-11-19) as pure code motion; the
// trace text, the --renderer-resize-selftest switch and the exit codes
// (0 pass, 14 initialize failed, 15 checks failed) are unchanged.
int runRendererSelftest(tf2::native::Renderer& renderer, HWND window, bool faultSpecIgnored);

// --------------------------------------------- shutdown persistence (N24 B2-1)
// Moved out of wWinMain (main.cpp:15997-16065 as HEAD 54d7f3e7 had it) as pure
// code motion: the bookmarks/keybinds save, renderer.shutdown(), the logs panel's
// last frame, saveSettings(), the T51 hud: keys reading, the [hud] save/summary
// and the review session's finish/reset, in the order the exit path always ran
// them. g_renderer = nullptr and the exit code deliberately stay in wWinMain.
//
// The five globals the tail names -- g_cameraBookmarks, g_hud, g_reviewSession,
// g_keyBinds and g_keybinds -- stay globals: main_shutdown.cpp declares them
// through the same headers main.cpp uses, so no second copy exists. renderer,
// persistent and assets are wWinMain locals and travel by reference, as do the
// three HUD switch values -- the tail only reads them, and they outlive the call.
struct ShutdownPersistenceInputs {
  tf2::native::Renderer& renderer;
  tf2::native::PersistentSettings& persistent;
  const tf2::native::AssetRoot& assets;
  bool hudConfigRequested = false;
  const std::filesystem::path& hudRoot;
  const std::string& hudLayout;
};
void runShutdownPersistence(ShutdownPersistenceInputs& inputs);

// ------------------------------------------------- capture export (G0-2a)
// Moved out of wWinMain (2026-12-01) as pure code motion: the capture arm block
// and the capture report/exit block keep their statements, order and trace text.
// PostQuitMessage and continue cannot cross a function boundary, so reportCapture
// returns Exit with the code and the caller keeps both statements. Every mutable
// input is a reference because the plan is built once before the loop; a value
// copy would print the prefix's numbers forever.
struct CaptureReadings {
  std::function<void()> viewModel;                    // writeViewModelReading
  std::function<void()> worldFaces;                   // traceWorldFaces
  std::function<void(std::uint64_t)> worldClipCapture; // traceWorldClipCapture
  std::function<void()> worldHoles;                   // traceWorldHoles
};

struct CapturePlan {
  tf2::native::Renderer& renderer;
  HWND window;
  bool& captureArmed;
  bool& captureRequested;
  bool& captureSequenceFailed;
  std::filesystem::path& captureFramePath;
  const std::filesystem::path& captureDepthPath;
  const std::filesystem::path& capturePassDepthPrefix;
  const std::filesystem::path& captureRangeDepthPrefix;
  const unsigned (&captureRangeWindow)[4];
  int captureRangeSkip;
  const std::filesystem::path& captureSequenceDir;
  const std::int64_t& captureSequenceStartTick;
  const std::int64_t& captureSequenceCount;
  std::int64_t& captureSequenceIndex;
  std::int64_t& captureTick;
  const bool& entityIdOverflow;
  const std::uint64_t& renderedFrames;
  const std::size_t& entityTintWhiteInstances;
  const std::size_t& entityTintFallbackInstances;
  const std::size_t& entityTintDeferredInstances;
  const bool& entityTintMutation;
  const bool& entityBindPoseMutation;
  const std::size_t& entityBindPoseMutationInstances;
  const std::size_t& entityBodyMutationInstances;
  const std::unordered_map<std::string, std::size_t>& entityTintFallbackKeyCounts;
  const CaptureReadings& readings;
};

enum class CaptureOutcome { Continue, Exit };
struct CaptureReportResult {
  CaptureOutcome outcome = CaptureOutcome::Continue;
  int exitCode = 0;
};
void armCapture(CapturePlan& plan);
CaptureReportResult reportCapture(CapturePlan& plan);
int captureExitCode(const CapturePlan& plan);

// ------------------------------------------------ diagnostics (G0-2b)
// Moved out of wWinMain (2026-12-02) as pure code motion: the exit-summary
// block and the N12-C eye counters keep their statements, order and trace text.
// Anonymous-namespace counters cannot be named across a TU, so they travel by
// value/reference in the inputs; the shutdown-persistence call stays in main.
struct CameraEyeStats {
  std::size_t queries = 0;
  std::size_t exact = 0;
  std::size_t backfill = 0;
  std::int32_t backfillMaxTicks = -1;
  std::size_t fallbackNoSample = 0;
  std::size_t fallbackDistance = 0;
  std::size_t fallbackTickUnresolved = 0;
  std::size_t identityMismatch = 0;
  std::size_t rowMissingOrigin = 0;
  std::size_t rowMissingOffset = 0;
  std::size_t rowOffsetOutOfRange = 0;
  std::size_t rowIncomplete = 0;
  std::size_t rowDead = 0;
  std::size_t rowObserving = 0;
  std::size_t applied = 0;
  std::size_t snapshotFallbacks = 0;
};

struct ExitSummaryInputs {
  HWND window;
  const tf2::native::AudioEventScheduler& soundScheduler;
  bool audioDisabled;
  int exitWParam;
  std::uint64_t renderedFrames;
  bool captureRequested;
  const tf2::native::Renderer& renderer;
  const std::filesystem::path& captureDepthPath;
  const std::filesystem::path& metricsPath;
  const std::ofstream& metricsFile;
  std::uint64_t metricsWriteCalls;
  const tf2::native::SoundEventTimeline& soundTimeline;
  std::size_t soundEventsRead;
  std::int32_t firstPacketTick;
  std::int32_t soundOriginTick;
  std::uint64_t captureOvershootClamped;
  std::uint32_t cameraFollows;
  std::uint32_t cameraHoldsNoTarget;
  std::uint32_t cameraFreezeFrames;
  std::uint32_t cameraModeApplies;
  std::uint32_t spectateArgumentRejected;
  bool spectateShowCorpses;
  std::uint32_t spectateHiddenInstances;
  const tf2::native::SpectateDirector& spectateDirector;
  const tf2::native::FollowTarget& followTarget;
  tf2::native::FollowState followState;
  std::uint32_t followPicks;
  std::uint32_t followIdempotent;
  std::uint32_t followRejects;
  std::uint32_t followFallbacks;
  std::uint32_t followPinnedDeaths;
  std::uint32_t followNameMissing;
  std::uint32_t followArgumentRejected;
  const std::uint32_t (&followRejectByBucket)[7];
  std::size_t followQueueCount;
  std::uint32_t followQueueOverflows;
  std::size_t followQueueCapacity;
};

struct CameraEyeSummaryInputs {
  const CameraEyeStats& pov;
  const CameraEyeStats& relay;
  const tf2::native::DemoNetworkSummary& demoNetworkSummary;
};

void printExitSummaries(const ExitSummaryInputs& inputs);
void printCameraEyeSummary(const CameraEyeSummaryInputs& inputs);

// ---------------------------------------------------- hud shell (G0-3)
// Moved out of wWinMain (2026-12-02) as pure code motion: the per-frame camera
// trace, playback-state push, controls sync, results click, title/minimap/
// timeline/broadcast and hudApplyLive keep their order and trace text. The
// writeMetrics lambda stays in main; its call follows this function.
struct FramePanels {
  HWND window;
  tf2::native::NativeUiController& nativeUi;
  tf2::native::PlaybackHudState& hudState;
  const std::vector<tf2::native::EntityState>& currentEntityStates;
  tf2::native::DemoNetworkSummary& demoNetworkSummary;
  const tf2::native::DemoHeader& demoHeader;
  tf2::native::SpectateDirector& spectateDirector;
  bool hudOff;
  bool hudLive;
  const std::filesystem::path& captureFramePath;
  std::int32_t spectateSceneTick;
  bool cameraTraceReady;
  bool cameraTraceDeferred;
  const char* cameraTraceMode;
  bool cameraTraceHasTarget;
  const float (&cameraTraceEye)[3];
  float cameraTracePitch;
  float cameraTraceYaw;
  const char* cameraTraceSource;
  std::uint64_t& uiUpdateCalls;
  const std::uint32_t& cameraFollows;
  std::uint32_t& cameraHoldsNoTarget;
  const std::uint32_t& cameraFreezeFrames;
  std::int32_t& spectateLastTarget;
  std::int32_t& spectateLastTransitioning;
  double& spectateLastProgress;
  std::int32_t& spectateManualTarget;
  bool spectateShowCorpses;
  bool& minimapPoseValid;
  std::string& minimapPoseMap;
  float& minimapPoseEyeX;
  float& minimapPoseEyeY;
  float& minimapPoseYaw;
  std::function<bool()> refreshWindowTitle;
  std::uint64_t& titleUpdateCalls;
  bool hudMinimapCli;
  bool hudBroadcastCli;
  const tf2::native::GameplayFxReading& gameplayFxReading;
  bool gameplayFxReadingValid;
  int hudTimelineEntity;
  std::int32_t hudObservedEntity = -1;
  bool hudObservedValid = false;
};
void pushFramePanels(FramePanels& panels);

// ---------------------------------------------- demo session (G0-4)
// Moved out of wWinMain (2026-12-02) as pure code motion: demo open, asset root,
// cache/hash, item schema, header/index/scan, the CA-02c interp index, the
// analysis pass and the asset-reference loop keep their order (arm-before-scan
// inside the function). Everything travels by reference because the declarations
// stay in main and later code reads them; a field-based session would rename
// ~310 uses, which is a rewrite, not motion.
struct ProgressiveDemoLoader {
  std::thread worker;
  std::atomic<bool> cancelRequested{false};
  std::atomic<bool> ready{false};
  std::atomic<bool> failed{false};
  tf2::native::DemoNetworkSummary fullSummary;
  tf2::native::EntityInterpIndex fullInterpIndex;
  bool hasInterpIndex = false;
  double phase2ElapsedMs = 0.0;

  ~ProgressiveDemoLoader() { cancel(); }
  void cancel() {
    cancelRequested.store(true, std::memory_order_release);
    if (worker.joinable()) worker.join();
  }
  bool pollReady(tf2::native::DemoNetworkSummary& outSummary,
      tf2::native::EntityInterpIndex& outInterpIndex) {
    if (!ready.load(std::memory_order_acquire)) return false;
    if (worker.joinable()) worker.join();
    if (failed.load(std::memory_order_acquire)) {
      ready.store(false, std::memory_order_release);
      return false;
    }
    outSummary = std::move(fullSummary);
    if (hasInterpIndex) outInterpIndex = std::move(fullInterpIndex);
    ready.store(false, std::memory_order_release);
    return true;
  }
};

struct DemoSession {
  tf2::native::AssetRoot& assets;
  std::string& cacheStatus;
  std::filesystem::path& cacheDirectory;
  std::string& hashStatus;
  std::string& demoSha256;
  std::string& itemSchemaStatus;
  std::unique_ptr<tf2::native::ItemSchema>& itemSchema;
  tf2::native::DemoHeader& header;
  tf2::native::DemoIndex& index;
  tf2::native::DemoNetworkSummary& networkSummary;
  tf2::native::EntityInterpIndex& interpIndex;
  tf2::native::EntityInterpLimits& interpLimits;
  tf2::native::WearableSlotCapture& wearableSlotCapture;
  std::size_t& modelLooseHits;
  std::size_t& modelVpkHits;
  std::size_t& modelUnknownPaths;
  std::size_t& itemSchemaHits;
  std::size_t& itemSchemaMisses;
  std::shared_ptr<ProgressiveDemoLoader> progressiveLoader;
  bool playbackReady = true;
  tf2::native::DemoMatchStats cachedMatchStats;
};

struct DemoSessionRequest {
  const std::filesystem::path& demoPath;
  const std::vector<std::filesystem::path>& candidates;
  const std::filesystem::path& requestedTfRoot;
  const std::filesystem::path& fallbackTfRoot;
  tf2::native::NativeUiController& nativeUi;
  tf2::native::TimelineReviewMachine& timelineReview;
  std::int32_t& timelineReviewOffset;
  bool& timelineReviewOpenedByArgument;
  bool demoTickAuditRequested;
  bool analysisScanEnabled;
  bool wearableCaptureEnabled;
  bool tickPhasePure;
  bool entityInterp;
  bool entityInterpInteractive;
  bool entityInterpTrace;
  int resultsSelectCli;
  int hudReview;
  int hudTimelineFocus;
  // D2D step 3: the startup window wants the ImportReview state after the open
  // (it confirms only when a row is clicked); every other caller keeps the
  // historical confirm-after-open behaviour.
  bool confirmAfterOpen = true;
  bool archiveEntityStatesOnDisk = false;
  bool retainArchivedEntityDeltas = false;
  bool captureProjectileModels = false;
  bool capturePlayerVisibility = false;
  bool captureViewModelSequences = false;
  bool progressiveLoad = false;
  bool analysisOnly = false;
  std::function<bool(unsigned)> importProgress;
  std::function<bool()> finishMotionAnalysis;
  std::function<void(const tf2::native::AssetRoot&, const std::string&)> prepareMap;
};

enum class DemoSessionStatus { Ok, DemoOpenFailed };
DemoSessionStatus openDemoSession(DemoSession& session, const DemoSessionRequest& request);
DemoSessionStatus upgradeDemoSessionForPlayback(DemoSession& session, const DemoSessionRequest& request);
bool hasDemoAnalysisCache(const std::filesystem::path& demoPath);

// ----------------------------------------------------- installer lifecycle
// T37 (moved out of main.cpp:72-151): four modes, not "a playback run with a
// flag": each answers a question and exits. They are recognised before the
// settings file is read and before the window is created, which is what makes
// --version usable from a script and keeps an uninstall from depending on a
// working GPU, a demo or a saved root.
enum class LifecycleMode { None, Version, Install, Uninstall, Status };

struct LifecycleRequest {
  LifecycleMode mode = LifecycleMode::None;
  tf2::native::installer::Options options;
  bool directoryGiven = false;
  // Set when `--install-dry-run` was given without `--install` and with another
  // explicit mode beside it: the combination has no meaning, and answering it
  // with a product launch or with a silent "the other mode wins" hides it.
  bool dryRunConflict = false;
};

bool parseLifecycleRequest(int argumentCount, wchar_t** arguments, LifecycleRequest* request);
std::filesystem::path defaultInstallDirectory();
int runLifecycle(LifecycleRequest& request);

// --------------------------------------------------- file, path, byte helpers
// T76 stage 2 (moved out of main.cpp:179-2311 as a pure move). Seven functions
// with no captured state and no globals: the ones the camera script, the
// argument scan and the frame writers call when they need a file read, a hash,
// a normalized model path or the per-user cache directory.
//
// narrowAscii is the logs-panel URL policy's conversion: bytes in, bytes out,
// and a non-ASCII character becomes 0x7F so the policy refuses the argument
// instead of a '?' quietly passing it.
std::string narrowAscii(const wchar_t* value);
std::string normalizedModelPath(const std::string& rawPath, const std::filesystem::path& tfRoot);
const wchar_t* entitySnapshotStatusName(tf2::native::EntitySnapshotQueryStatus status);
void addSteamRegistryRoots(std::vector<std::filesystem::path>& roots);

// AUTOCFG (owner 2026-12-03): the ordered automatic tf-root search and the
// console-less "nothing found" refusal. The decision itself is
// tf2::native::resolveStartupTfRoot (asset_root.cpp, unit-tested by
// startup_root_probe); these two functions are the product-only edges around it
// -- registry/Steam discovery and a Win32 message box.
std::vector<std::filesystem::path> autoTfRootCandidates(
  const std::filesystem::path& exeDirectory,
  const std::filesystem::path& storedRoot);
void showTfRootMissingPopup(const std::vector<std::filesystem::path>& searched);
std::vector<std::uint8_t> readFile(const std::filesystem::path& path);
std::vector<std::shared_ptr<const VpkArchive>> mountReplayArchives(
  AssetRoot& assets, AssetStoreChain& chain, std::size_t& refusedCount);
std::string sha256File(const std::filesystem::path& path, std::string& status);
std::filesystem::path localCacheDirectory(std::string& status);

// ------------------------------------------------- the native Win32 controls
// T76 stage 3 (moved out of main.cpp). src/main_ui.cpp owns the code; the
// handles and the two flags below stay DEFINED in main.cpp so the objects keep
// the initialisation order that translation unit already had -- only their
// linkage changed, which is what lets the new unit name them.
//
// g_uiBookmarkSlot is the slot the bookmark controls act on: 1-based, matching
// the store and the settings keys, so the control and the saved file cannot
// drift by one.
extern HWND g_uiStatus;
extern HWND g_uiOpen;
extern HWND g_uiCancel;
extern HWND g_uiConfirm;
extern HWND g_uiPlay;
extern HWND g_uiStop;
extern HWND g_uiBack;
extern HWND g_uiForward;
extern HWND g_uiReverse;
extern HWND g_uiTimeline;
extern HWND g_uiCameraMode;
extern HWND g_uiFreeFly;
extern HWND g_uiResetToPlayer;
extern HWND g_uiResetView;
extern HWND g_uiBookmarkSave;
extern HWND g_uiBookmarkName;
extern HWND g_uiBookmarkDelete;
extern HWND g_uiBookmarkList;
extern HWND g_uiKeybindReset;
// I3c (2026-11-24): the analysis result list -- the one listbox on the review screen.
extern HWND g_uiResultsList;
// The rows that list holds, and the click waiting to be honored. Both live here
// because the window procedure (a mouse double-click) and the command line
// (--results-select, --ui-list-click) write the same slot, and the frame loop is the
// only consumer: a seek request made outside it is refused before the session binds.
extern std::vector<tf2::native::UiResultRow> g_analysisResultRows;
extern int g_resultsSelectPending;
// --ui-list-click N: the mouse path's test hook. Selects row N in the control and
// posts the notification a double-click would, so a scripted run exercises
// LB_GETCURSEL and the window procedure, not just the model.
extern int g_uiListClickCli;
extern HWND g_uiHudImport;
extern HWND g_uiHudReset;
extern tf2::native::NativeUiController* g_nativeUi;
extern bool g_d2dShellMode;
extern std::size_t g_uiBookmarkSlot;
extern bool g_keybindsLoaded;
extern bool g_textFieldFocused;

void applyUiLayout(HWND window);
void setUiControlVisible(HWND control, bool visible);
bool uiControlsUnchanged(
    const tf2::native::UiSnapshot& state,
    int cameraMode,
    const std::tuple<int, std::int32_t, std::int32_t, bool, bool, std::string, std::string,
                     bool, std::uint32_t, std::string, int, std::size_t, bool, bool>& signature);
bool updateNativeUiControls(HWND window);
void createNativeUiControls(HWND window, HINSTANCE instance);

// S2/S6 (docs/UI-SHELL-DESIGN-2026-11-22.md): Chrome shell defaults ON (--ui-shell off restores legacy layout).
inline bool g_cliUiShell = true;
inline int g_cliUiShellRejected = 0;
// D2D step 2 (owner 2026-12-03) shipped it opt-in; owner 2026-12-04 made it the
// default, so the launcher's own relaunch no longer has to re-state the switch.
// --ui-shell-legacy names the existing Win32 shell for A/B, and --ui-shell-d2d
// off does the same thing; asking for both D2D and legacy is refused by
// resolveShellMode() before a window is created.
inline bool g_cliUiShellD2d = true;
inline int g_cliUiShellD2dRejected = 0;
inline bool g_cliUiShellLegacy = false;
inline bool g_cliUiShellPlayerPanel = true;
inline int g_cliUiShellSelectPlayer = -1;
bool uiShellActive();
bool uiShellPlayerPanelVisible();
void toggleUiShellPlayerPanel(HWND window, const char* source);
bool initializeUiShell(HWND window, HINSTANCE instance,
    const tf2::native::KeyBindTable* cameraKeybinds = nullptr);
void refreshUiShellRuntimeUi(HWND window, bool hasDemo, bool minimapOpen,
    bool outlineEnabled, bool paneSplit, bool gameplayFx,
    bool projectileTrajectory, bool bulletTracer, bool cosmetics);
void updateUiShellPlayers(const std::vector<tf2::native::EntityState>& states,
    const tf2::native::DemoNetworkSummary& summary, const std::string& mapName,
    std::int32_t tick, double tickRate, std::int32_t activeEntity);
std::int32_t uiShellPlayerEntityAtRow(int rowIndex);
HWND uiShellPlayerPanelWindow();
bool requestFollowPlayerEntity(std::int32_t entity, const char* source);

// S4: timeline markers cache shared between scan time (demo_session.cpp),
// bookmark edits (main.cpp), Win32 trackbar custom draw (main_ui.cpp), and S5.
void uiShellSetScanTimelineData(
    const std::vector<tf2::native::DemoFxChargeEdge>& chargeEdges,
    const tf2::native::MatchTimelineReport& timeline,
    std::int32_t totalPlaybackTicks);
void uiShellRefreshTimelineBookmarks(const tf2::native::CameraBookmarkStore* bookmarks);
bool uiShellHandleTimelineCustomDraw(LPARAM lParam, LRESULT& result);
std::size_t uiShellTimelineUberCount();
std::size_t uiShellTimelineKillCount();
std::size_t uiShellTimelineBookmarkCount();

// S5: fullscreen D3D overlay + auto-fading bottom playback bar state.
inline bool g_uiShellOverlayVisible = true;
void toggleUiShellOverlayVisible();
void notifyUiShellFullscreenMouseMove(int clientX, int clientY);
void resetUiShellFullscreenBarFade();
bool uiShellFullscreenActive();
bool uiShellFullscreenHudVisible();
bool uiShellAutoBroadcastEnabled(bool hudBroadcastCli);
tf2::native::UiShellFullscreenHit hitTestUiShellFullscreen(int clientX, int clientY, std::int32_t totalPlaybackTicks);
const tf2::native::MatchTimelineReport& uiShellMatchTimeline();
const tf2::native::UiShellTimelineMarkerTable& uiShellTimelineMarkers();
std::uint64_t uiShellFullscreenBarIdleMs();
bool uiShellFullscreenBarHoverPinned();
void uiShellSetFullscreenBarLayout(
    const tf2::native::UiShellFullscreenBarLayout& layout,
    float alpha);

// S1 (2026-11-23, docs/UI-SHELL-DESIGN-2026-11-22.md): borderless fullscreen.
// One implementation for every entry point (Alt+Enter, Esc, --fullscreen, the
// future menu item): the window drops its frame, covers the monitor it is on,
// and gets its exact previous style and placement back on exit. Never DXGI
// exclusive mode (the renderer turns DXGI's own Alt+Enter off).
//   sizePinned  --window-size was given: refused, because every frame such a
//               run captures was promised at the pinned size.
//   source      a stable word for the trace ("alt-enter", "escape", "cli", ...).
// Returns true when the window ends in the requested state.
bool windowFullscreen();
bool setWindowFullscreen(HWND window, bool wanted, bool sizePinned, const char* source);
// Re-cover the monitor after a dpi or display-mode change; no-op when windowed.
void fullscreenRefit(HWND window, const char* reason);
// I2 (2026-11-23): F11 toggles fullscreen. This is the one call both the window
// procedure and the camera script's `fullscreen` step use, so the key and the
// gate cannot disagree about what the key does. source is the stable trace word
// ("f11", "script"); returns true when the window ends in the requested state.
bool toggleProductFullscreen(const char* source);
// N16 (2026-11-23): the pane layout --pane-layout sets, declared so the camera
// script can drive it too. name is "split" or "inset"; source is the stable trace
// word ("cli", "script"); applied receives the layout the renderer holds
// afterwards. Returns false on an unknown name or before a renderer exists.
bool setPaneLayoutNamed(const char* name, const char* source, std::string* applied);
// --fullscreen-selftest N: N enter/exit cycles, each checked against the monitor
// rect and against the rect, client size, style, zoom and visibility the window
// had before the first one. One trace line; returns true on status=pass.
bool runFullscreenSelfTest(HWND window, int cycles, bool sizePinned);

// I1 (2026-11-23): watch the next / previous player (left / right mouse click,
// camera-script `switch-player next|prev`). Queues FollowAction::Next/Prev; refused
// in free-look, free-fly, with the map overview open, or with no demo. One
// "input: player-switch" trace line per call. reasonOut may be null.
bool requestPlayerSwitch(bool next, const char* source, std::string* reasonOut);


// The control ids the Win32 layer creates and dispatches. Moved here with the
// layer itself so main_ui.cpp and main.cpp name the same numbers; inline so the
// header stays header-only and no gate has to link anything.
inline constexpr int kUiOpen = 4101;
inline constexpr int kUiCancel = 4102;
inline constexpr int kUiConfirm = 4103;
inline constexpr int kUiPlay = 4104;
inline constexpr int kUiStop = 4105;
inline constexpr int kUiBack = 4106;
inline constexpr int kUiForward = 4107;
inline constexpr int kUiReverse = 4108;
inline constexpr int kUiTimeline = 4109;
inline constexpr int kUiFreeFly = 4110;
inline constexpr int kUiResetToPlayer = 4111;
inline constexpr int kUiResetView = 4112;
inline constexpr int kUiBookmarkSave = 4113;
inline constexpr int kUiBookmarkName = 4114;
inline constexpr int kUiBookmarkDelete = 4115;
inline constexpr int kUiBookmarkList = 4116;
inline constexpr int kUiKeybindReset = 4117;
inline constexpr int kUiHudImport = 4121;
inline constexpr int kUiHudPreview = 4122;
inline constexpr int kUiHudScale = 4123;
inline constexpr int kUiHudReset = 4124;
inline constexpr int kUiResultsList = 4131;

// ------------------------------------------------- T76 stage 4 shared state
// The camera-script driver (src/camera_script.cpp) names the key table, the
// pause controller, the review session and the two hotkey dispatchers. They
// stay DEFINED in main.cpp -- same objects, same order among themselves -- and
// only their linkage changed, which is the stage-3 pattern above.
extern tf2::native::PauseKeyController g_pauseKey;
extern tf2::native::KeyBindTable g_keyBinds;
extern std::string g_lastDispatchedAction;
extern std::uint32_t g_hotkeySuppressedByFocus;
extern std::unique_ptr<tf2::native::ReviewSession> g_reviewSession;

bool handleCameraAction(const std::string& action, std::string& reason);
bool dispatchHotkey(unsigned vk, bool ctrl, bool alt, bool shift, bool character,
    std::string& action, std::string& result);

// ----------------------------------------- renderer & HUD startup (N24 B2-2)
// Moved out of wWinMain (main.cpp:8296-8376) as pure code motion.
// registerKeybinds stays DEFINED in main.cpp (hud-check.sh mutation-3 edits
// its registerDefault line there); g_renderer stays DEFINED in main.cpp and
// keeps its nullptr teardown and exit-code ownership in wWinMain.
extern tf2::native::Renderer* g_renderer;
void registerKeybinds(const std::filesystem::path& settingsFile);

struct RendererHudInitInputs {
  tf2::native::Renderer& renderer;
  HWND window = nullptr;
  const std::filesystem::path& hudRoot;
  const std::string& hudLayout;
  int hudScale = 100;
  bool hudScaleGiven = false;
  bool hudOnGiven = false;
  bool hudOn = false;
  bool hudResetRequested = false;
  bool hudApplyRequested = false;
};
bool initializeRendererAndHud(const RendererHudInitInputs& inputs);

}  // namespace tf2::native::main_internal
