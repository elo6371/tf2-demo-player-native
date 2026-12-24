#pragma once
// Owner ruling 2026-12-03 (task list item 16, plan B): the Direct2D self-drawn
// shell. Step 2 is the infrastructure plus the 940x640 startup window from
// docs/design-previews/09-1. Step 4 is the workspace: the five tracks over the
// playback surface (docs/design-previews/09-3), the player panel, and the
// per-anomaly review banner, all painted from the same pure composers the HUD
// path already uses so the two shells cannot disagree about what a tick means.
//
// This header carries two layers:
//
//   * Pure values and arithmetic -- palette, layout, recent-list model, mode
//     gating, hit testing, status text. No D2D/D3D type appears here, so
//     d2d_shell_probe --self-test can assert them at 96/144/192 DPI on a machine
//     with no device.
//   * D2dShellRuntime -- the device-bound part. Implemented behind a PIMPL so a
//     translation unit that only wants the pure functions does not have to see
//     d2d1.h. It binds D2D to the renderer's existing D3D11 device and DXGI swap
//     chain; it never creates a second device or a second window.
//
// Fonts: the user's TF2 install is read at run time (tf/resource/tf2build.ttf
// and tf2secondary.ttf) and built into a private DirectWrite font collection.
// Nothing is bundled or redistributed. Bahnschrift / Segoe UI are the fallbacks.

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "native_ui.h"
#include "ui_theme.h"
// The workspace draws the timeline strip, the review banner and the player
// panel. Those composers are pure (no D3D, no window, no renderer) and already
// shared with the HUD path, so the shell reads them rather than keeping a second
// copy of the geometry that a click would then disagree with.
#include "timeline_hud.h"

struct ID3D11Device;
struct ID3D11DeviceContext;
struct IDXGISwapChain;

