// d2d_shell_probe -- Direct2D startup shell, step 2 (owner 2026-12-03).
//
//   d2d_shell_probe --self-test
//     Asserts the pure contract: layout at 96/144/192 DPI, palette mapping,
//     recent-list model, status/view text, hit testing and mode gating. No
//     device, no window, no files.
//
//   d2d_shell_probe --smoke
//     Creates a hidden window and a D3D11/DXGI swap chain, binds D2D through the
//     same runtime the product uses, draws one startup frame and Presents it.
//     Exit 0 only when one frame was composed and no draw error was recorded.
//
// Exit: 0 = every requested arm passed, 1 = a reading failed.

#include "playback_control.h"
#include "ui_d2d.h"
#include "ui_strings.h"
#include "main_internal.h"
#include "map_basemap.h"
#include "map_overview.h"
#include "native_renderer.h"
#include <cwchar>

#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include "animation_clock.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace tf2::native {
std::string Renderer::hudImageSamplerMode() const { return "none"; }
std::string Renderer::hudImageTextureFormat() const { return "none"; }
bool Renderer::setHudImageTexture(UINT, UINT, const std::uint8_t*,
    const std::string&, std::string*) {
  return false;
}
namespace main_internal {
void traceFmt(const char*, ...) {}
}  // namespace main_internal
}  // namespace tf2::native

namespace {
using tf2::native::StartupHitKind;
using tf2::native::StartupLayout;
using tf2::native::StartupView;
using tf2::native::UiPalette;
using tf2::native::UiRectF;

std::uint32_t g_checks = 0;
std::uint32_t g_failures = 0;
// Frames the smoke arm actually composed. It used to be the literal 2 in the
// summary line, which stopped being true when the arm grew the return-button and
// latch frames; a printed number that nothing measured is a number that lies.
std::uint32_t g_smokeFrames = 0;

void check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::cerr << "FAIL " << what << "\n";
  } else {
    // Every passing assertion is a greppable line: tools/d2d-shell-gate.sh
    // fails the arm when a new assertion silently stops running.
    std::cout << "PASS " << what << "\n";
  }
}

// Not named `near`: minwindef.h defines that as an empty legacy macro (the same
// trap main.cpp documents around pose_upright.h).
bool almostEqual(float left, float right, float epsilon = 0.01f) {
  return std::fabs(left - right) <= epsilon;
}

bool noOverlap(const UiRectF& left, const UiRectF& right) {
  return left.right() <= right.x + 0.01f || right.right() <= left.x + 0.01f
    || left.bottom() <= right.y + 0.01f || right.bottom() <= left.y + 0.01f;
}

std::filesystem::path executablePath() {
  wchar_t buffer[MAX_PATH]{};
  const DWORD length = GetModuleFileNameW(nullptr, buffer,
    static_cast<DWORD>(std::size(buffer)));
  if (length == 0u || length >= static_cast<DWORD>(std::size(buffer))) return {};
  return std::filesystem::path(buffer);
}

void checkPalette() {
  struct Entry { UiPalette token; std::uint32_t rgb; const char* name; };
  const Entry entries[] = {
    {UiPalette::Background, 0x2B2725u, "background #2B2725"},
    {UiPalette::Panel, 0x36302Cu, "panel #36302C"},
    {UiPalette::Highlight, 0x463E38u, "highlight #463E38"},
    {UiPalette::Text, 0xEBE2CAu, "text #EBE2CA"},
    {UiPalette::Red, 0xBD3B3Bu, "red #BD3B3B"},
    {UiPalette::Blu, 0x5B7A8Cu, "blu #5B7A8C"},
    {UiPalette::Accent, 0xCF6A32u, "accent #CF6A32"},
    {UiPalette::Bad, 0xFF4B3Eu, "bad #FF4B3E"},
  };
  for (const Entry& entry : entries) {
    check(tf2::native::uiPaletteRgb(entry.token) == entry.rgb, entry.name);
    const tf2::native::UiColor colour = tf2::native::uiPaletteColor(entry.token);
    check(colour.rgb() == entry.rgb, "palette colour round-trips to its hex");
    check(almostEqual(colour.a, 1.0f), "palette alpha is opaque");
  }
}

void checkLayout() {
  const unsigned dpis[] = {96u, 144u, 192u};
  for (const unsigned dpi : dpis) {
    const float scale = static_cast<float>(dpi) / 96.0f;
    const unsigned width = static_cast<unsigned>(std::ceil(940.0f * scale));
    const unsigned height = static_cast<unsigned>(std::ceil(640.0f * scale));
    const StartupLayout layout = tf2::native::computeStartupLayout(width, height,
      scale, 5u);
    check(layout.valid, "layout is valid for every DPI");
    check(almostEqual(layout.scale, scale), "layout uses the requested DPI scale");
    check(almostEqual(layout.background.w, static_cast<float>(width)),
      "background covers the client width");
    check(almostEqual(layout.background.h, static_cast<float>(height)),
      "background covers the client height");
    check(almostEqual(layout.leftColumn.w, 440.0f * scale), "left column is 440 logical");
    check(almostEqual(layout.rightColumn.w, 428.0f * scale), "right column is 428 logical");
    check(layout.recentRows.size() == 5u, "one list row per model row");

    check(layout.brand.inside(layout.background), "brand inside the client");
    check(layout.tagline.inside(layout.background), "tagline inside the client");
    check(layout.dropZone.inside(layout.leftColumn), "drop zone inside the left column");
    check(layout.openButton.inside(layout.dropZone), "open button inside the drop zone");
    check(layout.recentLabel.inside(layout.leftColumn), "recent label inside the left column");
    check(layout.recentList.inside(layout.leftColumn), "recent list inside the left column");
    check(layout.selectedTitle.inside(layout.rightColumn), "title inside the right column");
    check(layout.statusPanel.inside(layout.rightColumn), "status inside the right column");
    check(layout.progressBar.inside(layout.statusPanel), "progress inside the status panel");
    check(layout.anomalyPanel.inside(layout.rightColumn), "anomaly panel inside the right column");
    check(layout.footer.inside(layout.background), "footer inside the client");
    // Task B: the launcher's "data / F8" control and its overlay.
    check(layout.matchStatsButton.valid(), "launcher match-stats button has a rectangle");
    check(layout.matchStatsButton.inside(layout.statusPanel),
      "match-stats button sits inside the status card");
    check(almostEqual(layout.matchStatsButton.x, 760.0f * scale, 0.01f)
        && almostEqual(layout.matchStatsButton.y, 364.0f * scale, 0.01f)
        && almostEqual(layout.matchStatsButton.w, 140.0f * scale, 0.01f)
        && almostEqual(layout.matchStatsButton.h, 22.0f * scale, 0.01f),
      "match-stats button keeps its DIP geometry");
    check(layout.matchStatsPanel.inside(layout.background),
      "match-stats overlay stays inside the launcher");
    check(layout.leftColumn.right() <= layout.rightColumn.x,
      "left and right columns do not overlap");
    check(layout.brand.bottom() <= layout.leftColumn.y,
      "header does not overlap the content");

    for (std::size_t index = 0; index < layout.recentRows.size(); ++index) {
      check(layout.recentRows[index].inside(layout.recentList),
        "every recent row is inside the list");
      if (index > 0) {
        check(noOverlap(layout.recentRows[index - 1], layout.recentRows[index]),
          "recent rows do not overlap");
      }
    }
    check(noOverlap(layout.dropZone, layout.recentLabel),
      "drop zone and recent label do not overlap");
    check(noOverlap(layout.recentLabel, layout.recentList),
      "recent label and list do not overlap");
    check(noOverlap(layout.recentList, layout.footer),
      "recent list and footer do not overlap");
    check(noOverlap(layout.selectedTitle, layout.statusPanel),
      "title and status do not overlap");
    check(noOverlap(layout.statusPanel, layout.anomalyPanel),
      "status and anomaly panel do not overlap");
    check(noOverlap(layout.anomalyPanel, layout.footer),
      "anomaly panel and footer do not overlap");
  }
}

void checkRecentModel() {
  const std::filesystem::path exe = executablePath();
  check(!exe.empty(), "the probe can name its own executable");
  std::vector<std::filesystem::path> paths;
  paths.push_back(exe);
  for (int index = 1; index < 10; ++index) {
    paths.push_back(std::filesystem::path(L"D:/no/such/recent")
      / (L"recent" + std::to_wstring(index) + L".dem"));
  }
  const auto rows = tf2::native::buildStartupRecentRows(paths, 8u);
  check(rows.size() == 8u, "recent model is capped at eight rows");
  check(rows[0].name == exe.filename().wstring(), "row name is the file name");
  check(rows[0].exists, "an existing file is marked as existing");
  check(rows[0].status == (tf2::native::uiEnglish() ? L"Pending" : L"未分析"), "a file with no cache is marked not analysed");
  check(!rows[1].exists, "a missing file is marked missing");
  check(rows[1].status == (tf2::native::uiEnglish() ? L"File missing" : L"文件缺失"), "a missing file says so");
  check(!rows[1].detail.empty(), "a row carries its directory");

  const auto empty = tf2::native::buildStartupRecentRows({}, 8u);
  check(empty.empty(), "an empty recent list yields no rows");
}

void checkStatusAndView() {
  tf2::native::UiSnapshot opening;
  opening.screen = tf2::native::UiScreen::Opening;
  opening.importStatus = tf2::native::ImportStatus::Idle;
  const auto idle = tf2::native::buildStartupStatus(opening);
  check(!idle.phase.empty(), "idle status has a phase line");
  check(!idle.active, "idle status is not active");

  opening.importStatus = tf2::native::ImportStatus::Indexing;
  opening.importProgress = 50u;
  const auto running = tf2::native::buildStartupStatus(opening);
  check(running.active, "indexing status is active");
  check(almostEqual(running.progress, 0.5f), "indexing progress is the controller's percentage");
  check(running.phase == (tf2::native::uiEnglish() ? L"Analyzing" : L"正在分析"), "indexing phase is the analysis phase");

  tf2::native::UiSnapshot review;
  review.screen = tf2::native::UiScreen::ImportReview;
  review.mapName = "koth_bagel_rc13";
  review.recordingType = "SourceTV";
  review.ticks = 120000;
  review.durationSeconds = 1800.0f;
  review.demoPath = L"D:/demos/koth_bagel_rc13.dem";
  review.recentDemos = {L"D:/demos/koth_bagel_rc13.dem"};
  review.motionAnalysis.valid = true;
  review.motionAnalysis.stalls = 9;
  review.motionAnalysis.teleports = 5;
  review.motionAnalysis.sharpTurns = 6;
  const auto complete = tf2::native::buildStartupStatus(review);
  check(complete.complete, "import review status is complete");
  check(almostEqual(complete.progress, 1.0f), "complete progress is one");

  const StartupView view = tf2::native::buildStartupView(review, 7);
  check(view.recent.size() == 1u, "view copies the snapshot's recent list");
  check(view.recent[0].analyzed, "the open demo is marked analysed when a scan ran");
  check(view.selectedRecent == 0, "an out-of-range selection clamps to the last row");
  check(view.selectedTitle == L"koth_bagel_rc13", "the selected title is the map name");
  check(view.mapLine.find(L"koth_bagel_rc13") != std::wstring::npos,
    "the map line carries the map name");
  check(view.lengthLine.find(L"120000") != std::wstring::npos,
    "the length line carries the tick count");
  check(view.hasAnalysis, "view exposes the analysis reading");
  check(view.anomalySummary.find((tf2::native::uiEnglish() ? L"Stutter 9" : L"卡顿 9")) != std::wstring::npos,
    "the anomaly summary counts stalls");
  check(view.anomalySummary.find((tf2::native::uiEnglish() ? L"Teleports 5" : L"瞬移 5")) != std::wstring::npos,
    "the anomaly summary counts teleports");

  tf2::native::UiSnapshot pending = review;
  pending.screen = tf2::native::UiScreen::Opening;
  pending.motionAnalysis = {};
  pending.importStatus = tf2::native::ImportStatus::Indexing;
  pending.importProgress = 25;
  check(tf2::native::buildStartupView(pending, 0).canPlayDemo,
    "the pending recording offers playback with confirmation");
  pending.preparingPlayback = true;
  check(!tf2::native::buildStartupView(pending, 0).canPlayDemo,
    "playback preparation cannot be started twice");
  const auto skipped = tf2::native::computeWorkspaceLayout(940, 640, 1.0f, false);
  check(skipped.valid && skipped.playButton.valid() && skipped.strip.valid()
      && !skipped.anomalyPanel.valid() && !skipped.reviewBar.valid(),
    "skipping analysis keeps playback controls and the timeline axis");

  tf2::native::DemoNetworkSummary match;
  match.gameEvents = {
    {1, 0, "player_hurt", {{"userid", "2"}, {"attacker", "1"}, {"damageamount", "80"}}},
    {2, 0, "player_death", {{"userid", "2"}, {"attacker", "1"}, {"assister", "3"}}},
    {3, 0, "player_death", {{"userid", "1"}, {"attacker", "1"}}},
    {4, 0, "player_healed", {{"healer", "3"}, {"patient", "1"}, {"amount", "25"}}},
    {5, 0, "player_healed", {{"healer", "3"}, {"patient", "3"}, {"amount", "40"}}},
    {6, 0, "teamplay_round_win", {{"team", "3"}}},
    {7, 0, "player_death", {{"userid", "2"}, {"attacker", "1"}, {"assister", "3"}, {"death_flags", "160"}}}
  };
  const auto stats = tf2::native::buildDemoMatchStats(match);
  check(stats.valid && stats.damageRecorded && stats.healingRecorded && stats.bluWins == 1
      && stats.kills == 1 && stats.players.size() == 3
      && stats.players[0].kills == 1 && stats.players[0].deaths == 1 && stats.players[0].damage == 80
      && stats.players[1].damageTaken == 80 && stats.players[2].assists == 1 && stats.players[2].healing == 25,
    "local match totals count recorded damage, assists, deaths, healing and wins");

  const auto timeline = tf2::native::buildMatchTimeline(match, nullptr);
  check(timeline.killCount == 2 && timeline.kills.size() == 2,
    "the timeline retains real deaths and excludes feigned deaths");

  tf2::native::AnimationClockState clock;
  tf2::native::advanceAnimationClock(clock, 10.0, 60.0f, 125.0f);
  const auto halfTick = tf2::native::advanceAnimationClock(clock, 10.5, 60.0f, 125.0f);
  const auto sameSample = tf2::native::advanceAnimationClock(clock, 10.5, 60.0f, 125.0f);
  const auto nextTick = tf2::native::advanceAnimationClock(clock, 11.0, 60.0f, 125.0f);
  check(halfTick.advanced && !sameSample.advanced && nextTick.advanced
      && std::fabs(halfTick.deltaCycle - nextTick.deltaCycle) < 0.000001f,
    "locomotion advances across fractional ticks and holds repeated samples");

  tf2::native::AnimationSpeedWindow speedWindow;
  const auto speedAt = [&speedWindow](double distance, double elapsedTicks) {
    return speedWindow.advance(distance, elapsedTicks / 64.0);
  };
  check(std::fabs(speedAt(1.0, 0.25) - 256.0f) < 0.001f
      && std::fabs(speedAt(3.0, 0.75) - 256.0f) < 0.001f,
    "locomotion speed agrees across unequal fractional intervals at steady pace");
  check(std::fabs(speedAt(0.0, 3.0) - 64.0f) < 0.001f,
    "locomotion speed averages distance over elapsed time");
  check(std::fabs(speedAt(0.0, 3.0) - 16.0f) < 0.001f,
    "locomotion speed trims a partial sample at the 100 ms boundary");
  check(speedAt(0.0, 7.0) == 0.0f,
    "locomotion speed reaches zero when the window is entirely stationary");
  speedWindow.clear();
  check(std::fabs(speedAt(2.0, 0.5) - 256.0f) < 0.001f,
    "locomotion speed after a reset uses only new samples");

  tf2::native::UiSnapshot failed;
  failed.screen = tf2::native::UiScreen::Error;
  failed.error = "cannot open demo";
  const auto error = tf2::native::buildStartupStatus(failed);
  check(!error.error.empty(), "an error screen carries its error text");
}

