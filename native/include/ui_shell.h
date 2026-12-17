#pragma once

#include "camera_bookmarks.h"
#include "demo_match_timeline.h"
#include "demo_tick_audit.h"
#include "keybinds.h"
#include "map_overview.h"
#include "native_ui.h"
#include "playback_hud.h"

#include <Windows.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tf2::native {

struct ModTextureIndex;
struct KillIconAtlas;

// S2b (2026-12-03 13:55 owner feedback): dark theme for the packaged Win32
// chrome. Values are the ones from the third-revision HTML preview; the owner
// saw the system-default white menu/toolbar/status bar after packaging, so the
// chrome is owner/custom drawn instead of themed by the OS.
// Panel layers: deep #1E1A18, mid #28231F, high #322C28.
inline constexpr COLORREF kUiShellColourPanelDeep = RGB(0x1E, 0x1A, 0x18);
inline constexpr COLORREF kUiShellColourPanelMid = RGB(0x28, 0x23, 0x1F);
inline constexpr COLORREF kUiShellColourPanelHigh = RGB(0x32, 0x2C, 0x28);
// Team, alarm, warning, ok.
inline constexpr COLORREF kUiShellColourRed = RGB(0xB8, 0x38, 0x3B);
inline constexpr COLORREF kUiShellColourBlue = RGB(0x58, 0x85, 0xA2);
inline constexpr COLORREF kUiShellColourAlarm = RGB(0xFF, 0x55, 0x44);
inline constexpr COLORREF kUiShellColourWarning = RGB(0xD9, 0x87, 0x3F);
inline constexpr COLORREF kUiShellColourOk = RGB(0x8F, 0xC2, 0x5B);
// Warm text layers derived from the preview's cream-on-brown hierarchy.
inline constexpr COLORREF kUiShellColourText = RGB(0xED, 0xE6, 0xDD);
inline constexpr COLORREF kUiShellColourTextMuted = RGB(0x9C, 0x90, 0x86);
inline constexpr COLORREF kUiShellColourDisabled = RGB(0x5C, 0x55, 0x50);
inline constexpr COLORREF kUiShellColourHover = RGB(0x3A, 0x32, 0x2D);
inline constexpr COLORREF kUiShellColourSeam = RGB(0x4A, 0x40, 0x3A);

// RED team (2) / BLU team (3) colour for team-tinted chrome elements; neutral
// text colour otherwise. Shared by the timeline markers, the fullscreen
// overlay and the gate probe so one map governs every team colour.
COLORREF uiShellTeamColour(std::int32_t team);

// S2b probe accessor: owner-drawn menu items keep their label in the item data
// (MF_OWNERDRAW cannot also carry MF_STRING), so GetMenuItemInfo(MIIM_STRING)
// no longer sees it. Returns the label including the "\t<shortcut>" suffix.
std::wstring uiShellMenuItemLabel(HMENU menuBar, UINT id);

// S2 (docs/UI-SHELL-DESIGN-2026-11-22.md): standard Windows chrome (--ui-shell on).
// Control & menu command IDs occupy 4201..4259 so they never collide with legacy
// controls (4101..4141), logs panel (4301..4306) or settings panel (4401..4409).
inline constexpr int kUiShellToolbar = 4201;
inline constexpr int kUiShellStatusBar = 4202;
inline constexpr int kUiShellPlayerPanel = 4203;

inline constexpr int kMenuFileOpen = 4210;
inline constexpr int kMenuFileConfirm = 4211;
inline constexpr int kMenuFileExit = 4212;

inline constexpr int kMenuPlayPause = 4215;
inline constexpr int kMenuPlayStop = 4216;
inline constexpr int kMenuPlayStepBack = 4217;
inline constexpr int kMenuPlayStepForward = 4218;
inline constexpr int kMenuPlaySecBack = 4219;
inline constexpr int kMenuPlaySecForward = 4220;
inline constexpr int kMenuPlayJumpStart = 4221;
inline constexpr int kMenuPlayJumpEnd = 4222;
inline constexpr int kMenuPlayReverse = 4223;
inline constexpr int kMenuPlaySlower = 4224;
inline constexpr int kMenuPlayFaster = 4225;
inline constexpr int kMenuPlayVolumeDown = 4226;
inline constexpr int kMenuPlayVolUp = 4227;
inline constexpr int kMenuPlayMute = 4228;

inline constexpr int kMenuViewFullscreen = 4230;
inline constexpr int kMenuViewHudToggle = 4231;
inline constexpr int kMenuViewHudPreview = 4232;
inline constexpr int kMenuViewHudReset = 4233;
inline constexpr int kMenuViewMinimap = 4234;
inline constexpr int kMenuViewOutline = 4235;
inline constexpr int kMenuViewPaneSplit = 4236;
inline constexpr int kMenuViewPlayerPanel = 4237;

