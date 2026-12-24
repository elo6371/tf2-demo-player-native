// T76 stage 3 (2026-11-02): the native Win32 control layer -- layout, the
// per-frame control sync and the control creation -- moved verbatim out of
// main.cpp's anonymous namespace.
//
// These five functions are the only place the product pushes state at the
// Win32 controls, and they read nothing but the twenty-five handles and two
// flags that now live in tf2::native::main_internal. That is what made them the
// next slice: nothing in the cluster calls back into main.cpp, so the move is
// code motion and not a rewrite.
//
// Still in main.cpp, on purpose: dispatchHotkey and windowProc. windowProc is
// the message pump that calls these, and moving it would put the Win32 entry
// point in a second file for no gain while hud-check.sh still mutates text in
// main.cpp.
//
// Moved as motion: bodies, comments, the control ids and every string are the
// shipped bytes; only the namespace and the linkage changed.

#include "main_internal.h"

#include <Windows.h>
#include <commctrl.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>

#include "main_camera.h"
#include "main_hud.h"
#include "native_ui.h"
#include "playback_state.h"
#include "settings_panel.h"
#include "ui_shell.h"

namespace tf2::native::main_internal {

namespace {

tf2::native::UiShellChrome g_uiShellChrome;
const tf2::native::KeyBindTable* g_shellCamKeybinds = nullptr;
bool g_shellLastFullscreen = false;
bool g_shellLastPanel = false;
bool g_shellHasDemo = false;
bool g_shellMinimapOpen = false;
bool g_shellOutlineEnabled = false;
bool g_shellPaneSplit = false;
bool g_shellGameplayFx = false;
bool g_shellProjectile = false;
bool g_shellBulletTracer = true;
bool g_shellCosmetics = true;
std::vector<tf2::native::DemoFxChargeEdge> g_shellChargeEdges;
tf2::native::MatchTimelineReport g_shellMatchTimeline;
std::int32_t g_shellTotalPlaybackTicks = 0;
const tf2::native::CameraBookmarkStore* g_shellBookmarks = nullptr;
tf2::native::UiShellTimelineMarkerTable g_shellMarkerTable;
std::uint64_t g_shellFullscreenLastMoveMs = 0;
bool g_shellFullscreenMoveInit = false;
int g_shellFullscreenLastMouseX = -1;
int g_shellFullscreenLastMouseY = -1;
bool g_shellFullscreenHoverPinned = false;
tf2::native::UiShellFullscreenBarLayout g_shellFullscreenBarLayout;
float g_shellFullscreenBarAlpha = 0.0f;

// I3c: the listbox is filled from the same rows the product prints, and only when the
// rows change -- LB_ADDSTRING on every frame would reset the scroll position and the
// selection of a list the user is reading. The signature is the row identity a rebuild
// depends on (the row set is deterministic given the scan), not a pixel hash.
std::uint64_t resultsListSignature(const std::vector<tf2::native::UiResultRow>& rows) {
  std::uint64_t hash = 1469598103934665603ull;
  const auto mix = [&hash](std::uint64_t value) {
    hash ^= value;
    hash *= 1099511628211ull;
  };
  mix(rows.size());
  for (const auto& row : rows) {
    mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(row.startTick)));
    mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(row.endTick)));
    mix(static_cast<std::uint64_t>(row.kind));
    mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(row.entity)));
  }
  return hash;
}

std::uint64_t g_resultsListSignature = 0;
bool g_resultsListFilled = false;

}  // namespace

// Repositions every UI control from the planner's answer for the current
// client rect and window dpi. The planner guarantees containment and
// non-overlap; this function is the only place that turns a plan into
// MoveWindow calls, so a layout regression is a planner regression the probe
// can see, not a Win32 accident it cannot.
void applyUiLayout(HWND window) {
  if (!window) return;
  RECT client{};
  if (!GetClientRect(window, &client)) return;
  const UINT dpi = GetDpiForWindow(window);
  const float dpiScale = static_cast<float>(dpi) / 96.0f;
  if (g_cliUiShell && g_uiShellChrome.active) {
    const auto shellPlan = tf2::native::planShellLayout(client.right, client.bottom,
      dpiScale, g_uiShellChrome.playerPanelVisible, windowFullscreen());
    if (shellPlan.valid) {
      tf2::native::layoutUiShellChrome(window, g_uiShellChrome, shellPlan);
      const auto& tl = shellPlan.rects[
        static_cast<std::size_t>(tf2::native::UiShellRegionId::Timeline)];
      if (g_uiTimeline) MoveWindow(g_uiTimeline, tl.x, tl.y, tl.w, tl.h, TRUE);
      const auto& vp = shellPlan.rects[
        static_cast<std::size_t>(tf2::native::UiShellRegionId::Viewport)];
      if (g_uiConfirm) {
        const int btnW = (std::min)(120, (std::max)(0, vp.w - 24));
        const int btnH = (std::min)(30, (std::max)(0, vp.h - 24));
        MoveWindow(g_uiConfirm, vp.x + 12, vp.y + 12, btnW, btnH, TRUE);
      }
      if (g_uiResultsList) {
        const int listY = vp.y + 48;
        const int listW = (std::max)(0, vp.w - 24);
        const int listH = (std::max)(0, (vp.y + vp.h) - listY - 12);
        MoveWindow(g_uiResultsList, vp.x + 12, listY, listW, listH, TRUE);
      }
      if (g_nativeUi) {
        g_nativeUi->setDisplayMetrics(dpi, static_cast<unsigned>(client.right),
          static_cast<unsigned>(client.bottom), windowFullscreen());
      }
    }
    return;
  }
  const auto plan = tf2::native::planUiLayout(client.right, client.bottom, dpiScale);
  if (!plan.valid) return;
  const auto move = [&](tf2::native::UiControlId id, HWND control) {
    if (!control) return;
    const auto& rect = plan.rects[static_cast<std::size_t>(id)];
    MoveWindow(control, rect.x, rect.y, rect.w, rect.h, TRUE);
  };
  move(tf2::native::UiControlId::Status, g_uiStatus);
  move(tf2::native::UiControlId::Open, g_uiOpen);
  move(tf2::native::UiControlId::Cancel, g_uiCancel);
  move(tf2::native::UiControlId::Confirm, g_uiConfirm);
  move(tf2::native::UiControlId::Play, g_uiPlay);
  move(tf2::native::UiControlId::Stop, g_uiStop);
  move(tf2::native::UiControlId::Back, g_uiBack);
  move(tf2::native::UiControlId::Forward, g_uiForward);
  move(tf2::native::UiControlId::Reverse, g_uiReverse);
  move(tf2::native::UiControlId::Timeline, g_uiTimeline);
  move(tf2::native::UiControlId::CameraMode, g_uiCameraMode);
  move(tf2::native::UiControlId::FreeFly, g_uiFreeFly);
  move(tf2::native::UiControlId::ResetToPlayer, g_uiResetToPlayer);
  move(tf2::native::UiControlId::ResetView, g_uiResetView);
  move(tf2::native::UiControlId::BookmarkSave, g_uiBookmarkSave);
  move(tf2::native::UiControlId::BookmarkNameEdit, g_uiBookmarkName);
  move(tf2::native::UiControlId::BookmarkDelete, g_uiBookmarkDelete);
  move(tf2::native::UiControlId::BookmarkList, g_uiBookmarkList);
  move(tf2::native::UiControlId::KeybindReset, g_uiKeybindReset);
  // T51: the HUD row is placed by consuming the plan above, never by editing it.
  const auto hudPlan = tf2::native::planHudLayout(plan, client.right, client.bottom,
    static_cast<float>(dpi) / 96.0f);
  if (hudPlan.valid) {
    const auto moveHud = [&](tf2::native::UiHudControlId id, HWND control) {
      if (!control) return;
      const auto& rect = hudPlan.rects[static_cast<std::size_t>(id)];
      MoveWindow(control, rect.x, rect.y, rect.w, rect.h, TRUE);
    };
    moveHud(tf2::native::UiHudControlId::Import, g_uiHudImport);
    moveHud(tf2::native::UiHudControlId::Preview, g_uiHudPreview);
    moveHud(tf2::native::UiHudControlId::Scale, g_uiHudScale);
    moveHud(tf2::native::UiHudControlId::Reset, g_uiHudReset);
    moveHud(tf2::native::UiHudControlId::Status, g_uiHudStatus);
  }
  // I3c: the results list consumes both plans above; it never writes either.
  const auto analysisPlan = tf2::native::planAnalysisLayout(plan, hudPlan,
    client.right, client.bottom, static_cast<float>(dpi) / 96.0f);
  if (analysisPlan.valid && g_uiResultsList) {
    const auto& rect = analysisPlan.rects[
      static_cast<std::size_t>(tf2::native::UiAnalysisControlId::Results)];
    MoveWindow(g_uiResultsList, rect.x, rect.y, rect.w, rect.h, TRUE);
  }
  if (g_nativeUi) {
    // S1: the snapshot's `fullscreen` is the real borderless state now. It used to
    // be IsZoomed(), i.e. "maximized", because no fullscreen existed; nothing reads
    // the field yet (grep: native_ui.cpp only), so the meaning is fixed before the
    // status bar starts showing it.
    g_nativeUi->setDisplayMetrics(dpi, static_cast<unsigned>(client.right),
      static_cast<unsigned>(client.bottom), windowFullscreen());
  }
}