void checkHitTesting() {
  const StartupLayout layout = tf2::native::computeStartupLayout(940u, 640u, 1.0f,
    5u);
  check(layout.valid, "hit-test layout is valid");
  const auto centre = [](const UiRectF& rect) {
    return std::pair<float, float>(rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f);
  };
  {
    const auto point = centre(layout.openButton);
    const auto hit = tf2::native::hitTestStartup(layout, 5u, point.first, point.second);
    check(hit.kind == StartupHitKind::OpenButton, "open button hit");
  }
  {
    const auto point = centre(layout.recentRows[2]);
    const auto hit = tf2::native::hitTestStartup(layout, 5u, point.first, point.second);
    check(hit.kind == StartupHitKind::RecentRow && hit.index == 2, "recent row hit");
  }
  {
    const auto point = centre(layout.dropZone);
    const auto hit = tf2::native::hitTestStartup(layout, 5u, point.first, point.second);
    check(hit.kind == StartupHitKind::DropZone, "drop zone hit");
  }
  {
    const auto point = centre(layout.statusPanel);
    const auto hit = tf2::native::hitTestStartup(layout, 5u, point.first, point.second);
    check(hit.kind == StartupHitKind::StatusPanel, "status panel hit");
  }
  {
    const auto point = centre(layout.anomalyPanel);
    const auto hit = tf2::native::hitTestStartup(layout, 5u, point.first, point.second);
    check(hit.kind == StartupHitKind::AnomalyPanel, "anomaly panel hit");
  }
  {
    const auto hit = tf2::native::hitTestStartup(layout, 5u, -1.0f, -1.0f);
    check(hit.kind == StartupHitKind::None, "outside the client is no hit");
  }
}

// ---------------------------------------------------------------------------
// D2D step 3: anomaly row model, filter, click seek and stage transitions.
// ---------------------------------------------------------------------------
tf2::native::UiMotionAnomaly makeAnomaly(int kind, std::int32_t start,
    std::int32_t end, std::int32_t entity, double metric) {
  tf2::native::UiMotionAnomaly anomaly;
  anomaly.kind = kind;
  anomaly.startTick = start;
  anomaly.endTick = end;
  anomaly.durationTicks = end - start;
  anomaly.entity = entity;
  anomaly.metric = metric;
  return anomaly;
}

void checkAnomalyRowModel() {
  tf2::native::UiMotionAnalysis analysis;
  analysis.valid = true;
  // Deliberately out of tick order in the detector's two lists: buildResultRows
  // is the one sort, and the view must preserve it.
  analysis.anomalies.push_back(makeAnomaly(1, 5000, 5002, 13, 300.0));  // teleport
  analysis.anomalies.push_back(makeAnomaly(0, 1000, 1040, -1, 40.0));   // stall
  analysis.hints.push_back(makeAnomaly(2, 3000, 3001, 7, 150.0));       // sharp turn
  const auto rows = tf2::native::buildResultRows(analysis);
  check(rows.size() == 3u, "result rows: one per anomaly and hint");
  check(rows[0].startTick == 1000 && rows[1].startTick == 3000
      && rows[2].startTick == 5000, "result rows are sorted by start tick");
  check(rows[0].index == 0 && rows[1].index == 1 && rows[2].index == 2,
    "row index is assigned after the sort");

  const std::vector<tf2::native::UiPlayerName> names = {
    {13, "Alice"}, {7, "Bob"},
  };
  const auto all = tf2::native::buildAnomalyRows(rows, names);
  check(all.size() == 3u, "row view: one per result row");
  check(all[0].kind == 0 && all[1].kind == 2 && all[2].kind == 1,
    "row view keeps start-tick order");
  check(all[0].type == (tf2::native::uiEnglish() ? L"Stutter" : L"卡顿") && all[1].type == (tf2::native::uiEnglish() ? L"Sharp turn" : L"急转") && all[2].type == (tf2::native::uiEnglish() ? L"Teleport" : L"瞬移"),
    "row view names each kind");
  check(all[0].player == L"—", "a stall (entity -1) stays nameless");
  check(all[1].player == L"Bob", "a turn joins its player name");
  check(all[2].player == L"Alice", "a teleport joins its player name");
  check(all[0].sourceIndex == 0 && all[1].sourceIndex == 1 && all[2].sourceIndex == 2,
    "row view preserves the click payload index");
  check(almostEqual(static_cast<float>(all[0].durationSeconds), 40.0f / 66.0f),
    "row duration is ticks / the list tick rate");
  check(tf2::native::formatAnomalyRowDuration(all[0].durationSeconds) == L"0.6s",
    "duration renders with one decimal");
  check(tf2::native::formatAnomalyRowTime(all[0].startSeconds) == L"0:15",
    "time renders as m:ss");
  check(all[0].seekTick == 800 && all[2].seekTick == 4800,
    "row seek is start - 200");

  // Unsorted input still lists by tick, and the source index follows the row,
  // not the visible position -- that is what makes a filtered click correct.
  std::vector<tf2::native::UiResultRow> unsorted(rows.rbegin(), rows.rend());
  const auto sortedAgain = tf2::native::buildAnomalyRows(unsorted, names);
  check(sortedAgain.size() == 3u && sortedAgain[0].startTick == 1000,
    "row view sorts unsorted input by tick");
  check(sortedAgain[0].sourceIndex == 2,
    "row view's source index addresses the input row, not the visible slot");

  const auto stutter = tf2::native::buildAnomalyRows(rows, names,
    tf2::native::AnomalyFilter::Stutter);
  check(stutter.size() == 1u && stutter[0].kind == 0, "stutter filter keeps stalls");
  const auto teleport = tf2::native::buildAnomalyRows(rows, names,
    tf2::native::AnomalyFilter::Teleport);
  check(teleport.size() == 1u && teleport[0].player == L"Alice",
    "teleport filter keeps teleports");
  const auto turn = tf2::native::buildAnomalyRows(rows, names,
    tf2::native::AnomalyFilter::Turn);
  check(turn.size() == 1u && turn[0].player == L"Bob", "turn filter keeps sharp turns");
  const auto none = tf2::native::buildAnomalyRows({}, names);
  check(none.empty(), "no result rows yields no view rows");

  check(tf2::native::anomalyFilterMatches(tf2::native::AnomalyFilter::All, 9),
    "all filter matches any kind");
  check(!tf2::native::anomalyFilterMatches(tf2::native::AnomalyFilter::Teleport, 0),
    "teleport filter refuses a stall");
  check(std::string(tf2::native::anomalyFilterKey(
      tf2::native::AnomalyFilter::Stutter)) == "stutter", "filter key is stable");
  check(tf2::native::anomalyKindPalette(0) == tf2::native::UiPalette::Bad
      && tf2::native::anomalyKindPalette(1) == tf2::native::UiPalette::Accent
      && tf2::native::anomalyKindPalette(2) == tf2::native::UiPalette::Text,
    "kind colors are existing palette tokens");
}

void checkResultActivation() {
  check(tf2::native::analysisResultSeekTick(0) == 0, "seek clamps at zero");
  check(tf2::native::analysisResultSeekTick(199) == 0, "seek clamps below 200");
  check(tf2::native::analysisResultSeekTick(200) == 0, "seek at 200 lands on zero");
  check(tf2::native::analysisResultSeekTick(12000) == 11800,
    "seek is start - 200");
  tf2::native::UiMotionAnalysis analysis;
  analysis.valid = true;
  analysis.anomalies.push_back(makeAnomaly(0, 12000, 12040, -1, 40.0));
  analysis.hints.push_back(makeAnomaly(2, 400, 401, 5, 140.0));
  const auto rows = tf2::native::buildResultRows(analysis);
  // rows[0] is the sharp turn at tick 400 (sorted first), rows[1] the stall.
  const auto activation = tf2::native::activateResultRow(rows, 0u);
  check(activation.valid, "row activation returns the addressed row");
  check(activation.row.seekTick == 200, "activated row carries its seek tick");
  check(activation.row.switchesPlayer, "a sharp turn switches the followed player");
  const auto stallActivation = tf2::native::activateResultRow(rows, 1u);
  check(stallActivation.valid && stallActivation.row.seekTick == 11800,
    "a stall row seeks start - 200");
  check(!stallActivation.row.switchesPlayer, "a stall does not switch the player");
  const auto refused = tf2::native::activateResultRow(rows, 9u);
  check(!refused.valid, "an out-of-range click is refused");
}

void checkAnomalyPanelLayout() {
  const StartupLayout layout = tf2::native::computeStartupLayout(940u, 640u,
    1.0f, 5u);
  check(layout.valid, "anomaly panel layout is valid");
  check(layout.anomalyTitle.inside(layout.anomalyPanel), "list title inside panel");
  check(layout.anomalySummary.inside(layout.anomalyPanel), "list summary inside panel");
  check(layout.anomalyIntegrity.inside(layout.anomalyPanel), "integrity inside panel");
  check(layout.anomalyList.inside(layout.anomalyPanel), "list viewport inside panel");
  for (const UiRectF& chip : layout.anomalyFilters) {
    check(chip.inside(layout.anomalyPanel), "filter chip inside panel");
    check(chip.valid(), "filter chip has positive area");
  }
  check(noOverlap(layout.anomalySummary, layout.anomalyFilters[0]),
    "summary and chips do not overlap");
  check(noOverlap(layout.anomalyFilters[3], layout.anomalyIntegrity),
    "last chip and integrity do not overlap");
  check(noOverlap(layout.anomalyIntegrity, layout.anomalyList),
    "integrity and list do not overlap");

  const auto list = tf2::native::computeAnomalyListLayout(layout, 12u, 0);
  check(list.valid, "list layout is valid with rows");
  check(list.visibleRows >= 3u, "at least three rows fit");
  check(list.rows.size() == list.visibleRows, "one rect per visible row");
  check(list.maxScroll == 12u - list.visibleRows, "max scroll is rows - visible");
  check(noOverlap(list.rows[0], list.rows[1]), "visible rows do not overlap");
  check(list.rows.back().inside(layout.anomalyList), "last visible row inside list");

  const auto scrolled = tf2::native::computeAnomalyListLayout(layout, 12u, 2);
  check(scrolled.scrollRows == 2, "scroll offset is applied");
  check(scrolled.rows.size() == list.rows.size(), "scrolling keeps the same window");
  check(almostEqual(scrolled.rows[0].y, list.rows[0].y),
    "the viewport stays put; the scroll offset picks the content");
  const auto clampedHigh = tf2::native::computeAnomalyListLayout(layout, 12u, 999);
  check(clampedHigh.scrollRows == static_cast<int>(clampedHigh.maxScroll),
    "scroll clamps at max");
  const auto clampedLow = tf2::native::computeAnomalyListLayout(layout, 12u, -5);
  check(clampedLow.scrollRows == 0, "scroll clamps at zero");
  const auto shortList = tf2::native::computeAnomalyListLayout(layout, 1u, 0);
  check(shortList.maxScroll == 0u && shortList.rows.size() == 1u,
    "a short list needs no scroll");

  const auto centre = [](const UiRectF& rect) {
    return std::pair<float, float>(rect.x + rect.w * 0.5f,
      rect.y + rect.h * 0.5f);
  };
  {
    const auto point = centre(layout.anomalyFilters[2]);
    const auto hit = tf2::native::hitTestAnomalyPanel(layout, {}, 0, point.first,
      point.second);
    check(hit.kind == tf2::native::AnomalyPanelHit::Kind::FilterChip
        && hit.filter == tf2::native::AnomalyFilter::Teleport, "teleport chip hit");
  }
  tf2::native::UiMotionAnalysis analysis;
  analysis.valid = true;
  for (int index = 0; index < 12; ++index) {
    analysis.hints.push_back(makeAnomaly(2, 100 * (index + 1), 100 * (index + 1) + 1,
      index, 140.0));
  }
  const auto rows = tf2::native::buildAnomalyRows(
    tf2::native::buildResultRows(analysis), {});
  {
    const auto point = centre(list.rows[1]);
    const auto hit = tf2::native::hitTestAnomalyPanel(layout, rows, 0, point.first,
      point.second);
    check(hit.kind == tf2::native::AnomalyPanelHit::Kind::Row && hit.row == 1,
      "first window row hit reports its filtered position");
  }
  {
    const auto point = centre(list.rows[0]);
    const auto hit = tf2::native::hitTestAnomalyPanel(layout, rows, 2, point.first,
      point.second);
    check(hit.kind == tf2::native::AnomalyPanelHit::Kind::Row && hit.row == 2,
      "scrolled row hit adds the scroll offset");
  }
  {
    const auto hit = tf2::native::hitTestAnomalyPanel(layout, rows, 0, -1.0f, -1.0f);
    check(hit.kind == tf2::native::AnomalyPanelHit::Kind::None,
      "outside the panel is no anomaly hit");
  }
}