inline constexpr int kMenuCamModeCycle = 4240;
inline constexpr int kMenuCamFreeFly = 4241;
inline constexpr int kMenuCamResetToPlayer = 4242;
inline constexpr int kMenuCamResetView = 4243;
inline constexpr int kMenuCamBookmarkSave = 4244;
inline constexpr int kMenuCamBookmarkDelete = 4245;

inline constexpr int kMenuFxGameplay = 4248;
inline constexpr int kMenuFxProjectile = 4249;
inline constexpr int kMenuFxBulletTracer = 4250;
inline constexpr int kMenuFxCosmetics = 4251;

inline constexpr int kMenuToolsSettings = 4253;
inline constexpr int kMenuToolsHudImport = 4254;
inline constexpr int kMenuToolsHudReset = 4255;
inline constexpr int kMenuToolsKeybindReset = 4256;

inline constexpr int kMenuHelpShortcuts = 4258;

struct UiShellMenuChecks {
  bool hasDemo = false;
  bool canConfirmImport = false;
  bool playing = false;
  bool reverse = false;
  bool muted = false;
  bool fullscreen = false;
  bool hudVisible = true;
  bool hudPreview = false;
  bool minimapOpen = false;
  bool outlineEnabled = false;
  bool paneSplit = false;
  bool playerPanelVisible = false;
  bool freeFly = false;
  bool gameplayFx = false;
  bool projectileTrajectory = false;
  bool bulletTracer = true;
  bool cosmetics = true;
};

struct UiShellStatusFields {
  bool hasDemo = false;
  std::int32_t tick = 0;
  std::int32_t totalTicks = 0;
  bool playing = false;
  bool reverse = false;
  double speed = 1.0;
  int cameraMode = 0;  // matches CameraMode::FirstPerson..FreeLook
  bool freeFly = false;
  std::string mapName;
  bool fxEnabled = false;
};

struct UiShellPlayerRow {
  std::int32_t entity = -1;
  std::int32_t team = 0;  // 2 RED, 3 BLU
  std::int32_t cls = 0;   // 1..9 TF_CLASS_*
  std::int32_t health = 0;
  std::int32_t maxHealth = 0;
  bool alive = true;
  std::string name;
};

struct UiShellChrome {
  HMENU menuBar = nullptr;
  HWND toolbar = nullptr;
  HWND statusBar = nullptr;
  HWND playerPanel = nullptr;
  bool active = false;
  bool playerPanelVisible = true;
  std::uint64_t playerPanelSignature = 0;
  bool playerPanelPopulated = false;
};

// Builds the 7-menu Windows menu bar using localized labels from ui_strings and
// live hotkey text read from `keybinds` / `secondaryKeybinds` (either may be null).
HMENU createUiShellMenuBar(const KeyBindTable* keybinds,
    const KeyBindTable* secondaryKeybinds = nullptr);

// Updates checkmarks and enabled state on an existing shell menu bar.
void syncUiShellMenuChecks(HMENU menuBar, const UiShellMenuChecks& checks);

// Rebuilds localized menu item labels + hotkeys in-place (for live rebinds).
void refreshUiShellMenuShortcuts(HMENU menuBar, const KeyBindTable* keybinds,
    const KeyBindTable* secondaryKeybinds = nullptr);

// Creates the TOOLBARWINDOW32 toolbar and STATUSBAR_CLASSW status bar under
// `window`, attaches `menuBar` when `!fullscreen`, and lays out child chrome.
bool createUiShellChrome(HWND window, HINSTANCE instance, const KeyBindTable* keybinds,
    const KeyBindTable* secondaryKeybinds, UiShellChrome& chrome, bool fullscreen);

// Releases GDI/USER resources owned by `chrome` (detaches menu, destroys bars).
void destroyUiShellChrome(HWND window, UiShellChrome& chrome);

// Applies `plan` and visibility (`!fullscreen`) to `chrome` and attaches/detaches
// the menu bar so fullscreen mode hides every Win32 child control and menu.
void layoutUiShellChrome(HWND window, UiShellChrome& chrome, const UiShellLayoutPlan& plan);

// Updates the 6 status-bar sections from `fields`.
void updateUiShellStatusBar(const UiShellChrome& chrome, const UiShellStatusFields& fields,
    int statusBarWidth);

// S3: builds ordered RED/BLU roster rows from OverviewPlayer input and updates
// the right-hand WC_LISTVIEWW player panel when rows/selection change.
std::vector<UiShellPlayerRow> buildUiShellPlayerRows(const std::vector<OverviewPlayer>& players);
bool updateUiShellPlayerPanel(UiShellChrome& chrome, const std::vector<UiShellPlayerRow>& rows,
    std::int32_t activeEntity);