void setUiControlVisible(HWND control, bool visible) {
  if (control) ShowWindow(control, visible ? SW_SHOW : SW_HIDE);
}

// Signature of everything updateNativeUiControls actually pushes to a control:
// the screen, the fields that appear in the status line, the camera mode the
// player status line shows, and the timeline range and position. `dpi`/
// `recentDemos`/`tfRoot` are deliberately absent -- nothing here renders them,
// so a change there must not force a refresh. dtors of the tuple members
// (std::string) are cheap next to a SendMessageW round trip.
bool uiControlsUnchanged(const tf2::native::UiSnapshot& state, int cameraMode,
    const std::tuple<int, std::int32_t, std::int32_t, bool, bool, std::string,
      std::string, bool, std::uint32_t, std::string, int, std::size_t, bool, bool>&
      signature) {
  return std::get<0>(signature) == static_cast<int>(state.screen)
    && std::get<1>(signature) == state.tick
    && std::get<2>(signature) == state.ticks
    && std::get<3>(signature) == state.playing
    && std::get<4>(signature) == state.reverse
    && std::get<5>(signature) == state.mapName
    && std::get<6>(signature) == state.recordingType
    && std::get<7>(signature) == state.bspAvailable
    && std::get<8>(signature) == state.missingResourceCount
    && std::get<9>(signature) == state.error
    && std::get<10>(signature) == cameraMode
    && std::get<11>(signature) == g_uiBookmarkSlot
    && std::get<12>(signature) == g_cameraDirector.freeFly()
    && std::get<13>(signature) == g_textFieldFocused;
}