void checkIntegrityAndStages() {
  tf2::native::UiSnapshot snapshot;
  check(tf2::native::buildIntegrityLine(snapshot).find((tf2::native::uiEnglish() ? L"after analysis" : L"分析后显示"))
      != std::wstring::npos, "integrity says so before a scan");
  snapshot.integrity.valid = true;
  snapshot.integrity.ticks = 120000;
  snapshot.integrity.tickBackwards = 3;
  snapshot.integrity.clockJumps = 2;
  snapshot.integrity.anomalyCount = 14;
  snapshot.integrity.killCount = 120;
  snapshot.integrity.roundCount = 9;
  const std::wstring line = tf2::native::buildIntegrityLine(snapshot);
  check(line.find(L"Tick 120000") != std::wstring::npos, "integrity carries ticks");
  check(line.find((tf2::native::uiEnglish() ? L"Reversals 3" : L"回退 3")) != std::wstring::npos, "integrity carries backwards ticks");
  check(line.find((tf2::native::uiEnglish() ? L"Clock jumps 2" : L"时钟跳变 2")) != std::wstring::npos, "integrity carries clock jumps");
  check(line.find((tf2::native::uiEnglish() ? L"Anomalies 14" : L"异常 14")) != std::wstring::npos, "integrity carries anomaly count");
  check(line.find((tf2::native::uiEnglish() ? L"Kills 120" : L"击杀 120")) != std::wstring::npos, "integrity carries kill count");
  check(line.find((tf2::native::uiEnglish() ? L"Rounds 9" : L"回合 9")) != std::wstring::npos, "integrity carries round count");

  using tf2::native::ShellEvent;
  using tf2::native::ShellStage;
  check(tf2::native::nextShellStage(ShellStage::Startup, ShellEvent::ActivateRow)
      == ShellStage::Workspace, "a row activation enters the workspace");
  check(tf2::native::nextShellStage(ShellStage::Workspace, ShellEvent::Escape)
      == ShellStage::Startup, "Esc returns to the startup panel");
  check(tf2::native::nextShellStage(ShellStage::Startup, ShellEvent::Escape)
      == ShellStage::Startup, "Esc in the panel keeps the panel");
  check(tf2::native::nextShellStage(ShellStage::Workspace, ShellEvent::ActivateRow)
      == ShellStage::Workspace, "a second activation stays in the workspace");
  check(tf2::native::nextShellStage(ShellStage::Workspace, ShellEvent::OpenDemo)
      == ShellStage::Startup, "a new open returns to the panel");
  check(std::string(tf2::native::shellStageName(ShellStage::Workspace)) == "workspace",
    "workspace stage is named");

  const unsigned dpis[] = {96u, 144u, 192u};
  for (const unsigned dpi : dpis) {
    const float scale = static_cast<float>(dpi) / 96.0f;
    const unsigned width = static_cast<unsigned>(std::ceil(940.0f * scale));
    const unsigned height = static_cast<unsigned>(std::ceil(640.0f * scale));
    const auto workspace = tf2::native::computeWorkspaceLayout(width, height, scale);
    check(workspace.valid, "workspace layout is valid at every DPI");
    check(almostEqual(workspace.topBar.w, static_cast<float>(width)),
      "workspace bar spans the client");
    check(workspace.topBar.h <= static_cast<float>(height),
      "workspace bar never exceeds the client");
    check(workspace.title.inside(workspace.topBar), "workspace title inside the bar");
    check(workspace.status.inside(workspace.topBar), "workspace status inside the bar");
    check(workspace.hint.inside(workspace.topBar), "workspace hint inside the bar");
  }
  const auto empty = tf2::native::computeWorkspaceLayout(0u, 0u, 1.0f);
  check(!empty.valid, "a zero-sized workspace is invalid");
  const auto wide = tf2::native::computeWorkspaceLayout(1676u, 938u, 1.0f);
  check(almostEqual(wide.transport.w, wide.client.w)
      && wide.strip.right() > wide.playerPanel.x,
    "workspace transport and timeline continue underneath the player panel");
  check(wide.anomalyPanel.valid()
      && almostEqual(wide.anomalyPanel.bottom(), wide.transport.y),
    "workspace anomaly list ends above the transport controls");
}

// Step 4: the picture under the bar. These are the readings the painters and the
// click handlers both consume, so a probe here is what keeps a click on the tick
// the user saw: the same strip, composed once, hit tested again.
tf2::native::MatchTimelineReport syntheticTimeline() {
  tf2::native::MatchTimelineReport report;
  report.valid = true;
  report.serverToEntryOffset = 1000;
  report.firstServerTick = 1000;
  report.lastServerTick = 13000;
  tf2::native::MatchTimelineRound first;
  first.index = 0;
  first.startServerTick = 1000;
  first.winServerTick = 6000;
  first.winTeam = 2;
  first.endServerTick = 7000;
  first.closed = true;
  first.kills = 4;
  tf2::native::MatchTimelineRound second;
  second.index = 1;
  second.startServerTick = 7000;
  second.endServerTick = 13000;
  second.kills = 3;
  report.rounds = {first, second};
  report.roundStarts = 2;
  report.roundWins = 1;
  report.roundsWithWinTeam = 1;
  report.killCount = 7;
  report.killsWithTeam = 7;
  for (int index = 0; index < 7; ++index) {
    tf2::native::MatchTimelineKill kill;
    kill.serverTick = 1500 + index * 1600;
    kill.playbackTick = kill.serverTick - report.serverToEntryOffset;
    kill.roundIndex = index < 4 ? 0 : 1;
    kill.attackerTeam = index % 2 == 0 ? 2 : 3;
    kill.weapon = "tf_projectile_rocket";
    report.kills.push_back(kill);
  }
  return report;
}