namespace tf2::native {

// ---------------------------------------------------------------------------
// Mode gating (owner ruling 2026-12-04: D2D is the DEFAULT shell; the Win32
// shell stays reachable with --ui-shell-legacy, and --ui-shell-d2d on|off still
// names either side explicitly).
// ---------------------------------------------------------------------------
enum class ShellMode { LegacyWin32 = 0, D2D = 1 };

struct ShellModeRequest {
  // Tri-state on purpose. "--ui-shell-d2d on/off" was the shipped spelling and
  // has to keep meaning what it says; what changed is only what "said nothing"
  // resolves to, and a bool default cannot tell "off" from "absent".
  enum class D2dAsk { Unstated = 0, On, Off };
  D2dAsk d2d = D2dAsk::Unstated;
  bool legacyOn = false;
  bool hiddenWindow = false;   // --hidden-window: scripted capture path
  bool capturePath = false;    // any --capture-* switch
};

struct ShellModeDecision {
  ShellMode mode = ShellMode::D2D;
  bool valid = true;
  // Stable names gates can parse: "default", "d2d", "d2d-default", "legacy",
  // "scripted", "conflict".
  const char* reason = "d2d-default";
};

// A scripted run (hidden window or any capture switch) never enters D2D, because
// those paths are the byte-pinned ones. Asking for both D2D and legacy is a
// refusal, not a precedence rule. --ui-shell-d2d off is honoured: it is the only
// way left to ask for the Win32 shell without also naming --ui-shell-legacy.
ShellModeDecision resolveShellMode(const ShellModeRequest& request);
const char* shellModeName(ShellMode mode);

// ---------------------------------------------------------------------------
// Palette -- the preview's values, which the owner asked to match exactly
// (docs/reports/D2D-UI-INFRASTRUCTURE-DESIGN-2026-12-03.md section 4).
// ---------------------------------------------------------------------------
enum class UiPalette {
  Background = 0,  // #2B2725
  Panel,           // #36302C
  Highlight,       // #463E38
  Text,            // #EBE2CA
  Red,             // #BD3B3B
  Blu,             // #5B7A8C
  Accent,          // #CF6A32
  Bad,             // #FF4B3E
  Muted,           // #8F8576 (preview ink ramp, not one of the eight decisions)
  Line,            // #5A5048 (preview hairline)
  StatsPaper, StatsStripe, StatsInk, StatsRule, StatsBlu, StatsRed, StatsWhite,
  Count
};

struct UiColor {
  float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
  // 0xRRGGBB, so a reading can be compared with the design's hex.
  std::uint32_t rgb() const;
};

UiColor uiPaletteColor(UiPalette token);
std::uint32_t uiPaletteRgb(UiPalette token);

// ---------------------------------------------------------------------------
// Layout -- 940x640 logical (DIPs). computeStartupLayout scales every rectangle
// by dpiScale (96 -> 1.0, 144 -> 1.5, 192 -> 2.0) and returns physical pixels,
// which is what D2D draws because the context is left at 96 DPI.
// ---------------------------------------------------------------------------
struct UiRectF {
  float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
  float right() const { return x + w; }
  float bottom() const { return y + h; }
  bool valid() const { return w > 0.0f && h > 0.0f; }
  bool contains(float px, float py) const {
    return px >= x && py >= y && px < right() && py < bottom();
  }
  bool inside(const UiRectF& outer) const {
    return x >= outer.x - 0.01f && y >= outer.y - 0.01f
      && right() <= outer.right() + 0.01f && bottom() <= outer.bottom() + 0.01f;
  }
};

// Step 4: the workspace chrome. Sizes are in DIPs and multiply by the client's
// DPI scale, like every other rect here.
inline constexpr float kTimelineReviewBarGap = 4.0f;
inline constexpr float kWorkspacePlayerPanelWidth = 260.0f;
// Task A (owner 2026-12-07): the player column can be dragged wider by its left
// edge. The width lives in DIPs and is clamped between these floors so the
// picture never vanishes: 200 DIP still shows a player row, and the viewport
// keeps at least 320 DIP even on a narrow client. The old 0.35*width cap made
// the panel 329 px on a 940 px client, so dragging right had no room at all.
inline constexpr float kWorkspacePlayerPanelMinWidth = 200.0f;
inline constexpr float kWorkspaceViewportMinWidth = 320.0f;
inline constexpr float kWorkspacePlayerPanelMaxHeight = 420.0f;
// Task 7 (owner 2026-12-07): the player column carries the playback-speed row
// directly under its heading, so the list starts below it. 54 DIP clears the
// heading (which ends at y+24) and the 20 DIP row at y+26, and still leaves the
// strip of rows the compact 640 client had before.
inline constexpr float kWorkspacePlayerListTop = 30.0f;
inline constexpr float kWorkspacePlayerRowHeight = 22.0f;
inline constexpr float kWorkspaceSpeedButtonWidth = 34.0f;
inline constexpr float kWorkspaceSpeedReadoutWidth = 52.0f;
inline constexpr float kWorkspaceSpeedGap = 6.0f;
// Step 5 (owner 2026-12-04): the top bar carries one button, "back to the
// launcher". Opening a recording now lands in the workspace, so the way back has
// to be a thing on the picture and not only a key the user has to be told about.
inline constexpr float kWorkspaceReturnButtonWidth = 96.0f;
inline constexpr float kWorkspaceReturnButtonGap = 12.0f;

constexpr float kStartupDesignWidth = 940.0f;
constexpr float kStartupDesignHeight = 640.0f;
constexpr std::size_t kStartupMaxRecent = 8;

struct StartupLayout {
  bool valid = false;
  float scale = 1.0f;
  UiRectF background;
  UiRectF brand;
  UiRectF tagline;
  UiRectF themeButton;
  UiRectF languageButton;
  UiRectF dropZone;
  UiRectF dropText;
  UiRectF openButton;
  UiRectF batchScanButton;
  UiRectF recentLabel;
  UiRectF libraryModeToggle;
  UiRectF recentStatusFilter;
  UiRectF recentMapFilter;
  UiRectF librarySearchBox;
  UiRectF libraryTypeFilter;
  UiRectF libraryRecorderFilter;
  UiRectF libraryDateFilter;
  UiRectF recentList;
  UiRectF footer;
  UiRectF cacheClearButton;
  UiRectF leftColumn;
  UiRectF rightColumn;
  UiRectF selectedTitle;
  UiRectF statusPanel;
  UiRectF progressBar;
  UiRectF analyzeDemoButton;
  UiRectF playDemoButton;
  UiRectF analyzeMatchButton;
  UiRectF anomalyPanel;
  // D2D step 3: the anomaly panel's own rows -- title, count summary, the four
  // filter chips (All/Stutter/Teleport/Turn, in AnomalyFilter order), the
  // integrity line and the scrolling list below it.
  UiRectF anomalyTitle;
  UiRectF anomalySummary;
  UiRectF anomalyFilters[4];
  UiRectF anomalyIntegrity;
  UiRectF anomalyList;
  std::vector<UiRectF> recentRows;
  // Task B: the launcher's "data / F8" control and the overlay it opens. The
  // overlay borrows the free area under the status card, above the progress bar.
  UiRectF matchStatsButton;
  UiRectF matchStatsPanel;
};

// recentCount is clamped to kStartupMaxRecent; the returned recentRows has one
// slot per row that has a model entry, so hit testing and drawing share it.
StartupLayout computeStartupLayout(unsigned clientWidth, unsigned clientHeight,
  float dpiScale, std::size_t recentCount);

// ---------------------------------------------------------------------------
// Recent-demos model -- ui.ini recentDemo0..7 through NativeUiController.
// ---------------------------------------------------------------------------
struct StartupRecentRow {
  int sourceIndex = -1;   // original index in snapshot.recentDemos
  std::filesystem::path path;
  std::wstring name;      // file name
  std::wstring detail;    // containing directory (or "-")
  std::wstring mapName;   // HL2DEMO header map name (empty if unknown)
  bool exists = false;
  bool analyzed = false;  // true if .analysis disk cache exists or analyzed in session
  std::wstring status;    // "已分析" / "未分析"
};

std::vector<StartupRecentRow> buildStartupRecentRows(
  const std::vector<std::filesystem::path>& paths,
  std::size_t maxRows = kStartupMaxRecent);

struct StartupStatus {
  std::wstring phase;      // one line, e.g. "正在分析 / Analysing"
  std::wstring detail;     // the phase's own reading
  std::wstring integrity;  // the integrity line (placeholder until step 3)
  std::wstring error;      // non-empty on UiScreen::Error / ImportStatus::Failed
  float progress = 0.0f;   // 0..1
  bool active = false;
  bool complete = false;
};

StartupStatus buildStartupStatus(const UiSnapshot& snapshot);

// D2D step 3: the one integrity/summary line above the anomaly list, built
// only from the product's report projection (UiSnapshot::integrity). No value
// is recomputed here; "unknown" is a named absence, never a zero pretending to
// be a measurement.
std::wstring buildIntegrityLine(const UiSnapshot& snapshot);

struct StartupView {
  bool canAnalyzeDemo = false;
  bool canPlayDemo = false;
  bool analyzeMatch = false;
  std::wstring brand;
  std::wstring tagline;
  std::vector<StartupRecentRow> recent;
  int selectedRecent = -1;
  bool recentOnlyAnalyzed = false;
  std::wstring recentMapFilter;
  std::size_t totalRecentCount = 0;
  std::size_t analyzedRecentCount = 0;
  std::size_t recentFilteredCount = 0;
  std::size_t recentScrollOffset = 0;
  std::uint64_t demoCacheBytes = 0;
  std::size_t demoCacheFiles = 0;
  std::wstring selectedTitle;
  std::wstring mapLine;
  std::wstring typeLine;
  std::wstring lengthLine;
  std::wstring pathLine;
  StartupStatus status;
  bool hasAnalysis = false;
  std::size_t stalls = 0;
  std::size_t teleports = 0;
  std::size_t sharpTurns = 0;
  std::wstring anomalySummary;
  std::wstring tfRootLine;
  bool tfRootAvailable = false;
};

// buildStartupView consumes the snapshot the controller already publishes: no
// second copy of recentDemos, screen or motion analysis.
StartupView buildStartupView(const UiSnapshot& snapshot, int selectedRecent,
  bool onlyAnalyzed = false, const std::wstring& mapFilter = {}, int recentScroll = 0);

// ---------------------------------------------------------------------------
// D2D step 3: the anomaly list model.
//
// The list is a projection of three things the product already measured:
//   * UiResultRow, built once by buildResultRows (sorted by start tick; the
//     index is the click payload the existing activateResultRow answers with);
//   * the player-name table, joined by entity index (a stall has entity = -1,
//     so it stays nameless by construction, not by a failed lookup);
//   * the filter choice, which is a view over the same rows and never a second
//     scan.
// No color outside UiPalette is introduced; anomalyKindPalette returns one of
// the preview tokens the palette check already asserts.
// ---------------------------------------------------------------------------
enum class AnomalyFilter { All = 0, Stutter, Teleport, Turn, Count };

const char* anomalyFilterKey(AnomalyFilter filter);   // "all"/"stutter"/"teleport"/"turn"
std::wstring anomalyFilterLabel(AnomalyFilter filter);  // 全部/卡顿/瞬移/急转
bool anomalyFilterMatches(AnomalyFilter filter, int kind);

std::wstring anomalyKindLabel(int kind);   // 卡顿/瞬移/急转/未知
UiPalette anomalyKindPalette(int kind);    // Bad / Accent / Text

enum class AnomalySeverityFilter { All = 0, HighOnly = 1, MediumAndHigh = 2 };

struct AnomalyRowView {
  int sourceIndex = -1;          // index into the UiResultRow list (click payload)
  int kind = 0;
  int severity = 0;              // 0=Low, 1=Medium, 2=High
  int confidence = 0;            // 0..100
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  std::int32_t durationTicks = 0;
  std::int32_t seekTick = 0;
  std::int32_t entity = -1;
  double startSeconds = 0.0;
  double durationSeconds = 0.0;
  std::wstring type;    // 卡顿/瞬移/急转/Silent Aim/...
  std::wstring player;  // name, or "—" when the row has no entity / no name
  std::wstring tag;     // human-readable context tag
};

std::vector<AnomalyRowView> buildAnomalyRows(const std::vector<UiResultRow>& rows,
    const std::vector<UiPlayerName>& names, AnomalyFilter filter = AnomalyFilter::All);
std::vector<AnomalyRowView> buildAnomalyRowsForReview(const std::vector<UiResultRow>& rows,
    const std::vector<UiPlayerName>& names, AnomalyFilter filter = AnomalyFilter::All,
    AnomalySeverityFilter severityFilter = AnomalySeverityFilter::All,
    std::int32_t playerEntityFilter = -1, bool hideLowByDefault = true);
std::vector<AnomalyRowView> filterAnomalyRows(const std::vector<AnomalyRowView>& rows,
    AnomalyFilter filter);

// "m:ss" for a start position; "—" for a non-positive time. Duration is
// rendered with one decimal and an "s" suffix ("0.6s").
std::wstring formatAnomalyRowTime(double seconds);
std::wstring formatAnomalyRowDuration(double seconds);

// The viewport of a scrolling list inside StartupLayout::anomalyList. visibleRows
// is how many whole rows fit; maxScroll is rowCount - visibleRows (0 when the
// list fits); scrollRows is the clamped input. Every returned rect is inside
// anomalyList, so drawing and hit testing share one arithmetic.
struct AnomalyListLayout {
  bool valid = false;
  std::size_t visibleRows = 0;
  std::size_t maxScroll = 0;
  int scrollRows = 0;
  std::vector<UiRectF> rows;
};

AnomalyListLayout computeAnomalyListLayout(const StartupLayout& layout,
    std::size_t rowCount, int scrollRows);

struct AnomalyPanelHit {
  enum class Kind { None = 0, FilterChip, Row };
  Kind kind = Kind::None;
  AnomalyFilter filter = AnomalyFilter::All;
  int row = -1;  // index into the filtered row vector, not the source list
};

// `rows` is the already-filtered vector. A row hit reports its position in that
// vector; the caller resolves the click payload through rows[row].sourceIndex.
AnomalyPanelHit hitTestAnomalyPanel(const StartupLayout& layout,
    const std::vector<AnomalyRowView>& rows, int scrollRows, float x, float y);

// ---------------------------------------------------------------------------
// D2D step 3: startup <-> workspace.
//
// The shell state is deliberately separate from UiScreen: the controller can be
// in Player while the startup panel still owns the picture (a demo opened with
// --demo must be reviewable before a row is clicked), and Esc from the workspace
// returns to the panel without touching the controller's session.
// ---------------------------------------------------------------------------
enum class ShellStage { Startup = 0, Workspace };
enum class ShellEvent { OpenDemo = 0, ActivateRow, Escape, SessionOpen, ReturnToStartup, Count };

ShellStage nextShellStage(ShellStage stage, ShellEvent event);
const char* shellStageName(ShellStage stage);

struct WorkspaceLayout {
  bool valid = false;
  float scale = 1.0f;
  UiRectF client;
  UiRectF topBar;
  UiRectF title;
  UiRectF status;
  UiRectF hint;
  // Step 4: the picture under the bar. The player column is on the right, the
  // review banner and the five-track strip share the band left of it. Each of
  // the three is invalid when the client is too short to hold it, and the
  // painter then leaves that part out instead of drawing a sliver: a strip with
  // no room for a tick axis is worse than no strip.
  UiRectF viewport;
  UiRectF playerPanel;
  UiRectF anomalyPanel;
  UiRectF anomalyTabButton;
  UiRectF highlightTabButton;
  UiRectF anomalyList;
  UiRectF reviewButton;
  UiRectF transport;
  UiRectF playButton;
  UiRectF tickButtons[2]{};
  UiRectF broadcastButton;
  UiRectF transportTime;
  UiRectF mapButton;
  UiRectF splitButton;
  UiRectF themeButton;
  UiRectF workspaceSettingsButton;
  UiRectF launcherButton;
  UiRectF matchStatsButton;
  // Task 7: the playback-speed row in the player column -- slower / readout /
  // faster, left to right, so the number sits between the two buttons that move
  // it. All three are invalid when the panel is too short to hold the row.
  UiRectF speedSlowerButton;
  UiRectF speedReadout;
  UiRectF speedFasterButton;
  UiRectF speedPresetButtons[5]{};
  UiRectF timelineDisplayButton;
  UiRectF volumeSlider;
  UiRectF volumeButtons[3]{};
  UiRectF cameraButtons[3]{};
  UiRectF outlineButton;
  UiRectF damageModeButton;
  UiRectF reviewBar;
  UiRectF strip;
  UiRectF overview;
  UiRectF zoomPresets[5]{};
  UiRectF timelineMode;
  UiRectF returnToPlayhead;
  UiRectF transportTick;
  // The launcher button, at the right end of the bar. It is the last rect the
  // title/status/hint row is measured against, so it stays valid wherever the
  // other three are, and it never overlaps them.
  UiRectF returnButton;
};

// The workspace frame: one top bar over the existing D3D playback surface, the
// player column on the right, and (when the client is tall enough) the review
// banner over the five tracks at the bottom. Every rect is inside the client.
// playerPanelWidth is the live DIP width owned by D2dShellRuntime (the player
// column splitter); it is clamped so the viewport keeps kWorkspaceViewportMinWidth
// and the panel keeps kWorkspacePlayerPanelMinWidth. Callers that never drag
// pass nothing and get the historical default.
WorkspaceLayout computeWorkspaceLayout(unsigned clientWidth, unsigned clientHeight,
    float dpiScale, bool analysisVisible = true,
    float playerPanelWidth = kWorkspacePlayerPanelWidth, bool resultsOpen = false);

// ---------------------------------------------------------------------------
// Step 4: the workspace data, and the geometry composed from it.
//
// The split mirrors the HUD path: the product hands over the reports it already
// built (the match timeline, the anomaly list, the review machine view, the
// player table) and the shell turns them into rectangles. Every composer used
// here is the one the HUD path uses, so a click and a red block cannot disagree
// about which tick they are on.
// ---------------------------------------------------------------------------
struct D2dPlayerRow {
  std::int32_t entity = -1;
  std::int32_t team = 0;  // the demo own numbering: 2 RED, 3 BLU, else unknown
  std::int32_t cls = 0;   // 1..9, the demo's class index
  std::int32_t health = 0;
  std::int32_t maxHealth = 0;
  bool alive = true;
  std::string name;
  std::int32_t userId = 0;
  bool inPvs = true;
  bool uberKnown = false;
  std::int32_t uberPercent = 0;
  bool uberActive = false;
  int medigunKind = 0;  // 0=Uber, 1=Kritz, 2=Quick-Fix, 3=Vaccinator
};

struct D2dWorkspaceInput {
  std::string broadcaster;
  bool broadcastEnabled = false;
  bool mapOpen = false;
  bool splitEnabled = false;
  bool splitPopout = false;
  float splitFraction = 0.5f;
  // An analyzed report adds rounds and events to the playback axis.
  const MatchTimelineReport* timeline = nullptr;
  std::vector<TimelineHudAnomaly> anomalies;
  const std::vector<TimelineHudAnomaly>* anomaliesPtr = nullptr;  // zero-copy live anomalies from product
  TimelineHudFocus focus;
  TimelineHudView view;  // fallback value copy for standalone callers/probes
  const TimelineHudView* viewPtr = nullptr;  // zero-copy live view from product
  std::uint64_t viewSeq = 0;
  int focusedAnomalyIndex = -1;
  bool skipTurnPeaks = false;
  TimelineReviewView review;
  std::vector<D2dPlayerRow> players;
  // Playback ticks, not server ticks: the strip converts with the report own
  // serverToEntryOffset, exactly as the HUD compositions do.
  std::int32_t playheadPlaybackTick = -1;
  std::int32_t playbackEndTick = 0;
  std::int32_t followedEntity = -1;
  bool followOnlyKills = false;
  int anomalyScroll = 0;
  bool showHighlightsTab = false;
  float timelinePointerX = -1.0f;
  float timelinePointerY = -1.0f;
  double durationSeconds = 0.0;
  double tickRate = 66.0;
  bool playing = false;
  std::int32_t tick = 0;
  int volumePercent = 0;
  bool muted = false;
  CameraMode cameraMode = CameraMode::FirstPerson;
  bool outlineEnabled = false;
  bool stackDamageNumbers = true;
  // Task 7: the transport's speed, read-only. The shell paints it and asks the
  // product to change it; it never owns the value, which is why the buttons send
  // a factor and not a number.
  double playbackSpeed = 1.0;
  // T5.5: POV recording HUD banner & out-of-PVS target notice
  bool isPovDemo = false;
  std::int32_t povRecorderEntity = -1;
  std::string povRecorderName;
  bool povTargetLeftPvs = false;
  bool povHeldTargetDead = false;
  std::string povHeldTargetName;
  std::int32_t povBannerElapsedMs = 0;
  std::size_t entityHistoryGapCount = 0;
  bool entityArchiveWriteFailed = false;
  bool abLoopEnabled = false;
  std::int32_t abLoopStartTick = -1;
  std::int32_t abLoopEndTick = -1;
  std::vector<std::int32_t> tickBookmarks;
};

struct D2dTimelineKillMark {
  float x = 0.0f;
  int team = -1;
  bool above = false;
  bool below = false;
  bool focusedKill = false;
};

struct D2dRoundSegmentBar {
  int index = 0;
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  std::int32_t winnerTeam = 0;  // 2=RED, 3=BLU, 0=tie/undecided
  float x = 0.0f;
  float w = 0.0f;
  bool hovered = false;
};

struct D2dRoundGapBand {
  float x = 0.0f;
  float w = 0.0f;
};

struct D2dWorkspaceModel {
  std::string broadcaster;
  bool broadcastEnabled = false;
  bool mapOpen = false;
  bool splitEnabled = false;
  bool splitPopout = false;
  float splitFraction = 0.5f;
  bool tracksVisible = false;
  TimelineHudStrip strip;  // composed in CLIENT pixels, placed inside layout.strip
  std::vector<D2dRoundSegmentBar> roundBars;
  std::vector<D2dRoundGapBand> roundGaps;
  std::wstring roundTooltip;
  std::vector<D2dTimelineKillMark> killTicks;
  std::wstring killTooltip;
  std::vector<std::pair<UiRectF, bool>> presenceSpans;
  std::vector<float> turnPeaks;
  float stripTrackWidth = 0.0f;
  int focusedAnomalyIndex = -1;
  TimelineReviewOverlay review;  // placed in layout.reviewBar when the banner draws
  std::vector<D2dPlayerRow> players;
  std::vector<TimelineHudAnomaly> visibleAnomalies;
  std::vector<int> visibleAnomalyIndices;
  std::vector<int> filteredAnomalyIndices;
  bool showHighlightsTab = false;
  std::size_t anomalyTabCount = 0;
  std::size_t highlightTabCount = 0;
  int firstAnomaly = 0;
  int maxAnomalyScroll = 0;
  int volumePercent = 0;
  bool muted = false;
  CameraMode cameraMode = CameraMode::FirstPerson;
  bool outlineEnabled = false;
  bool stackDamageNumbers = true;
  double playbackSpeed = 1.0;
  std::int32_t followedEntity = -1;
  // The strip reports server ticks; playback runs on entry ticks. Carrying the
  // report's own offset keeps the conversion beside the geometry it belongs to.
  std::int32_t serverToEntryOffset = 0;
  std::int32_t viewFrom = 0;
  std::int32_t viewTo = 0;
  bool timelineFollow = true;
  std::int32_t overviewFirst = 0;
  std::int32_t overviewLast = 0;
  double timelineTickRate = 66.0;
  std::vector<std::pair<UiRectF, int>> overviewMarks;
  bool playheadInView = true;
  float overviewPlayheadX = -1.0f;
  float overviewWindowX = 0.0f;
  float overviewWindowW = 0.0f;
  bool isPovDemo = false;
  std::int32_t povRecorderEntity = -1;
  std::string povRecorderName;
  bool povTargetLeftPvs = false;
  bool povHeldTargetDead = false;
  std::string povHeldTargetName;
  std::int32_t povBannerElapsedMs = 0;
  std::size_t entityHistoryGapCount = 0;
  bool entityArchiveWriteFailed = false;
  bool abLoopEnabled = false;
  std::int32_t abLoopStartTick = -1;
  std::int32_t abLoopEndTick = -1;
  std::vector<std::int32_t> tickBookmarks;
};

// Pure: no device, no window. The probe asserts it at 96/144/192 DPI.
void composeWorkspace(const D2dWorkspaceInput& input, const WorkspaceLayout& layout,
    D2dWorkspaceModel& model, std::int32_t viewFrom = 0,
    std::int32_t viewLength = 0, bool followMode = true);

// The player rows rectangles, top to bottom in player order. Drawing and hit
// testing both call this, so a click lands on the row the pixels show.
std::vector<UiRectF> workspacePlayerRows(const WorkspaceLayout& layout,
    const std::vector<D2dPlayerRow>& players);

enum class D2dWorkspaceHitKind {
  None = 0,
  StripTick,     // a point on the tick axis; serverTick carries the tick
  TimelineOverview,
  TimelinePreset,
  TimelineMode,
  ReturnToPlayhead,
  TransportTime,
  TransportTick,
  ReviewButton,  // index = the TimelineReviewButton index
  PlayerRow,     // index = the row position in D2dWorkspaceModel::players
  ReturnButton,  // the top-bar button that goes back to the launcher
  PlayButton,
  VolumeButton,
  SpeedButton,   // index 0 = slower, 1 = faster (the player column's speed row)
  CameraButton,
  OutlineButton,
  BroadcastButton,
  MapButton,
  SplitButton,
  ThemeButton,
  WorkspaceSettingsButton,
  LauncherButton,
  DamageModeButton,
  ReviewStart,
  AnomalyTab,
  AnomalyRow,
  PanelSplitter,  // the draggable edge between the viewport and the player column
  PovReturnButton,
};

struct D2dWorkspaceHit {
  D2dWorkspaceHitKind kind = D2dWorkspaceHitKind::None;
  int index = -1;
  std::int32_t serverTick = -1;
};

D2dWorkspaceHit hitTestWorkspace(const WorkspaceLayout& layout,
    const D2dWorkspaceModel& model, float x, float y);

// ---------------------------------------------------------------------------
// Hit testing (physical pixels, the same rectangles drawing uses).
// ---------------------------------------------------------------------------
enum class StartupHitKind {
  None = 0,
  OpenButton,
  BatchScanButton,
  LibraryModeToggle,
  LibrarySearchBox,
  LibraryTypeFilter,
  LibraryRecorderFilter,
  LibraryDateFilter,
  ThemeButton,
  LanguageButton,
  DropZone,
  RecentStatusFilter,
  RecentMapFilter,
  CacheClearButton,
  RecentRow,
  StatusPanel,
  AnomalyPanel,
};

struct StartupHit {
  StartupHitKind kind = StartupHitKind::None;
  int index = -1;  // RecentRow: row index
};

StartupHit hitTestStartup(const StartupLayout& layout, std::size_t recentCount,
  float x, float y);

struct StartupInteraction {
  int hoverRecent = -1;
  bool hoverOpen = false;
  bool hoverDrop = false;
  bool hoverTheme = false;
  bool hoverRecentStatusFilter = false;
  bool hoverRecentMapFilter = false;
  bool hoverCacheClear = false;
  bool pressRecentStatusFilter = false;
  bool pressRecentMapFilter = false;
  bool pressCacheClear = false;
  int pressRecent = -1;
  bool pressOpen = false;
  // D2D step 3: the anomaly panel's own hover/press state. -1 means none.
  int hoverAnomalyRow = -1;
  int pressAnomalyRow = -1;
  int hoverFilter = -1;   // index into AnomalyFilter order
  int pressFilter = -1;
  bool pressAnalyzeDemo = false;
  bool pressPlayDemo = false;
};

// ---------------------------------------------------------------------------
// The device-bound runtime.
// ---------------------------------------------------------------------------
struct OverviewClassChip;
class DemoLibrary;

struct D2dRuntimeCallbacks {
  void* user = nullptr;
  UiSnapshot (*snapshot)(void* user) = nullptr;
  // Existing product paths: chooseDemoFile + openDemo; openRecentDemo; and the
  // controller's cancelImport. closeWindow posts WM_CLOSE.
  void (*openFile)(void* user) = nullptr;
  void (*openRecent)(void* user, std::size_t index) = nullptr;
  void (*selectRecent)(void* user, std::size_t index) = nullptr;
  void (*openDemoPath)(void* user, const std::filesystem::path& path) = nullptr;
  void (*selectDemoPath)(void* user, const std::filesystem::path& path) = nullptr;
  void (*startBatchScan)(void* user) = nullptr;
  void (*cancelBatchScan)(void* user) = nullptr;
  DemoLibrary* (*demoLibrary)(void* user) = nullptr;
  void (*analyzeDemo)(void* user, int selectedRecent) = nullptr;
  void (*clearDemoCache)(void* user) = nullptr;
  void (*toggleMatchAnalysis)(void* user) = nullptr;
  const DemoMatchStats* (*matchStats)(void* user) = nullptr;
  bool (*matchClassIcon)(std::int32_t playerClass, std::vector<OverviewClassChip>& out) = nullptr;
  void (*cancelImport)(void* user) = nullptr;
  void (*closeWindow)(void* user) = nullptr;
  // D2D step 3: one anomaly row clicked. `index` is the UiResultRow index the
  // product's activateResultRow path expects. The product seeks/follows and
  // answers whether the session accepted it; the shell enters the workspace
  // only on true, so a refused click cannot leave a blank picture claiming to
  // play.
  bool (*activateRow)(void* user, std::size_t index) = nullptr;
  bool (*playDemo)(void* user) = nullptr;