// Returns true when it actually pushed to the controls, false when the cached
// signature said there was nothing to push. Callers use the return value as the
// "work done" reading rather than counting the call itself.
bool updateNativeUiControls(HWND window) {
  if (!g_nativeUi) return false;
  const auto state = g_nativeUi->snapshot(false);
  const int cameraMode = static_cast<int>(g_cameraMode.mode());
  // Cached signature of the previous push. A static here is safe: there is one
  // window, hence one call site, and the whole reason this function is called
  // every iteration is to keep the controls in step with the playback state.
  static std::tuple<int, std::int32_t, std::int32_t, bool, bool, std::string,
    std::string, bool, std::uint32_t, std::string, int, std::size_t, bool, bool>
    lastSignature{};
  static bool signatureValid = false;
  // T50 adds the bookmark slot, the free-fly state and the text-field focus to
  // the cache key. Without them the camera label and the slot button would only
  // refresh when some unrelated field moved, which is exactly the stale-label
  // class this cache exists to avoid -- a control that is correct once and
  // frozen afterwards.
  const std::tuple<int, std::int32_t, std::int32_t, bool, bool, std::string,
    std::string, bool, std::uint32_t, std::string, int, std::size_t, bool, bool>
    signature{
      static_cast<int>(state.screen), state.tick, state.ticks, state.playing,
      state.reverse, state.mapName, state.recordingType, state.bspAvailable,
      state.missingResourceCount, state.error, cameraMode, g_uiBookmarkSlot,
      g_cameraDirector.freeFly(), g_textFieldFocused};
  const bool shellMode = g_cliUiShell && g_uiShellChrome.active;
  if (signatureValid && uiControlsUnchanged(state, cameraMode, lastSignature)
      && (!shellMode || (g_shellLastFullscreen == windowFullscreen()
          && g_shellLastPanel == g_uiShellChrome.playerPanelVisible))) {
    return false;
  }
  lastSignature = signature;
  signatureValid = true;
  g_shellLastFullscreen = windowFullscreen();
  g_shellLastPanel = g_uiShellChrome.playerPanelVisible;
  const bool opening = state.screen == tf2::native::UiScreen::Opening;
  const bool review = state.screen == tf2::native::UiScreen::ImportReview;
  const bool player = state.screen == tf2::native::UiScreen::Player;
  const bool error = state.screen == tf2::native::UiScreen::Error;
  const tf2::native::UiMotionAnalysis& motionAnalysis = g_nativeUi->motionAnalysis();
  // I3c: fill or refill the result list. Done on the review screen (where the list is
  // visible) and in a player-screen scripted run too, because the rows are the same
  // rows -- the control is hidden there, and a gate needs to see it populated without
  // a mouse.
  if (g_uiResultsList) {
    const std::vector<tf2::native::UiResultRow> rows = motionAnalysis.valid
      ? tf2::native::buildResultRows(motionAnalysis)
      : std::vector<tf2::native::UiResultRow>{};
    const std::uint64_t listSignature = resultsListSignature(rows);
    if (!g_resultsListFilled || listSignature != g_resultsListSignature) {
      g_resultsListSignature = listSignature;
      g_resultsListFilled = true;
      SendMessageW(g_uiResultsList, LB_RESETCONTENT, 0, 0);
      for (const auto& row : rows) {
        const std::string label =
          tf2::native::formatResultRowLabel(row, tf2::native::kResultTickRate);
        const std::wstring wide(label.begin(), label.end());
        SendMessageW(g_uiResultsList, LB_ADDSTRING, 0,
          reinterpret_cast<LPARAM>(wide.c_str()));
      }
      // Read back from the control: what the list HOLDS is count, what the model
      // produced is items, and a mismatch is the failure this line exists to show.
      const int count = static_cast<int>(SendMessageW(g_uiResultsList, LB_GETCOUNT, 0, 0));
      traceFmt("analysis: results list items=%zu count=%d", rows.size(), count);
    }
  }
  if (g_cliUiShell && g_uiShellChrome.active) {
    const bool showBars = !windowFullscreen();
    setUiControlVisible(g_uiStatus, false);
    setUiControlVisible(g_uiOpen, false);
    setUiControlVisible(g_uiCancel, false);
    setUiControlVisible(g_uiConfirm, showBars && review);
    setUiControlVisible(g_uiPlay, false);
    setUiControlVisible(g_uiStop, false);
    setUiControlVisible(g_uiBack, false);
    setUiControlVisible(g_uiForward, false);
    setUiControlVisible(g_uiReverse, false);
    setUiControlVisible(g_uiTimeline, showBars && player);
    setUiControlVisible(g_uiCameraMode, false);
    setUiControlVisible(g_uiFreeFly, false);
    setUiControlVisible(g_uiResetToPlayer, false);
    setUiControlVisible(g_uiResetView, false);
    setUiControlVisible(g_uiBookmarkSave, false);
    setUiControlVisible(g_uiBookmarkName, false);
    setUiControlVisible(g_uiBookmarkDelete, false);
    setUiControlVisible(g_uiBookmarkList, false);
    setUiControlVisible(g_uiKeybindReset, false);
    setUiControlVisible(g_uiHudImport, false);
    setUiControlVisible(g_uiHudPreview, false);
    setUiControlVisible(g_uiHudScale, false);
    setUiControlVisible(g_uiHudReset, false);
    setUiControlVisible(g_uiHudStatus, false);
    setUiControlVisible(g_uiResultsList, showBars && review);
    refreshUiShellRuntimeUi(window, g_shellHasDemo || player || review,
      g_shellMinimapOpen, g_shellOutlineEnabled, g_shellPaneSplit,
      g_shellGameplayFx, g_shellProjectile, g_shellBulletTracer, g_shellCosmetics);
  } else {
    setUiControlVisible(g_uiOpen, opening || error);
    setUiControlVisible(g_uiCancel, review || error);
    setUiControlVisible(g_uiConfirm, review);
    setUiControlVisible(g_uiPlay, player);
    setUiControlVisible(g_uiStop, player);
    setUiControlVisible(g_uiBack, player);
    setUiControlVisible(g_uiForward, player);
    setUiControlVisible(g_uiReverse, player);
    setUiControlVisible(g_uiTimeline, player);
    // T50: the camera controls are player-screen controls, like the transport.
    setUiControlVisible(g_uiCameraMode, player);
    setUiControlVisible(g_uiFreeFly, player);
    setUiControlVisible(g_uiResetToPlayer, player);
    setUiControlVisible(g_uiResetView, player);
    setUiControlVisible(g_uiBookmarkSave, player);
    setUiControlVisible(g_uiBookmarkName, player);
    setUiControlVisible(g_uiBookmarkDelete, player);
    setUiControlVisible(g_uiBookmarkList, player);
    setUiControlVisible(g_uiKeybindReset, player);
    // I3c: the result list belongs to the analysis (import review) screen. Hidden on the
    // player screen, where it would compete with the transport; its rows stay loaded.
    setUiControlVisible(g_uiResultsList, review);
  }
  if (player) {
    // The camera row is a readout: the mode the frame is drawing from, plus
    // whether a text field currently owns the keyboard. Both are state a user
    // needs to see to understand why a key did nothing.
    if (g_uiCameraMode) {
      const char* modeName = tf2::native::cameraModeName(g_cameraMode.mode());
      std::wstring text = L"camera: " + std::wstring(modeName, modeName + std::strlen(modeName));
      if (g_cameraDirector.freeFly()) text += L" | free-fly";
      if (g_textFieldFocused) text += L" | typing";
      SetWindowTextW(g_uiCameraMode, text.c_str());
    }
    if (g_uiBookmarkList) {
      // "Slot n/9" carries the slot, whether it holds a bookmark and the name,
      // so the cycler's state is readable without opening a dialog.
      const auto& bookmark = g_cameraBookmarks.at(g_uiBookmarkSlot);
      std::wstring label = L"Slot " + std::to_wstring(g_uiBookmarkSlot);
      if (bookmark.saved) {
        label += L": " + std::wstring(bookmark.name.begin(), bookmark.name.end());
      }
      SetWindowTextW(g_uiBookmarkList, label.c_str());
    }
    if (g_uiBookmarkDelete) EnableWindow(g_uiBookmarkDelete,
      g_cameraBookmarks.saved(g_uiBookmarkSlot) ? TRUE : FALSE);
  }
  if (g_uiTimeline) {
    SendMessageW(g_uiTimeline, TBM_SETRANGE, TRUE,
      MAKELONG(0, std::max<std::int32_t>(0, state.ticks)));
    SendMessageW(g_uiTimeline, TBM_SETPOS, TRUE, state.tick);
  }
  std::wstring status = L"Opening: choose a .dem file";
  if (review) {
    status = L"Import review: " + std::wstring(state.mapName.begin(), state.mapName.end())
      + L" | " + std::wstring(state.recordingType.begin(), state.recordingType.end())
      + L" | ticks=" + std::to_wstring(state.ticks)
      + L" | BSP=" + (state.bspAvailable ? L"ready" : L"missing")
      + L" | missing=" + std::to_wstring(state.missingResourceCount)
      // I3: the motion numbers belong on this line rather than in a new control:
      // planUiLayout's rectangles are pinned by camera-ui-check, so the analysis screen
      // reports what it measured here until the 9.2 chrome replaces the whole shell.
      + L" | motion stall=" + std::to_wstring(motionAnalysis.stalls)
      + L" teleport=" + std::to_wstring(motionAnalysis.teleports)
      + L" turn=" + std::to_wstring(motionAnalysis.sharpTurns)
      + (motionAnalysis.valid ? L"" : L" (not scanned)");
  } else if (player) {
    status = L"Player: tick " + std::to_wstring(state.tick) + L"/" + std::to_wstring(state.ticks)
      + (state.playing ? L" | playing" : L" | paused")
      + (state.reverse ? L" | reverse" : L"")
      + L" | camera " + [&]() {
          const char* modeName = tf2::native::cameraModeName(g_cameraMode.mode());
          return std::wstring(modeName, modeName + std::strlen(modeName));
        }();
  } else if (error) {
    status = L"Error: " + std::wstring(state.error.begin(), state.error.end());
  }
  if (g_uiStatus) SetWindowTextW(g_uiStatus, status.c_str());
  if (window) InvalidateRect(window, nullptr, FALSE);
  return true;
}