void checkWorkspace() {
  using tf2::native::D2dPlayerRow;
  using tf2::native::D2dWorkspaceHitKind;
  using tf2::native::D2dWorkspaceInput;
  using tf2::native::D2dWorkspaceModel;
  using tf2::native::UiRectF;

  const unsigned dpis[] = {96u, 144u, 192u};
  const tf2::native::MatchTimelineReport timeline = syntheticTimeline();
  const auto compact = tf2::native::computeWorkspaceLayout(600u, 640u, 1.0f);
  check(compact.valid, "compact workspace layout is valid");
  for (const auto& button : compact.cameraButtons) {
    check(button.valid() && button.inside(compact.topBar)
        && noOverlap(button, compact.returnButton)
        && (!compact.hint.valid() || noOverlap(button, compact.hint)),
      "compact camera controls fit in the top bar");
  }
  for (const unsigned dpi : dpis) {
    const float scale = static_cast<float>(dpi) / 96.0f;
    const unsigned width = static_cast<unsigned>(std::ceil(940.0f * scale));
    const unsigned height = static_cast<unsigned>(std::ceil(640.0f * scale));
    const auto layout = tf2::native::computeWorkspaceLayout(width, height, scale);
    check(layout.valid, "workspace layout is valid at every DPI");
    // Task A: the player column is resizable and its width is clamped in DIPs.
    check(almostEqual(layout.playerPanel.w, tf2::native::kWorkspacePlayerPanelWidth * scale),
      "player column defaults to the historical width at every DPI");
    check(almostEqual(layout.viewport.w + layout.playerPanel.w, static_cast<float>(width)),
      "viewport plus player column cover the client width");
    check(almostEqual(layout.playerPanel.x, layout.viewport.right()),
      "player column starts at the viewport's right edge");
    const auto widePanel = tf2::native::computeWorkspaceLayout(width, height, scale, true, 400.0f);
    check(widePanel.valid && almostEqual(widePanel.playerPanel.w, 400.0f * scale)
        && almostEqual(widePanel.playerPanel.x, widePanel.viewport.right())
        && almostEqual(widePanel.viewport.w + widePanel.playerPanel.w, static_cast<float>(width)),
      "a requested 400 DIP player width is honoured and keeps the viewport adjacent");
    const auto narrowPanel = tf2::native::computeWorkspaceLayout(width, height, scale, true, 100.0f);
    check(narrowPanel.valid
        && almostEqual(narrowPanel.playerPanel.w,
          tf2::native::kWorkspacePlayerPanelMinWidth * scale),
      "player width clamps up to the panel floor");
    const auto hugePanel = tf2::native::computeWorkspaceLayout(width, height, scale, true, 900.0f);
    check(hugePanel.valid
        && almostEqual(hugePanel.playerPanel.w,
          static_cast<float>(width) - tf2::native::kWorkspaceViewportMinWidth * scale)
        && hugePanel.viewport.w >= tf2::native::kWorkspaceViewportMinWidth * scale - 0.01f,
      "player width clamps down to the viewport floor");
    // The band under the bar: the strip keeps its own height, the banner sits
    // above it, and neither may reach into the bar or off the client.
    check(layout.strip.valid(), "the track strip has a band at every DPI");
    check(layout.reviewBar.valid(), "the review banner has a band at every DPI");
    check(layout.reviewBar.bottom() <= layout.strip.y + 0.01f,
      "the banner sits above the strip");
    check(layout.strip.y >= layout.topBar.bottom() - 0.01f,
      "the strip starts below the bar");
    check(layout.strip.bottom() <= static_cast<float>(height),
      "the strip stays on the client");
    check(almostEqual(layout.strip.h, tf2::native::kTimelineStripHeight * scale),
      "the strip keeps its own height");
    check(layout.playerPanel.valid(), "the player column is placed");
    check(layout.viewport.valid() && layout.viewport.inside(layout.client)
        && noOverlap(layout.viewport, layout.playerPanel) && noOverlap(layout.viewport, layout.strip),
      "the scene has its own viewport beside the players and above the tracks");
    check(!layout.transportTime.valid()
        || (layout.transportTime.inside(layout.transport)
          && noOverlap(layout.transportTime, layout.speedFasterButton)
          && noOverlap(layout.transportTime, layout.volumeButtons[0])),
      "the transport clock fits between speed and volume when there is room");
    check(tf2::native::hitTestWorkspace(layout, {}, layout.mapButton.x + scale,
        layout.mapButton.y + scale).kind == tf2::native::D2dWorkspaceHitKind::MapButton
        && tf2::native::hitTestWorkspace(layout, {}, layout.splitButton.x + scale,
          layout.splitButton.y + scale).kind
        == tf2::native::D2dWorkspaceHitKind::SplitButton,
      "map and split toolbar controls have independent hit regions");
    check(layout.playButton.valid() && layout.playButton.inside(layout.transport)
        && noOverlap(layout.transport, layout.strip),
      "the play button is in a separate row above the tracks");
    for (const auto& button : layout.cameraButtons) {
      check(button.valid() && (button.inside(layout.topBar) || button.inside(layout.transport))
          && noOverlap(button, layout.playButton),
        "the camera selector is in a toolbar and clear of the play control");
      for (const auto& volume : layout.volumeButtons) {
        check(volume.valid() && noOverlap(button, volume),
          "playback camera and volume controls do not overlap");
      }
    }
    check(noOverlap(layout.playerPanel, layout.topBar)
        || layout.playerPanel.y >= layout.topBar.bottom() - 0.01f,
      "the player column sits below the bar");
    check(layout.playerPanel.right() <= static_cast<float>(width) + 0.01f,
      "the player column stays on the client");

    D2dWorkspaceInput input;
    input.timeline = &timeline;
    input.playheadPlaybackTick = 2000;
    input.volumePercent = 40;
    input.muted = true;
    input.outlineEnabled = true;
    input.stackDamageNumbers = false;
    input.playbackSpeed = 2.0;
    input.anomalies = {{0, 2030, 2040}, {1, 2050, 2051}};
    input.players = {D2dPlayerRow{1, 2, 1, 125, 125, true, "alpha"},
      D2dPlayerRow{2, 3, 5, 80, 125, true, "beta"}};
    D2dWorkspaceModel model;
    tf2::native::composeWorkspace(input, layout, model);
    check(model.tracksVisible, "a valid timeline produces a visible strip");
    check(!model.strip.primitives.empty(), "the strip carries primitives to paint");
    check(model.strip.y >= layout.topBar.bottom() - 0.01f,
      "the composed strip is placed below the bar, not at the client bottom");
    check(almostEqual(model.strip.x, layout.strip.x),
      "the composed strip lands on the layout's own band");
    check(model.players.size() == 2u, "the model carries the player rows");
    for (int index = 0; index < 3; ++index) {
      const auto& button = layout.cameraButtons[index];
      const auto cameraHit = tf2::native::hitTestWorkspace(layout, model,
        button.x + 1.0f, button.y + 1.0f);
      check(cameraHit.kind == tf2::native::D2dWorkspaceHitKind::CameraButton
          && cameraHit.index == index, "each camera button selects its own mode");
    }
    check(model.volumePercent == 40 && model.muted, "the workspace reads the transport audio settings");
    // Task 7: the speed row is a readout of the product's own transport value.
    check(model.playbackSpeed == 2.0, "the workspace model carries the playback speed");
    check(model.outlineEnabled && layout.outlineButton.valid()
        && layout.outlineButton.inside(layout.topBar)
        && noOverlap(layout.outlineButton, layout.returnButton),
      "the workspace shows the active outline control in the top bar");
    const auto outlineHit = tf2::native::hitTestWorkspace(layout, model,
      layout.outlineButton.x + 1.0f, layout.outlineButton.y + 1.0f);
    check(outlineHit.kind == tf2::native::D2dWorkspaceHitKind::OutlineButton,
      "the outline button has its own hit target");
    const auto& damageButton = layout.damageModeButton;
    check(!model.stackDamageNumbers && damageButton.valid() && damageButton.inside(layout.topBar)
        && noOverlap(damageButton, layout.outlineButton) && noOverlap(damageButton, layout.returnButton),
      "the workspace shows the damage mode beside the outline control");
    const auto damageHit = tf2::native::hitTestWorkspace(layout, model,
      damageButton.x + 1.0f, damageButton.y + 1.0f);
    check(damageHit.kind == tf2::native::D2dWorkspaceHitKind::DamageModeButton,
      "the damage mode button has its own hit target");
    check(layout.speedSlowerButton.valid() && layout.speedReadout.valid()
        && layout.speedFasterButton.valid()
        && layout.speedSlowerButton.inside(layout.transport)
        && layout.speedReadout.inside(layout.transport)
        && layout.speedFasterButton.inside(layout.transport),
      "the speed group is placed in the timeline transport");
    check(layout.speedSlowerButton.x >= layout.tickButtons[1].right()
        && noOverlap(layout.speedFasterButton, layout.broadcastButton)
        && noOverlap(layout.speedFasterButton, layout.transportTime)
        && noOverlap(layout.speedFasterButton, layout.volumeButtons[0]),
      "the speed group follows the tick controls without overlapping the other controls");
    check(layout.speedReadout.x >= layout.speedSlowerButton.right() - 0.01f
        && layout.speedFasterButton.x >= layout.speedReadout.right() - 0.01f
        && noOverlap(layout.speedSlowerButton, layout.speedReadout)
        && noOverlap(layout.speedReadout, layout.speedFasterButton),
      "the speed readout sits between the slower and faster buttons");
    {
      const auto slowerHit = tf2::native::hitTestWorkspace(layout, model,
        layout.speedSlowerButton.x + 1.0f, layout.speedSlowerButton.y + 1.0f);
      const auto fasterHit = tf2::native::hitTestWorkspace(layout, model,
        layout.speedFasterButton.x + 1.0f, layout.speedFasterButton.y + 1.0f);
      check(slowerHit.kind == D2dWorkspaceHitKind::SpeedButton && slowerHit.index == 0
          && fasterHit.kind == D2dWorkspaceHitKind::SpeedButton && fasterHit.index == 1,
        "each playback-speed button has its own hit target");
      const auto readoutHit = tf2::native::hitTestWorkspace(layout, model,
        layout.speedReadout.x + 1.0f, layout.speedReadout.y + 1.0f);
      check(readoutHit.kind == D2dWorkspaceHitKind::None,
        "the playback-speed readout is text, not a control");
    }
    for (int index = 0; index < 3; ++index) {
      const auto& button = layout.volumeButtons[index];
      check(button.valid() && button.inside(layout.transport)
          && noOverlap(button, layout.playButton), "volume controls fit beside play");
      const auto hit = tf2::native::hitTestWorkspace(layout, model, button.x + 1.0f, button.y + 1.0f);
      check(hit.kind == tf2::native::D2dWorkspaceHitKind::VolumeButton
          && hit.index == index, "each volume control has its own hit target");
    }
    check(layout.anomalyList.inside(layout.anomalyPanel) && model.visibleAnomalies.size() == 2u,
      "the sidebar displays anomaly rows alongside the scene");
    const auto anomalyHit = tf2::native::hitTestWorkspace(layout, model,
      layout.anomalyList.x + 1.0f, layout.anomalyList.y + 1.0f);
    check(anomalyHit.kind == tf2::native::D2dWorkspaceHitKind::AnomalyRow && anomalyHit.index == 0,
      "the sidebar anomaly points to the corresponding source row");
    const auto reviewHit = tf2::native::hitTestWorkspace(layout, model,
      layout.reviewButton.x + 1.0f, layout.reviewButton.y + 1.0f);
    check(reviewHit.kind == tf2::native::D2dWorkspaceHitKind::ReviewStart,
      "the sidebar review button is actionable");

    const auto popup = tf2::native::computeWorkspaceLayout(940u, 640u, 1.0f, true,
      tf2::native::kWorkspacePlayerPanelWidth, true);
    D2dWorkspaceModel popupModel;
    tf2::native::composeWorkspace(input, popup, popupModel);
    check(popup.anomalyPanel.inside(popup.viewport)
        && popup.anomalyPanel.w < popup.viewport.w && popup.anomalyPanel.h < popup.viewport.h
        && popupModel.tracksVisible,
      "results open inside the workspace above the playback controls");
    const auto popupHit = tf2::native::hitTestWorkspace(popup, popupModel,
      popup.anomalyList.x + 1.0f, popup.anomalyList.y + 1.0f);
    check(popupHit.kind == tf2::native::D2dWorkspaceHitKind::AnomalyRow && popupHit.index == 0,
      "the floating results keep the source row index for playback seeking");

    // A click on the playhead's own cell must answer with the tick it paints.
    const auto strip = model.strip;
    const float playheadY = strip.trackY + strip.trackH * 0.5f;
    const auto playheadHit = tf2::native::hitTestWorkspace(layout, model,
      strip.playheadX, playheadY);
    check(playheadHit.kind == D2dWorkspaceHitKind::StripTick,
      "a click on the track answers a tick");
    check(playheadHit.serverTick >= strip.firstServerTick
        && playheadHit.serverTick <= strip.lastServerTick,
      "the answered tick is inside the strip's range");

    // A click on a player row answers that row, and its entity is the row's.
    const std::vector<UiRectF> rows = tf2::native::workspacePlayerRows(layout,
      model.players);
    check(!rows.empty(), "the player column lists the players that fit");
    if (!rows.empty()) {
      const auto rowHit = tf2::native::hitTestWorkspace(layout, model,
        rows[0].x + 4.0f * scale, rows[0].y + rows[0].h * 0.5f);
      check(rowHit.kind == D2dWorkspaceHitKind::PlayerRow,
        "a click on a player row answers that row");
      check(rowHit.index == 0, "the row index is the one that was clicked");
    }

    // Nothing under the bar but off every control is not a hit.
    const auto missHit = tf2::native::hitTestWorkspace(layout, model,
      layout.client.w * 0.5f, layout.topBar.bottom() + 2.0f * scale);
    check(missHit.kind == D2dWorkspaceHitKind::None,
      "a click on empty workspace answers nothing");
  }

  // An empty input composes nothing: a shell that never got a timeline must not
  // paint a strip out of an all-zero report.
  {
    const auto layout = tf2::native::computeWorkspaceLayout(940u, 640u, 1.0f);
    check(layout.launcherButton.inside(layout.topBar)
        && noOverlap(layout.launcherButton, layout.returnButton),
      "back to player and analysis both fit in the top bar");
    {
      tf2::native::MatchTimelineReport events;
      events.valid = true;
      events.firstServerTick = 1100;
      events.lastServerTick = 2500;
      events.serverToEntryOffset = 1000;
      tf2::native::D2dWorkspaceInput playback;
      playback.timeline = &events;
      playback.playbackEndTick = 5000;
      playback.tickRate = 66.0;
      playback.playheadPlaybackTick = 1700;
      D2dWorkspaceModel viewport;
      tf2::native::composeWorkspace(playback, layout, viewport, 2000, 500, false);
      check(viewport.viewFrom == 2000 && !viewport.playheadInView,
        "paused manual browsing keeps its requested window");
      playback.playing = true;
      tf2::native::composeWorkspace(playback, layout, viewport, 2000, 500, false);
      check(viewport.viewFrom == 2500 && viewport.playheadInView && viewport.overviewLast == 6000,
        "playing pages beyond the last match event up to the end of the recording");
    }
    D2dWorkspaceModel model;
    tf2::native::composeWorkspace(D2dWorkspaceInput{}, layout, model);
    check(!model.tracksVisible, "an empty input composes no tracks");
    check(!model.review.active, "an empty input composes no banner");
    check(tf2::native::hitTestWorkspace(layout, model, 100.0f, 300.0f).kind
        == D2dWorkspaceHitKind::None, "an empty model answers no click");
  }

  {
    const auto layout = tf2::native::computeWorkspaceLayout(940u, 640u, 1.0f, false);
    D2dWorkspaceInput input;
    input.playheadPlaybackTick = 700;
    input.playbackEndTick = 2000;
    D2dWorkspaceModel model;
    tf2::native::composeWorkspace(input, layout, model);
    check(model.tracksVisible && model.strip.firstServerTick == 0
        && model.strip.lastServerTick == 2000 && model.serverToEntryOffset == 0
        && model.strip.bands.empty() && model.strip.marks.empty(),
      "the skipped analysis strip spans the recording with no analysis marks");
    if (model.tracksVisible) {
      const auto hit = tf2::native::hitTestWorkspace(layout, model, model.strip.playheadX,
        model.strip.trackY);
      check(hit.kind == D2dWorkspaceHitKind::StripTick && hit.serverTick == 700,
        "the playback-only playhead maps back to an entry tick");
    }
  }

  // The banner is a control of its own: its buttons answer before the strip does.
  {
    auto scopedTimeline = syntheticTimeline();
    scopedTimeline.kills[0].attackerUserid = 10;
    scopedTimeline.kills[0].attackerKnown = true;
    scopedTimeline.kills[0].attackerName = u8"皮革warrior";
    scopedTimeline.kills[0].victimName = u8"椎名立希";
    scopedTimeline.kills[0].attackerClass = 3;
    scopedTimeline.kills[0].victimClass = 5;
    scopedTimeline.kills[1].victimUserid = 10;
    scopedTimeline.kills[2].attackerUserid = 20;
    D2dWorkspaceInput input;
    input.timeline = &scopedTimeline;
    input.playheadPlaybackTick = 2000;
    input.followOnlyKills = true;
    input.followedEntity = 1;
    input.players = {{1, 2, 1, 125, 125, true, "alpha", 10},
      {2, 3, 5, 125, 125, true, "beta", 20}};
    const auto layout = tf2::native::computeWorkspaceLayout(940u, 640u, 1.0f);
    D2dWorkspaceModel model;
    tf2::native::composeWorkspace(input, layout, model);
    check(model.strip.ticksRed == 1 && model.strip.ticksBlu == 1,
      "the focused timeline includes the player's kill and death");
    check(model.killTicks.size() == 2
        && model.killTicks[0].above && model.killTicks[0].focusedKill
        && model.killTicks[1].below && !model.killTicks[1].focusedKill,
      "the workspace separates the followed player's kills and deaths at the midline");
    input.playbackEndTick = 12000;
    input.durationSeconds = 120.0;
    input.timelinePointerX = model.killTicks[0].x;
    input.timelinePointerY = layout.strip.y + layout.strip.h * 0.27f;
    input.view.valid = true;
    input.view.entity = input.followedEntity;
    input.view.presence = {{1200, 1300, 1}, {1301, 1500, 2}, {1501, 1600, 0}, {1601, 1800, 1}};
    tf2::native::composeWorkspace(input, layout, model);
    check(model.killTooltip == (tf2::native::uiEnglish() ? L"0:05  皮革warrior（Soldier） killed 椎名立希（Medic）  ·  tf_projectile_rocket" : L"0:05  皮革warrior（Soldier） 击杀 椎名立希（Medic）  ·  tf_projectile_rocket"),
      "the timeline tooltip uses the recorded names, weapon and playback time");
    check(model.presenceSpans.size() == 3
        && model.presenceSpans[0].second && !model.presenceSpans[1].second && model.presenceSpans[2].second
        && model.presenceSpans[1].first.right() < model.presenceSpans[2].first.x,
      "the followed player bar distinguishes alive and dead and leaves unknown intervals empty");
    input.timelinePointerY = layout.strip.y + layout.strip.h * 0.47f;
    tf2::native::composeWorkspace(input, layout, model);
    check(model.killTooltip.empty(), "hovering the opposite side does not select a kill");
    input.followedEntity = 2;
    tf2::native::composeWorkspace(input, layout, model);
    check(model.strip.ticksRed == 1 && model.strip.ticksBlu == 0,
      "switching players filters the kill marks immediately");
    input.followOnlyKills = false;
    tf2::native::composeWorkspace(input, layout, model);
    check(model.strip.ticksRed == 4 && model.strip.ticksBlu == 3,
      "turning off the filter shows all kills");
  }
  {
    auto gapTimeline = syntheticTimeline();
    gapTimeline.roundSegments = {
      {1000, 1750, 2, true},
      {1900, 2600, 3, true},
      {2750, 3000, 0, false},
    };
    D2dWorkspaceInput input;
    input.timeline = &gapTimeline;
    input.playheadPlaybackTick = 1200;
    const auto layout = tf2::native::computeWorkspaceLayout(940u, 640u, 1.0f);
    D2dWorkspaceModel model;
    tf2::native::composeWorkspace(input, layout, model);
    check(model.roundBars.size() == 3
        && model.roundBars[0].winnerTeam == 2
        && model.roundBars[1].winnerTeam == 3
        && model.roundBars[2].winnerTeam == 0,
      "workspace round win bars preserve RED, BLU, and draw/open winner states");
    check(model.roundGaps.size() == 2
        && model.roundGaps[0].x > model.roundBars[0].x
        && model.roundGaps[0].w > 0.5f,
      "workspace round gaps open cleanly between round win and next round start");
    input.timelinePointerX = model.roundBars[1].x + model.roundBars[1].w * 0.5f;
    input.timelinePointerY = layout.strip.y + 4.0f;
    tf2::native::composeWorkspace(input, layout, model);
    check(model.roundBars[1].hovered && model.roundTooltip.find(L"R2") != std::wstring::npos
        && model.roundTooltip.find(L"BLU") != std::wstring::npos,
      "hovering round win bar emits round tooltip with round index and winning team");
  }
  {
    const auto layout = tf2::native::computeWorkspaceLayout(940u, 640u, 1.0f);
    D2dWorkspaceInput input;
    const auto reviewTimeline = syntheticTimeline();
    input.timeline = &reviewTimeline;
    input.playheadPlaybackTick = 2000;
    tf2::native::TimelineReviewView review;
    review.active = true;
    review.index = 1;
    review.count = 4;
    review.startTick = 2000;
    review.endTick = 2300;
    input.review = review;
    D2dWorkspaceModel model;
    tf2::native::composeWorkspace(input, layout, model);
    check(model.review.active, "an active review composes a banner");
    check(!model.review.buttons.empty(), "the banner carries its buttons");
    if (!model.review.buttons.empty()) {
      const tf2::native::TimelineHudShape& button = model.review.buttons[0];
      const auto buttonHit = tf2::native::hitTestWorkspace(layout, model,
        button.x + button.w * 0.5f, button.y + button.h * 0.5f);
      check(buttonHit.kind == D2dWorkspaceHitKind::ReviewButton,
        "a click on a banner button is a button, not a tick");
      check(buttonHit.index == 0, "the banner answers the button that was clicked");
      check(button.y >= layout.reviewBar.y - 0.01f,
        "the banner's buttons land inside the reserved band");
    }
  }

  // A short client gives the tracks up rather than drawing a sliver of them.
  {
    const auto shortLayout = tf2::native::computeWorkspaceLayout(940u, 120u, 1.0f);
    check(shortLayout.valid, "a short workspace is still a valid frame");
    check(!shortLayout.strip.valid(), "a short client gives the strip up");
    check(!shortLayout.reviewBar.valid(), "a short client gives the banner up too");
  }
}