  // Step 4: the workspace. The product fills `input` from the reports it already
  // built (the same ones the HUD path reads) and the shell composes the tracks.
  void (*workspaceData)(void* user, D2dWorkspaceInput& input) = nullptr;
  // A point on the tick axis, in PLAYBACK ticks. The product scrubs, exactly as
  // a click on the HUD strip does, and answers whether the transport took it.
  bool (*seekTick)(void* user, std::int32_t playbackTick) = nullptr;
  void (*setTimelineState)(void* user, bool follow, std::int32_t windowTicks) = nullptr;
  bool timelineFollow = true;
  std::int32_t timelineWindowTicks = 0;
  // A player row clicked: follow that entity. -1 means stop following.
  void (*followEntity)(void* user, std::int32_t entity) = nullptr;
  // The review banner five buttons (TimelineReviewButton): prev / replay / next /
  // auto / exit. Kept as one callback so the shell never owns the machine.
  void (*reviewAction)(void* user, int button) = nullptr;
  // Plain toggle: open the review at the current tick, or stop it. The product
  // keeps the seek offset and the anomaly list, so the shell only asks.
  void (*toggleReview)(void* user) = nullptr;
  void (*togglePlayback)(void* user) = nullptr;
  void (*returnToPlayer)(HWND window) = nullptr;
  void (*changeVolume)(void* user, int deltaPercent) = nullptr;
  // Task 7: the player column's speed row. `factor` is the step to apply (0.5
  // slower, 2.0 faster); the product multiplies the live speed by it through the
  // same PlaybackRequest the keyboard takes, so there is one source of truth for
  // the transport and the readout cannot disagree with the clock.
  void (*changePlaybackSpeed)(void* user, double factor) = nullptr;
  void (*setCameraMode)(void* user, CameraMode mode) = nullptr;
  void (*toggleOutline)(void* user) = nullptr;
  void (*toggleBroadcast)(void* user) = nullptr;
  void (*toggleMap)(void* user) = nullptr;
  void (*toggleSplit)(void* user) = nullptr;
  void (*openSplitMenu)(void* user, HWND owner) = nullptr;
  void (*openWorkspaceSettings)(void* user, HWND window) = nullptr;
  bool (*isMatchStatsKey)(void* user, WPARAM key) = nullptr;
  void (*openWorkspaceDisplay)(void* user, HWND window) = nullptr;
  void (*activateAnomaly)(void* user, int index) = nullptr;
  bool (*getEnglish)(void* user) = nullptr;
  void (*setEnglish)(void* user, bool english) = nullptr;
  UiLanguage (*getLanguage)(void* user) = nullptr;
  void (*setLanguage)(void* user, UiLanguage language) = nullptr;
  UiTheme (*getTheme)(void* user) = nullptr;
  void (*setTheme)(void* user, UiTheme theme) = nullptr;
  void (*openThemeMenu)(void* user, HWND owner) = nullptr;
  void (*backToPov)(void* user) = nullptr;
};

class D2dShellRuntime {
public:
  D2dShellRuntime();
  ~D2dShellRuntime();
  D2dShellRuntime(const D2dShellRuntime&) = delete;
  D2dShellRuntime& operator=(const D2dShellRuntime&) = delete;