void createNativeUiControls(HWND window, HINSTANCE instance) {
  INITCOMMONCONTROLSEX common{sizeof(common), ICC_BAR_CLASSES};
  InitCommonControlsEx(&common);
  const auto make = [&](LPCWSTR className, LPCWSTR text, DWORD style, int id,
      int x, int y, int width, int height) {
    return CreateWindowExW(0, className, text, WS_CHILD | style,
      x, y, width, height, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
      instance, nullptr);
  };
  // The initial geometry comes from the same planner WM_SIZE will use later,
  // so the first paint and every resize after it follow one set of rules.
  RECT client{};
  UINT dpi = 96;
  if (GetClientRect(window, &client)) {
    dpi = GetDpiForWindow(window);
  } else {
    client.right = 1280;
    client.bottom = 720;
  }
  const auto plan = tf2::native::planUiLayout(client.right, client.bottom,
    static_cast<float>(dpi) / 96.0f);
  const auto& rects = plan.rects;
  const auto rectFor = [&](tf2::native::UiControlId id, int fallbackX, int fallbackY,
      int fallbackW, int fallbackH) {
    if (!plan.valid) return std::make_tuple(fallbackX, fallbackY, fallbackW, fallbackH);
    const auto& rect = rects[static_cast<std::size_t>(id)];
    return std::make_tuple(rect.x, rect.y, rect.w, rect.h);
  };
  auto [sx, sy, sw, sh] = rectFor(tf2::native::UiControlId::Status, 16, 12, 900, 28);
  g_uiStatus = make(L"STATIC", L"Opening: choose a .dem file", SS_LEFT, 0, sx, sy, sw, sh);
  auto [ox, oy, ow, oh] = rectFor(tf2::native::UiControlId::Open, 16, 48, 120, 30);
  g_uiOpen = make(L"BUTTON", L"Open Demo...", BS_PUSHBUTTON, kUiOpen, ox, oy, ow, oh);
  auto [cx, cy, cw, ch] = rectFor(tf2::native::UiControlId::Cancel, 144, 48, 90, 30);
  g_uiCancel = make(L"BUTTON", L"Cancel", BS_PUSHBUTTON, kUiCancel, cx, cy, cw, ch);
  auto [fx, fy, fw, fh] = rectFor(tf2::native::UiControlId::Confirm, 240, 48, 90, 30);
  g_uiConfirm = make(L"BUTTON", L"Import", BS_DEFPUSHBUTTON, kUiConfirm, fx, fy, fw, fh);
  auto [px, py, pw, ph] = rectFor(tf2::native::UiControlId::Play, 16, 84, 110, 30);
  g_uiPlay = make(L"BUTTON", L"Play/Pause", BS_PUSHBUTTON, kUiPlay, px, py, pw, ph);
  auto [tx, ty, tw, th] = rectFor(tf2::native::UiControlId::Stop, 132, 84, 80, 30);
  g_uiStop = make(L"BUTTON", L"Stop", BS_PUSHBUTTON, kUiStop, tx, ty, tw, th);
  auto [bx, by, bw, bh] = rectFor(tf2::native::UiControlId::Back, 218, 84, 80, 30);
  g_uiBack = make(L"BUTTON", L"< Tick", BS_PUSHBUTTON, kUiBack, bx, by, bw, bh);
  auto [nx, ny, nw, nh] = rectFor(tf2::native::UiControlId::Forward, 304, 84, 80, 30);
  g_uiForward = make(L"BUTTON", L"Tick >", BS_PUSHBUTTON, kUiForward, nx, ny, nw, nh);
  auto [rx, ry, rw, rh] = rectFor(tf2::native::UiControlId::Reverse, 390, 84, 90, 30);
  g_uiReverse = make(L"BUTTON", L"Reverse", BS_PUSHBUTTON, kUiReverse, rx, ry, rw, rh);
  auto [lx, ly, lw, lh] = rectFor(tf2::native::UiControlId::Timeline, 16, 122, 700, 30);
  g_uiTimeline = make(TRACKBAR_CLASSW, L"", TBS_AUTOTICKS | TBS_ENABLESELRANGE,
    kUiTimeline, lx, ly, lw, lh);
  // T50: the camera controls. Labels are the shipped key names so the button and
  // the binding read the same; a rebound key does not rename the button (the
  // binding is the source of truth and the tooltip/hint names the action, not a
  // key that may have moved).
  auto [ffx, ffy, ffw, ffh] = rectFor(tf2::native::UiControlId::FreeFly, 16, 158, 90, 30);
  g_uiFreeFly = make(L"BUTTON", L"Free-fly", BS_PUSHBUTTON, kUiFreeFly, ffx, ffy, ffw, ffh);
  auto [rpx, rpy, rpw, rph] = rectFor(tf2::native::UiControlId::ResetToPlayer, 112, 158, 90, 30);
  g_uiResetToPlayer = make(L"BUTTON", L"To player", BS_PUSHBUTTON, kUiResetToPlayer,
    rpx, rpy, rpw, rph);
  auto [rvx, rvy, rvw, rvh] = rectFor(tf2::native::UiControlId::ResetView, 208, 158, 90, 30);
  g_uiResetView = make(L"BUTTON", L"Reset view", BS_PUSHBUTTON, kUiResetView,
    rvx, rvy, rvw, rvh);
  {
    // A copy, not a reference: the ternary would otherwise have to reconcile a
    // const reference with a temporary.
    tf2::native::UiRect rect{304, 158, 200, 30};
    if (plan.valid) rect = rects[static_cast<std::size_t>(tf2::native::UiControlId::CameraMode)];
    g_uiCameraMode = make(L"STATIC", L"camera: first-person", SS_LEFT, 0,
      rect.x, rect.y, rect.w, rect.h);
  }
  auto [bsx, bsy, bsw, bsh] = rectFor(tf2::native::UiControlId::BookmarkSave, 16, 194, 90, 28);
  g_uiBookmarkSave = make(L"BUTTON", L"Save mark", BS_PUSHBUTTON, kUiBookmarkSave,
    bsx, bsy, bsw, bsh);
  auto [bnx, bny, bnw, bnh] = rectFor(tf2::native::UiControlId::BookmarkNameEdit, 112, 194, 240, 28);
  // A text field owns the keyboard while it has focus: dispatchHotkey consults
  // shouldDispatchHotkey BEFORE the table, and the flag it reads is set from the
  // edit control EN_SETFOCUS / EN_KILLFOCUS notifications in WM_COMMAND. No
  // subclass is used: WM_COMMAND is a path the product already routes, so focus
  // state has one owner.
  g_uiBookmarkName = make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL,
    kUiBookmarkName, bnx, bny, bnw, bnh);
  auto [bdx, bdy, bdw, bdh] = rectFor(tf2::native::UiControlId::BookmarkDelete, 358, 194, 90, 28);
  g_uiBookmarkDelete = make(L"BUTTON", L"Delete", BS_PUSHBUTTON, kUiBookmarkDelete,
    bdx, bdy, bdw, bdh);
  auto [blx, bly, blw, blh] = rectFor(tf2::native::UiControlId::BookmarkList, 454, 194, 110, 28);
  g_uiBookmarkList = make(L"BUTTON", L"Slot 1", BS_PUSHBUTTON, kUiBookmarkList,
    blx, bly, blw, blh);
  auto [krx, kry, krw, krh] = rectFor(tf2::native::UiControlId::KeybindReset, 570, 194, 110, 28);
  g_uiKeybindReset = make(L"BUTTON", L"Default keys", BS_PUSHBUTTON, kUiKeybindReset,
    krx, kry, krw, krh);
  // T51: the HUD row, from the HUD planner. It consumes the base plan computed
  // above, so the HUD controls follow whatever T50's row ends up being.
  const auto hudPlan = tf2::native::planHudLayout(plan, client.right, client.bottom,
    static_cast<float>(dpi) / 96.0f);
  const auto hudRectFor = [&](tf2::native::UiHudControlId id, int fallbackX,
      int fallbackY, int fallbackW, int fallbackH) {
    if (!hudPlan.valid) return std::make_tuple(fallbackX, fallbackY, fallbackW, fallbackH);
    const auto& rect = hudPlan.rects[static_cast<std::size_t>(id)];
    return std::make_tuple(rect.x, rect.y, rect.w, rect.h);
  };
  auto [hix, hiy, hiw, hih] = hudRectFor(tf2::native::UiHudControlId::Import, 16, 160, 130, 30);
  g_uiHudImport = make(L"BUTTON", L"Import HUD...", BS_PUSHBUTTON, kUiHudImport, hix, hiy, hiw, hih);
  auto [hpx, hpy, hpw, hph] = hudRectFor(tf2::native::UiHudControlId::Preview, 152, 160, 120, 30);
  g_uiHudPreview = make(L"BUTTON", L"Preview HUD", BS_AUTOCHECKBOX, kUiHudPreview, hpx, hpy, hpw, hph);
  auto [hsx, hsy, hsw, hsh] = hudRectFor(tf2::native::UiHudControlId::Scale, 278, 160, 160, 30);
  g_uiHudScale = make(TRACKBAR_CLASSW, L"", TBS_AUTOTICKS | TBS_HORZ,
    kUiHudScale, hsx, hsy, hsw, hsh);
  if (g_uiHudScale) {
    // 50..200 in the contract's window, one tick per 10% so a drag lands on a
    // round number and the preview text is readable.
    SendMessageW(g_uiHudScale, TBM_SETRANGE, TRUE, MAKELONG(50, 200));
    SendMessageW(g_uiHudScale, TBM_SETTICFREQ, 10, 0);
    SendMessageW(g_uiHudScale, TBM_SETPOS, TRUE, 100);
  }
  auto [hrx, hry, hrw, hrh] = hudRectFor(tf2::native::UiHudControlId::Reset, 444, 160, 140, 30);
  g_uiHudReset = make(L"BUTTON", L"Reset HUD", BS_PUSHBUTTON, kUiHudReset, hrx, hry, hrw, hrh);
  auto [hcx, hcy, hcw, hch] = hudRectFor(tf2::native::UiHudControlId::Status, 590, 160, 400, 30);
  g_uiHudStatus = make(L"STATIC", L"HUD: none", SS_LEFT, 0, hcx, hcy, hcw, hch);
  // I3c: the analysis result list. LBS_NOTIFY is what makes the parent window receive
  // LBN_DBLCLK at all; LBS_NOINTEGRALHEIGHT keeps the planner's rectangle instead of
  // letting the list snap to a whole number of item heights and overflow its row.
  {
    const auto analysisPlan = tf2::native::planAnalysisLayout(plan, hudPlan,
      client.right, client.bottom, static_cast<float>(dpi) / 96.0f);
    tf2::native::UiRect rect{16, 268, 900, 300};
    if (analysisPlan.valid) {
      rect = analysisPlan.rects[static_cast<std::size_t>(tf2::native::UiAnalysisControlId::Results)];
    }
    g_uiResultsList = make(L"LISTBOX", L"",
      WS_VSCROLL | WS_BORDER | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | LBS_HASSTRINGS,
      kUiResultsList, rect.x, rect.y, rect.w, rect.h);
  }
  updateNativeUiControls(window);
}