void checkModeGating() {
  using Ask = tf2::native::ShellModeRequest::D2dAsk;
  // Owner 2026-12-04: D2D is the default. A run that names no shell switch gets
  // the Direct2D shell, and "default" in a trace now means "nobody asked".
  const auto defaultMode = tf2::native::resolveShellMode({});
  check(defaultMode.valid, "default mode is valid");
  check(defaultMode.mode == tf2::native::ShellMode::D2D,
    "default mode is the Direct2D shell");
  check(std::string(defaultMode.reason) == "d2d-default", "default reason is named");

  const auto d2d = tf2::native::resolveShellMode({Ask::On, false, false, false});
  check(d2d.valid && d2d.mode == tf2::native::ShellMode::D2D, "--ui-shell-d2d on selects D2D");
  check(std::string(d2d.reason) == "d2d", "an explicit ask says so");
  check(std::string(tf2::native::shellModeName(d2d.mode)) == "d2d", "mode name is d2d");

  // "off" is not "unstated" any more: it is the shortest way to ask for Win32.
  const auto off = tf2::native::resolveShellMode({Ask::Off, false, false, false});
  check(off.valid && off.mode == tf2::native::ShellMode::LegacyWin32,
    "--ui-shell-d2d off selects the Win32 shell");
  check(std::string(off.reason) == "legacy", "--ui-shell-d2d off reports legacy");

  const auto legacy = tf2::native::resolveShellMode({Ask::Unstated, true, false, false});
  check(legacy.valid && legacy.mode == tf2::native::ShellMode::LegacyWin32,
    "--ui-shell-legacy selects the Win32 shell");
  check(std::string(legacy.reason) == "legacy", "legacy reason is named");

  const auto bothOff = tf2::native::resolveShellMode({Ask::Off, true, false, false});
  check(bothOff.valid && bothOff.mode == tf2::native::ShellMode::LegacyWin32,
    "--ui-shell-d2d off beside --ui-shell-legacy agrees");

  const auto conflict = tf2::native::resolveShellMode({Ask::On, true, false, false});
  check(!conflict.valid, "d2d and legacy together are refused");

  const auto hidden = tf2::native::resolveShellMode({Ask::On, false, true, false});
  check(hidden.valid && hidden.mode == tf2::native::ShellMode::LegacyWin32,
    "--hidden-window keeps the scripted legacy path");
  check(std::string(hidden.reason) == "scripted", "scripted reason is named");

  // The gate that matters most for the pins: a scripted run that says nothing
  // about the shell must still land on Win32.
  const auto hiddenDefault = tf2::native::resolveShellMode({Ask::Unstated, false, true, false});
  check(hiddenDefault.valid && hiddenDefault.mode == tf2::native::ShellMode::LegacyWin32,
    "--hidden-window alone never enters D2D");
  check(std::string(hiddenDefault.reason) == "scripted-default",
    "a scripted default says so");

  const auto capture = tf2::native::resolveShellMode({Ask::On, false, false, true});
  check(capture.valid && capture.mode == tf2::native::ShellMode::LegacyWin32,
    "--capture-* keeps the scripted legacy path");

  const auto captureDefault = tf2::native::resolveShellMode({Ask::Unstated, false, false, true});
  check(captureDefault.valid && captureDefault.mode == tf2::native::ShellMode::LegacyWin32,
    "--capture-* alone never enters D2D");
}

// ---------------------------------------------------------------------------
// Smoke: a hidden window, one frame, one Present.
// ---------------------------------------------------------------------------
tf2::native::UiSnapshot g_smokeSnapshot;
int g_smokeSeeks = 0;
int g_smokeActivatedAnomaly = -1;
std::int32_t g_smokeLastSeekTick = -1;
int g_smokeFollows = 0;
std::int32_t g_smokeFollowEntity = -2;
int g_smokeReviewButtons = 0;
int g_smokeReviewButton = -1;
int g_smokeToggles = 0;

tf2::native::UiSnapshot smokeSnapshot(void*) {
  return g_smokeSnapshot;
}

void smokeOpenFile(void*) {}
void smokeOpenRecent(void*, std::size_t) {}
void smokeCancelImport(void*) {}
void smokeCloseWindow(void*) {}

// The workspace arm: the strip only exists once a timeline arrives, so this is
// the reading that proves the shell asks for it and not just paints the bar.
void smokeWorkspaceData(void*, tf2::native::D2dWorkspaceInput& input) {
  static const auto timeline = syntheticTimeline();
  input.timeline = g_smokeSnapshot.skipMotionAnalysis ? nullptr : &timeline;
  input.playbackEndTick = g_smokeSnapshot.ticks;
  input.playheadPlaybackTick = 2000;
  input.followedEntity = 1;
  input.players = {
    tf2::native::D2dPlayerRow{1, 2, 1, 125, 125, true, "alpha"},
    tf2::native::D2dPlayerRow{2, 3, 5, 0, 125, false, "beta"}};
  tf2::native::TimelineReviewView review;
  review.active = true;
  review.index = 0;
  review.count = 2;
  review.startTick = 2000;
  review.endTick = 2040;
  if (!g_smokeSnapshot.skipMotionAnalysis) {
    input.review = review;
    input.anomalies = {{0, 2030, 2040}};
  }
}

bool smokeSeekTick(void*, std::int32_t playbackTick) {
  ++g_smokeSeeks;
  g_smokeLastSeekTick = playbackTick;
  return true;
}

void smokeFollowEntity(void*, std::int32_t entity) {
  ++g_smokeFollows;
  g_smokeFollowEntity = entity;
}

void smokeReviewAction(void*, int button) {
  ++g_smokeReviewButtons;
  g_smokeReviewButton = button;
}

void smokeToggleReview(void*) { ++g_smokeToggles; }

// The row activation the workspace entry depends on: the shell only moves on when
// the product accepted the row, so a stub that always accepts is what lets the
// smoke arm reach the workspace at all.
bool smokeActivateRow(void*, std::size_t index) {
  return index < 8u;
}

LRESULT CALLBACK smokeWindowProc(HWND window, UINT message, WPARAM wParam,
    LPARAM lParam) {
  return DefWindowProcW(window, message, wParam, lParam);
}