std::int32_t uiShellPlayerPanelEntityAtRow(const UiShellChrome& chrome, int rowIndex);

// S4 (docs/UI-SHELL-DESIGN-2026-11-22.md): timeline scrub bar marks built once
// at scan time from Uber charge edges, player_death kills, and bookmarks.
enum class UiShellTimelineMarkKind { Uber = 0, Kill, Bookmark };

struct UiShellTimelineMark {
  UiShellTimelineMarkKind kind = UiShellTimelineMarkKind::Kill;
  std::int32_t playbackTick = 0;
  std::int32_t team = -1;  // 2 RED, 3 BLU, -1 neutral/unknown
  bool uberOn = true;
};

struct UiShellTimelineMarkerTable {
  std::vector<UiShellTimelineMark> marks;
  std::size_t uberCount = 0;
  std::size_t killCount = 0;
  std::size_t bookmarkCount = 0;
  std::int32_t totalPlaybackTicks = 0;
};

UiShellTimelineMarkerTable buildUiShellTimelineMarkers(
    const std::vector<DemoFxChargeEdge>& chargeEdges,
    std::int32_t serverToEntryOffset,
    const MatchTimelineReport& timeline,
    const CameraBookmarkStore* bookmarks,
    std::int32_t totalPlaybackTicks);

int computeUiShellMarkerX(std::int32_t playbackTick, std::int32_t totalPlaybackTicks,
    int channelLeft, int channelRight);

void drawUiShellTimelineMarkers(HDC hdc, const RECT& controlRect, const RECT& channelRect,
    const UiShellTimelineMarkerTable& table);

// S5 (docs/UI-SHELL-DESIGN-2026-11-22.md section 3): fullscreen D3D overlay +
// auto-fading bottom playback bar (--ui-shell on & fullscreen).
enum class UiShellOverlayFont { UiSemiBold = 0, UiBold = 1, Bitmap8 = 2 };
enum class UiShellOverlayAlign { Left = 0, Center = 1, Right = 2 };