// ---------------------------------------------------------------------------
// S1 (2026-11-23): borderless fullscreen. See main_internal.h for the contract.
//
// The shape is the standard one for a windowed swap chain: remember the style
// and the WINDOWPLACEMENT, swap WS_OVERLAPPEDWINDOW for WS_POPUP, cover the
// monitor's full rect (not its work area, so the taskbar is covered too), and
// on exit put the style back and hand the saved placement to
// SetWindowPlacement -- which restores a maximized window as maximized, not as
// a window the size of the work area. WM_SIZE does the swap-chain resize and
// the control re-layout, exactly as for a user drag; nothing here talks to the
// renderer.
//
// --hidden-window runs keep their visibility: the popup is never shown, and the
// restore passes SW_HIDE instead of the saved show command, because
// SetWindowPlacement(SW_SHOWNORMAL) would make a hidden capture run visible.
// ---------------------------------------------------------------------------
namespace {

struct FullscreenState {
  bool active = false;
  DWORD savedStyle = 0;
  WINDOWPLACEMENT savedPlacement{};
  RECT savedRect{};
  bool savedVisible = false;
  bool savedZoomed = false;
  std::uint32_t enters = 0;
  std::uint32_t exits = 0;
  std::uint32_t refusals = 0;
  std::uint32_t refits = 0;
};

FullscreenState g_fullscreen;

bool monitorRectFor(HWND window, RECT& out) {
  HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
  MONITORINFO info{};
  info.cbSize = sizeof(info);
  if (!monitor || !GetMonitorInfoW(monitor, &info)) return false;
  out = info.rcMonitor;
  return out.right > out.left && out.bottom > out.top;
}

void refuseFullscreen(const char* reason, const char* source) {
  ++g_fullscreen.refusals;
  traceFmt("window: fullscreen refused reason=%s source=%s refusals=%u", reason,
    source ? source : "-", static_cast<unsigned>(g_fullscreen.refusals));
}

bool sameRect(const RECT& a, const RECT& b) {
  return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

}  // namespace

bool windowFullscreen() { return g_fullscreen.active; }

bool setWindowFullscreen(HWND window, bool wanted, bool sizePinned, const char* source) {
  if (!window) return false;
  if (wanted == g_fullscreen.active) return true;
  if (wanted) {
    if (sizePinned) {
      refuseFullscreen("window-size-pinned", source);
      return false;
    }
    RECT target{};
    if (!monitorRectFor(window, target)) {
      refuseFullscreen("no-monitor", source);
      return false;
    }
    WINDOWPLACEMENT placement{};
    placement.length = sizeof(placement);
    if (!GetWindowPlacement(window, &placement)) {
      refuseFullscreen("no-placement", source);
      return false;
    }
    g_fullscreen.savedPlacement = placement;
    g_fullscreen.savedStyle = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE));
    GetWindowRect(window, &g_fullscreen.savedRect);
    g_fullscreen.savedVisible = IsWindowVisible(window) != FALSE;
    g_fullscreen.savedZoomed = IsZoomed(window) != FALSE;
    // Set BEFORE the resize: SetWindowPos sends WM_SIZE (and possibly
    // WM_DPICHANGED) synchronously, and those handlers must already see the
    // window as fullscreen.
    g_fullscreen.active = true;
    const DWORD popupStyle = (g_fullscreen.savedStyle & ~static_cast<DWORD>(WS_OVERLAPPEDWINDOW))
      | static_cast<DWORD>(WS_POPUP);
    SetWindowLongPtrW(window, GWL_STYLE, static_cast<LONG_PTR>(popupStyle));
    SetWindowPos(window, HWND_TOP, target.left, target.top,
      target.right - target.left, target.bottom - target.top,
      SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    // Wait: reset S5 fullscreen bar idle timer when entering fullscreen.
    resetUiShellFullscreenBarFade();
    applyUiLayout(window);
    ++g_fullscreen.enters;
    RECT client{};
    GetClientRect(window, &client);
    traceFmt("window: fullscreen enter source=%s monitor=%ld,%ld %ldx%ld from=%ld,%ld %ldx%ld"
      " zoomed=%d visible=%d client=%ldx%ld enters=%u",
      source ? source : "-", target.left, target.top, target.right - target.left,
      target.bottom - target.top, g_fullscreen.savedRect.left, g_fullscreen.savedRect.top,
      g_fullscreen.savedRect.right - g_fullscreen.savedRect.left,
      g_fullscreen.savedRect.bottom - g_fullscreen.savedRect.top,
      g_fullscreen.savedZoomed ? 1 : 0, g_fullscreen.savedVisible ? 1 : 0,
      client.right, client.bottom, static_cast<unsigned>(g_fullscreen.enters));
    return true;
  }
  SetWindowLongPtrW(window, GWL_STYLE, static_cast<LONG_PTR>(g_fullscreen.savedStyle));
  WINDOWPLACEMENT placement = g_fullscreen.savedPlacement;
  if (!g_fullscreen.savedVisible) placement.showCmd = SW_HIDE;
  g_fullscreen.active = false;
  SetWindowPlacement(window, &placement);
  SetWindowPos(window, nullptr, 0, 0, 0, 0,
    SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
  applyUiLayout(window);
  ++g_fullscreen.exits;
  RECT after{};
  GetWindowRect(window, &after);
  traceFmt("window: fullscreen exit source=%s rect=%ld,%ld %ldx%ld restoredRect=%d"
    " restoredStyle=%d zoomed=%d visible=%d exits=%u",
    source ? source : "-", after.left, after.top, after.right - after.left, after.bottom - after.top,
    sameRect(after, g_fullscreen.savedRect) ? 1 : 0,
    static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)) == g_fullscreen.savedStyle ? 1 : 0,
    IsZoomed(window) ? 1 : 0, IsWindowVisible(window) ? 1 : 0,
    static_cast<unsigned>(g_fullscreen.exits));
  return true;
}