bool runSmoke(const std::wstring& tfRoot) {
  const HINSTANCE instance = GetModuleHandleW(nullptr);
  const wchar_t* className = L"TF2D2DShellProbeWindow";
  WNDCLASSW windowClass{};
  windowClass.hInstance = instance;
  windowClass.lpfnWndProc = smokeWindowProc;
  windowClass.lpszClassName = className;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  if (!RegisterClassW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    std::cerr << "FAIL smoke: RegisterClassW\n";
    ++g_failures;
    return false;
  }
  HWND window = CreateWindowExW(0, className, L"d2d-shell-probe",
    WS_OVERLAPPEDWINDOW, 0, 0, 960, 680, nullptr, nullptr, instance, nullptr);
  if (!window) {
    std::cerr << "FAIL smoke: CreateWindowExW\n";
    ++g_failures;
    return false;
  }

  RECT client{};
  GetClientRect(window, &client);
  const unsigned width = static_cast<unsigned>(client.right > 0 ? client.right : 940);
  const unsigned height = static_cast<unsigned>(client.bottom > 0 ? client.bottom : 640);

  DXGI_SWAP_CHAIN_DESC desc{};
  desc.BufferCount = 2;
  desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.OutputWindow = window;
  desc.SampleDesc.Count = 1;
  desc.Windowed = TRUE;
  desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
  Microsoft::WRL::ComPtr<IDXGISwapChain> swapChain;
  // Direct2D interop requires BGRA support on the shared device.
  const UINT deviceFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  HRESULT result = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE,
    nullptr, deviceFlags, levels, static_cast<UINT>(std::size(levels)),
    D3D11_SDK_VERSION, &desc, swapChain.GetAddressOf(), device.GetAddressOf(),
    nullptr, context.GetAddressOf());
  if (FAILED(result)) {
    result = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP,
      nullptr, deviceFlags, levels, static_cast<UINT>(std::size(levels)),
      D3D11_SDK_VERSION, &desc, swapChain.GetAddressOf(), device.GetAddressOf(),
      nullptr, context.GetAddressOf());
  }
  if (FAILED(result) || !device || !context || !swapChain) {
    std::cerr << "FAIL smoke: D3D11CreateDeviceAndSwapChain\n";
    ++g_failures;
    DestroyWindow(window);
    return false;
  }

  g_smokeSnapshot = tf2::native::UiSnapshot{};
  g_smokeSnapshot.screen = tf2::native::UiScreen::Opening;
  g_smokeSnapshot.importStatus = tf2::native::ImportStatus::Idle;
  g_smokeSnapshot.tfRoot = tfRoot;
  g_smokeSnapshot.tfRootAvailable = !tfRoot.empty();
  g_smokeSnapshot.clientWidth = width;
  g_smokeSnapshot.clientHeight = height;
  g_smokeSnapshot.recentDemos = {L"D:/demos/one.dem", L"D:/demos/two.dem"};

  tf2::native::D2dRuntimeCallbacks callbacks;
  callbacks.user = nullptr;
  callbacks.snapshot = &smokeSnapshot;
  callbacks.openFile = &smokeOpenFile;
  callbacks.openRecent = &smokeOpenRecent;
  callbacks.cancelImport = &smokeCancelImport;
  callbacks.closeWindow = &smokeCloseWindow;
  callbacks.activateRow = &smokeActivateRow;
  callbacks.playDemo = [](void*) {
    if (g_smokeSnapshot.screen == tf2::native::UiScreen::Opening) return false;
    g_smokeSnapshot.screen = tf2::native::UiScreen::Player;
    return true;
  };
  callbacks.workspaceData = &smokeWorkspaceData;
  callbacks.seekTick = &smokeSeekTick;
  callbacks.activateAnomaly = [](void*, int index) { g_smokeActivatedAnomaly = index; };
  callbacks.followEntity = &smokeFollowEntity;
  callbacks.reviewAction = &smokeReviewAction;
  callbacks.toggleReview = &smokeToggleReview;
  static std::vector<int> volumeActions;
  volumeActions.clear();
  callbacks.changeVolume = [](void*, int deltaPercent) {
    volumeActions.push_back(deltaPercent);
  };

  tf2::native::D2dShellRuntime runtime;
  check(runtime.enable(callbacks, window), "runtime enables");
  runtime.render(device.Get(), context.Get(), swapChain.Get(), width, height);
  if (!runtime.lastError().empty()) {
    std::wcerr << L"smoke lastError=" << runtime.lastError() << L"\n";
  }
  check(runtime.frameCount() == 1u, "smoke composed exactly one frame");
  check(runtime.lastError().empty(), "smoke frame has no draw error");
  check(runtime.handleMessage(window, WM_MOUSEMOVE, 0,
      MAKELPARAM(20, 20)), "startup chrome consumes mouse move");
  const HRESULT present = swapChain->Present(0, 0);
  check(SUCCEEDED(present), "smoke frame presents");

  // The workspace picture. A demo carrying anomalies is what the panel lists.
  // A loaded session is itself the way in: the controller is on the player
  // screen with a path for it, and the shell has to follow -- the owner's
  // 2026-12-04 report was exactly a demo playing behind a launcher that stayed.
  check(runtime.stage() == tf2::native::ShellStage::Startup,
    "the empty shell sits on the launcher");
  const auto launchLayout = tf2::native::computeStartupLayout(width, height,
    static_cast<float>(GetDpiForWindow(window)) / 96.0f, 2u);
  const auto& playDemo = launchLayout.playDemoButton;
  const LPARAM playPoint = MAKELPARAM(static_cast<int>(playDemo.x + playDemo.w / 2),
    static_cast<int>(playDemo.y + playDemo.h / 2));
  auto clickPlayDemo = [&] {
    runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, playPoint);
    runtime.handleMessage(window, WM_LBUTTONUP, 0, playPoint);
  };
  g_smokeSnapshot.demoPath = L"D:/demos/one.dem";
  g_smokeSnapshot.importStatus = tf2::native::ImportStatus::Indexing;
  clickPlayDemo();
  check(runtime.stage() == tf2::native::ShellStage::Startup,
    "declining playback during analysis keeps the launcher open");
  g_smokeSnapshot.screen = tf2::native::UiScreen::ImportReview;
  g_smokeSnapshot.importStatus = tf2::native::ImportStatus::Complete;
  check(runtime.stage() == tf2::native::ShellStage::Startup,
    "analyzed demo waits on the results screen");
  clickPlayDemo();
  check(runtime.stage() == tf2::native::ShellStage::Workspace && !g_smokeSnapshot.playing,
    "play demo with zero anomalies enters the workspace paused");
  runtime.handleMessage(window, WM_KEYDOWN, VK_ESCAPE, 0);
  clickPlayDemo();
  check(runtime.stage() == tf2::native::ShellStage::Workspace,
    "returning to results allows playing the same demo again");
  runtime.handleMessage(window, WM_KEYDOWN, VK_ESCAPE, 0);
  g_smokeSnapshot.screen = tf2::native::UiScreen::Player;
  g_smokeSnapshot.demoPath = L"D:/demos/one.dem";
  g_smokeSnapshot.mapName = "ctf_2fort";
  g_smokeSnapshot.ticks = 13200;
  g_smokeSnapshot.tick = 2000;
  g_smokeSnapshot.playing = true;
  g_smokeSnapshot.motionAnalysis.valid = true;
  g_smokeSnapshot.motionAnalysis.anomalies = {
    tf2::native::UiMotionAnomaly{0, 12000, 12040, 40, -1, 40.0},
    tf2::native::UiMotionAnomaly{1, 6000, 6010, 10, 13, 220.0}};
  g_smokeSnapshot.motionAnalysis.hints = {
    tf2::native::UiMotionAnomaly{2, 400, 401, 1, 5, 140.0}};
  g_smokeSnapshot.motionAnalysis.stalls = 1;
  g_smokeSnapshot.motionAnalysis.teleports = 1;
  g_smokeSnapshot.motionAnalysis.sharpTurns = 1;
  g_smokeSnapshot.playerNames = {
    tf2::native::UiPlayerName{1, "alpha", 2, 1, 125, 125, true},
    tf2::native::UiPlayerName{2, "beta", 3, 5, 0, 125, false}};

  const auto startupLayout = tf2::native::computeStartupLayout(width, height,
    1.0f, 0u);
  const auto startupRows = tf2::native::buildAnomalyRows(
    tf2::native::buildResultRows(g_smokeSnapshot.motionAnalysis),
    g_smokeSnapshot.playerNames, tf2::native::AnomalyFilter::All);
  check(startupRows.size() == 3u, "smoke snapshot lists three anomalies");
  const auto listLayout = tf2::native::computeAnomalyListLayout(startupLayout,
    startupRows.size(), 0);
  check(!startupLayout.valid || !listLayout.rows.empty(),
    "the anomaly list has a row to click at this size");
  runtime.render(device.Get(), context.Get(), swapChain.Get(), width, height);
  check(runtime.stage() == tf2::native::ShellStage::Workspace,
    "a loaded session lands on the workspace without anyone clicking");
  check(runtime.lastError().empty(), "the workspace frame has no draw error");
  check(runtime.frameCount() == 2u, "smoke composed the workspace frame too");
  swapChain->Present(0, 0);

  // Exercise the results window while the recording remains visible.
  {
    const auto workspace = tf2::native::computeWorkspaceLayout(width, height,
      static_cast<float>((unsigned)GetDpiForWindow(window)) / 96.0f);
    check(workspace.returnButton.valid(),
      "the workspace bar lays out a return button");
    check(workspace.returnButton.inside(workspace.topBar),
      "the return button sits in the bar");
    if (workspace.returnButton.valid()) {
      const LPARAM buttonPoint = MAKELPARAM(
        static_cast<int>(workspace.returnButton.x
          + workspace.returnButton.w * 0.5f),
        static_cast<int>(workspace.returnButton.y
          + workspace.returnButton.h * 0.5f));
      tf2::native::D2dWorkspaceInput input;
      smokeWorkspaceData(nullptr, input);
      tf2::native::D2dWorkspaceModel model;
      tf2::native::composeWorkspace(input, workspace, model);
      const auto hit = tf2::native::hitTestWorkspace(workspace, model,
        static_cast<float>(static_cast<int>(workspace.returnButton.x
          + workspace.returnButton.w * 0.5f)),
        static_cast<float>(static_cast<int>(workspace.returnButton.y
          + workspace.returnButton.h * 0.5f)));
      check(hit.kind == tf2::native::D2dWorkspaceHitKind::ReturnButton,
        "the bar button hit-tests as the return button");
      runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, buttonPoint);
      const bool consumed = runtime.handleMessage(window, WM_LBUTTONUP, 0,
        buttonPoint);
      check(consumed, "the return button click is consumed by the shell");
      check(runtime.stage() == tf2::native::ShellStage::Workspace,
        "the results button keeps the recording visible");
    }
  }

  runtime.render(device.Get(), context.Get(), swapChain.Get(), width, height);
  check(runtime.stage() == tf2::native::ShellStage::Workspace && runtime.lastError().empty(),
    "the results window renders over the workspace");
  const float dpiScale = static_cast<float>(GetDpiForWindow(window)) / 96.0f;
  const auto popup = tf2::native::computeWorkspaceLayout(width, height, dpiScale, true,
    tf2::native::kWorkspacePlayerPanelWidth, true);
  const LPARAM resultPoint = MAKELPARAM(static_cast<int>(popup.anomalyList.x + 4.0f),
    static_cast<int>(popup.anomalyList.y + 4.0f));
  check(runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, resultPoint)
      && runtime.handleMessage(window, WM_LBUTTONUP, 0, resultPoint)
      && runtime.stage() == tf2::native::ShellStage::Workspace
      && g_smokeActivatedAnomaly == 0,
    "clicking a result activates its source row and keeps the recording open");

  // F12 toggles the review machine; the shell must hand it over, not keep it.
  check(runtime.handleMessage(window, WM_KEYDOWN, VK_F12, 0),
    "F12 is consumed in the workspace");
  check(g_smokeToggles == 1, "F12 asks the product to toggle the review");

  // A click on the strip answers a tick and asks the product to seek it, with
  // the entry-tick conversion already applied.
  {
    const auto workspace = tf2::native::computeWorkspaceLayout(width, height,
      static_cast<float>((unsigned)GetDpiForWindow(window)) / 96.0f);
    tf2::native::D2dWorkspaceInput input;
    smokeWorkspaceData(nullptr, input);
    tf2::native::D2dWorkspaceModel model;
    tf2::native::composeWorkspace(input, workspace, model);
    if (model.tracksVisible && workspace.strip.valid()) {
      const float clickX = model.strip.playheadX;
      const float clickY = model.strip.trackY + model.strip.trackH * 0.5f;
      const LPARAM stripPoint = MAKELPARAM(static_cast<int>(clickX),
        static_cast<int>(clickY));
      // What the click answers is the cell under the pointer, which is what the
      // hit test says -- not necessarily the playhead's own tick. WM_* carries
      // integers, so the expectation is taken at the truncated point: the
      // playhead sits on a cell edge and the pixel below it is the cell before.
      const auto expected = tf2::native::hitTestWorkspace(workspace, model,
        static_cast<float>(static_cast<int>(clickX)),
        static_cast<float>(static_cast<int>(clickY)));
      runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, stripPoint);
      runtime.handleMessage(window, WM_LBUTTONUP, 0, stripPoint);
      check(g_smokeSeeks == 1, "a strip click asks the product to seek");
      check(g_smokeLastSeekTick >= 0,
        "the seek tick is a playback tick, never negative");
      check(expected.kind == tf2::native::D2dWorkspaceHitKind::StripTick,
        "the smoke strip point is on the tick axis");
      check(g_smokeLastSeekTick
          == expected.serverTick - model.serverToEntryOffset,
        "the seek tick is the clicked server tick minus the entry offset");
    }
    for (const auto& button : workspace.volumeButtons) {
      check(button.valid() && button.right() <= workspace.viewport.right(),
        "volume control fits under the viewport");
      if (!button.valid()) continue;
      const LPARAM point = MAKELPARAM(static_cast<int>(button.x + button.w * 0.5f),
        static_cast<int>(button.y + button.h * 0.5f));
      check(runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, point),
        "volume press is consumed by the shell");
      check(runtime.handleMessage(window, WM_LBUTTONUP, 0, point),
        "volume release is consumed by the shell");
    }
    check(volumeActions == std::vector<int>{-5, 0, 5},
      "volume buttons request decrease, mute toggle, and increase in order");

    // And a player row click asks the product to follow that entity.
    const auto rows = tf2::native::workspacePlayerRows(workspace,
      model.players);
    if (!rows.empty()) {
      const LPARAM rowPoint = MAKELPARAM(
        static_cast<int>(rows[0].x + 4.0f),
        static_cast<int>(rows[0].y + rows[0].h * 0.5f));
      runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, rowPoint);
      runtime.handleMessage(window, WM_LBUTTONUP, 0, rowPoint);
      check(g_smokeFollows == 1, "a player row click asks the product to follow");
      check(g_smokeFollowEntity == 1, "the followed entity is the row's entity");
    }
  }

  g_smokeSnapshot.skipMotionAnalysis = true;
  runtime.render(device.Get(), context.Get(), swapChain.Get(), width, height);
  {
    const auto layout = tf2::native::computeWorkspaceLayout(width, height, dpiScale, false);
    tf2::native::D2dWorkspaceInput input;
    smokeWorkspaceData(nullptr, input);
    tf2::native::D2dWorkspaceModel model;
    tf2::native::composeWorkspace(input, layout, model);
    check(model.tracksVisible, "the unanalysed recording has a playback strip");
    if (model.tracksVisible) {
      const LPARAM start = MAKELPARAM(static_cast<int>(model.strip.playheadX),
        static_cast<int>(model.strip.trackY));
      const LPARAM end = MAKELPARAM(static_cast<int>(model.strip.trackX1 + 18.0f),
        static_cast<int>(model.strip.trackY - model.strip.h));
      const int previousSeeks = g_smokeSeeks;
      check(runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, start),
        "the rendered unanalysed timeline accepts a mouse press");
      runtime.handleMessage(window, WM_MOUSEMOVE, MK_LBUTTON, end);
      check(runtime.handleMessage(window, WM_LBUTTONUP, 0, end)
          && g_smokeSeeks == previousSeeks + 1
          && g_smokeLastSeekTick == g_smokeSnapshot.ticks,
        "dragging the unanalysed timeline seeks to the final tick on release");
    }
  }

  // Esc leaves the workspace and the next frame is the panel again.
  check(runtime.handleMessage(window, WM_KEYDOWN, VK_ESCAPE, 0),
    "Esc is consumed in the workspace");
  check(runtime.stage() == tf2::native::ShellStage::Startup,
    "Esc returns to the startup panel");
  runtime.render(device.Get(), context.Get(), swapChain.Get(), width, height);
  check(runtime.stage() == tf2::native::ShellStage::Startup,
    "Esc's launcher also survives the next frame");
  check(runtime.frameCount() == 5u, "the launcher frame after Esc was composed");
  g_smokeFrames = runtime.frameCount();
  runtime.disable();
  DestroyWindow(window);
  return g_failures == 0u;
}

std::wstring defaultTfRoot() {
  const std::filesystem::path candidate =
    L"D:/SteamLibrary/steamapps/common/Team Fortress 2/tf";
  std::error_code error;
  return std::filesystem::exists(candidate, error)
    ? candidate.wstring() : std::wstring();
}