struct UiShellOverlayShape {
  bool isText = false;
  bool isImage = false;
  bool isCircle = false;
  float uv[4] = {0.0f, 0.0f, 1.0f, 1.0f};
  float x = 0.0f;
  float y = 0.0f;
  float w = 0.0f;
  float h = 0.0f;
  float colour[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  bool filled = true;
  std::string text;
  UiShellOverlayFont font = UiShellOverlayFont::UiSemiBold;
  float pixelSize = 14.0f;
  UiShellOverlayAlign align = UiShellOverlayAlign::Left;
  float maxWidth = 0.0f;
};

struct UiShellKillfeedEntry {
  std::int32_t playbackTick = 0;
  std::int32_t attackerTeam = -1;
  std::int32_t victimTeam = -1;
  std::string attackerName;
  std::string victimName;
  std::string weapon;
  float ageSeconds = 0.0f;
  float alpha = 1.0f;
  // T7.2 / T7.3 fields.
  std::string iconKey;
  bool highlighted = false;
  bool crit = false;
  bool miniCrit = false;
  bool isObject = false;
  std::int32_t objectType = -1;
  std::int32_t attackerEntity = -1;
  std::int32_t victimEntity = -1;
  std::int32_t assisterTeam = -1;
  std::string assisterName;
  std::string weaponRaw;
  std::int32_t customKill = 0;
};

enum class UiShellFullscreenHitKind {
  None = 0,
  PlayPause,
  StepBack,
  StepForward,
  Slower,
  Faster,
  ExitFullscreen,
};

struct UiShellFullscreenBarButton {
  UiShellFullscreenHitKind kind = UiShellFullscreenHitKind::None;
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  std::string label;
};

struct UiShellFullscreenBarLayout {
  bool valid = false;
  int barX = 0;
  int barY = 0;
  int barW = 0;
  int barH = 0;
  std::vector<UiShellFullscreenBarButton> buttons;
};

struct UiShellFullscreenHit {
  UiShellFullscreenHitKind kind = UiShellFullscreenHitKind::None;
  std::int32_t scrubTick = -1;
};

struct UiShellControlPoint {
  int team = 0;
  bool locked = false;
  int cappingTeam = 0;
  float progress = 0.0f;
};

struct UiShellPayloadCheckpoint {
  float pathDistance = 0.0f;
  int ownerTeam = 0;
  bool blocked = false;
};

struct UiShellPayloadCart {
  bool valid = false;
  int team = 3;  // 3 BLU, 2 RED
  float progress = 0.0f;
  int speedLevel = 0;
  int numCappers = 0;
  double recedeSeconds = 0.0;
  bool blocked = false;
  std::vector<UiShellPayloadCheckpoint> checkpoints;
};

struct UiShellFullscreenOverlayInput {
  int clientW = 1280;
  int clientH = 720;
  bool hudVisible = true;
  bool broadcastActive = false;
  std::int32_t playbackTick = 0;
  std::int32_t totalPlaybackTicks = 0;
  double tickRate = 66.6667;
  bool playing = false;
  double speed = 1.0;
  std::uint64_t barIdleMs = 0;
  bool barPinnedVisible = false;
  bool redScoreKnown = false;
  int redScore = 0;
  bool bluScoreKnown = false;
  int bluScore = 0;
  std::string redTeamName;
  std::string bluTeamName;
  bool roundClockKnown = false;
  double roundClockSeconds = 0.0;
  bool roundTimerPaused = false;
  std::string gameMode;
  bool redKothClockKnown = false;
  double redKothClockSeconds = 0.0;
  bool redKothClockPaused = false;
  bool bluKothClockKnown = false;
  double bluKothClockSeconds = 0.0;
  bool bluKothClockPaused = false;
  std::optional<bool> redReady;
  std::optional<bool> bluReady;
  std::vector<UiShellControlPoint> controlPoints;
  std::vector<UiShellPayloadCart> payloadCarts;
  const MatchTimelineReport* timeline = nullptr;
  const UiShellTimelineMarkerTable* markers = nullptr;
  std::string killCountLabel;
  // T7.3 / T7.4 killfeed context.
  std::int32_t observedEntity = -1;
  std::int32_t recorderEntity = -1;
  const ModTextureIndex* modTextures = nullptr;
  const KillIconAtlas* killIconAtlas = nullptr;
  float killfeedAvoidLeft = 0.0f;
};

struct UiShellKillfeedHitRect {
  float left = 0.0f;
  float top = 0.0f;
  float right = 0.0f;
  float bottom = 0.0f;
  std::int32_t attackerEntity = -1;
  std::int32_t victimEntity = -1;
};

struct UiShellFullscreenOverlayDraw {
  std::vector<UiShellOverlayShape> shapes;
  UiShellFullscreenBarLayout barLayout;
  float barAlpha = 0.0f;
  std::size_t killfeedCount = 0;
  std::vector<UiShellKillfeedHitRect> killfeedHits;
};

float computeUiShellBarAlpha(std::uint64_t idleMs, bool paused, bool pinnedVisible);

std::vector<UiShellKillfeedEntry> buildUiShellKillfeedRows(
    const MatchTimelineReport& timeline,
    std::int32_t playbackTick,
    double tickRate,
    std::int32_t observedEntity = -1,
    std::int32_t recorderEntity = -1,
    const ModTextureIndex* modTextures = nullptr);

struct UiShellKillfeedLayout {
  float anchorRight = 0.0f;
  float startY = 0.0f;
  float minLeft = 0.0f;
  float avoidLeft = 0.0f;
  float scale = 1.0f;
};

void appendUiShellKillfeedShapes(
    std::vector<UiShellOverlayShape>& out,
    const std::vector<UiShellKillfeedEntry>& rows,
    const UiShellKillfeedLayout& layout,
    const KillIconAtlas* atlas = nullptr,
    std::vector<UiShellKillfeedHitRect>* hitRectsOut = nullptr);

UiShellFullscreenBarLayout layoutUiShellFullscreenBar(int clientW, int clientH);

void appendUiShellFullscreenVitals(std::vector<UiShellOverlayShape>& shapes,
    const UiShellFullscreenBarLayout& bar, const PlaybackHudState& vitals,
    const std::string& name, const std::string& details);

UiShellFullscreenHit hitTestUiShellFullscreenBar(
    const UiShellFullscreenBarLayout& layout,
    int x,
    int y,
    std::int32_t totalPlaybackTicks);

void appendUiShellPlayerVitals(std::vector<UiShellOverlayShape>& shapes,
    const RECT& viewport, const PlaybackHudState& vitals, const std::string& observedName,
    bool showNumbers = true, bool thirdPerson = false);

void appendUiShellControlPoints(std::vector<UiShellOverlayShape>& shapes,
    const std::vector<UiShellControlPoint>& points, int width, int height, float bottom);

void appendUiShellPayloadTrack(std::vector<UiShellOverlayShape>& shapes,
    const std::vector<UiShellPayloadCart>& carts, int width, int height, float bottom);

UiShellFullscreenOverlayDraw composeUiShellFullscreenOverlay(
    const UiShellFullscreenOverlayInput& input);

}  // namespace tf2::native