void fullscreenRefit(HWND window, const char* reason) {
  if (!window || !g_fullscreen.active) return;
  RECT target{};
  if (!monitorRectFor(window, target)) return;
  SetWindowPos(window, nullptr, target.left, target.top,
    target.right - target.left, target.bottom - target.top,
    SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE);
  applyUiLayout(window);
  ++g_fullscreen.refits;
  traceFmt("window: fullscreen refit reason=%s monitor=%ld,%ld %ldx%ld refits=%u",
    reason ? reason : "-", target.left, target.top, target.right - target.left,
    target.bottom - target.top, static_cast<unsigned>(g_fullscreen.refits));
}

bool runFullscreenSelfTest(HWND window, int cycles, bool sizePinned) {
  if (!window || cycles <= 0) return false;
  RECT rect0{};
  RECT client0{};
  GetWindowRect(window, &rect0);
  GetClientRect(window, &client0);
  const DWORD style0 = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE));
  const bool zoomed0 = IsZoomed(window) != FALSE;
  const bool visible0 = IsWindowVisible(window) != FALSE;
  RECT monitor{};
  const bool haveMonitor = monitorRectFor(window, monitor);
  int full = 0, restoredRect = 0, restoredClient = 0, restoredStyle = 0, ran = 0;
  bool refused = false;
  for (int cycle = 0; cycle < cycles; ++cycle) {
    if (!setWindowFullscreen(window, true, sizePinned, "selftest")) { refused = true; break; }
    ++ran;
    RECT rect{};
    RECT client{};
    GetWindowRect(window, &rect);
    GetClientRect(window, &client);
    if (haveMonitor && sameRect(rect, monitor) && client.right == monitor.right - monitor.left
        && client.bottom == monitor.bottom - monitor.top) {
      ++full;
    }
    setWindowFullscreen(window, false, sizePinned, "selftest");
    GetWindowRect(window, &rect);
    GetClientRect(window, &client);
    if (sameRect(rect, rect0)) ++restoredRect;
    if (sameRect(client, client0)) ++restoredClient;
    if (static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)) == style0
        && (IsZoomed(window) != FALSE) == zoomed0 && (IsWindowVisible(window) != FALSE) == visible0) {
      ++restoredStyle;
    }
  }
  const bool pass = !refused && ran == cycles && full == cycles && restoredRect == cycles
    && restoredClient == cycles && restoredStyle == cycles;
  traceFmt("window: fullscreen-selftest cycles=%d ran=%d full=%d restoredRect=%d restoredClient=%d"
    " restoredStyle=%d monitor=%ldx%ld window=%ldx%ld client=%ldx%ld style=0x%08lX visible=%d status=%s",
    cycles, ran, full, restoredRect, restoredClient, restoredStyle,
    monitor.right - monitor.left, monitor.bottom - monitor.top,
    rect0.right - rect0.left, rect0.bottom - rect0.top, client0.right, client0.bottom,
    static_cast<unsigned long>(style0), visible0 ? 1 : 0,
    refused ? "refused" : (pass ? "pass" : "fail"));
  return pass;
}

bool openSettingsPanel(HWND owner, HINSTANCE instance) {
  tf2::native::SettingsPanelContext* ctx = ::tf2::native::boundSettingsPanelContext();
  if (!ctx || !ctx->persistent) return false;
  return openSettingsPanel(owner, instance, *ctx->persistent, ctx->bindings);
}

bool openSettingsPanel(HWND owner, HINSTANCE instance,
    tf2::native::PersistentSettings& persistent,
    const tf2::native::SettingsRuntimeBindings& bindings) {
  tf2::native::SettingsPanelContext context;
  context.persistent = &persistent;
  context.bindings = bindings;
  if (!context.bindings.onToggled) {
    context.bindings.onToggled = [](const char* key, bool value, bool saved) {
      traceFmt("settings: toggle key=%s value=%d saved=%d",
        key ? key : "-", value ? 1 : 0, saved ? 1 : 0);
    };
  }
  traceFmt("settings: panel open");
  const bool ok = ::tf2::native::openSettingsPanel(owner, instance, context);
  traceFmt("settings: panel close ok=%d", ok ? 1 : 0);
  return ok;
}