// Task A: the player-column splitter must be a real drag, not a one-shot click.
// This arm drives the runtime's own state machine on a hidden window and reads
// the width back through the public accessor.
void checkWorkspaceSplitterDrag() {
  const HINSTANCE instance = GetModuleHandleW(nullptr);
  const wchar_t* className = L"TF2D2DShellProbeDragWindow";
  WNDCLASSW windowClass{};
  windowClass.hInstance = instance;
  windowClass.lpfnWndProc = smokeWindowProc;
  windowClass.lpszClassName = className;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  if (!RegisterClassW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    check(false, "splitter drag window class registers");
    return;
  }
  HWND window = CreateWindowExW(0, className, L"d2d-shell-probe-drag",
    WS_POPUP, 0, 0, 940, 640, nullptr, nullptr, instance, nullptr);
  if (!window) {
    check(false, "splitter drag window creates");
    return;
  }
  static tf2::native::UiSnapshot dragSnapshot;
  dragSnapshot = tf2::native::UiSnapshot{};
  dragSnapshot.screen = tf2::native::UiScreen::ImportReview;
  dragSnapshot.importStatus = tf2::native::ImportStatus::Complete;
  dragSnapshot.demoPath = L"D:/demos/drag.dem";
  dragSnapshot.recentDemos = {L"D:/demos/drag.dem"};
  RECT client{};
  GetClientRect(window, &client);
  dragSnapshot.clientWidth = static_cast<unsigned>(client.right);
  dragSnapshot.clientHeight = static_cast<unsigned>(client.bottom);

  tf2::native::D2dRuntimeCallbacks callbacks;
  callbacks.user = nullptr;
  callbacks.snapshot = [](void*) -> tf2::native::UiSnapshot { return dragSnapshot; };
  callbacks.playDemo = [](void*) {
    if (dragSnapshot.screen == tf2::native::UiScreen::Opening) return false;
    dragSnapshot.screen = tf2::native::UiScreen::Player;
    return true;
  };
  tf2::native::D2dShellRuntime runtime;
  check(runtime.enable(callbacks, window), "splitter drag runtime enables");
  const unsigned dpi = GetDpiForWindow(window);
  const float scale = (dpi >= 48u && dpi <= 768u)
    ? static_cast<float>(dpi) / 96.0f : 1.0f;
  const unsigned width = static_cast<unsigned>(client.right);
  const unsigned height = static_cast<unsigned>(client.bottom);
  const auto startLayout = tf2::native::computeStartupLayout(width, height, scale,
    dragSnapshot.recentDemos.size());
  check(startLayout.valid, "splitter drag arm lays out the launcher");
  if (startLayout.valid) {
    const auto& play = startLayout.playDemoButton;
    const LPARAM playPoint = MAKELPARAM(static_cast<int>(play.x + play.w * 0.5f),
      static_cast<int>(play.y + play.h * 0.5f));
    runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, playPoint);
    runtime.handleMessage(window, WM_LBUTTONUP, 0, playPoint);
  }
  check(runtime.stage() == tf2::native::ShellStage::Workspace,
    "splitter drag arm reaches the workspace");
  if (runtime.stage() != tf2::native::ShellStage::Workspace) {
    DestroyWindow(window);
    return;
  }
  const auto layout = tf2::native::computeWorkspaceLayout(width, height, scale);
  check(layout.valid && layout.playerPanel.valid(),
    "splitter drag arm has a player column");
  if (!layout.playerPanel.valid()) {
    DestroyWindow(window);
    return;
  }
  check(almostEqual(runtime.workspacePlayerPanelWidth(),
    tf2::native::kWorkspacePlayerPanelWidth),
    "the player column starts at the historical width");
  const int splitterX = static_cast<int>(layout.playerPanel.x);
  const int dragY = static_cast<int>(layout.playerPanel.y + 40.0f * scale);
  check(runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON,
    MAKELPARAM(splitterX, dragY)), "pressing the splitter is consumed");
  const int movedX = splitterX - static_cast<int>(40.0f * scale);
  const LPARAM movePoint = MAKELPARAM(movedX, dragY);
  check(runtime.handleMessage(window, WM_MOUSEMOVE, MK_LBUTTON, movePoint),
    "dragging the splitter is consumed");
  check(runtime.handleMessage(window, WM_LBUTTONUP, 0, movePoint),
    "releasing the splitter is consumed");
  const float grown = runtime.workspacePlayerPanelWidth();
  check(grown > tf2::native::kWorkspacePlayerPanelWidth + 1.0f,
    "dragging left grows the player column");
  check(almostEqual(grown, tf2::native::kWorkspacePlayerPanelWidth + 40.0f / scale, 2.5f),
    "the splitter tracks the cursor in DIPs");
  const auto grownLayout = tf2::native::computeWorkspaceLayout(width, height, scale,
    true, grown);
  check(grownLayout.valid
      && almostEqual(grownLayout.playerPanel.w, grown * scale, 2.5f)
      && almostEqual(grownLayout.viewport.w + grownLayout.playerPanel.w,
        static_cast<float>(width)),
    "the runtime width reaches the laid-out frame");
  DestroyWindow(window);
}

// Task B: the launcher exposes the workspace's match table behind a "data / F8"
// control. This arm drives the runtime on a hidden window and reads matchStatsOpen()
// back, so a dead button or a broken key handler reds the gate instead of shipping.
void checkStartupMatchStatsToggle() {
  const HINSTANCE instance = GetModuleHandleW(nullptr);
  const wchar_t* className = L"TF2D2DShellProbeStatsWindow";
  WNDCLASSW windowClass{};
  windowClass.hInstance = instance;
  windowClass.lpfnWndProc = smokeWindowProc;
  windowClass.lpszClassName = className;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  if (!RegisterClassW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    check(false, "match-stats window class registers");
    return;
  }
  HWND window = CreateWindowExW(0, className, L"d2d-shell-probe-stats",
    WS_POPUP, 0, 0, 940, 640, nullptr, nullptr, instance, nullptr);
  if (!window) {
    check(false, "match-stats window creates");
    return;
  }
  static tf2::native::UiSnapshot statsSnapshot;
  statsSnapshot = tf2::native::UiSnapshot{};
  statsSnapshot.screen = tf2::native::UiScreen::ImportReview;
  statsSnapshot.importStatus = tf2::native::ImportStatus::Complete;
  statsSnapshot.demoPath = L"D:/demos/stats.dem";
  statsSnapshot.recentDemos = {L"D:/demos/stats.dem"};
  static tf2::native::DemoMatchStats stats;
  stats = tf2::native::DemoMatchStats{};
  stats.valid = true;
  stats.kills = 7;
  stats.redWins = 1;
  RECT client{};
  GetClientRect(window, &client);
  statsSnapshot.clientWidth = static_cast<unsigned>(client.right);
  statsSnapshot.clientHeight = static_cast<unsigned>(client.bottom);

  tf2::native::D2dRuntimeCallbacks callbacks;
  callbacks.user = nullptr;
  callbacks.snapshot = [](void*) -> tf2::native::UiSnapshot { return statsSnapshot; };
  callbacks.matchStats = [](void*) -> const tf2::native::DemoMatchStats* {
    return &stats;
  };
  tf2::native::D2dShellRuntime runtime;
  check(runtime.enable(callbacks, window), "match-stats runtime enables");
  const unsigned dpi = GetDpiForWindow(window);
  const float scale = (dpi >= 48u && dpi <= 768u)
    ? static_cast<float>(dpi) / 96.0f : 1.0f;
  const unsigned width = static_cast<unsigned>(client.right);
  const unsigned height = static_cast<unsigned>(client.bottom);
  const auto layout = tf2::native::computeStartupLayout(width, height, scale, 1u);
  check(layout.valid && layout.matchStatsButton.valid(),
    "match-stats arm lays out the launcher");
  if (layout.valid) {
    const auto& button = layout.matchStatsButton;
    const LPARAM buttonPoint = MAKELPARAM(
      static_cast<int>(button.x + button.w * 0.5f),
      static_cast<int>(button.y + button.h * 0.5f));
    check(runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, buttonPoint),
      "pressing the match-stats button is consumed");
    check(runtime.handleMessage(window, WM_LBUTTONUP, 0, buttonPoint),
      "releasing the match-stats button is consumed");
    check(runtime.matchStatsOpen(), "the match-stats button opens the table");
    const HWND statsPopup = FindWindowW(L"TF2DemoMatchStatsWindow", nullptr);
    check(statsPopup && GetWindow(statsPopup, GW_OWNER) == window && IsWindowVisible(statsPopup),
      "the match table opens in a visible owned top-level window");
    check(runtime.stage() == tf2::native::ShellStage::Startup,
      "the match table leaves the launcher open");
    runtime.handleMessage(window, WM_KEYDOWN, VK_F8, 0);
    check(!runtime.matchStatsOpen(), "F8 closes the match table");
    runtime.handleMessage(window, WM_KEYDOWN, VK_F8, 0);
    check(runtime.matchStatsOpen(), "F8 reopens the match table");
    const HWND reopenedPopup = FindWindowW(L"TF2DemoMatchStatsWindow", nullptr);
    if (reopenedPopup) SendMessageW(reopenedPopup, WM_KEYDOWN, VK_ESCAPE, 0);
    check(reopenedPopup && !runtime.matchStatsOpen() && !IsWindow(reopenedPopup),
      "Escape from the match window closes it");
    check(runtime.stage() == tf2::native::ShellStage::Startup,
      "dismissing the match table stays on the launcher");
    runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, buttonPoint);
    runtime.handleMessage(window, WM_LBUTTONUP, 0, buttonPoint);
    const auto& footer = layout.footer;
    const LPARAM footerPoint = MAKELPARAM(
      static_cast<int>(footer.x + footer.w * 0.5f),
      static_cast<int>(footer.y + footer.h * 0.5f));
    runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, footerPoint);
    runtime.handleMessage(window, WM_LBUTTONUP, 0, footerPoint);
    check(runtime.matchStatsOpen(), "the match window stays open when interacting with the launcher");
  }

  HWND bareWindow = CreateWindowExW(0, className, L"d2d-shell-probe-stats-bare",
    WS_POPUP, 0, 0, 940, 640, nullptr, nullptr, instance, nullptr);
  if (bareWindow) {
    tf2::native::D2dRuntimeCallbacks bareCallbacks;
    bareCallbacks.user = nullptr;
    bareCallbacks.snapshot = [](void*) -> tf2::native::UiSnapshot { return statsSnapshot; };
    tf2::native::D2dShellRuntime bare;
    check(bare.enable(bareCallbacks, bareWindow), "bare match-stats runtime enables");
    const auto bareLayout = tf2::native::computeStartupLayout(width, height, scale, 1u);
    if (bareLayout.valid) {
      const auto& button = bareLayout.matchStatsButton;
      const LPARAM buttonPoint = MAKELPARAM(
        static_cast<int>(button.x + button.w * 0.5f),
        static_cast<int>(button.y + button.h * 0.5f));
      bare.handleMessage(bareWindow, WM_LBUTTONDOWN, MK_LBUTTON, buttonPoint);
      bare.handleMessage(bareWindow, WM_LBUTTONUP, 0, buttonPoint);
      bare.handleMessage(bareWindow, WM_KEYDOWN, VK_F8, 0);
      check(!bare.matchStatsOpen(), "the match table stays closed without stats");
    }
    DestroyWindow(bareWindow);
  }
  DestroyWindow(window);
}

}  // namespace

// Task 7: the playback-speed buttons must reach the transport clock, not just a
// field. This arm drives the runtime's own mouse path on a hidden window, feeds
// the factor the callback received into a PlaybackControl -- the same class the
// product's +/- keys and menu items request through -- and compares the ticks a
// one-second frame advance moves at 1x and at the speed the button asked for.
void checkWorkspaceSpeedButtons() {
  const HINSTANCE instance = GetModuleHandleW(nullptr);
  const wchar_t* className = L"TF2D2DShellProbeSpeedWindow";
  WNDCLASSW windowClass{};
  windowClass.hInstance = instance;
  windowClass.lpfnWndProc = smokeWindowProc;
  windowClass.lpszClassName = className;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  if (!RegisterClassW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    check(false, "speed button window class registers");
    return;
  }
  HWND window = CreateWindowExW(0, className, L"d2d-shell-probe-speed",
    WS_POPUP, 0, 0, 940, 640, nullptr, nullptr, instance, nullptr);
  if (!window) {
    check(false, "speed button window creates");
    return;
  }
  static tf2::native::UiSnapshot speedSnapshot;
  speedSnapshot = tf2::native::UiSnapshot{};
  speedSnapshot.screen = tf2::native::UiScreen::ImportReview;
  speedSnapshot.importStatus = tf2::native::ImportStatus::Complete;
  speedSnapshot.demoPath = L"D:/demos/speed.dem";
  speedSnapshot.recentDemos = {L"D:/demos/speed.dem"};
  RECT client{};
  GetClientRect(window, &client);
  speedSnapshot.clientWidth = static_cast<unsigned>(client.right);
  speedSnapshot.clientHeight = static_cast<unsigned>(client.bottom);

  // The transport the callback drives. The probe's callback is the product's
  // rule in miniature: multiply the live speed by the step, clamp it, and ask the
  // one PlaybackRequest path -- so what this arm proves is the shared path, not
  // a private arithmetic shortcut.
  static tf2::native::PlaybackControl speedControl;
  speedControl.clear();
  speedControl.setDemo(30000, tf2::native::PlaybackControl::kDefaultTickRate, -1,
    false, false);
  static double speedValue = 1.0;
  static int speedCallbacks = 0;

  tf2::native::D2dRuntimeCallbacks callbacks;
  callbacks.user = nullptr;
  callbacks.snapshot = [](void*) -> tf2::native::UiSnapshot { return speedSnapshot; };
  callbacks.playDemo = [](void*) {
    if (speedSnapshot.screen == tf2::native::UiScreen::Opening) return false;
    speedSnapshot.screen = tf2::native::UiScreen::Player;
    return true;
  };
  callbacks.togglePlayback = [](void*) {};
  callbacks.workspaceData = [](void*, tf2::native::D2dWorkspaceInput& input) {
    input.playbackSpeed = speedValue;
  };
  callbacks.changePlaybackSpeed = [](void*, double factor) {
    ++speedCallbacks;
    const double wanted = std::clamp(speedValue * factor, 0.125, 8.0);
    tf2::native::PlaybackRequest request;
    request.kind = tf2::native::PlaybackRequestKind::SetSpeed;
    request.speed = wanted;
    request.source = "probe";
    const tf2::native::PlaybackResult result = speedControl.request(request);
    speedValue = result.speedAfter;
  };
  tf2::native::D2dShellRuntime runtime;
  check(runtime.enable(callbacks, window), "speed button runtime enables");
  const unsigned dpi = GetDpiForWindow(window);
  const float scale = (dpi >= 48u && dpi <= 768u)
    ? static_cast<float>(dpi) / 96.0f : 1.0f;
  const unsigned width = static_cast<unsigned>(client.right);
  const unsigned height = static_cast<unsigned>(client.bottom);
  const auto startLayout = tf2::native::computeStartupLayout(width, height, scale,
    speedSnapshot.recentDemos.size());
  check(startLayout.valid, "speed button arm lays out the launcher");
  if (startLayout.valid) {
    const auto& play = startLayout.playDemoButton;
    const LPARAM playPoint = MAKELPARAM(static_cast<int>(play.x + play.w * 0.5f),
      static_cast<int>(play.y + play.h * 0.5f));
    runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, playPoint);
    runtime.handleMessage(window, WM_LBUTTONUP, 0, playPoint);
  }
  check(runtime.stage() == tf2::native::ShellStage::Workspace,
    "speed button arm reaches the workspace");
  if (runtime.stage() != tf2::native::ShellStage::Workspace) {
    DestroyWindow(window);
    return;
  }

  // Baseline: one wall-clock second at the default speed.
  speedControl.resetAccumulator();
  const std::int32_t baselineTicks = speedControl.advance(1.0);
  check(baselineTicks >= 66 && baselineTicks <= 67,
    "one second at the default speed advances one tick rate");

  const auto layout = tf2::native::computeWorkspaceLayout(width, height, scale);
  check(layout.speedSlowerButton.valid() && layout.speedFasterButton.valid(),
    "the workspace lays out the speed row for the runtime");
  if (!layout.speedFasterButton.valid()) {
    DestroyWindow(window);
    return;
  }
  const auto pressButton = [&](const tf2::native::UiRectF& button, const char* pressName,
      const char* releaseName) {
    const LPARAM point = MAKELPARAM(static_cast<int>(button.x + button.w * 0.5f),
      static_cast<int>(button.y + button.h * 0.5f));
    check(runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, point), pressName);
    check(runtime.handleMessage(window, WM_LBUTTONUP, 0, point), releaseName);
  };
  pressButton(layout.returnButton, "pressing analysis results is consumed",
    "releasing analysis results is consumed");
  check(runtime.stage() == tf2::native::ShellStage::Workspace,
    "analysis results keep the player workspace open");
  check(runtime.handleMessage(window, WM_KEYDOWN, VK_ESCAPE, 0)
      && runtime.stage() == tf2::native::ShellStage::Workspace,
    "Escape closes the results while leaving the recording on screen");
  const int beforeFaster = speedCallbacks;
  pressButton(layout.speedFasterButton, "pressing the faster speed button is consumed",
    "releasing the faster speed button is consumed");
  check(speedCallbacks == beforeFaster + 1,
    "the faster speed button fires the speed callback once");
  check(std::abs(speedValue - 2.0) < 1e-9,
    "the faster speed button doubles the transport speed");
  {
    tf2::native::D2dWorkspaceInput input;
    input.playbackSpeed = speedValue;
    tf2::native::D2dWorkspaceModel model;
    tf2::native::composeWorkspace(input, layout, model);
    check(model.playbackSpeed == speedValue,
      "the workspace readout carries the speed the callback requested");
  }
  speedControl.resetAccumulator();
  const std::int32_t fastTicks = speedControl.advance(1.0);
  check(fastTicks >= baselineTicks * 2 - 2 && fastTicks <= baselineTicks * 2 + 2,
    "the faster button changes the playback clock, not just a field");

  const int beforeSlower = speedCallbacks;
  pressButton(layout.speedSlowerButton, "pressing the slower speed button is consumed",
    "releasing the slower speed button is consumed");
  check(speedCallbacks == beforeSlower + 1,
    "the slower speed button fires the speed callback once");
  check(std::abs(speedValue - 1.0) < 1e-9,
    "the slower speed button halves the transport speed back to 1x");
  speedControl.resetAccumulator();
  const std::int32_t backTicks = speedControl.advance(1.0);
  check(backTicks == baselineTicks,
    "the slower button returns the playback clock to its baseline");

  // The readout is text: a click there must not reach the transport.
  const int beforeReadout = speedCallbacks;
  const LPARAM readoutPoint = MAKELPARAM(
    static_cast<int>(layout.speedReadout.x + layout.speedReadout.w * 0.5f),
    static_cast<int>(layout.speedReadout.y + layout.speedReadout.h * 0.5f));
  runtime.handleMessage(window, WM_LBUTTONDOWN, MK_LBUTTON, readoutPoint);
  runtime.handleMessage(window, WM_LBUTTONUP, 0, readoutPoint);
  check(speedCallbacks == beforeReadout && std::abs(speedValue - 1.0) < 1e-9,
    "a click on the speed readout leaves the transport alone");
  DestroyWindow(window);
}