  // The runtime is inert until enable() is called. With no callbacks it never
  // draws and never consumes a message, which is what keeps the default path
  // byte-identical.
  bool enable(const D2dRuntimeCallbacks& callbacks, HWND window);
  void disable();
  bool enabled() const;

  // Pre-present hook body: bind to the renderer's device/swap chain on first
  // use, draw the startup chrome when the controller is not in the player
  // screen, and release the D2D target before the caller Presents.
  void render(ID3D11Device* device, ID3D11DeviceContext* context,
    IDXGISwapChain* swapChain, unsigned width, unsigned height);

  // Consumes only the messages the startup chrome owns. Returns true when the
  // caller must not process the message further.
  bool handleMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam);

  int selectedRecent() const;
  void setSelectedRecent(int index);
  ShellStage stage() const;
  AnomalyFilter anomalyFilter() const;
  std::wstring lastError() const;
  unsigned frameCount() const;
  unsigned drawErrorCount() const;
  // Task A: the live DIP width of the workspace player column, as owned by the
  // splitter drag. main.cpp reads this so its own layout copies agree with the
  // frame the runtime painted.
  float workspacePlayerPanelWidth() const;
  // Task B: true while the launcher overlay is showing the match table.
  bool matchStatsOpen() const;
  bool toggleMatchStats(HWND owner);

private:
  struct Impl;
  Impl* impl_;
};

}  // namespace tf2::native