bool handleSettingsPanelCommand(HWND owner, HINSTANCE instance, int commandId) {
  if (commandId != ::tf2::native::kUiSettingsOpen) return false;
  openSettingsPanel(owner, instance);
  return true;
}

bool handleSettingsPanelCommand(HWND owner, HINSTANCE instance, int commandId,
    tf2::native::PersistentSettings& persistent,
    const tf2::native::SettingsRuntimeBindings& bindings) {
  if (commandId != ::tf2::native::kUiSettingsOpen) return false;
  openSettingsPanel(owner, instance, persistent, bindings);
  return true;
}

bool handleSettingsPanelKeyDown(HWND owner, HINSTANCE instance, WPARAM wParam,
    LPARAM lParam) {
  if (!::tf2::native::isSettingsPanelOpenHotkey(wParam, lParam)) return false;
  openSettingsPanel(owner, instance);
  return true;
}

bool handleSettingsPanelKeyDown(HWND owner, HINSTANCE instance, WPARAM wParam,
    LPARAM lParam, tf2::native::PersistentSettings& persistent,
    const tf2::native::SettingsRuntimeBindings& bindings) {
  if (!::tf2::native::isSettingsPanelOpenHotkey(wParam, lParam)) return false;
  openSettingsPanel(owner, instance, persistent, bindings);
  return true;
}

bool uiShellActive() {
  return g_cliUiShell && g_uiShellChrome.active;
}

bool uiShellPlayerPanelVisible() {
  return g_uiShellChrome.playerPanelVisible;
}

void toggleUiShellPlayerPanel(HWND window, const char* source) {
  if (!uiShellActive()) return;
  g_uiShellChrome.playerPanelVisible = !g_uiShellChrome.playerPanelVisible;
  applyUiLayout(window);
  updateNativeUiControls(window);
  traceFmt("ui: shell-panel visible=%d source=%s",
    g_uiShellChrome.playerPanelVisible ? 1 : 0, source ? source : "-");
}

bool initializeUiShell(HWND window, HINSTANCE instance,
    const tf2::native::KeyBindTable* cameraKeybinds) {
  if (!g_cliUiShell || !window) return false;
  g_shellCamKeybinds = cameraKeybinds;
  g_uiShellChrome.playerPanelVisible = g_cliUiShellPlayerPanel;
  if (!tf2::native::createUiShellChrome(window, instance, g_shellCamKeybinds,
        &g_keybinds, g_uiShellChrome, windowFullscreen())) {
    return false;
  }
  applyUiLayout(window);
  updateNativeUiControls(window);
  traceFmt("ui: shell active=1 toolbar=%d statusbar=%d fullscreen=%d panel=%d",
    g_uiShellChrome.toolbar ? 1 : 0, g_uiShellChrome.statusBar ? 1 : 0,
    windowFullscreen() ? 1 : 0, g_uiShellChrome.playerPanelVisible ? 1 : 0);
  return true;
}

void refreshUiShellRuntimeUi(HWND window, bool hasDemo, bool minimapOpen,
    bool outlineEnabled, bool paneSplit, bool gameplayFx,
    bool projectileTrajectory, bool bulletTracer, bool cosmetics) {
  g_shellHasDemo = hasDemo;
  g_shellMinimapOpen = minimapOpen;
  g_shellOutlineEnabled = outlineEnabled;
  g_shellPaneSplit = paneSplit;
  g_shellGameplayFx = gameplayFx;
  g_shellProjectile = projectileTrajectory;
  g_shellBulletTracer = bulletTracer;
  g_shellCosmetics = cosmetics;
  if (!uiShellActive() || !g_nativeUi) return;

  const auto state = g_nativeUi->snapshot();
  tf2::native::UiShellMenuChecks checks;
  checks.hasDemo = hasDemo;
  checks.canConfirmImport = state.screen == tf2::native::UiScreen::ImportReview;
  checks.playing = state.playing;
  checks.reverse = state.reverse;
  checks.muted = state.muted;
  checks.fullscreen = windowFullscreen();
  checks.hudVisible = checks.fullscreen ? g_uiShellOverlayVisible : g_hud.settings().enabled;
  checks.hudPreview = g_hud.settings().preview;
  checks.minimapOpen = minimapOpen;
  checks.outlineEnabled = outlineEnabled;
  checks.paneSplit = paneSplit;
  checks.playerPanelVisible = g_uiShellChrome.playerPanelVisible;
  checks.freeFly = g_cameraDirector.freeFly();
  checks.gameplayFx = gameplayFx;
  checks.projectileTrajectory = projectileTrajectory;
  checks.bulletTracer = bulletTracer;
  checks.cosmetics = cosmetics;
  tf2::native::refreshUiShellMenuShortcuts(g_uiShellChrome.menuBar,
    g_shellCamKeybinds, &g_keybinds);
  tf2::native::syncUiShellMenuChecks(g_uiShellChrome.menuBar, checks);

  RECT client{};
  if (window) GetClientRect(window, &client);
  tf2::native::UiShellStatusFields fields;
  fields.hasDemo = hasDemo || state.screen == tf2::native::UiScreen::Player;
  fields.tick = state.tick;
  fields.totalTicks = state.ticks;
  fields.playing = state.playing;
  fields.reverse = state.reverse;
  fields.speed = state.speed;
  fields.cameraMode = static_cast<int>(g_cameraMode.mode());
  fields.freeFly = g_cameraDirector.freeFly();
  fields.mapName = state.mapName;
  fields.fxEnabled = gameplayFx || projectileTrajectory || bulletTracer || cosmetics;
  tf2::native::updateUiShellStatusBar(g_uiShellChrome, fields,
    static_cast<int>(client.right));
}

void updateUiShellPlayers(const std::vector<tf2::native::EntityState>& states,
    const tf2::native::DemoNetworkSummary& summary, const std::string& mapName,
    std::int32_t tick, double tickRate, std::int32_t activeEntity) {
  if (!uiShellActive()) return;
  static std::int32_t cachedTick = -2;
  static std::size_t cachedStates = static_cast<std::size_t>(-1);
  static const tf2::native::DemoNetworkSummary* cachedSummary = nullptr;
  static std::string cachedMap;
  static double cachedTickRate = -1.0;
  static std::size_t cachedUserInfos = static_cast<std::size_t>(-1);
  static std::size_t cachedGameEvents = static_cast<std::size_t>(-1);
  static std::size_t cachedPackets = static_cast<std::size_t>(-1);
  static std::int32_t cachedLastHistTick = -2;
  static std::vector<tf2::native::UiShellPlayerRow> cachedRows;
  const bool cacheHit = cachedSummary == &summary && cachedTick == tick
      && cachedStates == states.size() && cachedMap == mapName
      && cachedTickRate == tickRate
      && cachedUserInfos == summary.userInfos.size()
      && cachedGameEvents == summary.gameEvents.size()
      && cachedPackets == summary.packetsScanned
      && cachedLastHistTick == summary.entityHistoryLastTick;
  if (!cacheHit) {
    const auto overview = tf2::native::mapOverviewBuildInput(
      states, summary, mapName, 1280, 720, tick, tickRate,
      tf2::native::main_internal::hudRecordingClassification());
    cachedRows = tf2::native::buildUiShellPlayerRows(overview.players);
    cachedSummary = &summary;
    cachedTick = tick;
    cachedStates = states.size();
    cachedMap = mapName;
    cachedTickRate = tickRate;
    cachedUserInfos = summary.userInfos.size();
    cachedGameEvents = summary.gameEvents.size();
    cachedPackets = summary.packetsScanned;
    cachedLastHistTick = summary.entityHistoryLastTick;
  }
  if (tf2::native::updateUiShellPlayerPanel(g_uiShellChrome, cachedRows, activeEntity)) {
    traceFmt("ui: shell player-panel rows=%zu active=%d", cachedRows.size(), activeEntity);
  }
}