void checkMinimapProjection() {
  const bool wasOpen = tf2::native::mapOverviewOpen();
  tf2::native::mapOverviewSetOpen(true);

  tf2::native::BasemapBounds bounds;
  bounds.minX = -512.0;
  bounds.minY = -256.0;
  bounds.maxX = 512.0;
  bounds.maxY = 256.0;
  bounds.valid = true;
  std::vector<std::uint8_t> rgba(64u * 32u * 4u, 255u);
  tf2::native::basemapSetBspFallback("test_nonsquare_1024x512", bounds, 64, 32, std::move(rgba));

  tf2::native::OverviewInput input;
  input.mapName = "test_nonsquare_1024x512";
  input.clientWidth = 1280;
  input.clientHeight = 720;
  input.sceneViewport = {0, 0, 1280, 720};
  input.players = {
    {1, 1, 2, "red_min", true, 125, 125, true, true, true, -512.0f, -256.0f, true, 0.0f, false, -1, true},
    {2, 2, 3, "blu_max", true, 200, 200, true, true, true, 512.0f, 256.0f, true, 180.0f, false, -1, true},
    {3, 4, 2, "red_mid", true, 175, 175, true, true, true, 128.0f, -64.0f, true, 90.0f, false, -1, true},
    {4, 7, 3, "blu_out", true, 150, 150, true, true, true, 900.0f, 0.0f, true, 45.0f, false, -1, true},
  };

  const tf2::native::OverviewDraw draw = tf2::native::mapOverviewCompose(nullptr, input, nullptr);
  check(draw.ready && draw.mappingValid && draw.basemapReady,
    "minimap-projection: centered compose resolves non-square basemap");
  check(draw.textureW > draw.textureH && std::abs(draw.textureW - 2 * draw.textureH) <= 2,
    "minimap-projection: 1024x512 world preserves 2:1 texture aspect");
  check(draw.iconsDrawn == 3 && draw.iconsOffMap == 1,
    "minimap-projection: in-bounds markers draw and out-of-bounds marker clips");

  const float texLeft = static_cast<float>(draw.textureX);
  const float texTop = static_cast<float>(draw.textureY);
  const float texRight = static_cast<float>(draw.textureX + draw.textureW);
  const float texBottom = static_cast<float>(draw.textureY + draw.textureH);

  int playerChipsChecked = 0;
  bool foundTitle = false;
  bool titleWithinHeader = false;
  for (const auto& prim : draw.primitives) {
    if (prim.kind == tf2::native::Renderer::HudPrimitiveKind::Rect
        && std::abs(prim.w - 16.0f) < 0.01f && std::abs(prim.h - 16.0f) < 0.01f) {
      const float cx = prim.x + prim.w * 0.5f;
      const float cy = prim.y + prim.h * 0.5f;
      check(cx >= texLeft - 0.5f && cx <= texRight + 0.5f
          && cy >= texTop - 0.5f && cy <= texBottom + 0.5f,
        "minimap-projection: player marker center lies inside [textureX..textureX+W] x [textureY..textureY+H]");
      ++playerChipsChecked;
    } else if (prim.kind == tf2::native::Renderer::HudPrimitiveKind::Text
        && prim.text == "test_nonsquare_1024x512") {
      foundTitle = true;
      titleWithinHeader = prim.y >= static_cast<float>(draw.screenY)
        && prim.y + prim.h <= static_cast<float>(draw.mapY)
        && prim.y + prim.h <= texTop
        && prim.x >= static_cast<float>(draw.screenX)
        && prim.x + prim.w <= static_cast<float>(draw.screenX + draw.screenSide);
    }
  }
  check(playerChipsChecked == 3,
    "minimap-projection: verified all three in-bounds player markers");
  check(foundTitle && titleWithinHeader,
    "minimap-projection: centered map title stays inside top header bar without overlapping map");

  tf2::native::basemapClearBspFallback();
  tf2::native::mapOverviewSetOpen(wasOpen);
}

int main(int argc, char** argv) {
  bool selfTest = true;
  bool smoke = false;
  bool english = false;
  std::wstring tfRoot;
  for (int index = 1; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "--self-test") {
      selfTest = true;
    } else if (argument == "--english") {
      english = true;
    } else if (argument == "--smoke") {
      smoke = true;
      selfTest = false;
    } else if (argument == "--tf-root" && index + 1 < argc) {
      const std::string narrow = argv[++index];
      const int length = MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(), -1,
        nullptr, 0);
      if (length > 1) {
        std::wstring wide(static_cast<std::size_t>(length), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(), -1, wide.data(), length);
        wide.resize(static_cast<std::size_t>(length - 1));
        tfRoot = wide;
      }
    } else {
      std::cerr << "unknown argument: " << argument << "\n";
      return 2;
    }
  }
  tf2::native::setUiEnglish(english);
  if (tfRoot.empty()) tfRoot = defaultTfRoot();

  if (selfTest) {
    using tf2::native::UiTextId;
    for (int index = 0; index < static_cast<int>(UiTextId::Count); ++index) {
      check(*tf2::native::uiText(static_cast<UiTextId>(index)) != L'\0', "registered UI text is nonempty");
    }
    check(std::wcscmp(tf2::native::uiText(UiTextId::StatusCamFirstPerson),
      english ? L"First person" : L"第一人称") == 0, "camera label uses the selected language");
    checkPalette();
    checkLayout();
    checkRecentModel();
    checkStatusAndView();
    checkHitTesting();
    checkAnomalyRowModel();
    checkResultActivation();
    checkAnomalyPanelLayout();
    checkIntegrityAndStages();
    checkWorkspace();
    {
      using ReviewKind = tf2::native::TimelineReviewCommand::Kind;
      tf2::native::TimelineReviewMachine review;
      review.setAnomalies({{0, 200, 210}, {0, 400, 410}}, 100, 500);
      review.startPaused(350, 66.6667);
      auto commands = review.takeCommands();
      check(commands.size() == 2 && commands[0].kind == ReviewKind::Seek
        && commands[0].tick == 100 && commands[1].kind == ReviewKind::Pause
        && commands[1].paused, "review starts paused at the clamped lead tick");
      review.step(1);
      commands = review.takeCommands();
      check(commands.size() == 2 && commands[0].kind == ReviewKind::Seek
        && commands[0].tick == 267 && commands[1].kind == ReviewKind::Pause
        && commands[1].paused, "next review item pauses two recording seconds early");
      check(review.restoreTick() == 350, "review navigation keeps the original playback tick");
    }
    checkWorkspaceSplitterDrag();
    checkStartupMatchStatsToggle();
    checkWorkspaceSpeedButtons();
    checkModeGating();
    checkMinimapProjection();
  {
    // 4-theme verification (Original, Morning, Night, Christmas) + non-overlap frame check
    const auto savedTheme = tf2::native::uiTheme();
    check(savedTheme == tf2::native::UiTheme::Original, "default theme is Original");
    check(tf2::native::nextUiTheme(tf2::native::UiTheme::Original) == tf2::native::UiTheme::Morning, "next theme Original->Morning");
    check(tf2::native::nextUiTheme(tf2::native::UiTheme::Morning) == tf2::native::UiTheme::Night, "next theme Morning->Night");
    check(tf2::native::nextUiTheme(tf2::native::UiTheme::Night) == tf2::native::UiTheme::Christmas, "next theme Night->Christmas");
    check(tf2::native::nextUiTheme(tf2::native::UiTheme::Christmas) == tf2::native::UiTheme::Original, "next theme Christmas->Original");
    check(tf2::native::parseUiTheme(L"morning") == tf2::native::UiTheme::Morning, "parseUiTheme morning");
    check(tf2::native::parseUiTheme(L"night") == tf2::native::UiTheme::Night, "parseUiTheme night");
    check(tf2::native::parseUiTheme(L"christmas") == tf2::native::UiTheme::Christmas, "parseUiTheme christmas");
    check(!tf2::native::uiThemeIsDark(tf2::native::UiTheme::Morning), "Morning is light theme");
    check(tf2::native::uiThemeIsDark(tf2::native::UiTheme::Night), "Night is dark theme");
    check(tf2::native::uiThemeIsDark(tf2::native::UiTheme::Christmas), "Christmas is dark festive theme");
    for (int i = 0; i < 4; ++i) {
      const auto t = static_cast<tf2::native::UiTheme>(i);
      tf2::native::setUiTheme(t);
      const auto st = tf2::native::computeStartupLayout(1280u, 800u, 1.0f, 3u);
      check(st.valid && st.themeButton.valid(), "startup layout valid with themeButton for theme");
      const auto ws = tf2::native::computeWorkspaceLayout(1280u, 800u, 1.0f);
      check(ws.valid && ws.themeButton.valid(), "workspace layout valid with themeButton for theme");
      if (t == tf2::native::UiTheme::Christmas) {
        // Christmas outer frame rim (10px) must keep topBar, viewport, and title clear of lights & top-left Santa TF2 logo
        check(ws.topBar.x >= 9.9f && ws.topBar.y >= 9.9f, "Christmas topBar inset from outer fairy-lights rim");
        check(ws.viewport.x >= 9.9f && ws.viewport.y >= 53.9f, "Christmas viewport clear of outer lights and top-left logo");
        check(ws.title.x >= 55.0f, "Christmas title clear of top-left cartoon TF2 Santa-hat logo");
        check(ws.topBar.right() <= 1270.1f, "Christmas topBar right inset from right fairy-lights rim");
        check(st.brand.x >= 45.0f && st.brand.y >= 10.0f, "Christmas startup brand clear of outer fairy-lights rim and top-left Santa TF2 logo");
        check(st.tagline.x >= 45.0f, "Christmas startup tagline clear of top-left Santa TF2 logo");
      }
    }
    tf2::native::setUiTheme(savedTheme);
  }
    if (g_failures == 0u) {
      std::cout << "SELFTEST=PASS checks=" << g_checks << "\n";
    }
  }
  if (smoke) {
    runSmoke(tfRoot);
    if (g_failures == 0u) {
      std::cout << "SMOKE=PASS checks=" << g_checks
      << " frames=" << g_smokeFrames << "\n";
    }
  }
  if (g_failures != 0u) {
    std::cout << "D2D-SHELL=FAIL failures=" << g_failures
      << " checks=" << g_checks << "\n";
    return 1;
  }
  return 0;
}