std::int32_t uiShellPlayerEntityAtRow(int rowIndex) {
  return tf2::native::uiShellPlayerPanelEntityAtRow(g_uiShellChrome, rowIndex);
}

HWND uiShellPlayerPanelWindow() {
  return g_uiShellChrome.playerPanel;
}

void uiShellSetScanTimelineData(
    const std::vector<tf2::native::DemoFxChargeEdge>& chargeEdges,
    const tf2::native::MatchTimelineReport& timeline,
    std::int32_t totalPlaybackTicks) {
  g_shellChargeEdges = chargeEdges;
  g_shellMatchTimeline = timeline;
  g_shellTotalPlaybackTicks = totalPlaybackTicks;
  g_shellMarkerTable = tf2::native::buildUiShellTimelineMarkers(
    g_shellChargeEdges, g_shellMatchTimeline.serverToEntryOffset,
    g_shellMatchTimeline, g_shellBookmarks, g_shellTotalPlaybackTicks);
  if (g_uiTimeline) InvalidateRect(g_uiTimeline, nullptr, TRUE);
}

void uiShellRefreshTimelineBookmarks(const tf2::native::CameraBookmarkStore* bookmarks) {
  g_shellBookmarks = bookmarks;
  g_shellMarkerTable = tf2::native::buildUiShellTimelineMarkers(
    g_shellChargeEdges, g_shellMatchTimeline.serverToEntryOffset,
    g_shellMatchTimeline, g_shellBookmarks, g_shellTotalPlaybackTicks);
  if (g_uiTimeline) InvalidateRect(g_uiTimeline, nullptr, TRUE);
}

bool uiShellHandleTimelineCustomDraw(LPARAM lParam, LRESULT& result) {
  if (!uiShellActive() || !lParam) return false;
  auto* nm = reinterpret_cast<LPNMCUSTOMDRAW>(lParam);
  if (nm->dwDrawStage == CDDS_PREPAINT) {
    result = CDRF_NOTIFYPOSTPAINT;
    return true;
  }
  if (nm->dwDrawStage == CDDS_POSTPAINT && g_uiTimeline) {
    RECT ctrlRect{};
    RECT chanRect{};
    GetClientRect(g_uiTimeline, &ctrlRect);
    SendMessageW(g_uiTimeline, TBM_GETCHANNELRECT, 0, reinterpret_cast<LPARAM>(&chanRect));
    tf2::native::drawUiShellTimelineMarkers(nm->hdc, ctrlRect, chanRect, g_shellMarkerTable);
    result = CDRF_DODEFAULT;
    return true;
  }
  return false;
}

std::size_t uiShellTimelineUberCount() { return g_shellMarkerTable.uberCount; }
std::size_t uiShellTimelineKillCount() { return g_shellMarkerTable.killCount; }
std::size_t uiShellTimelineBookmarkCount() { return g_shellMarkerTable.bookmarkCount; }

void resetUiShellFullscreenBarFade() {
  g_shellFullscreenLastMoveMs = GetTickCount64();
  g_shellFullscreenMoveInit = true;
}

void notifyUiShellFullscreenMouseMove(int clientX, int clientY) {
  if (!uiShellFullscreenActive()) {
    g_shellFullscreenHoverPinned = false;
    return;
  }
  const bool inBar = g_shellFullscreenBarLayout.valid
    && clientX >= g_shellFullscreenBarLayout.barX
    && clientX < (g_shellFullscreenBarLayout.barX + g_shellFullscreenBarLayout.barW)
    && clientY >= g_shellFullscreenBarLayout.barY
    && clientY < (g_shellFullscreenBarLayout.barY + g_shellFullscreenBarLayout.barH);
  if (!g_shellFullscreenMoveInit || clientX != g_shellFullscreenLastMouseX
      || clientY != g_shellFullscreenLastMouseY || inBar) {
    g_shellFullscreenLastMouseX = clientX;
    g_shellFullscreenLastMouseY = clientY;
    g_shellFullscreenLastMoveMs = GetTickCount64();
    g_shellFullscreenMoveInit = true;
  }
  g_shellFullscreenHoverPinned = inBar;
}

void toggleUiShellOverlayVisible() {
  g_uiShellOverlayVisible = !g_uiShellOverlayVisible;
}

bool uiShellFullscreenActive() {
  return (uiShellActive() || g_d2dShellMode) && windowFullscreen();
}

bool uiShellFullscreenHudVisible() {
  return g_uiShellOverlayVisible;
}

bool uiShellAutoBroadcastEnabled(bool hudBroadcastCli) {
  return hudBroadcastCli;
}

tf2::native::UiShellFullscreenHit hitTestUiShellFullscreen(int clientX, int clientY,
    std::int32_t totalPlaybackTicks) {
  if (!uiShellFullscreenActive() || !uiShellFullscreenHudVisible()) {
    return {};
  }
  const auto hit = tf2::native::hitTestUiShellFullscreenBar(
    g_shellFullscreenBarLayout, clientX, clientY, totalPlaybackTicks);
  return hit.kind != tf2::native::UiShellFullscreenHitKind::None
      && g_shellFullscreenBarAlpha > 0.05f ? hit : tf2::native::UiShellFullscreenHit{};
}

const tf2::native::MatchTimelineReport& uiShellMatchTimeline() {
  return g_shellMatchTimeline;
}

const tf2::native::UiShellTimelineMarkerTable& uiShellTimelineMarkers() {
  return g_shellMarkerTable;
}

std::uint64_t uiShellFullscreenBarIdleMs() {
  if (!g_shellFullscreenMoveInit) {
    g_shellFullscreenLastMoveMs = GetTickCount64();
    g_shellFullscreenMoveInit = true;
  }
  const std::uint64_t now = GetTickCount64();
  return now >= g_shellFullscreenLastMoveMs ? (now - g_shellFullscreenLastMoveMs) : 0;
}

bool uiShellFullscreenBarHoverPinned() {
  return g_shellFullscreenHoverPinned;
}

void uiShellSetFullscreenBarLayout(
    const tf2::native::UiShellFullscreenBarLayout& layout,
    float alpha) {
  g_shellFullscreenBarLayout = layout;
  g_shellFullscreenBarAlpha = alpha;
}
}  // namespace tf2::native::main_internal
