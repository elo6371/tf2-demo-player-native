// Owner ruling 2026-12-03 (task list item 16, plan B): Direct2D infrastructure
// and the 940x640 startup window (docs/design-previews/09-1).
//
// The pure half of this file (palette, layout, recent-list model, mode gating,
// hit testing, status text) knows nothing about D2D and is asserted by
// native/tools/d2d_shell_probe.cpp at 96/144/192 DPI. The device half binds D2D
// to the renderer's existing D3D11 device and DXGI swap chain -- no second
// device, no second window -- and is called from the renderer's pre-present hook
// so it draws after the world pass and before Present.

#include "ui_strings.h"
#include "ui_d2d.h"
#include "ui_christmas_decor.h"
#include "map_overview.h"

#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <d2d1helper.h>
#include <d3d11.h>
#include <dwrite_3.h>
#include <dxgi.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace tf2::native {
namespace {
constexpr double kWorkspaceSpeedPresets[] = {0.25, 0.5, 1.0, 2.0, 4.0};
constexpr std::int32_t kTimelineMinWindowTicks = 5 * 66;
constexpr int kTimelinePresetSeconds[] = {0, 300, 60, 30, 10};
constexpr std::int32_t kTimelineDefaultWindowTicks = 10 * 60 * 66;
constexpr std::array<const wchar_t*, 10> kPlayerClassNames{
  L"", L"Scout", L"Sniper", L"Soldier", L"Demoman", L"Medic",
  L"Heavy", L"Pyro", L"Spy", L"Engineer"};

using Microsoft::WRL::ComPtr;

std::uint32_t colourRgb(std::uint32_t rgb) {
  return rgb & 0x00FFFFFFu;
}

std::wstring widenUtf8(const std::string& text) {
  if (text.empty()) return {};
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(),
    static_cast<int>(text.size()), nullptr, 0);
  if (length <= 0) return {};
  std::wstring out(static_cast<std::size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
    out.data(), length);
  return out;
}

std::wstring formatDuration(float seconds) {
  if (!(seconds > 0.0f)) return L"—";
  const int total = static_cast<int>(seconds + 0.5f);
  const int minutes = total / 60;
  const int remainder = total % 60;
  std::wstring out = std::to_wstring(minutes) + L":";
  if (remainder < 10) out += L"0";
  out += std::to_wstring(remainder);
  return out;
}

// Task 7: the playback-speed readout. The transport only ever moves by halving or
// doubling, so every speed is 0.125 * 2^n up to 8 and three decimals is exact;
// trailing zeros are trimmed so 1x does not read as 1.000x.
std::wstring formatPlaybackSpeed(double speed) {
  if (!(speed > 0.0) || !std::isfinite(speed)) return L"1×";
  const long long milli = static_cast<long long>(speed * 1000.0 + 0.5);
  std::wstring text = std::to_wstring(milli / 1000);
  const long long fraction = milli % 1000;
  if (fraction > 0) {
    std::wstring digits = std::to_wstring(fraction + 1000).substr(1);
    while (!digits.empty() && digits.back() == L'0') digits.pop_back();
    text += L"." + digits;
  }
  return text + L"×";
}

bool samePath(const std::filesystem::path& left, const std::filesystem::path& right) {
  if (left.empty() || right.empty()) return false;
  return left.lexically_normal() == right.lexically_normal();
}

UiRectF place(const UiRectF& origin, float scale, float x, float y, float w, float h) {
  UiRectF result;
  result.x = origin.x + x * scale;
  result.y = origin.y + y * scale;
  result.w = w * scale;
  result.h = h * scale;
  return result;
}

D2D1_COLOR_F d2dColour(const UiColor& colour) {
  D2D1_COLOR_F result{};
  result.r = colour.r;
  result.g = colour.g;
  result.b = colour.b;
  result.a = colour.a;
  return result;
}

D2D1_COLOR_F paletteBrush(UiPalette token) {
  return d2dColour(uiPaletteColor(token));
}

D2D1_RECT_F d2dRect(const UiRectF& rect) {
  return D2D1::RectF(rect.x, rect.y, rect.right(), rect.bottom());
}

// Font slot indices. The names are the product's three text roles; the DPI
// scale is folded into the point size when the formats are rebuilt.
enum class FontSlot {
  Brand = 0,
  Tagline,
  Label,
  Title,
  Body,
  Small,
  Status,
  Count
};

DWRITE_FONT_WEIGHT slotWeight(FontSlot slot) {
  switch (slot) {
    case FontSlot::Brand:
    case FontSlot::Title:
      return DWRITE_FONT_WEIGHT_BOLD;
    case FontSlot::Tagline:
    case FontSlot::Label:
      return DWRITE_FONT_WEIGHT_SEMI_BOLD;
    default:
      return DWRITE_FONT_WEIGHT_NORMAL;
  }
}

float slotBaseSize(FontSlot slot) {
  switch (slot) {
    case FontSlot::Brand: return 34.0f;
    case FontSlot::Tagline: return 14.0f;
    case FontSlot::Label: return 13.0f;
    case FontSlot::Title: return 22.0f;
    case FontSlot::Body: return 15.0f;
    case FontSlot::Small: return 12.5f;
    case FontSlot::Status: return 14.0f;
    default: return 12.0f;
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// Palette
// ---------------------------------------------------------------------------
std::uint32_t UiColor::rgb() const {
  const auto channel = [](float value) -> std::uint32_t {
    const float clamped = (std::max)(0.0f, (std::min)(1.0f, value));
    return static_cast<std::uint32_t>(clamped * 255.0f + 0.5f) & 0xFFu;
  };
  return (channel(r) << 16) | (channel(g) << 8) | channel(b);
}

std::uint32_t uiPaletteRgb(UiPalette token) {
  return uiThemePaletteRgb(uiTheme(), token);
}

UiColor uiPaletteColor(UiPalette token) {
  const std::uint32_t rgb = colourRgb(uiPaletteRgb(token));
  UiColor colour;
  colour.r = static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f;
  colour.g = static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f;
  colour.b = static_cast<float>(rgb & 0xFFu) / 255.0f;
  colour.a = 1.0f;
  return colour;
}

// ---------------------------------------------------------------------------
// Mode gating
// ---------------------------------------------------------------------------
ShellModeDecision resolveShellMode(const ShellModeRequest& request) {
  ShellModeDecision decision;
  const bool d2dOn = request.d2d == ShellModeRequest::D2dAsk::On;
  const bool d2dOff = request.d2d == ShellModeRequest::D2dAsk::Off;
  if (d2dOn && request.legacyOn) {
    decision.mode = ShellMode::LegacyWin32;
    decision.valid = false;
    decision.reason = "conflict";
    return decision;
  }
  // Ask for both spellings of the Win32 shell and there is nothing to argue
  // about: --ui-shell-d2d off already means legacy, so --ui-shell-legacy beside
  // it is agreement, not a conflict.
  if (request.hiddenWindow || request.capturePath) {
    decision.mode = ShellMode::LegacyWin32;
    decision.reason = d2dOn ? "scripted"
      : (request.legacyOn || d2dOff ? "legacy" : "scripted-default");
    return decision;
  }
  if (request.legacyOn || d2dOff) {
    decision.mode = ShellMode::LegacyWin32;
    decision.reason = "legacy";
    return decision;
  }
  decision.mode = ShellMode::D2D;
  decision.reason = d2dOn ? "d2d" : "d2d-default";
  return decision;
}

const char* shellModeName(ShellMode mode) {
  return mode == ShellMode::D2D ? "d2d" : "legacy";
}

// ---------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------
StartupLayout computeStartupLayout(unsigned clientWidth, unsigned clientHeight,
    float dpiScale, std::size_t recentCount) {
  StartupLayout layout;
  if (clientWidth == 0u || clientHeight == 0u) return layout;
  const float baseScale = dpiScale > 0.0f ? dpiScale : 1.0f;
  const bool xmas = uiTheme() == UiTheme::Christmas;
  const float xmasMargin = xmas ? (11.0f * baseScale) : 0.0f;
  const float availW = (std::max)(1.0f, static_cast<float>(clientWidth) - 2.0f * xmasMargin);
  const float availH = (std::max)(1.0f, static_cast<float>(clientHeight) - 2.0f * xmasMargin);
  const float fitWidth = availW / kStartupDesignWidth;
  const float fitHeight = availH / kStartupDesignHeight;
  const float scale = (std::min)(baseScale, (std::min)(fitWidth, fitHeight));
  if (!(scale > 0.0f) || !std::isfinite(scale)) return layout;

  const float contentWidth = kStartupDesignWidth * scale;
  const float contentHeight = kStartupDesignHeight * scale;
  UiRectF origin;
  origin.x = xmasMargin + (availW - contentWidth) * 0.5f;
  origin.y = xmasMargin + (availH - contentHeight) * 0.5f;

  layout.scale = scale;
  layout.background = UiRectF{0.0f, 0.0f, static_cast<float>(clientWidth),
    static_cast<float>(clientHeight)};
  const float xmasBrandShift = xmas ? 36.0f : 0.0f;
  layout.brand = place(origin, scale, 24.0f + xmasBrandShift, 14.0f, 560.0f - xmasBrandShift, 44.0f);
  layout.tagline = place(origin, scale, 24.0f + xmasBrandShift, 58.0f, 560.0f - xmasBrandShift, 20.0f);
  layout.themeButton = place(origin, scale, 738.0f, 22.0f, 94.0f, 28.0f);
  layout.languageButton = place(origin, scale, 840.0f, 22.0f, 76.0f, 28.0f);
  layout.leftColumn = place(origin, scale, 24.0f, 96.0f, 440.0f, 494.0f);
  layout.rightColumn = place(origin, scale, 488.0f, 96.0f, 428.0f, 494.0f);
  layout.dropZone = place(origin, scale, 24.0f, 96.0f, 440.0f, 96.0f);
  layout.dropText = place(origin, scale, 40.0f, 118.0f, 250.0f, 52.0f);
  layout.openButton = place(origin, scale, 318.0f, 124.0f, 130.0f, 40.0f);
  layout.recentLabel = place(origin, scale, 24.0f, 208.0f, 440.0f, 24.0f);
  layout.recentList = place(origin, scale, 24.0f, 236.0f, 440.0f, 354.0f);
  layout.selectedTitle = place(origin, scale, 488.0f, 96.0f, 428.0f, 36.0f);
  layout.statusPanel = place(origin, scale, 488.0f, 214.0f, 428.0f, 176.0f);
  layout.progressBar = place(origin, scale, 504.0f, 356.0f, 396.0f, 8.0f);
  layout.analyzeDemoButton = place(origin, scale, 504.0f, 311.0f, 118.0f, 34.0f);
  layout.playDemoButton = place(origin, scale, 632.0f, 311.0f, 118.0f, 34.0f);
  layout.analyzeMatchButton = place(origin, scale, 760.0f, 311.0f, 140.0f, 34.0f);
  layout.anomalyPanel = place(origin, scale, 488.0f, 402.0f, 428.0f, 188.0f);
  // Task B: the launcher's "data / F8" control sits under the button row, and the
  // overlay it opens borrows the free area under the status card.
  layout.matchStatsButton = place(origin, scale, 760.0f, 364.0f, 140.0f, 22.0f);
  layout.matchStatsPanel = place(origin, scale, 24.0f, 96.0f, 892.0f, 494.0f);
  layout.anomalyTitle = place(origin, scale, 504.0f, 410.0f, 396.0f, 18.0f);
  layout.anomalySummary = place(origin, scale, 504.0f, 432.0f, 396.0f, 18.0f);
  for (int chip = 0; chip < 4; ++chip) {
    layout.anomalyFilters[chip] = place(origin, scale,
      504.0f + static_cast<float>(chip) * 78.0f, 454.0f, 72.0f, 22.0f);
  }
  layout.anomalyIntegrity = place(origin, scale, 504.0f, 480.0f, 396.0f, 16.0f);
  layout.anomalyList = place(origin, scale, 504.0f, 500.0f, 396.0f, 80.0f);
  layout.footer = place(origin, scale, 24.0f, 602.0f, 892.0f, 34.0f);

  const std::size_t rows = (std::min)(recentCount, kStartupMaxRecent);
  layout.recentRows.reserve(rows);
  for (std::size_t index = 0; index < rows; ++index) {
    layout.recentRows.push_back(place(origin, scale, 24.0f,
      236.0f + static_cast<float>(index) * 44.0f, 440.0f, 40.0f));
  }

  // The containment/non-overlap contract the probe asserts. Kept here rather
  // than only in the probe: a layout that fails one of these has no consumer.
  bool valid = layout.background.valid() && layout.brand.inside(layout.background)
    && layout.tagline.inside(layout.background)
    && layout.leftColumn.inside(layout.background)
    && layout.rightColumn.inside(layout.background)
    && layout.dropZone.inside(layout.leftColumn)
    && layout.openButton.inside(layout.dropZone)
    && layout.recentLabel.inside(layout.leftColumn)
    && layout.recentList.inside(layout.leftColumn)
    && layout.selectedTitle.inside(layout.rightColumn)
    && layout.statusPanel.inside(layout.rightColumn)
    && layout.progressBar.inside(layout.statusPanel)
    && layout.analyzeDemoButton.inside(layout.statusPanel)
    && layout.playDemoButton.inside(layout.statusPanel)
    && layout.analyzeMatchButton.inside(layout.statusPanel)
    && layout.matchStatsButton.inside(layout.statusPanel)
    && layout.matchStatsPanel.inside(layout.background)
    && layout.anomalyPanel.inside(layout.rightColumn)
    && layout.anomalyTitle.inside(layout.anomalyPanel)
    && layout.anomalySummary.inside(layout.anomalyPanel)
    && layout.anomalyIntegrity.inside(layout.anomalyPanel)
    && layout.anomalyList.inside(layout.anomalyPanel)
    && layout.footer.inside(layout.background)
    && layout.leftColumn.right() <= layout.rightColumn.x
    && layout.brand.bottom() <= layout.leftColumn.y;
  for (const UiRectF& chip : layout.anomalyFilters) {
    valid = valid && chip.inside(layout.anomalyPanel);
  }
  for (const UiRectF& row : layout.recentRows) {
    valid = valid && row.inside(layout.recentList);
  }
  layout.valid = valid;
  return layout;
}

// ---------------------------------------------------------------------------
// Recent-demos model
// ---------------------------------------------------------------------------
std::vector<StartupRecentRow> buildStartupRecentRows(
    const std::vector<std::filesystem::path>& paths, std::size_t maxRows) {
  std::vector<StartupRecentRow> rows;
  const std::size_t limit = (std::min)(maxRows, kStartupMaxRecent);
  rows.reserve((std::min)(paths.size(), limit));
  for (std::size_t index = 0; index < paths.size() && rows.size() < limit; ++index) {
    const std::filesystem::path& path = paths[index];
    StartupRecentRow row;
    row.path = path;
    row.name = path.filename().wstring();
    if (row.name.empty()) row.name = path.wstring();
    std::error_code error;
    row.exists = std::filesystem::exists(path, error) && !error;
    const std::filesystem::path parent = path.parent_path();
    row.detail = parent.empty() ? std::wstring(L"—") : parent.wstring();
    row.analyzed = false;
    row.status = row.exists ? std::wstring(uiText(UiTextId::RecentPending))
                            : std::wstring(uiText(UiTextId::MissingFile));
    rows.push_back(std::move(row));
  }
  return rows;
}

StartupStatus buildStartupStatus(const UiSnapshot& snapshot) {
  StartupStatus status;
  const auto progressPercent = [](unsigned value) {
    const unsigned clamped = (std::min)(value, 100u);
    return static_cast<float>(clamped) / 100.0f;
  };
  switch (snapshot.screen) {
    case UiScreen::Opening:
      switch (snapshot.importStatus) {
        case ImportStatus::ReadingHeader:
          status.phase = uiText(UiTextId::Analyzing);
          status.detail = uiText(UiTextId::ReadHeader);
          status.progress = progressPercent(snapshot.importProgress);
          status.active = true;
          break;
        case ImportStatus::Indexing:
          status.phase = snapshot.preparingPlayback ? uiText(UiTextId::PreparePlayback) : uiText(UiTextId::Analyzing);
          status.detail = snapshot.preparingPlayback
            ? uiText(UiTextId::LoadAssets) : uiText(UiTextId::AnalyzePackets);
          status.progress = progressPercent(snapshot.importProgress);
          status.active = true;
          break;
        case ImportStatus::CancelRequested:
          status.phase = uiText(UiTextId::Cancelling);
          status.detail = uiText(UiTextId::CancelPending);
          status.active = true;
          break;
        case ImportStatus::Cancelled:
          status.phase = uiText(UiTextId::Cancelled);
          status.detail = uiText(UiTextId::RetryOpen);
          break;
        case ImportStatus::Failed:
          status.phase = uiText(UiTextId::AnalysisFailed);
          status.error = widenUtf8(snapshot.error);
          break;
        case ImportStatus::Complete:
          status.phase = uiText(UiTextId::AnalysisComplete);
          status.progress = 1.0f;
          status.complete = true;
          break;
        default:
          status.phase = uiText(UiTextId::OpenHint);
          status.detail = uiText(UiTextId::ChooseDemo);
          break;
      }
      break;
    case UiScreen::ImportReview:
      status.phase = uiText(UiTextId::AnalysisComplete);
      status.detail = uiText(UiTextId::AnalysisReady);
      status.progress = 1.0f;
      status.complete = true;
      break;
    case UiScreen::Player:
      status.phase = uiText(UiTextId::StatusPlaying);
      status.progress = 1.0f;
      status.complete = true;
      break;
    case UiScreen::Settings:
      status.phase = uiText(UiTextId::ToolSettings);
      status.detail = uiText(UiTextId::SettingsPanel);
      break;
    case UiScreen::Error:
      status.phase = uiText(UiTextId::OpenFailed);
      status.error = widenUtf8(snapshot.error);
      break;
    default:
      break;
  }
  status.integrity = buildIntegrityLine(snapshot);
  return status;
}

std::wstring buildIntegrityLine(const UiSnapshot& snapshot) {
  const UiIntegritySummary& integrity = snapshot.integrity;
  if (!integrity.valid) return uiText(UiTextId::IntegrityPending);
  const std::int32_t ticks = integrity.ticks > 0 ? integrity.ticks : snapshot.ticks;
  return L"Tick " + std::to_wstring(ticks)
    + uiText(UiTextId::TickBackwards) + std::to_wstring(integrity.tickBackwards)
    + uiText(UiTextId::ClockJumps) + std::to_wstring(integrity.clockJumps)
    + L" · " + uiText(UiTextId::StutterCount) + std::to_wstring(integrity.stalls)
    + uiText(UiTextId::AnomaliesCount) + std::to_wstring(integrity.anomalyCount)
    + uiText(UiTextId::KillsCount) + std::to_wstring(integrity.killCount)
    + uiText(UiTextId::RoundsCount) + std::to_wstring(integrity.roundCount);
}

StartupView buildStartupView(const UiSnapshot& snapshot, int selectedRecent) {
  StartupView view;
  view.brand = L"TF2 NATIVE";
  view.tagline = L"Demo Player";
  view.recent = buildStartupRecentRows(snapshot.recentDemos, kStartupMaxRecent);

  int selected = -1;
  if (!view.recent.empty()) {
    selected = (std::max)(0, (std::min)(selectedRecent,
      static_cast<int>(view.recent.size()) - 1));
  }
  view.selectedRecent = selected;

  const bool hasDemo = !snapshot.demoPath.empty();
  for (StartupRecentRow& row : view.recent) {
    if (hasDemo && samePath(row.path, snapshot.demoPath) && snapshot.motionAnalysis.valid) {
      row.analyzed = true;
      row.status = uiText(UiTextId::RecentAnalyzed);
    }
  }

  const std::wstring mapName = widenUtf8(snapshot.mapName);
  const std::wstring recording = widenUtf8(snapshot.recordingType);
  const std::wstring fileName = snapshot.demoPath.empty()
    ? (selected >= 0 ? view.recent[static_cast<std::size_t>(selected)].name : std::wstring())
    : snapshot.demoPath.filename().wstring();
  view.selectedTitle = !mapName.empty() ? mapName
    : (!fileName.empty() ? fileName : std::wstring(uiText(UiTextId::NoSelection)));
  view.mapLine = uiText(UiTextId::MapPrefix) + (mapName.empty() ? std::wstring(L"—") : mapName);
  view.typeLine = uiText(UiTextId::RecordingPrefix) + (recording.empty() ? std::wstring(L"—") : recording);
  view.lengthLine = snapshot.ticks > 0
    ? uiText(UiTextId::DurationPrefix) + formatDuration(snapshot.durationSeconds) + L" · "
      + std::to_wstring(snapshot.ticks) + L" tick"
    : std::wstring(uiText(UiTextId::DurationPending));
  view.pathLine = uiText(UiTextId::FilePrefix) + (fileName.empty() ? std::wstring(L"—") : fileName);

  view.status = buildStartupStatus(snapshot);
  const bool hasSelectedRecent = selected >= 0
    && view.recent[static_cast<std::size_t>(selected)].exists;
  const bool analyzingNow = snapshot.importStatus == ImportStatus::ReadingHeader
    || snapshot.importStatus == ImportStatus::Indexing
    || snapshot.importStatus == ImportStatus::CancelRequested;
  view.canAnalyzeDemo = !analyzingNow && !snapshot.preparingPlayback
    && (hasDemo || hasSelectedRecent);
  view.canPlayDemo = hasDemo && !snapshot.preparingPlayback && snapshot.screen != UiScreen::Error;
  if (view.status.error.empty() && !snapshot.error.empty()) {
    view.status.error = widenUtf8(snapshot.error);
  }
  view.analyzeMatch = snapshot.analyzeMatch;
  view.hasAnalysis = snapshot.motionAnalysis.valid;
  view.stalls = snapshot.motionAnalysis.stalls;
  view.teleports = snapshot.motionAnalysis.teleports;
  view.sharpTurns = snapshot.motionAnalysis.sharpTurns;
  if (view.hasAnalysis) {
    view.anomalySummary = uiText(UiTextId::StutterCount) + std::to_wstring(view.stalls)
      + uiText(UiTextId::TeleportCount) + std::to_wstring(view.teleports)
      + uiText(UiTextId::TurnCount) + std::to_wstring(view.sharpTurns);
  } else {
    view.anomalySummary = uiText(UiTextId::AnomalyPending);
  }
  view.tfRootLine = snapshot.tfRoot.wstring();
  view.tfRootAvailable = snapshot.tfRootAvailable && !view.tfRootLine.empty();
  return view;
}

// ---------------------------------------------------------------------------
// Anomaly list model (D2D step 3)
// ---------------------------------------------------------------------------
const char* anomalyFilterKey(AnomalyFilter filter) {
  switch (filter) {
    case AnomalyFilter::All: return "all";
    case AnomalyFilter::Stutter: return "stutter";
    case AnomalyFilter::Teleport: return "teleport";
    case AnomalyFilter::Turn: return "turn";
    default: return "unknown";
  }
}

std::wstring anomalyFilterLabel(AnomalyFilter filter) {
  switch (filter) {
    case AnomalyFilter::All: return uiText(UiTextId::AnomalyAny);
    case AnomalyFilter::Stutter: return uiText(UiTextId::AnomalyStutter);
    case AnomalyFilter::Teleport: return uiText(UiTextId::AnomalyTeleport);
    case AnomalyFilter::Turn: return uiText(UiTextId::AnomalyTurn);
    default: return uiText(UiTextId::PanelClassUnknown);
  }
}

bool anomalyFilterMatches(AnomalyFilter filter, int kind) {
  switch (filter) {
    case AnomalyFilter::All: return true;
    case AnomalyFilter::Stutter: return kind == 0;
    case AnomalyFilter::Teleport: return kind == 1;
    case AnomalyFilter::Turn: return kind == 2;
    default: return false;
  }
}

std::wstring anomalyKindLabel(int kind) {
  switch (kind) {
    case 0: return uiText(UiTextId::AnomalyStutter);
    case 1: return uiText(UiTextId::AnomalyTeleport);
    case 2: return uiText(UiTextId::AnomalyTurn);
    case 3: return uiText(UiTextId::AnomalyFastFire);
    case 4: return uiText(UiTextId::AnomalyPitch);
    case 5: return L"pSilent 静默自瞄";
    case 6: return L"Aimbot 暴力锁头";
    case 7: return L"Triggerbot 自动扳机";
    case 8: return L"Bhop 连跳脚本";
    case 9: return L"Wallhack 透视预瞄";
    case 10: return L"Crit-Hack 暴击操纵";
    case 11: return L"FakeLag 假卡回溯";
    case 12: return L"Anti-Backstab 反背刺";
    case 13: return L"Spinbot 陀螺反自瞄";
    default: return uiText(UiTextId::PanelClassUnknown);
  }
}

UiPalette anomalyKindPalette(int kind) {
  switch (kind) {
    case 1: return UiPalette::Accent;
    case 2:
    case 9: return UiPalette::Text;
    case 7:
    case 8: return UiPalette::Accent;
    case 0:
    case 3:
    case 4:
    case 5:
    case 6:
    case 10:
    case 11:
    case 12:
    case 13: return UiPalette::Bad;
    default: return UiPalette::Muted;
  }
}

std::wstring formatAnomalyRowTime(double seconds) {
  if (!(seconds >= 0.0)) return L"—";
  const int total = static_cast<int>(seconds);
  const int minutes = total / 60;
  const int remainder = total % 60;
  std::wstring out = std::to_wstring(minutes) + L":";
  if (remainder < 10) out += L"0";
  out += std::to_wstring(remainder);
  return out;
}

std::wstring formatAnomalyRowDuration(double seconds) {
  if (!(seconds >= 0.0)) return L"—";
  wchar_t buffer[32]{};
  _snwprintf_s(buffer, _TRUNCATE, L"%.1fs", seconds);
  return std::wstring(buffer);
}

std::vector<AnomalyRowView> filterAnomalyRows(const std::vector<AnomalyRowView>& rows,
    AnomalyFilter filter) {
  if (filter == AnomalyFilter::All) return rows;
  std::vector<AnomalyRowView> out;
  out.reserve(rows.size());
  for (const AnomalyRowView& row : rows) {
    if (anomalyFilterMatches(filter, row.kind)) out.push_back(row);
  }
  return out;
}

std::vector<AnomalyRowView> buildAnomalyRows(const std::vector<UiResultRow>& rows,
    const std::vector<UiPlayerName>& names, AnomalyFilter filter) {
  std::vector<AnomalyRowView> out;
  out.reserve(rows.size());
  const double tickRate = kResultTickRate > 0
    ? static_cast<double>(kResultTickRate) : 66.0;
  for (std::size_t index = 0; index < rows.size(); ++index) {
    const UiResultRow& row = rows[index];
    AnomalyRowView view;
    view.sourceIndex = static_cast<int>(index);
    view.kind = row.kind;
    view.severity = row.severity;
    view.confidence = row.confidence;
    view.startTick = row.startTick;
    view.endTick = row.endTick;
    view.durationTicks = row.durationTicks;
    view.seekTick = row.seekTick;
    view.entity = row.entity;
    view.startSeconds = static_cast<double>(row.startTick) / tickRate;
    view.durationSeconds = static_cast<double>(row.durationTicks) / tickRate;
    view.type = anomalyKindLabel(row.kind);
    if (!row.contextTag.empty()) view.tag = widenUtf8(row.contextTag);
    view.player = L"—";
    if (row.entity >= 0) {
      for (const UiPlayerName& name : names) {
        if (name.entity == row.entity && !name.name.empty()) {
          view.player = widenUtf8(name.name);
          break;
        }
      }
    }
    out.push_back(std::move(view));
  }
  // Stable sort: equal start ticks keep the detector's order, and the source
  // index still addresses the row activateResultRow was given.
  std::stable_sort(out.begin(), out.end(),
    [](const AnomalyRowView& left, const AnomalyRowView& right) {
      if (left.startTick != right.startTick) return left.startTick < right.startTick;
      return left.sourceIndex < right.sourceIndex;
    });
  return filterAnomalyRows(out, filter);
}

std::vector<AnomalyRowView> buildAnomalyRowsForReview(const std::vector<UiResultRow>& rows,
    const std::vector<UiPlayerName>& names, AnomalyFilter filter,
    AnomalySeverityFilter severityFilter, std::int32_t playerEntityFilter,
    bool hideLowByDefault) {
  std::vector<AnomalyRowView> base = buildAnomalyRows(rows, names, filter);
  std::vector<AnomalyRowView> out;
  out.reserve(base.size());
  for (const AnomalyRowView& row : base) {
    if (playerEntityFilter >= 0 && row.entity != playerEntityFilter) continue;
    if (severityFilter == AnomalySeverityFilter::HighOnly && row.severity < 2) continue;
    if (severityFilter == AnomalySeverityFilter::MediumAndHigh && row.severity < 1) continue;
    if (hideLowByDefault && severityFilter == AnomalySeverityFilter::All && row.severity == 0) continue;
    out.push_back(row);
  }
  std::stable_sort(out.begin(), out.end(), [](const AnomalyRowView& left, const AnomalyRowView& right) {
    if (left.severity != right.severity) return left.severity > right.severity;
    if (left.confidence != right.confidence) return left.confidence > right.confidence;
    return left.startTick < right.startTick;
  });
  return out;
}

AnomalyListLayout computeAnomalyListLayout(const StartupLayout& layout,
    std::size_t rowCount, int scrollRows) {
  AnomalyListLayout list;
  if (!layout.valid || !layout.anomalyList.valid()) return list;
  list.valid = true;
  const float scale = layout.scale > 0.0f ? layout.scale : 1.0f;
  const float rowHeight = 19.0f * scale;
  if (!(rowHeight > 0.0f)) return list;
  list.visibleRows = static_cast<std::size_t>(layout.anomalyList.h / rowHeight);
  list.maxScroll = rowCount > list.visibleRows ? rowCount - list.visibleRows : 0u;
  const int requested = scrollRows < 0 ? 0 : scrollRows;
  list.scrollRows = static_cast<int>((std::min)(static_cast<std::size_t>(requested),
    list.maxScroll));
  const std::size_t shown = (std::min)(list.visibleRows,
    rowCount - static_cast<std::size_t>(list.scrollRows));
  list.rows.reserve(shown);
  for (std::size_t index = 0; index < shown; ++index) {
    UiRectF rect;
    rect.x = layout.anomalyList.x;
    rect.y = layout.anomalyList.y + static_cast<float>(index) * rowHeight;
    rect.w = layout.anomalyList.w;
    rect.h = rowHeight;
    if (rect.bottom() > layout.anomalyList.bottom() + 0.01f) break;
    list.rows.push_back(rect);
  }
  return list;
}

AnomalyPanelHit hitTestAnomalyPanel(const StartupLayout& layout,
    const std::vector<AnomalyRowView>& rows, int scrollRows, float x, float y) {
  AnomalyPanelHit hit;
  if (!layout.valid) return hit;
  for (int chip = 0; chip < static_cast<int>(AnomalyFilter::Count); ++chip) {
    if (layout.anomalyFilters[chip].contains(x, y)) {
      hit.kind = AnomalyPanelHit::Kind::FilterChip;
      hit.filter = static_cast<AnomalyFilter>(chip);
      return hit;
    }
  }
  const AnomalyListLayout list = computeAnomalyListLayout(layout, rows.size(),
    scrollRows);
  if (!list.valid || !layout.anomalyList.contains(x, y)) return hit;
  for (std::size_t index = 0; index < list.rows.size(); ++index) {
    if (list.rows[index].contains(x, y)) {
      const std::size_t row = static_cast<std::size_t>(list.scrollRows) + index;
      if (row < rows.size()) {
        hit.kind = AnomalyPanelHit::Kind::Row;
        hit.row = static_cast<int>(row);
      }
      return hit;
    }
  }
  return hit;
}

// ---------------------------------------------------------------------------
// Startup <-> workspace
// ---------------------------------------------------------------------------
ShellStage nextShellStage(ShellStage stage, ShellEvent event) {
  switch (event) {
    // A fresh open returns to the startup panel; a row activation enters the
    // workspace from either state (a second row click keeps it there).
    case ShellEvent::OpenDemo: return ShellStage::Startup;
    case ShellEvent::ActivateRow: return ShellStage::Workspace;
    // Esc from the workspace goes back to the panel; Esc in the panel is the
    // existing cancel/close key and never invents a state change here.
    case ShellEvent::Escape: return ShellStage::Startup;
    // Step 5: an open session enters the workspace with no click at all, and the
    // top-bar button is the same door back that Esc is.
    case ShellEvent::SessionOpen: return ShellStage::Workspace;
    case ShellEvent::ReturnToStartup: return ShellStage::Startup;
    default: return stage;
  }
}

const char* shellStageName(ShellStage stage) {
  return stage == ShellStage::Workspace ? "workspace" : "startup";
}

// Task A: clamp the player-column width. The panel is stored in DIPs so it keeps
// its physical size across monitors; the viewport floor yields only when the
// client is narrower than both floors, and the panel can never exceed the client.
static float clampWorkspacePanelWidth(float requestedDip, float scale, float clientWidth) {
  const float minPanel = kWorkspacePlayerPanelMinWidth * scale;
  const float maxPanel = (std::max)(minPanel, clientWidth - kWorkspaceViewportMinWidth * scale);
  const float requested = std::isfinite(requestedDip) ? requestedDip * scale : minPanel;
  return (std::min)(std::clamp(requested, minPanel, maxPanel), (std::max)(0.0f, clientWidth));
}

WorkspaceLayout computeWorkspaceLayout(unsigned clientWidth, unsigned clientHeight,
    float dpiScale, bool analysisVisible, float playerPanelWidth, bool resultsOpen) {
  WorkspaceLayout layout;
  if (clientWidth == 0u || clientHeight == 0u) return layout;
  const float scale = (dpiScale > 0.0f && std::isfinite(dpiScale)) ? dpiScale : 1.0f;
  const float width = static_cast<float>(clientWidth);
  const float height = static_cast<float>(clientHeight);
  const bool xmas = uiTheme() == UiTheme::Christmas;
  const float xmasRim = xmas ? (10.0f * scale) : 0.0f;
  const float frameLeft = xmasRim;
  const float frameTop = xmasRim;
  const float frameW = (std::max)(0.0f, width - 2.0f * xmasRim);
  const float frameH = (std::max)(0.0f, height - 2.0f * xmasRim);
  const float barHeight = (std::min)(44.0f * scale, frameH);
  layout.scale = scale;
  layout.client = UiRectF{0.0f, 0.0f, width, height};
  layout.topBar = UiRectF{frameLeft, frameTop, frameW, barHeight};
  const float pad = 16.0f * scale;
  const float xmasLogoPad = xmas ? (34.0f * scale) : 0.0f;
  const float leftPad = frameLeft + pad + xmasLogoPad;
  const float rightEdge = frameLeft + frameW - pad;
  const float innerWidth = (std::max)(0.0f, rightEdge - leftPad);
  const float textHeight = (std::min)(24.0f * scale, barHeight - 8.0f * scale);
  const float textY = frameTop + (barHeight - textHeight) * 0.5f;
  // Step 5: the launcher button owns the right end of the bar and the text row is
  // measured against what is left, so the button can never cover the hint.
  const float buttonWidth = (std::min)(kWorkspaceReturnButtonWidth * scale, innerWidth);
  const float buttonGap = buttonWidth > 0.0f ? kWorkspaceReturnButtonGap * scale : 0.0f;
  const float launcherWidth = (std::min)(104.0f * scale,
    (std::max)(0.0f, innerWidth - buttonWidth - buttonGap));
  const float controlsWidth = innerWidth >= 530.0f * scale ? 228.0f * scale : 0.0f;
  const float outlineWidth = innerWidth >= 360.0f * scale ? 76.0f * scale : 0.0f;
  const float damageWidth = innerWidth >= 440.0f * scale ? 100.0f * scale : 0.0f;
  const bool themeInBar = innerWidth >= 820.0f * scale;
  const float themeWidth = themeInBar ? 68.0f * scale : 0.0f;
  const float viewControlsWidth = (innerWidth >= 760.0f * scale ? 304.0f * scale
    : innerWidth >= 680.0f * scale ? 208.0f * scale : 0.0f) + themeWidth;
  const float textAreaWidth = (std::max)(0.0f,
    innerWidth - buttonWidth - buttonGap - controlsWidth - outlineWidth - damageWidth
      - viewControlsWidth - launcherWidth - buttonGap);
  const float toolsLeft = leftPad + textAreaWidth + controlsWidth;
  if (viewControlsWidth > 0.0f) {
    const float left = toolsLeft + outlineWidth + damageWidth;
    layout.mapButton = {left, textY, 76.0f * scale, textHeight};
    layout.splitButton = {left + 80.0f * scale, textY, 68.0f * scale, textHeight};
    const bool statsInBar = (viewControlsWidth - themeWidth) > 208.0f * scale;
    if (statsInBar) layout.matchStatsButton = {left + 152.0f * scale, textY, 92.0f * scale, textHeight};
    const float settingsX = left + (statsInBar ? 248.0f : 152.0f) * scale;
    layout.workspaceSettingsButton = {settingsX, textY, 52.0f * scale, textHeight};
    if (themeInBar) {
      layout.themeButton = {settingsX + 56.0f * scale, textY, 64.0f * scale, textHeight};
    }
  }
  const float titleWidth = (std::min)(textAreaWidth, 176.0f * scale);
  const float statusWidth = (std::min)(textAreaWidth - titleWidth, 110.0f * scale);
  const float hintWidth = (std::max)(0.0f, textAreaWidth - titleWidth - statusWidth);
  layout.title = UiRectF{leftPad, textY, titleWidth, textHeight};
  layout.status = UiRectF{leftPad + titleWidth, textY, statusWidth, textHeight};
  layout.hint = UiRectF{leftPad + titleWidth + statusWidth, textY, hintWidth, textHeight};
  layout.launcherButton = {rightEdge - launcherWidth, textY, launcherWidth, textHeight};
  layout.returnButton = UiRectF{layout.launcherButton.x - buttonGap - buttonWidth, textY, buttonWidth,
    textHeight};
  if (outlineWidth > 0.0f) {
    layout.outlineButton = {toolsLeft, textY, outlineWidth - 4.0f * scale, textHeight};
  }
  if (damageWidth > 0.0f) {
    layout.damageModeButton = {toolsLeft + outlineWidth, textY,
      damageWidth - 4.0f * scale, textHeight};
  }
  if (controlsWidth > 0.0f) {
    const float left = (std::min)(toolsLeft - controlsWidth,
      (width - controlsWidth) * 0.5f);
    for (int index = 0; index < 3; ++index) {
      layout.cameraButtons[index] = {left + index * 76.0f * scale, textY,
        72.0f * scale, textHeight};
    }
    layout.hint.w = (std::max)(0.0f, left - layout.hint.x);
  }
  layout.valid = layout.topBar.valid() && textHeight > 0.0f
    && layout.title.inside(layout.topBar)
    && layout.status.inside(layout.topBar)
    && layout.hint.inside(layout.topBar)
    && layout.returnButton.inside(layout.topBar);
  if (!layout.valid) return layout;

  // Step 4: the band under the bar. The strip keeps its own height (the composer
  // in timeline_hud.cpp places it there) and the banner sits directly above it;
  // the player column takes the right edge for the panel height it needs. Both
  // give way on a short client rather than overlapping the bar or each other, and
  // a rect that cannot be placed stays invalid so the painter skips it.
  const float frameBottom = frameTop + frameH;
  const float stripHeight = frameH - kTimelineStripMargin * scale - barHeight
    >= (kTimelineStripHeight + 32.0f) * scale ? kTimelineStripHeight * scale : 0.0f;
  const float bannerHeight = kTimelineReviewBarHeight * scale;
  const float panelWidth = clampWorkspacePanelWidth(playerPanelWidth, scale, frameW);
  const float viewportWidth = frameW - panelWidth;
  const float bottom = frameBottom - kTimelineStripMargin * scale;
  const float stripTop = bottom - stripHeight;
  const bool timelineControlsFit = stripHeight > 0 && frameW >= 480.0f * scale
    && stripTop - 62.0f * scale >= layout.topBar.bottom();
  const float transportTop = stripTop - (timelineControlsFit ? 62.0f : 32.0f) * scale;
  const float bannerTop = transportTop - bannerHeight - kTimelineReviewBarGap * scale;
  if (stripTop >= layout.topBar.bottom()) {
    layout.strip = UiRectF{frameLeft + kTimelineStripMargin * scale, stripTop,
      (std::max)(0.0f, frameW - 2.0f * kTimelineStripMargin * scale), stripHeight};
  }
  if (analysisVisible && layout.strip.valid() && bannerTop >= layout.topBar.bottom()) {
    layout.reviewBar = UiRectF{frameLeft + kTimelineStripMargin * scale, bannerTop,
      (std::max)(0.0f, frameW - 2.0f * kTimelineStripMargin * scale), bannerHeight};
  }
  if (transportTop >= layout.topBar.bottom()) {
    const float margin = frameLeft + kTimelineStripMargin * scale;
    layout.transport = UiRectF{frameLeft, transportTop, frameW, stripTop - transportTop};
    const float buttonTop = transportTop + 3.0f * scale;
    const float buttonHeight = 26.0f * scale;
    if (timelineControlsFit) {
      const float y = transportTop + 36.0f * scale;
      for (int i = 0; i < 5; ++i) {
        layout.zoomPresets[i] = {margin + i * 38.0f * scale, y, 36.0f * scale, 20.0f * scale};
      }
      layout.timelineMode = {margin + 192.0f * scale, y, 54.0f * scale, 20.0f * scale};
      layout.returnToPlayhead = {margin + 248.0f * scale, y, 24.0f * scale, 20.0f * scale};
      const float overviewLeft = margin + 278.0f * scale;
      layout.transportTime = {frameLeft + frameW - kTimelineStripMargin * scale - 116.0f * scale, y, 54.0f * scale, 20.0f * scale};
      layout.transportTick = {layout.transportTime.right() + 4.0f * scale, y, 58.0f * scale, 20.0f * scale};
      layout.overview = {overviewLeft, y, layout.transportTime.x - overviewLeft - 4.0f * scale, 20.0f * scale};
    }
    const bool showTickButtons = width >= 480.0f * scale;
    const float tickW = 48.0f * scale;
    const float transportLeft = margin + 43.0f * scale;
    const float playX = showTickButtons ? transportLeft + tickW + 5.0f * scale : transportLeft;
    layout.playButton = {playX, buttonTop, 36.0f * scale, buttonHeight};
    if (showTickButtons) {
      layout.tickButtons[0] = {transportLeft, buttonTop, tickW, buttonHeight};
      layout.tickButtons[1] = {layout.playButton.right() + 5.0f * scale, buttonTop, tickW, buttonHeight};
    }
    constexpr float kVolumeControlsWidth = 154.0f;
    constexpr float kCameraControlsWidth = 228.0f;
    const float controlGap = 8.0f * scale;
    float controlRight = frameLeft + frameW - kTimelineStripMargin * scale;
    constexpr float kBroadcastWidth = 86.0f;
    constexpr float kSpeedWidth = 2.0f * kWorkspaceSpeedButtonWidth
      + kWorkspaceSpeedReadoutWidth + 2.0f * kWorkspaceSpeedGap;
    const float speedLeft = (showTickButtons ? layout.tickButtons[1].right()
      : layout.playButton.right()) + controlGap;
    const bool showPresets = width >= 1050.0f * scale;
    const float speedRight = speedLeft + (showPresets ? 185.0f : kSpeedWidth) * scale;
    const float cameraLeft = controlRight - kCameraControlsWidth * scale;
    if (!layout.cameraButtons[0].valid()
        && cameraLeft - 2.0f * controlGap - kVolumeControlsWidth * scale >= speedRight) {
      for (int index = 0; index < 3; ++index) {
        layout.cameraButtons[index] = {cameraLeft + index * 76.0f * scale,
          layout.playButton.y, 72.0f * scale, layout.playButton.h};
      }
      controlRight = cameraLeft - controlGap;
    }
    const float volumeLeft = controlRight - kVolumeControlsWidth * scale;
    const bool volumeFits = volumeLeft >= speedRight + controlGap;
    const float broadcastRight = volumeFits ? volumeLeft - controlGap : controlRight;
    const float broadcastLeft = broadcastRight - kBroadcastWidth * scale;
    if (broadcastLeft >= speedRight + controlGap) {
      layout.broadcastButton = {broadcastLeft, layout.playButton.y,
        kBroadcastWidth * scale, layout.playButton.h};
    }
    if (showPresets && speedRight <= controlRight) {
      for (int i = 0; i < 5; ++i) {
        layout.speedPresetButtons[i] = {speedLeft + 37.0f * i * scale, layout.playButton.y,
          37.0f * scale, layout.playButton.h};
      }
    } else if (speedRight <= controlRight) {
      const float rowTop = layout.playButton.y;
      const float rowHeight = layout.playButton.h;
      layout.speedSlowerButton = {speedLeft, rowTop, kWorkspaceSpeedButtonWidth * scale, rowHeight};
      layout.speedReadout = {layout.speedSlowerButton.right() + kWorkspaceSpeedGap * scale,
        rowTop, kWorkspaceSpeedReadoutWidth * scale, rowHeight};
      layout.speedFasterButton = {layout.speedReadout.right() + kWorkspaceSpeedGap * scale,
        rowTop, kWorkspaceSpeedButtonWidth * scale, rowHeight};
    }
    const float timeLeft = speedRight + controlGap;
    const float timeRight = (layout.broadcastButton.valid() ? broadcastLeft : broadcastRight) - controlGap;
    if (!timelineControlsFit && timeRight - timeLeft >= 92.0f * scale) {
      const float timeWidth = (timeRight - timeLeft) * 0.55f;
      layout.transportTime = {timeLeft, layout.playButton.y, timeWidth, layout.playButton.h};
      layout.transportTick = {timeLeft + timeWidth, layout.playButton.y,
        timeRight - timeLeft - timeWidth, layout.playButton.h};
    }
    if (volumeFits) {
      layout.volumeButtons[0] = {volumeLeft, layout.playButton.y, 26.0f * scale, layout.playButton.h};
      layout.volumeButtons[1] = {volumeLeft + 30.0f * scale, layout.playButton.y, 94.0f * scale, layout.playButton.h};
      layout.volumeButtons[2] = {volumeLeft + 128.0f * scale, layout.playButton.y, 26.0f * scale, layout.playButton.h};
      if (showPresets) {
        layout.volumeButtons[0] = {};
        layout.volumeSlider = {volumeLeft + 27.0f * scale, layout.playButton.y,
          80.0f * scale, layout.playButton.h};
        layout.volumeButtons[1] = {volumeLeft + 113.0f * scale, layout.playButton.y,
          41.0f * scale, layout.playButton.h};
        layout.volumeButtons[2] = {};
      }
    }
  }
  const float panelTop = layout.topBar.bottom();
  const float panelBottom = layout.transport.valid() ? layout.transport.y
    : (layout.strip.valid() ? layout.strip.y : frameBottom);
  const float panelHeight = (std::max)(0.0f, panelBottom - panelTop);
  if (panelWidth > 0.0f && panelHeight > 0.0f) {
    layout.playerPanel = UiRectF{frameLeft + viewportWidth, panelTop, panelWidth, panelHeight};
    layout.viewport = UiRectF{frameLeft, panelTop, viewportWidth, panelHeight};
    if (layout.reviewBar.valid()) layout.reviewBar.w = layout.viewport.right() - layout.reviewBar.x;
    if (!layout.matchStatsButton.valid()) {
      layout.matchStatsButton = {frameLeft + frameW - 90.0f * scale, panelTop + 5.0f * scale,
        82.0f * scale, 20.0f * scale};
    }
    if (!layout.themeButton.valid() && layout.playerPanel.w >= 170.0f * scale) {
      const bool statsInPanel = layout.matchStatsButton.valid()
        && layout.matchStatsButton.y >= panelTop;
      const float btnW = 60.0f * scale;
      const float btnX = statsInPanel
        ? (layout.matchStatsButton.x - btnW - 6.0f * scale)
        : (layout.playerPanel.right() - btnW - 8.0f * scale);
      if (btnX >= layout.playerPanel.x + 74.0f * scale) {
        layout.themeButton = {btnX, panelTop + 5.0f * scale, btnW, 20.0f * scale};
      }
    }
    if (analysisVisible && !resultsOpen && layout.playerPanel.h >= 240.0f * scale) {
      const float anomalyHeight = (std::min)(layout.playerPanel.h * 0.38f, 210.0f * scale);
      const float anomalyTop = panelBottom - anomalyHeight;
      layout.playerPanel.h = anomalyTop - panelTop;
      layout.anomalyPanel = UiRectF{layout.playerPanel.x, anomalyTop, panelWidth, anomalyHeight};
      layout.reviewButton = UiRectF{layout.playerPanel.x + 8.0f * scale, anomalyTop + 27.0f * scale,
        panelWidth - 16.0f * scale, 24.0f * scale};
      layout.anomalyList = UiRectF{layout.reviewButton.x, layout.reviewButton.bottom() + 5.0f * scale,
        layout.reviewButton.w, anomalyHeight - 62.0f * scale};
    }

  }
  if (resultsOpen) {
    const float popupWidth = (std::min)(420.0f * scale, layout.viewport.w - 2.0f * pad);
    const float popupBottom = layout.transport.valid() ? layout.transport.y : height;
    const float popupHeight = (std::min)(330.0f * scale, popupBottom - barHeight - 2.0f * pad);
    if (popupWidth > 2.0f * pad && popupHeight >= 92.0f * scale) {
      const float popupX = layout.viewport.right() - pad - popupWidth;
      const float popupY = barHeight + pad;
      layout.anomalyPanel = {popupX, popupY, popupWidth, popupHeight};
      layout.reviewButton = {popupX + pad, popupY + 27.0f * scale,
        popupWidth - 2.0f * pad, 24.0f * scale};
      layout.anomalyList = {layout.reviewButton.x, layout.reviewButton.bottom() + 5.0f * scale,
        layout.reviewButton.w, popupHeight - 62.0f * scale};
    }
  }
  return layout;
}

// ---------------------------------------------------------------------------
// Step 4: the workspace geometry
// ---------------------------------------------------------------------------
void composeWorkspace(const D2dWorkspaceInput& input, const WorkspaceLayout& layout,
    D2dWorkspaceModel& model, std::int32_t viewFrom,
    std::int32_t viewLength, bool followMode) {
  model = D2dWorkspaceModel{};
  model.broadcaster = input.broadcaster;
  model.broadcastEnabled = input.broadcastEnabled;
  model.mapOpen = input.mapOpen;
  model.splitEnabled = input.splitEnabled;
  model.splitPopout = input.splitPopout;
  model.splitFraction = input.splitFraction;
  model.players = input.players;
  const auto teamOrder = [](int team) { return team == 2 ? 0 : team == 3 ? 1 : 2; };
  std::stable_sort(model.players.begin(), model.players.end(), [&](const auto& a, const auto& b) {
    return teamOrder(a.team) < teamOrder(b.team);
  });
  model.followedEntity = input.followedEntity;
  model.volumePercent = input.volumePercent;
  model.muted = input.muted;
  model.cameraMode = input.cameraMode;
  model.outlineEnabled = input.outlineEnabled;
  model.stackDamageNumbers = input.stackDamageNumbers;
  model.playbackSpeed = input.playbackSpeed;
  model.isPovDemo = input.isPovDemo;
  model.povRecorderEntity = input.povRecorderEntity;
  model.povRecorderName = input.povRecorderName;
  model.povTargetLeftPvs = input.povTargetLeftPvs;
  model.povHeldTargetDead = input.povHeldTargetDead;
  model.povHeldTargetName = input.povHeldTargetName;
  model.povBannerElapsedMs = input.povBannerElapsedMs;
  model.abLoopEnabled = input.abLoopEnabled;
  model.abLoopStartTick = input.abLoopStartTick;
  model.abLoopEndTick = input.abLoopEndTick;
  model.tickBookmarks = input.tickBookmarks;
  model.serverToEntryOffset = 0;
  if (layout.anomalyList.valid()) {
    const auto fit = static_cast<std::size_t>(layout.anomalyList.h
      / (kWorkspacePlayerRowHeight * layout.scale));
    const auto count = (std::min)(fit, input.anomalies.size());
    model.maxAnomalyScroll = static_cast<int>(input.anomalies.size() - count);
    model.firstAnomaly = std::clamp(input.anomalyScroll, 0, model.maxAnomalyScroll);
    const auto start = input.anomalies.begin() + model.firstAnomaly;
    model.visibleAnomalies.assign(start, start + count);
  }
  if (!layout.valid || !layout.strip.valid()) return;

  MatchTimelineReport playbackAxis;
  playbackAxis.valid = input.playbackEndTick > 0;
  playbackAxis.lastServerTick = input.playbackEndTick;
  const MatchTimelineReport& timeline = input.timeline && input.timeline->valid
    ? *input.timeline : playbackAxis;
  model.serverToEntryOffset = timeline.serverToEntryOffset;
  const std::int32_t fullFirst = input.playbackEndTick > 0
    ? (std::min)(timeline.firstServerTick, timeline.serverToEntryOffset) : timeline.firstServerTick;
  const std::int32_t fullLast = input.playbackEndTick > 0
    ? (std::max)(timeline.lastServerTick, input.playbackEndTick + timeline.serverToEntryOffset)
    : timeline.lastServerTick;
  const std::int32_t fullSpan = (std::max)(1, fullLast - fullFirst);
  const std::int32_t minimumWindow = static_cast<std::int32_t>(std::ceil(
    (std::max)(1.0, input.tickRate) * 5.0));
  const std::int32_t requestedLength = viewLength <= 0 ? fullSpan
    : std::clamp(viewLength, (std::min)(minimumWindow, fullSpan), fullSpan);
  const std::int32_t playheadServer = input.playheadPlaybackTick >= 0
    ? input.playheadPlaybackTick + timeline.serverToEntryOffset : fullFirst;
  const std::int32_t maxFrom = (std::max)(fullFirst, fullLast - requestedLength);
  std::int32_t first = std::clamp(viewFrom, fullFirst, maxFrom);
  if (followMode && input.playheadPlaybackTick >= 0) {
    first = std::clamp(playheadServer - requestedLength / 2, fullFirst, maxFrom);
  } else if (input.playing && playheadServer > first + requestedLength) {
    const auto pages = (playheadServer - first - 1) / requestedLength;
    first = (std::min)(maxFrom, first + pages * requestedLength);
  }
  const std::int32_t last = (std::min)(fullLast, first + requestedLength);
  model.viewFrom = first;
  model.viewTo = last;
  model.timelineFollow = followMode;
  model.playheadInView = playheadServer >= first && playheadServer <= last;
  model.overviewFirst = fullFirst;
  model.overviewLast = fullLast;
  model.timelineTickRate = input.tickRate;
  if (layout.overview.valid()) {
    const auto overviewX = [&](std::int32_t tick) {
      return layout.overview.x + layout.overview.w
        * static_cast<float>(std::clamp(tick, fullFirst, fullLast) - fullFirst) / fullSpan;
    };
    model.overviewWindowX = overviewX(first);
    model.overviewWindowW = overviewX(last) - model.overviewWindowX;
    model.overviewPlayheadX = overviewX(playheadServer);
    std::vector<RoundSegment> effectiveSegments = timeline.roundSegments;
    if (effectiveSegments.empty() && !timeline.rounds.empty()) {
      effectiveSegments.reserve(timeline.rounds.size());
      for (const auto& round : timeline.rounds) {
        RoundSegment seg;
        seg.startTick = round.startServerTick;
        seg.endTick = (round.winServerTick > round.startServerTick)
          ? round.winServerTick : round.endServerTick;
        seg.winnerTeam = (round.winTeam == 2 || round.winTeam == 3) ? round.winTeam : 0;
        seg.hasWin = (round.winServerTick > 0);
        effectiveSegments.push_back(seg);
      }
    }
    for (const auto& seg : effectiveSegments) {
      const float x0 = overviewX(seg.startTick);
      const float x1 = overviewX((std::max)(seg.startTick + 1, seg.endTick));
      model.overviewMarks.push_back({{x0, layout.overview.y, x1 - x0, layout.overview.h},
        seg.winnerTeam == 2 || seg.winnerTeam == 3 ? seg.winnerTeam : -1});
    }
    for (const auto& kill : timeline.kills) {
      model.overviewMarks.push_back({{overviewX(kill.serverTick), layout.overview.y + layout.overview.h * 0.5f,
        1.0f, layout.overview.h * 0.5f}, 0});
    }
    for (const auto& anomaly : input.anomalies) {
      model.overviewMarks.push_back({{overviewX(anomaly.startTick), layout.overview.y,
        2.0f, layout.overview.h * 0.5f}, 1});
    }
  }


  // The strip is composed at the client size so its own margin and avoid logic
  // stay in one place, then translated onto the band the layout reserved. The
  // translation is what makes a click map back: timelineStripTickAt reads the
  // composed strip, and the shell only ever adds this offset to the point.
  const int clientW = static_cast<int>(std::ceil(layout.client.w));
  const int clientH = static_cast<int>(layout.client.h);
  std::optional<std::int32_t> killUserId;
  if (input.followOnlyKills) {
    killUserId = 0;
    const auto player = std::find_if(input.players.begin(), input.players.end(),
      [&](const D2dPlayerRow& row) { return row.entity == input.followedEntity; });
    if (player != input.players.end()) killUserId = player->userId;
  }
  MatchTimelineReport windowTimeline;
  windowTimeline.valid = timeline.valid;
  windowTimeline.serverToEntryOffset = timeline.serverToEntryOffset;
  windowTimeline.firstServerTick = first;
  windowTimeline.lastServerTick = last;
  for (const auto& r : timeline.rounds) {
    if (r.endServerTick < first || r.startServerTick > last) continue;
    MatchTimelineRound clipped = r;
    clipped.startServerTick = (std::max)(first, clipped.startServerTick);
    clipped.endServerTick = (std::min)(last, clipped.endServerTick);
    windowTimeline.rounds.push_back(clipped);
  }
  for (const auto& k : timeline.kills) {
    if (k.serverTick < first || k.serverTick > last) continue;
    windowTimeline.kills.push_back(k);
  }
  TimelineHudStrip strip = composeTimelineStrip(windowTimeline, clientW, clientH,
    model.playheadInView ? input.playheadPlaybackTick : -1, TimelineHudAvoidRect{}, 0.0f, input.anomalies,
    input.focus, input.view, killUserId);
  if (!strip.visible) return;
  const float dx = layout.strip.x - strip.x;
  const float dy = layout.strip.y - strip.y;
  if (dx != 0.0f || dy != 0.0f) {
    strip.x += dx;
    strip.y += dy;
    strip.trackY += dy;
    strip.anomalyLaneY += dy;
    strip.cellsY += dy;
    strip.presenceY += dy;
    strip.curveY += dy;
    strip.curveThresholdY += dy;
    strip.playheadX += dx;
    strip.trackX0 += dx;
    strip.trackX1 += dx;
    for (TimelineHudShape& shape : strip.primitives) {
      shape.x += dx;
      shape.y += dy;
    }
  }
  if (!strip.focusValid) {
    const float newLeft = layout.strip.x + 62.0f * layout.scale;
    const float oldLeft = strip.trackX0;
    const float oldWidth = strip.trackX1 - oldLeft;
    const auto remap = [&](float x) {
      return newLeft + (x - oldLeft) * (strip.trackX1 - newLeft) / oldWidth;
    };
    for (auto& band : strip.bands) {
      band.w = remap(band.x + dx + band.w) - remap(band.x + dx);
      band.x = remap(band.x + dx);
    }
    for (auto& mark : strip.marks) {
      mark.x = remap(mark.x + dx);
    }
    strip.playheadX = remap(strip.playheadX);
    strip.trackX0 = newLeft;
    const auto width = strip.trackX1 - strip.trackX0;
    const auto tickToX = [&](int tick) {
      return strip.trackX0 + width * (tick - strip.firstServerTick)
        / static_cast<float>(strip.lastServerTick - strip.firstServerTick);
    };
    const float pitch = layout.strip.h / 4.0f;
    const float midline = layout.strip.y + 1.5f * pitch - 1.5f * layout.scale;
    std::vector<RoundSegment> segments = timeline.roundSegments;
    if (segments.empty() && !timeline.rounds.empty()) {
      segments.reserve(timeline.rounds.size());
      for (const auto& round : timeline.rounds) {
        RoundSegment seg;
        seg.startTick = round.startServerTick;
        seg.endTick = (round.winServerTick > round.startServerTick)
          ? round.winServerTick : round.endServerTick;
        seg.winnerTeam = (round.winTeam == 2 || round.winTeam == 3) ? round.winTeam : 0;
        seg.hasWin = (round.winServerTick > 0);
        segments.push_back(seg);
      }
    }
    const UiRectF roundLane{strip.trackX0, layout.strip.y, width, pitch - 3.0f * layout.scale};
    const bool hoverRoundLane = roundLane.contains(input.timelinePointerX, input.timelinePointerY);
    for (std::size_t i = 0; i < segments.size(); ++i) {
      const auto& seg = segments[i];
      if (i + 1 < segments.size() && segments[i + 1].startTick > seg.endTick) {
        const std::int32_t gapStart = (std::max)(strip.firstServerTick, seg.endTick);
        const std::int32_t gapEnd = (std::min)(strip.lastServerTick, segments[i + 1].startTick);
        if (gapEnd > gapStart) {
          const float gx0 = tickToX(gapStart);
          const float gx1 = tickToX(gapEnd);
          if (gx1 - gx0 >= 0.5f) {
            model.roundGaps.push_back({gx0, gx1 - gx0});
          }
        }
      }
      if (seg.endTick < strip.firstServerTick || seg.startTick > strip.lastServerTick) continue;
      const std::int32_t clipStart = (std::max)(strip.firstServerTick, seg.startTick);
      const std::int32_t clipEnd = (std::min)(strip.lastServerTick,
        (std::max)(seg.startTick + 1, seg.endTick));
      const float bx0 = tickToX(clipStart);
      const float bx1 = tickToX(clipEnd);
      const float bw = bx1 - bx0;
      if (bw < 0.5f) continue;
      const bool hovered = hoverRoundLane
        && input.timelinePointerX >= bx0 && input.timelinePointerX <= bx1;
      D2dRoundSegmentBar bar;
      bar.index = static_cast<int>(i);
      bar.startTick = seg.startTick;
      bar.endTick = seg.endTick;
      bar.winnerTeam = seg.winnerTeam;
      bar.x = bx0;
      bar.w = bw;
      bar.hovered = hovered;
      model.roundBars.push_back(bar);
      if (hovered) {
        const double rate = (std::max)(input.tickRate, 1.0);
        const float startSec = static_cast<float>((std::max)(0, seg.startTick - model.serverToEntryOffset) / rate);
        const float endSec = static_cast<float>((std::max)(0, seg.endTick - model.serverToEntryOffset) / rate);
        const wchar_t* winnerLabel = seg.winnerTeam == 2
          ? (uiEnglish() ? L"RED Win" : L"RED 胜")
          : seg.winnerTeam == 3
            ? (uiEnglish() ? L"BLU Win" : L"BLU 胜")
            : (uiEnglish() ? L"Draw / Open" : L"平局 / 未决");
        model.roundTooltip = L"R" + std::to_wstring(i + 1) + L" · " + winnerLabel + L" · "
          + formatDuration(startSec) + L" - " + formatDuration(endSec);
      }
    }
    const UiRectF killLane{strip.trackX0, layout.strip.y + pitch, width, pitch};
    const bool hoverKillLane = killLane.contains(input.timelinePointerX, input.timelinePointerY);
    const MatchTimelineKill* hoveredKill = nullptr;
    float hoverDistance = 5.0f * layout.scale;
    for (const auto& kill : timeline.kills) {
      if (kill.serverTick < strip.firstServerTick || kill.serverTick > strip.lastServerTick
          || (killUserId && (*killUserId <= 0 || (kill.attackerUserid != *killUserId
              && kill.victimUserid != *killUserId)))) continue;
      const bool focusedDeath = killUserId && kill.victimUserid == *killUserId;
      const bool focusedKill = killUserId && !focusedDeath && kill.attackerUserid == *killUserId;
      const bool above = killUserId ? focusedKill : kill.attackerTeam == 2;
      const bool below = killUserId ? focusedDeath : kill.attackerTeam == 3;
      const auto team = focusedDeath && kill.attackerUserid == kill.victimUserid
        ? -1 : kill.attackerTeam;
      const float x = tickToX(kill.serverTick);
      model.killTicks.push_back({x, team, above, below, focusedKill});
      if (hoverKillLane) {
        const bool hoverSide = (above && input.timelinePointerY <= midline)
          || (below && input.timelinePointerY >= midline)
          || (!above && !below && std::abs(input.timelinePointerY - midline) <= 3.0f * layout.scale);
        const float distance = std::abs(input.timelinePointerX - x);
        if (hoverSide && distance < hoverDistance) {
          hoverDistance = distance;
          hoveredKill = &kill;
        }
      }
    }
    if (hoveredKill) {
      const auto& kill = *hoveredKill;
      const auto playerName = [](const std::string& name, int userId, int playerClass) {
        std::wstring label = widenUtf8(name);
        if (label.empty()) {
          label = userId > 0 && userId < 65535 ? uiText(UiTextId::PlayerNumber) + std::to_wstring(userId) : uiText(UiTextId::UnknownPlayer);
        }
        if (playerClass > 0 && static_cast<std::size_t>(playerClass) < kPlayerClassNames.size()) {
          label += L"（";
          label += kPlayerClassNames[playerClass];
          label += L"）";
        }
        return label;
      };
      const float time = input.playbackEndTick > 0
        ? static_cast<float>(input.durationSeconds * (std::max)(0, kill.playbackTick) / input.playbackEndTick)
        : 0.0f;
      const auto victim = playerName(kill.victimName, kill.victimUserid, kill.victimClass);
      model.killTooltip = (time > 0.0f ? formatDuration(time) : L"0:00") + L"  ";
      if (kill.attackerUserid > 0 && kill.attackerUserid < 65535
          && kill.attackerUserid == kill.victimUserid) {
        model.killTooltip += victim + uiText(UiTextId::SuicideSuffix);
      } else if (!kill.attackerKnown || kill.attackerUserid <= 0) {
        model.killTooltip += victim + uiText(UiTextId::EnvironmentKillSuffix);
      } else {
        model.killTooltip += playerName(kill.attackerName, kill.attackerUserid, kill.attackerClass)
          + uiText(UiTextId::KillsVerb) + victim;
      }
      if (!kill.weapon.empty()) model.killTooltip += L"  ·  " + widenUtf8(kill.weapon);
    }
    if (input.view.valid) {
      for (const auto& run : strip.presenceMarks) {
        if (input.view.entity != input.followedEntity) break;
        const float start = tickToX((std::max)(strip.firstServerTick, run.startTick));
        const float end = run.endTick < strip.lastServerTick
          ? tickToX(run.endTick + 1) : strip.trackX1;
        const float spanWidth = (std::min)(strip.trackX1 - start, (std::max)(layout.scale, end - start));
        if (spanWidth > 0.0f) model.presenceSpans.emplace_back(
          UiRectF{start, killLane.bottom() - 3.0f * layout.scale, spanWidth, 2.0f * layout.scale}, run.state == 1);
      }
      model.turnPeaks.assign(128, -1.0f);
      for (const auto& turn : input.view.turns) {
        if (turn.tick < strip.firstServerTick || turn.tick > strip.lastServerTick) continue;
        const int bin = std::clamp(static_cast<int>(127.0f * (tickToX(turn.tick) - newLeft) / width), 0, 127);
        model.turnPeaks[bin] = (std::max)(model.turnPeaks[bin], static_cast<float>(turn.degrees));
      }
    }
  }
  model.strip = strip;
  model.tracksVisible = true;

  // The banner is composed at the panel width and pinned inside layout.reviewBar,
  // so its right-hand buttons line up with the panel instead of the client edge.
  TimelineReviewOverlay overlay = composeReviewOverlay(input.review,
    static_cast<int>(layout.reviewBar.w));
  if (!overlay.active) return;
  const float bx = layout.reviewBar.x - overlay.x;
  const float by = layout.reviewBar.y - overlay.y;
  overlay.x += bx;
  overlay.y += by;
  for (TimelineHudShape& shape : overlay.primitives) {
    shape.x += bx;
    shape.y += by;
  }
  for (TimelineHudShape& button : overlay.buttons) {
    button.x += bx;
    button.y += by;
  }
  model.review = overlay;
}

std::vector<UiRectF> workspacePlayerRows(const WorkspaceLayout& layout,
    const std::vector<D2dPlayerRow>& players) {
  std::vector<UiRectF> rows;
  if (!layout.valid || !layout.playerPanel.valid() || players.empty()) return rows;
  const float scale = layout.scale;
  const float pad = 8.0f * scale;
  const float listTop = layout.playerPanel.y + kWorkspacePlayerListTop * scale;
  const float rowHeight = kWorkspacePlayerRowHeight * scale;
  float y = listTop;
  int lastTeam = -1;
  for (const auto& player : players) {
    if (player.team != lastTeam && (player.team == 2 || player.team == 3)) {
      y += rowHeight;
    }
    if (y + rowHeight > layout.playerPanel.bottom() - pad) break;
    rows.push_back(UiRectF{layout.playerPanel.x + pad, y,
      (std::max)(0.0f, layout.playerPanel.w - 2.0f * pad), rowHeight});
    y += rowHeight;
    lastTeam = player.team;
  }
  return rows;
}

static bool computePovBannerRects(const WorkspaceLayout& layout,
    const D2dWorkspaceModel& model, UiRectF& outPill, UiRectF& outReturnBtn, bool& outShowBtn) {
  outPill = {};
  outReturnBtn = {};
  outShowBtn = false;
  if (!model.isPovDemo || !layout.viewport.valid()) return false;
  const bool viewingOther = model.povRecorderEntity > 0 && model.followedEntity != model.povRecorderEntity;
  const bool showImportant = model.povTargetLeftPvs || viewingOther;
  if (!showImportant && model.povBannerElapsedMs >= 7000) return false;
  const float scale = layout.scale > 0.0f ? layout.scale : 1.0f;
  outShowBtn = showImportant && model.povRecorderEntity > 0;
  const float btnW = outShowBtn ? 148.0f * scale : 0.0f;
  const float maxW = (std::max)(260.0f * scale, layout.viewport.w - 32.0f * scale);
  const float basePillW = model.povTargetLeftPvs ? 660.0f : (outShowBtn ? 540.0f : 380.0f);
  const float pillW = (std::min)(maxW, basePillW * scale);
  const float pillH = 28.0f * scale;
  outPill = UiRectF{
    layout.viewport.x + (layout.viewport.w - pillW) * 0.5f,
    layout.viewport.y + 10.0f * scale,
    pillW,
    pillH,
  };
  if (outShowBtn) {
    outReturnBtn = UiRectF{
      outPill.right() - btnW - 6.0f * scale,
      outPill.y + 4.0f * scale,
      btnW,
      pillH - 8.0f * scale,
    };
  }
  return true;
}

D2dWorkspaceHit hitTestWorkspace(const WorkspaceLayout& layout,
    const D2dWorkspaceModel& model, float x, float y) {
  D2dWorkspaceHit hit;
  if (!layout.valid) return hit;
  {
    UiRectF povPill, povBtn;
    bool showPovBtn = false;
    if (computePovBannerRects(layout, model, povPill, povBtn, showPovBtn)
        && showPovBtn && povBtn.contains(x, y)) {
      hit.kind = D2dWorkspaceHitKind::PovReturnButton;
      return hit;
    }
  }
  if (layout.launcherButton.contains(x, y)) {
    hit.kind = D2dWorkspaceHitKind::LauncherButton;
    return hit;
  }
  // Step 5: the launcher button lives in the bar, which nothing else reaches, so
  // it answers before any band of the picture is consulted.
  if (layout.returnButton.contains(x, y)) {
    hit.kind = D2dWorkspaceHitKind::ReturnButton;
    return hit;
  }
  // Task A: the splitter is the vertical edge of the player column. Six DIPs to
  // either side of it answer before any band of the picture, so the drag does not
  // have to fight a player row that happens to sit on the edge.
  const float splitterHalfWidth = 6.0f * layout.scale;
  if (layout.playerPanel.valid()
      && std::abs(x - layout.playerPanel.x) <= splitterHalfWidth
      && y >= layout.playerPanel.y && y <= layout.playerPanel.bottom()) {
    hit.kind = D2dWorkspaceHitKind::PanelSplitter;
    return hit;
  }
  if (layout.playButton.contains(x, y)) {
    hit.kind = D2dWorkspaceHitKind::PlayButton;
    return hit;
  }
  if (layout.outlineButton.contains(x, y)) {
    hit.kind = D2dWorkspaceHitKind::OutlineButton;
    return hit;
  }
  if (layout.mapButton.contains(x, y)) {
    hit.kind = D2dWorkspaceHitKind::MapButton;
    return hit;
  }
  if (layout.themeButton.contains(x, y)) {
    hit.kind = D2dWorkspaceHitKind::ThemeButton;
    return hit;
  }
  if (layout.workspaceSettingsButton.contains(x, y)) {
    hit.kind = D2dWorkspaceHitKind::WorkspaceSettingsButton;
    return hit;
  }
  if (layout.splitButton.contains(x, y)) {
    hit.kind = D2dWorkspaceHitKind::SplitButton;
    return hit;
  }
  if (layout.broadcastButton.contains(x, y)) {
    hit.kind = D2dWorkspaceHitKind::BroadcastButton;
    return hit;
  }
  if (layout.damageModeButton.contains(x, y)) {
    hit.kind = D2dWorkspaceHitKind::DamageModeButton;
    return hit;
  }
  // Task 7: the speed row answers as two independent buttons; the readout between
  // them is text, not a control, so a click there falls through to nothing.
  if (layout.speedSlowerButton.contains(x, y)) {
    hit.kind = D2dWorkspaceHitKind::SpeedButton;
    hit.index = 0;
    return hit;
  }
  if (layout.speedFasterButton.contains(x, y)) {
    hit.kind = D2dWorkspaceHitKind::SpeedButton;
    hit.index = 1;
    return hit;
  }
  for (int i = 0; i < 5; ++i) {
    if (layout.speedPresetButtons[i].contains(x, y)) {
      hit.kind = D2dWorkspaceHitKind::SpeedButton;
      hit.index = i + 2;
      return hit;
    }
  }
  for (int index = 0; index < 3; ++index) {
    if (layout.cameraButtons[index].contains(x, y)) {
      hit.kind = D2dWorkspaceHitKind::CameraButton;
      hit.index = index;
      return hit;
    }
    if (layout.volumeButtons[index].contains(x, y)) {
      hit.kind = D2dWorkspaceHitKind::VolumeButton;
      hit.index = index;
      return hit;
    }
  }
  if (layout.reviewButton.contains(x, y) && !model.visibleAnomalies.empty()) {
    hit.kind = D2dWorkspaceHitKind::ReviewStart;
    return hit;
  }
  if (layout.anomalyList.contains(x, y)) {
    const auto row = static_cast<std::size_t>((y - layout.anomalyList.y)
      / (kWorkspacePlayerRowHeight * layout.scale));
    if (row < model.visibleAnomalies.size()) {
      hit.kind = D2dWorkspaceHitKind::AnomalyRow;
      hit.index = model.firstAnomaly + static_cast<int>(row);
      return hit;
    }
  }
  // The banner is drawn over the tracks and owns its buttons, so it answers first:
  // a button that overlaps a strip lane must stay a button.
  if (model.review.active) {
    const int button = reviewButtonAt(model.review, x, y);
    if (button >= 0 && button < kTimelineReviewButtonCount) {
      hit.kind = D2dWorkspaceHitKind::ReviewButton;
      hit.index = button;
      return hit;
    }
  }
  if (model.tracksVisible) {
    std::int32_t serverTick = -1;
    if (timelineStripTickAt(model.strip, x, y, serverTick)) {
      hit.kind = D2dWorkspaceHitKind::StripTick;
      hit.serverTick = serverTick;
      return hit;
    }
  }
  const std::vector<UiRectF> rows = workspacePlayerRows(layout, model.players);
  for (std::size_t index = 0; index < rows.size(); ++index) {
    if (rows[index].contains(x, y)) {
      hit.kind = D2dWorkspaceHitKind::PlayerRow;
      hit.index = static_cast<int>(index);
      return hit;
    }
  }
  return hit;
}

// ---------------------------------------------------------------------------
// Hit testing
// ---------------------------------------------------------------------------
StartupHit hitTestStartup(const StartupLayout& layout, std::size_t recentCount,
    float x, float y) {
  StartupHit hit;
  if (!layout.valid) return hit;
  if (layout.themeButton.contains(x, y)) {
    hit.kind = StartupHitKind::ThemeButton;
    return hit;
  }
  if (layout.languageButton.contains(x, y)) {
    hit.kind = StartupHitKind::LanguageButton;
    return hit;
  }
  if (layout.openButton.contains(x, y)) {
    hit.kind = StartupHitKind::OpenButton;
    return hit;
  }
  const std::size_t rows = (std::min)(recentCount, layout.recentRows.size());
  for (std::size_t index = 0; index < rows; ++index) {
    if (layout.recentRows[index].contains(x, y)) {
      hit.kind = StartupHitKind::RecentRow;
      hit.index = static_cast<int>(index);
      return hit;
    }
  }
  if (layout.dropZone.contains(x, y)) {
    hit.kind = StartupHitKind::DropZone;
    return hit;
  }
  if (layout.statusPanel.contains(x, y)) {
    hit.kind = StartupHitKind::StatusPanel;
    return hit;
  }
  if (layout.anomalyPanel.contains(x, y)) {
    hit.kind = StartupHitKind::AnomalyPanel;
    return hit;
  }
  return hit;
}

// ---------------------------------------------------------------------------
// The device-bound runtime
// ---------------------------------------------------------------------------
struct D2dShellRuntime::Impl {
  bool enabled = false;
  HWND window = nullptr;
  D2dRuntimeCallbacks callbacks{};
  int selectedRecent = 0;
  ShellStage stage = ShellStage::Startup;
  AnomalyFilter filter = AnomalyFilter::All;
  int anomalyScroll = 0;
  std::wstring lastDemoPath;
  StartupInteraction interaction;
  // The workspace model the last frame composed. handleMessage() hit tests this
  // very object, so a click can never land on geometry the user did not see.
  D2dWorkspaceModel workspaceModel;
  std::int32_t timelineFrom = 0;
  std::int32_t timelineLength = 0;
  bool timelineFollow = true;
  float timelineDragX = 0;
  int timelineDragFrom = 0;
  int timelineDragTick = 0;
  bool timelineDragging = false;
  bool timelineDragPlayhead = false;
  bool timelineResume = false;
  int timelineEdit = 0;
  bool timelineEditInvalid = false;
  std::wstring timelineEditValue;

  void saveTimelineState() const {
    if (callbacks.setTimelineState)
      callbacks.setTimelineState(callbacks.user, timelineFollow, timelineLength);
  }
  POINT workspaceTimelinePointer{-1, -1};
  int pressWorkspaceRow = -1;
  bool pressWorkspaceButton = false;
  bool pressWorkspaceReturn = false;
  bool pressWorkspaceStrip = false;
  bool ignoreNextWorkspaceStripUp = false;
  bool pressWorkspacePlay = false;
  bool pressWorkspaceVolumeSlider = false;
  int pressWorkspaceTick = -1;
  int pressWorkspaceVolume = -1;
  int pressWorkspaceSpeed = -1;
  int pressWorkspaceCamera = -1;
  bool pressWorkspaceOutline = false;
  bool pressWorkspaceBroadcast = false;
  D2dWorkspaceHitKind pressWorkspaceViewControl = D2dWorkspaceHitKind::None;
  bool pressWorkspaceDamageMode = false;
  bool pressWorkspaceReviewStart = false;
  bool pressWorkspacePovReturn = false;
  int pressWorkspaceAnomaly = -1;
  int workspaceAnomalyScroll = 0;
  HWND matchStatsWindow = nullptr;
  ComPtr<ID2D1HwndRenderTarget> statsTarget;
  ComPtr<ID2D1SolidColorBrush> statsBrushes[static_cast<int>(UiPalette::Count)];
  ComPtr<ID2D1SolidColorBrush> statsScratch;
  bool drawingStats = false;
  bool resultsOpen = false;

  int matchStatsScroll = 0;
  POINT matchStatsPointer{-1, -1};
  std::vector<UiRectF> matchStatsHoverRects;
  int lastMatchStatsHoverIndex = -1;
  enum class MatchStatsHitKind {
    PlayerExpand = 0,
    AnomalyBadge,
    RoundJump,
    ClassMatrixTab,
    PlayerSpectate,
  };
  struct MatchStatsHitTarget {
    UiRectF rect;
    MatchStatsHitKind kind = MatchStatsHitKind::PlayerExpand;
    std::int32_t payload = 0;
  };
  int classMatrixTab = 0;  // 0 = Kills, 1 = Kills+Assists, 2 = Deaths
  UiRectF missingMapBtnRect{};
  std::vector<std::int32_t> expandedMatchPlayers;
  std::vector<MatchStatsHitTarget> matchStatsHits;
  bool isPlayerExpanded(std::int32_t userId) const {
    return std::find(expandedMatchPlayers.begin(), expandedMatchPlayers.end(), userId) != expandedMatchPlayers.end();
  }
  void togglePlayerExpanded(std::int32_t userId) {
    const auto it = std::find(expandedMatchPlayers.begin(), expandedMatchPlayers.end(), userId);
    if (it != expandedMatchPlayers.end()) expandedMatchPlayers.erase(it);
    else expandedMatchPlayers.push_back(userId);
  }
  // Task A: the live player-column width in DIPs and the splitter drag state
  // (screen-space anchor, so a DPI change mid-drag cannot scale the delta twice).
  float playerPanelWidthDip = kWorkspacePlayerPanelWidth;
  bool splitterDragging = false;
  float splitterStartScreenX = 0.0f;
  float splitterStartDip = kWorkspacePlayerPanelWidth;
  // Step 5: the launcher the user went back to stays up until they open or
  // activate something; without this latch the open session would pull the shell
  // straight back into the workspace on the next frame.
  bool launcherPinned = false;
  bool mouseTracking = false;
  bool matchStatsMouseTracking = false;
  unsigned frames = 0;
  unsigned drawErrors = 0;
  std::wstring lastError;

  ComPtr<ID2D1Factory1> factory;
  ComPtr<ID2D1Device> device;
  ComPtr<ID2D1DeviceContext> context;
  ComPtr<IDWriteFactory5> dwrite;
  ComPtr<ID2D1SolidColorBrush> brushes[static_cast<int>(UiPalette::Count)];
  UiTheme appliedBrushTheme = UiTheme::Original;
  UiTheme appliedStatsBrushTheme = UiTheme::Original;
  bool xmasTimerActive = false;
  static constexpr UINT_PTR kXmasTwinkleTimerId = 0x54463258u;
  // The palette brushes are one per token and never change colour. The timeline
  // composer hands out arbitrary RGBA (team red, warning amber, per-shape alpha),
  // so it gets one extra brush that is recoloured per primitive instead of a
  // token that would quantise those colours back to the shell palette.
  ComPtr<ID2D1SolidColorBrush> scratch;
  ComPtr<ID2D1StrokeStyle> dashedStroke;

  ComPtr<IDWriteFontCollection1> buildFontCollection;
  ComPtr<IDWriteFontCollection1> secondaryFontCollection;
  ComPtr<IDWriteFontCollection> systemFontCollection;
  std::wstring buildFamily = L"Bahnschrift";
  std::wstring secondaryFamily = L"Segoe UI";
  std::wstring buildSource = L"fallback:Bahnschrift";
  std::wstring secondarySource = L"fallback:Segoe UI";
  bool buildCustom = false;
  bool secondaryCustom = false;
  bool fontsLoaded = false;
  std::wstring fontRoot;

  ComPtr<IDWriteTextFormat> formats[static_cast<int>(FontSlot::Count)];
  ComPtr<IDWriteInlineObject> ellipsis[static_cast<int>(FontSlot::Count)];
  float formatScale = -1.0f;
  struct TextLayoutEntry {
    IDWriteTextFormat* format = nullptr;
    IDWriteInlineObject* sign = nullptr;
    std::wstring value;
    float width = 0.0f;
    float height = 0.0f;
    DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING;
    ComPtr<IDWriteTextLayout> layout;
  };
  static constexpr std::size_t kTextLayoutCacheSize = 1024u;
  mutable std::vector<TextLayoutEntry> textLayouts;
  IDWriteTextLayout* cachedTextLayout(IDWriteTextFormat* format, IDWriteInlineObject* sign,
      const std::wstring& value, float width, float height,
      DWRITE_TEXT_ALIGNMENT alignment) const {
    if (!dwrite || !format || value.empty()) return nullptr;
    if (textLayouts.size() != kTextLayoutCacheSize) {
      textLayouts.assign(kTextLayoutCacheSize, TextLayoutEntry{});
    }
    std::size_t h = reinterpret_cast<std::uintptr_t>(format) >> 4;
    h ^= (reinterpret_cast<std::uintptr_t>(sign) >> 4) * 2654435761u;
    std::uint32_t wb = 0, hb = 0;
    std::memcpy(&wb, &width, sizeof(wb));
    std::memcpy(&hb, &height, sizeof(hb));
    h ^= static_cast<std::size_t>(wb) * 40503u;
    h ^= static_cast<std::size_t>(hb) * 1140071481u;
    h ^= static_cast<std::size_t>(alignment) * 16777619u;
    for (wchar_t ch : value) {
      h = (h * 1315423911u) ^ static_cast<std::size_t>(ch);
    }
    auto& entry = textLayouts[h & (kTextLayoutCacheSize - 1u)];
    if (entry.layout && entry.format == format && entry.sign == sign
        && entry.width == width && entry.height == height
        && entry.alignment == alignment && entry.value == value) {
      return entry.layout.Get();
    }
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite->CreateTextLayout(value.c_str(),
          static_cast<UINT32>(value.size()), format, width, height,
          layout.GetAddressOf())) || !layout) {
      return nullptr;
    }
    layout->SetTextAlignment(alignment);
    layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (sign) {
      DWRITE_TRIMMING trimming{};
      trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
      layout->SetTrimming(&trimming, sign);
    }
    entry.format = format;
    entry.sign = sign;
    entry.value = value;
    entry.width = width;
    entry.height = height;
    entry.alignment = alignment;
    entry.layout = std::move(layout);
    return entry.layout.Get();
  }
  // The timeline composer states its own label size per shape (11 px today, in
  // device pixels, matching what the HUD draws). Reusing the palette slots would
  // silently restyle the tracks, so sizes outside the slots are built on demand
  // and kept per frame for the shapes that share them.
  struct SizedFormat {
    float size = 0.0f;
    ComPtr<IDWriteTextFormat> format;
  };
  std::vector<SizedFormat> sizedFormats;

  ID3D11Device* boundDevice = nullptr;
  IDXGISwapChain* boundSwapChain = nullptr;
  ComPtr<ID2D1Bitmap1> targetBitmap;
  bool showHotkeyCheatsheet = false;
  bool initialised = false;

  void noteError(const wchar_t* text) {
    lastError = text;
    ++drawErrors;
    if (drawErrors == 1u) {
      OutputDebugStringW(L"TF2 Demo Player: D2D shell: ");
      OutputDebugStringW(text);
      OutputDebugStringW(L"\n");
    }
  }

  void releaseGraphics() {
    textLayouts.clear();
    for (auto& format : formats) format.Reset();
    for (auto& sign : ellipsis) sign.Reset();
    formatScale = -1.0f;
    buildFontCollection.Reset();
    secondaryFontCollection.Reset();
    systemFontCollection.Reset();
    buildCustom = false;
    secondaryCustom = false;
    fontsLoaded = false;
    fontRoot.clear();
    sizedFormats.clear();
    for (auto& brush : brushes) brush.Reset();
    scratch.Reset();
    dashedStroke.Reset();
    targetBitmap.Reset();
    context.Reset();
    device.Reset();
    dwrite.Reset();
    factory.Reset();
    boundDevice = nullptr;
    boundSwapChain = nullptr;
    initialised = false;
  }

  bool ensureFactories() {
    if (!factory) {
      D2D1_FACTORY_OPTIONS options{};
      const HRESULT result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
        __uuidof(ID2D1Factory1), &options,
        reinterpret_cast<void**>(factory.GetAddressOf()));
      if (FAILED(result) || !factory) return false;
    }
    if (!dwrite) {
      const HRESULT result = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory5),
        reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()));
      if (FAILED(result) || !dwrite) return false;
    }
    return true;
  }

  bool pickSystemFamily(const std::vector<const wchar_t*>& candidates,
      std::wstring& family) {
    if (!dwrite) return false;
    if (!systemFontCollection) {
      ComPtr<IDWriteFontCollection> collection;
      IDWriteFactory* base = dwrite.Get();
      if (FAILED(base->GetSystemFontCollection(collection.GetAddressOf(), FALSE))
          || !collection) return false;
      systemFontCollection = collection;
    }
    for (const wchar_t* candidate : candidates) {
      UINT32 index = 0;
      BOOL exists = FALSE;
      if (SUCCEEDED(systemFontCollection->FindFamilyName(candidate, &index, &exists))
          && exists) {
        family = candidate;
        return true;
      }
    }
    return false;
  }

  bool loadFontFile(const std::filesystem::path& path, const wchar_t* fallbackName,
      std::wstring& family, std::wstring& source, bool& custom,
      ComPtr<IDWriteFontCollection1>& collection) {
    std::error_code error;
    if (!path.empty() && std::filesystem::exists(path, error) && !error) {
      ComPtr<IDWriteFontFile> file;
      if (SUCCEEDED(dwrite->CreateFontFileReference(path.c_str(), nullptr,
            file.GetAddressOf())) && file) {
        ComPtr<IDWriteFontSetBuilder1> builder;
        ComPtr<IDWriteFontSet> set;
        if (SUCCEEDED(dwrite->CreateFontSetBuilder(builder.GetAddressOf())) && builder
            && SUCCEEDED(builder->AddFontFile(file.Get()))
            && SUCCEEDED(builder->CreateFontSet(set.GetAddressOf())) && set) {
          ComPtr<IDWriteFontCollection1> loaded;
          if (SUCCEEDED(dwrite->CreateFontCollectionFromFontSet(set.Get(),
                loaded.GetAddressOf())) && loaded) {
            const UINT32 familyCount = loaded->GetFontFamilyCount();
            ComPtr<IDWriteFontFamily> fontFamily;
            ComPtr<IDWriteLocalizedStrings> names;
            if (familyCount > 0u
                && SUCCEEDED(loaded->GetFontFamily(0, fontFamily.GetAddressOf()))
                && fontFamily
                && SUCCEEDED(fontFamily->GetFamilyNames(names.GetAddressOf())) && names) {
              UINT32 length = 0;
              if (SUCCEEDED(names->GetStringLength(0, &length)) && length > 0u
                  && length <= 256u) {
                std::vector<wchar_t> buffer(static_cast<std::size_t>(length) + 1u, L'\0');
                if (SUCCEEDED(names->GetString(0, buffer.data(), length + 1u))) {
                  family.assign(buffer.data(), static_cast<std::size_t>(length));
                  collection = loaded;
                  custom = true;
                  source = L"tf2:" + family;
                  return !family.empty();
                }
              }
            }
          }
        }
      }
    }
    // Fall through: the user's TF2 directory does not carry the face on this
    // machine, so use the documented Windows fallback.
    const std::vector<const wchar_t*> candidates = {
      fallbackName, L"Bahnschrift", L"Segoe UI",
    };
    if (!pickSystemFamily(candidates, family)) family = L"Segoe UI";
    custom = false;
    collection.Reset();
    source = L"fallback:" + family;
    return true;
  }

  bool loadFonts(const std::wstring& tfRoot) {
    if (!dwrite) return false;
    const std::filesystem::path root(tfRoot);
    const std::filesystem::path buildFont = root.empty()
      ? std::filesystem::path{} : root / L"resource" / L"tf2build.ttf";
    const std::filesystem::path secondaryFont = root.empty()
      ? std::filesystem::path{} : root / L"resource" / L"tf2secondary.ttf";
    const bool buildOk = loadFontFile(buildFont, L"Bahnschrift", buildFamily,
      buildSource, buildCustom, buildFontCollection);
    const bool secondaryOk = loadFontFile(secondaryFont, L"Segoe UI", secondaryFamily,
      secondarySource, secondaryCustom, secondaryFontCollection);
    return buildOk && secondaryOk;
  }

  IDWriteTextFormat* formatFor(FontSlot slot) const {
    const std::size_t index = static_cast<std::size_t>(slot);
    return index < static_cast<std::size_t>(FontSlot::Count)
      ? formats[index].Get() : nullptr;
  }

  IDWriteInlineObject* signFor(FontSlot slot) const {
    const std::size_t index = static_cast<std::size_t>(slot);
    return index < static_cast<std::size_t>(FontSlot::Count)
      ? ellipsis[index].Get() : nullptr;
  }

  bool makeFormats(float scale) {
    if (!context || !dwrite) return false;
    if (formatScale > 0.0f && std::fabs(formatScale - scale) < 0.001f) return true;
    textLayouts.clear();
    for (auto& format : formats) format.Reset();
    for (auto& sign : ellipsis) sign.Reset();
    for (int index = 0; index < static_cast<int>(FontSlot::Count); ++index) {
      const FontSlot slot = static_cast<FontSlot>(index);
      const bool useSecondary = slot == FontSlot::Body || slot == FontSlot::Small
        || slot == FontSlot::Status;
      const std::wstring& family = useSecondary ? secondaryFamily : buildFamily;
      IDWriteFontCollection* collection = useSecondary
        ? (secondaryCustom ? secondaryFontCollection.Get() : nullptr)
        : (buildCustom ? buildFontCollection.Get() : nullptr);
      const float size = slotBaseSize(slot) * scale;
      ComPtr<IDWriteTextFormat> format;
      if (FAILED(dwrite->CreateTextFormat(family.c_str(), collection,
            slotWeight(slot), DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            size, L"", format.GetAddressOf())) || !format) {
        // Last resort: the system collection with a known face.
        if (FAILED(dwrite->CreateTextFormat(L"Segoe UI", nullptr, slotWeight(slot),
              DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"",
              format.GetAddressOf())) || !format) {
          return false;
        }
      }
      format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
      format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      ComPtr<IDWriteInlineObject> sign;
      if (FAILED(dwrite->CreateEllipsisTrimmingSign(format.Get(),
            sign.GetAddressOf()))) {
        sign.Reset();
      }
      formats[index] = format;
      ellipsis[index] = sign;
    }
    formatScale = scale;
    return true;
  }

  bool ensureDevice(ID3D11Device* d3dDevice, IDXGISwapChain* swapChain) {
    if (initialised && boundDevice == d3dDevice && boundSwapChain == swapChain) {
      return true;
    }
    releaseGraphics();
    if (!d3dDevice || !swapChain) return false;
    if (!ensureFactories()) {
      noteError(L"factory creation failed");
      return false;
    }
    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(d3dDevice->QueryInterface(IID_PPV_ARGS(dxgiDevice.GetAddressOf())))
        || !dxgiDevice) {
      noteError(L"D3D11 device has no IDXGIDevice");
      return false;
    }
    if (FAILED(factory->CreateDevice(dxgiDevice.Get(), device.GetAddressOf()))
        || !device) {
      noteError(L"D2D CreateDevice failed");
      return false;
    }
    if (FAILED(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,
          context.GetAddressOf())) || !context) {
      noteError(L"D2D CreateDeviceContext failed");
      return false;
    }
    // One D2D unit is one back-buffer pixel. The DPI scale is folded into the
    // layout rectangles and font sizes instead, so a context that inherited the
    // desktop DPI cannot scale the shell twice.
    context->SetDpi(96.0f, 96.0f);
    for (int index = 0; index < static_cast<int>(UiPalette::Count); ++index) {
      if (FAILED(context->CreateSolidColorBrush(
            paletteBrush(static_cast<UiPalette>(index)),
            brushes[index].GetAddressOf()))) {
        noteError(L"D2D brush creation failed");
        return false;
      }
    }
    if (FAILED(context->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f),
          scratch.GetAddressOf()))) {
      noteError(L"D2D scratch brush creation failed");
      return false;
    }
    D2D1_STROKE_STYLE_PROPERTIES stroke{};
    stroke.dashStyle = D2D1_DASH_STYLE_DASH;
    stroke.dashCap = D2D1_CAP_STYLE_FLAT;
    stroke.startCap = D2D1_CAP_STYLE_FLAT;
    stroke.endCap = D2D1_CAP_STYLE_FLAT;
    if (FAILED(factory->CreateStrokeStyle(stroke, nullptr, 0,
          dashedStroke.GetAddressOf()))) {
      dashedStroke.Reset();
    }
    appliedBrushTheme = uiTheme();
    boundDevice = d3dDevice;
    boundSwapChain = swapChain;
    initialised = true;
    return true;
  }

  bool ensureTarget(IDXGISwapChain* swapChain, unsigned width, unsigned height) {
    if (!context || !swapChain || width == 0u || height == 0u) return false;
    targetBitmap.Reset();
    ComPtr<IDXGISurface> surface;
    if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(surface.GetAddressOf())))
        || !surface) {
      noteError(L"IDXGISwapChain::GetBuffer(0) failed");
      return false;
    }
    DXGI_SURFACE_DESC surfaceDesc{};
    if (FAILED(surface->GetDesc(&surfaceDesc))) return false;
    D2D1_BITMAP_PROPERTIES1 properties = D2D1::BitmapProperties1(
      static_cast<D2D1_BITMAP_OPTIONS>(D2D1_BITMAP_OPTIONS_TARGET
        | D2D1_BITMAP_OPTIONS_CANNOT_DRAW),
      D2D1::PixelFormat(surfaceDesc.Format, D2D1_ALPHA_MODE_IGNORE),
      96.0f, 96.0f);
    if (FAILED(context->CreateBitmapFromDxgiSurface(surface.Get(), &properties,
          targetBitmap.GetAddressOf())) || !targetBitmap) {
      noteError(L"CreateBitmapFromDxgiSurface failed");
      return false;
    }
    return true;
  }

  void syncBrushesForTheme() {
    const UiTheme current = uiTheme();
    if (appliedBrushTheme != current) {
      for (int index = 0; index < static_cast<int>(UiPalette::Count); ++index) {
        if (brushes[index]) {
          brushes[index]->SetColor(paletteBrush(static_cast<UiPalette>(index)));
        }
      }
      appliedBrushTheme = current;
    }
    if (appliedStatsBrushTheme != current) {
      for (int index = 0; index < static_cast<int>(UiPalette::Count); ++index) {
        if (statsBrushes[index]) {
          statsBrushes[index]->SetColor(paletteBrush(static_cast<UiPalette>(index)));
        }
      }
      appliedStatsBrushTheme = current;
    }
  }

  void syncChristmasTimer(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    const bool want = (uiTheme() == UiTheme::Christmas && stage == ShellStage::Startup);
    if (want && !xmasTimerActive) {
      if (SetTimer(hwnd, kXmasTwinkleTimerId, 120u, nullptr) != 0) {
        xmasTimerActive = true;
      }
    } else if (!want && xmasTimerActive) {
      KillTimer(hwnd, kXmasTwinkleTimerId);
      xmasTimerActive = false;
    }
  }

  ID2D1SolidColorBrush* brush(UiPalette token) const {
    const int index = static_cast<int>(token);
    if (index < 0 || index >= static_cast<int>(UiPalette::Count)) return nullptr;
    return drawingStats ? statsBrushes[index].Get() : brushes[index].Get();
  }

  ID2D1RenderTarget* drawTarget() const {
    if (drawingStats) return statsTarget.Get();
    return context.Get();
  }

  void fill(const UiRectF& rect, UiPalette token) const {
    if (drawTarget() && rect.valid() && brush(token)) {
      drawTarget()->FillRectangle(d2dRect(rect), brush(token));
    }
  }

  void stroke(const UiRectF& rect, UiPalette token, float width, bool dashed) const {
    if (drawTarget() && rect.valid() && brush(token)) {
      const D2D1_ROUNDED_RECT rounded{d2dRect(rect), 4.0f, 4.0f};
      drawTarget()->DrawRoundedRectangle(&rounded, brush(token), width,
        dashed ? dashedStroke.Get() : nullptr);
    }
  }

  void line(float x0, float y0, float x1, float y1, UiPalette token,
      float width) const {
    if (drawTarget() && brush(token)) {
      drawTarget()->DrawLine(D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1),
        brush(token), width);
    }
  }

  void text(FontSlot slot, const std::wstring& value, const UiRectF& rect,
      UiPalette token, DWRITE_TEXT_ALIGNMENT alignment) const {
    if (!drawTarget() || !dwrite || value.empty() || !rect.valid()) return;
    IDWriteTextLayout* layout = cachedTextLayout(
      formatFor(slot), signFor(slot), value, rect.w, rect.h, alignment);
    if (!layout) return;
    drawTarget()->DrawTextLayout(D2D1::Point2F(rect.x, rect.y), layout,
      brush(token), D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }

  // The same three primitives for colours that are not palette tokens. They share
  // one brush because it is painted and read back inside a single call, so no
  // state leaks between shapes.
  ID2D1SolidColorBrush* rgbBrush(const float colour[4]) const {
    auto* activeScratch = drawingStats ? statsScratch.Get() : scratch.Get();
    if (!activeScratch) return nullptr;
    const D2D1_COLOR_F value = D2D1::ColorF(colour[0], colour[1], colour[2], colour[3]);
    activeScratch->SetColor(value);
    return activeScratch;
  }

  void fillRgb(const UiRectF& rect, const float colour[4]) const {
    if (auto* activeScratch = drawTarget() && rect.valid() ? rgbBrush(colour) : nullptr) {
      drawTarget()->FillRectangle(d2dRect(rect), activeScratch);
    }
  }

  void fillTriangleRgb(const UiRectF& rect, const float colour[4]) const {
    if (!factory || !drawTarget() || !rect.valid()) return;
    auto* activeScratch = rgbBrush(colour);
    if (!activeScratch) return;
    ComPtr<ID2D1PathGeometry> path;
    if (FAILED(factory->CreatePathGeometry(path.GetAddressOf())) || !path) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(path->Open(sink.GetAddressOf())) || !sink) return;
    sink->BeginFigure(D2D1::Point2F(rect.x, rect.y), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(rect.x + rect.w, rect.y));
    sink->AddLine(D2D1::Point2F(rect.x + rect.w * 0.5f, rect.y + rect.h));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (SUCCEEDED(sink->Close())) {
      drawTarget()->FillGeometry(path.Get(), activeScratch);
    }
  }

  void strokeRgb(const UiRectF& rect, const float colour[4], float width) const {
    if (auto* activeScratch = drawTarget() && rect.valid() ? rgbBrush(colour) : nullptr) {
      drawTarget()->DrawRectangle(d2dRect(rect), activeScratch, width);
    }
  }

  // A text format at an arbitrary pixel size, reusing the family and weight of
  // FontSlot::Label (the closest role to a composer label) and kept for the rest
  // of the frame. Non-const because the cache is filled lazily.
  IDWriteTextFormat* sizedFormatFor(float size) {
    if (!dwrite || size <= 0.0f) return nullptr;
    for (const SizedFormat& cached : sizedFormats) {
      if (std::fabs(cached.size - size) < 0.01f) return cached.format.Get();
    }
    const bool useSecondary = false;
    const std::wstring& family = useSecondary ? secondaryFamily : buildFamily;
    IDWriteFontCollection* collection = useSecondary
      ? (secondaryCustom ? secondaryFontCollection.Get() : nullptr)
      : (buildCustom ? buildFontCollection.Get() : nullptr);
    ComPtr<IDWriteTextFormat> format;
    if (FAILED(dwrite->CreateTextFormat(family.c_str(), collection,
          DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
          DWRITE_FONT_STRETCH_NORMAL, size, L"", format.GetAddressOf()))
        || !format) {
      return nullptr;
    }
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    sizedFormats.push_back(SizedFormat{size, format});
    return sizedFormats.back().format.Get();
  }

  void textSized(const std::wstring& value, const UiRectF& rect, float pixelSize,
      const float colour[4], DWRITE_TEXT_ALIGNMENT alignment) {
    if (!drawTarget() || !dwrite || value.empty() || !rect.valid()) return;
    auto* activeScratch = rgbBrush(colour);
    if (!activeScratch) return;
    IDWriteTextLayout* layout = cachedTextLayout(
      sizedFormatFor(pixelSize), nullptr, value, rect.w, rect.h, alignment);
    if (!layout) return;
    drawTarget()->DrawTextLayout(D2D1::Point2F(rect.x, rect.y), layout,
      activeScratch, D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }

  void textRgb(FontSlot slot, const std::wstring& value, const UiRectF& rect,
      const float colour[4], DWRITE_TEXT_ALIGNMENT alignment) const {
    if (!drawTarget() || !dwrite || value.empty() || !rect.valid()) return;
    auto* activeScratch = rgbBrush(colour);
    if (!activeScratch) return;
    IDWriteTextLayout* layout = cachedTextLayout(
      formatFor(slot), nullptr, value, rect.w, rect.h, alignment);
    if (!layout) return;
    drawTarget()->DrawTextLayout(D2D1::Point2F(rect.x, rect.y), layout,
      activeScratch, D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }

  void drawFrame(const StartupView& view, const StartupLayout& layout,
      const StartupInteraction& state, float scale,
      const std::vector<AnomalyRowView>& allRows,
      const std::vector<AnomalyRowView>& shownRows,
      AnomalyFilter activeFilter, int scrollRows) {
    // Backdrop ------------------------------------------------------------
    fill(layout.background, UiPalette::Background);

    if (layout.themeButton.valid()) {
      const UiTheme activeTheme = uiTheme();
      const std::wstring themeLabel = uiEnglish()
        ? (std::wstring(L"Theme: ") + uiThemeName(activeTheme, true))
        : (std::wstring(L"\u4e3b\u9898:") + uiThemeName(activeTheme, false));
      fill(layout.themeButton, state.hoverTheme ? UiPalette::Highlight : UiPalette::Panel);
      stroke(layout.themeButton, UiPalette::Accent, state.hoverTheme ? 1.5f : 1.0f, false);
      text(FontSlot::Small, themeLabel, layout.themeButton,
        UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    fill(layout.languageButton, UiPalette::Panel);
    stroke(layout.languageButton, UiPalette::Line, 1.0f, false);
    text(FontSlot::Small, uiText(UiTextId::LanguageSwitch), layout.languageButton,
      UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);

    // Header --------------------------------------------------------------
    text(FontSlot::Brand, view.brand, layout.brand, UiPalette::Text,
      DWRITE_TEXT_ALIGNMENT_LEADING);
    text(FontSlot::Tagline, view.tagline, layout.tagline, UiPalette::Muted,
      DWRITE_TEXT_ALIGNMENT_LEADING);
    line(layout.brand.x, layout.brand.bottom() + 6.0f * scale,
      layout.footer.right(), layout.brand.bottom() + 6.0f * scale,
      UiPalette::Line, 1.0f);

    // Left: drag-drop and recent demos -----------------------------------
    fill(layout.dropZone, UiPalette::Panel);
    stroke(layout.dropZone, state.hoverDrop ? UiPalette::Text : UiPalette::Line,
      2.0f * scale, true);
    {
      UiRectF mainLine = layout.dropText;
      mainLine.h = 24.0f * scale;
      text(FontSlot::Body, uiText(UiTextId::DropDemo),
        mainLine, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_LEADING);
      UiRectF sub = layout.dropText;
      sub.y = layout.dropText.y + 26.0f * scale;
      sub.h = 18.0f * scale;
      text(FontSlot::Small, uiText(UiTextId::DropOpenHint),
        sub, UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    {
      const UiPalette buttonFill = state.pressOpen ? UiPalette::Accent
        : (state.hoverOpen ? UiPalette::Text : UiPalette::Highlight);
      const UiPalette buttonInk =
        (state.hoverOpen || state.pressOpen)
          ? UiPalette::Background : UiPalette::Text;
      fill(layout.openButton, buttonFill);
      text(FontSlot::Label, uiText(UiTextId::OpenEllipsis), layout.openButton, buttonInk,
        DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    text(FontSlot::Label, uiText(UiTextId::RecentDemos), layout.recentLabel,
      UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (view.recent.empty()) {
      UiRectF empty = layout.recentList;
      empty.x += 12.0f * scale;
      empty.w -= 24.0f * scale;
      text(FontSlot::Body, uiText(UiTextId::NoRecentDemos),
        empty, UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_LEADING);
    } else {
      for (std::size_t index = 0; index < view.recent.size()
          && index < layout.recentRows.size(); ++index) {
        const UiRectF& rowRect = layout.recentRows[index];
        const bool selected = static_cast<int>(index) == view.selectedRecent;
        const bool hovered = static_cast<int>(index) == state.hoverRecent;
        const bool pressed = static_cast<int>(index) == state.pressRecent;
        if (selected) {
          fill(rowRect, UiPalette::Highlight);
          fill(UiRectF{rowRect.x, rowRect.y, 3.0f * scale, rowRect.h},
            UiPalette::Accent);
        } else if (pressed) {
          fill(rowRect, UiPalette::Highlight);
        } else if (hovered) {
          fill(rowRect, UiPalette::Panel);
        }
        const StartupRecentRow& row = view.recent[index];
        UiRectF nameRect{rowRect.x + 12.0f * scale, rowRect.y + 2.0f * scale,
          rowRect.w - 104.0f * scale, 20.0f * scale};
        UiRectF detailRect{rowRect.x + 12.0f * scale, rowRect.y + 20.0f * scale,
          rowRect.w - 104.0f * scale, 16.0f * scale};
        UiRectF statusRect{rowRect.right() - 88.0f * scale,
          rowRect.y + 8.0f * scale, 76.0f * scale, 22.0f * scale};
        text(FontSlot::Body, row.name, nameRect, UiPalette::Text,
          DWRITE_TEXT_ALIGNMENT_LEADING);
        text(FontSlot::Small, row.detail, detailRect, UiPalette::Muted,
          DWRITE_TEXT_ALIGNMENT_LEADING);
        text(FontSlot::Small, row.status, statusRect,
          row.analyzed ? UiPalette::Accent : UiPalette::Muted,
          DWRITE_TEXT_ALIGNMENT_TRAILING);
      }
    }

    // Right: selected demo, status and the anomaly placeholder -----------
    text(FontSlot::Title, view.selectedTitle, layout.selectedTitle,
      UiPalette::Text, DWRITE_TEXT_ALIGNMENT_LEADING);
    {
      float y = layout.selectedTitle.bottom() + 6.0f * scale;
      const float rowHeight = 18.0f * scale;
      for (const std::wstring* lineText : {&view.mapLine, &view.typeLine,
          &view.lengthLine, &view.pathLine}) {
        text(FontSlot::Small, *lineText,
          UiRectF{layout.rightColumn.x, y, layout.rightColumn.w, rowHeight},
          UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += rowHeight;
      }
    }

    fill(layout.statusPanel, UiPalette::Panel);
    text(FontSlot::Label, uiText(UiTextId::AnalysisStatus),
      UiRectF{layout.statusPanel.x + 16.0f * scale,
        layout.statusPanel.y + 10.0f * scale,
        layout.statusPanel.w - 32.0f * scale, 20.0f * scale},
      UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_LEADING);
    text(FontSlot::Status, view.status.phase,
      UiRectF{layout.statusPanel.x + 16.0f * scale,
        layout.statusPanel.y + 34.0f * scale,
        layout.statusPanel.w - 32.0f * scale, 24.0f * scale},
      view.status.error.empty() ? UiPalette::Text : UiPalette::Bad,
      DWRITE_TEXT_ALIGNMENT_LEADING);
    text(FontSlot::Small, view.status.detail,
      UiRectF{layout.statusPanel.x + 16.0f * scale,
        layout.statusPanel.y + 60.0f * scale,
        layout.statusPanel.w - 32.0f * scale, 18.0f * scale},
      UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_LEADING);
    fill(layout.progressBar, UiPalette::Highlight);
    {
      const float progress = (std::max)(0.0f, (std::min)(1.0f, view.status.progress));
      if (progress > 0.0f) {
        UiRectF done = layout.progressBar;
        done.w *= progress;
        fill(done, UiPalette::Accent);
      }
    }
    if (view.status.active && !view.status.detail.empty()) {
      const UiRectF percent{layout.progressBar.x, layout.progressBar.y - 24.0f * scale,
        layout.progressBar.w, 18.0f * scale};
      text(FontSlot::Small,
        std::to_wstring(static_cast<unsigned>(std::lround(view.status.progress * 100.0f))) + L"%",
        percent, UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
    const auto* stats = callbacks.matchStats ? callbacks.matchStats(callbacks.user) : nullptr;
    const bool statsReady = stats != nullptr && stats->valid;
    {
      const float fullIntegrityW = layout.statusPanel.w - 32.0f * scale;
      const float integrityW = statsReady
        ? (std::max)(0.0f, layout.matchStatsButton.x - (layout.statusPanel.x + 16.0f * scale) - 10.0f * scale)
        : fullIntegrityW;
      UiRectF integrityRect{layout.statusPanel.x + 16.0f * scale,
        layout.progressBar.bottom() + 8.0f * scale,
        integrityW, 18.0f * scale};
      text(FontSlot::Small, view.status.integrity, integrityRect,
        UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    missingMapBtnRect = {};
    if (!view.status.error.empty()) {
      const bool isMapError = view.status.error.find(L".bsp") != std::wstring::npos
        || view.status.error.find(L"BSP") != std::wstring::npos
        || view.status.error.find(L"bsp") != std::wstring::npos
        || view.status.error.find(L"地图") != std::wstring::npos
        || view.status.error.find(L"map") != std::wstring::npos
        || view.status.error.find(L"Map") != std::wstring::npos;
      const float dlBtnW = isMapError ? 176.0f * scale : 0.0f;
      const float dlGap = isMapError ? 8.0f * scale : 0.0f;
      UiRectF errorRect{layout.statusPanel.x + 16.0f * scale,
        layout.progressBar.bottom() + 8.0f * scale,
        (std::max)(40.0f * scale, layout.statusPanel.w - 32.0f * scale - dlBtnW - dlGap), 18.0f * scale};
      text(FontSlot::Small, view.status.error, errorRect, UiPalette::Bad,
        DWRITE_TEXT_ALIGNMENT_LEADING);
      if (isMapError) {
        missingMapBtnRect = {errorRect.right() + dlGap,
          layout.progressBar.bottom() + 5.0f * scale,
          dlBtnW, 22.0f * scale};
        fill(missingMapBtnRect, UiPalette::Accent);
        text(FontSlot::Small, uiEnglish() ? L"Download Comp Maps" : L"下载竞技地图包",
          missingMapBtnRect, UiPalette::Background, DWRITE_TEXT_ALIGNMENT_CENTER);
      }
    }
    if (callbacks.analyzeDemo) {
      const bool ready = view.canAnalyzeDemo;
      const UiPalette bg = !ready ? UiPalette::Line
        : (state.pressAnalyzeDemo ? UiPalette::Highlight
          : (view.hasAnalysis ? UiPalette::Highlight : UiPalette::Accent));
      const UiPalette fg = !ready ? UiPalette::Muted
        : ((view.hasAnalysis || state.pressAnalyzeDemo) ? UiPalette::Text : UiPalette::Background);
      fill(layout.analyzeDemoButton, bg);
      text(FontSlot::Label, uiText(UiTextId::AnalyzeDemo), layout.analyzeDemoButton,
        fg, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    if (callbacks.playDemo) {
      const bool ready = view.canPlayDemo && view.hasAnalysis;
      fill(layout.playDemoButton, ready ? (state.pressPlayDemo ? UiPalette::Highlight : UiPalette::Accent)
        : UiPalette::Line);
      text(FontSlot::Label, uiText(UiTextId::PlayDemo), layout.playDemoButton,
        ready ? UiPalette::Background : UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    if (callbacks.toggleMatchAnalysis) {
      fill(layout.analyzeMatchButton, UiPalette::Line);
      text(FontSlot::Small, view.analyzeMatch ? uiText(UiTextId::AnalyzeMatchChecked) : uiText(UiTextId::AnalyzeMatchUnchecked),
        layout.analyzeMatchButton, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    fill(layout.anomalyPanel, UiPalette::Panel);
    if (statsReady) {
      fill(layout.matchStatsButton, matchStatsWindow ? UiPalette::Highlight : UiPalette::Line);
      text(FontSlot::Small, uiText(UiTextId::MatchStats), layout.matchStatsButton, UiPalette::Text,
        DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    text(FontSlot::Label, uiText(UiTextId::AnomalyList), layout.anomalyTitle, UiPalette::Bad,
      DWRITE_TEXT_ALIGNMENT_LEADING);
    text(FontSlot::Small, view.anomalySummary, layout.anomalySummary,
      UiPalette::Text, DWRITE_TEXT_ALIGNMENT_LEADING);
    // Filter chips: label + the count of that kind in the current scan. The
    // counts come from the same rows the list draws, never from a second read.
    for (int chip = 0; chip < static_cast<int>(AnomalyFilter::Count); ++chip) {
      const AnomalyFilter token = static_cast<AnomalyFilter>(chip);
      std::size_t count = 0;
      for (const AnomalyRowView& row : allRows) {
        if (anomalyFilterMatches(token, row.kind)) ++count;
      }
      const bool active = token == activeFilter;
      const bool hovered = state.hoverFilter == chip;
      const bool pressed = state.pressFilter == chip;
      if (active || pressed) fill(layout.anomalyFilters[chip], UiPalette::Highlight);
      stroke(layout.anomalyFilters[chip],
        active ? UiPalette::Accent : (hovered ? UiPalette::Text : UiPalette::Line),
        1.0f * scale, false);
      const std::wstring label = anomalyFilterLabel(token) + L" "
        + std::to_wstring(count);
      text(FontSlot::Small, label, layout.anomalyFilters[chip],
        active ? UiPalette::Text : (hovered ? UiPalette::Text : UiPalette::Muted),
        DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    text(FontSlot::Small, view.status.integrity, layout.anomalyIntegrity,
      view.status.error.empty() ? UiPalette::Muted : UiPalette::Bad,
      DWRITE_TEXT_ALIGNMENT_LEADING);
    // Rows: the empty/scanning/failed states are named, not blank. The list is
    // clipped by construction: only the rects computeAnomalyListLayout returned
    // are drawn, so a scroll index can never paint outside the panel.
    const AnomalyListLayout listLayout = computeAnomalyListLayout(layout,
      shownRows.size(), scrollRows);
    if (shownRows.empty()) {
      const std::wstring emptyText = !view.status.error.empty() ? uiText(UiTextId::AnalysisFailed)
        : (view.status.active ? uiText(UiTextId::AnalyzingEllipsis)
          : (!view.hasAnalysis ? uiText(UiTextId::AnomalyResultsPending)
            : (activeFilter == AnomalyFilter::All ? uiText(UiTextId::NoAnomalies)
              : uiText(UiTextId::NoMatchingAnomalies))));
      text(FontSlot::Small, emptyText, layout.anomalyList,
        view.status.error.empty() ? UiPalette::Muted : UiPalette::Bad,
        DWRITE_TEXT_ALIGNMENT_LEADING);
    } else if (listLayout.valid) {
      const float pad = 8.0f * scale;
      const float typeWidth = 44.0f * scale;
      const float rangeWidth = 126.0f * scale;
      const float durationWidth = 52.0f * scale;
      const float timeWidth = 50.0f * scale;
      for (std::size_t index = 0; index < listLayout.rows.size(); ++index) {
        const std::size_t rowIndex =
          static_cast<std::size_t>(listLayout.scrollRows) + index;
        if (rowIndex >= shownRows.size()) break;
        const AnomalyRowView& row = shownRows[rowIndex];
        const UiRectF& rect = listLayout.rows[index];
        const bool hovered = static_cast<int>(rowIndex) == state.hoverAnomalyRow;
        const bool pressed = static_cast<int>(rowIndex) == state.pressAnomalyRow;
        if (pressed) fill(rect, UiPalette::Highlight);
        else if (hovered) fill(rect, UiPalette::Highlight);
        float x = rect.x + pad;
        const auto cell = [&](float width) {
          UiRectF out{ x, rect.y, width, rect.h };
          x += width;
          return out;
        };
        text(FontSlot::Small, row.type, cell(typeWidth),
          anomalyKindPalette(row.kind), DWRITE_TEXT_ALIGNMENT_LEADING);
        text(FontSlot::Small,
          std::to_wstring(row.startTick) + L"→" + std::to_wstring(row.endTick),
          cell(rangeWidth), UiPalette::Text, DWRITE_TEXT_ALIGNMENT_LEADING);
        text(FontSlot::Small, formatAnomalyRowDuration(row.durationSeconds),
          cell(durationWidth), UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_LEADING);
        text(FontSlot::Small, formatAnomalyRowTime(row.startSeconds),
          cell(timeWidth), UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_LEADING);
        text(FontSlot::Small, row.player,
          cell((std::max)(0.0f, rect.right() - x - pad)), UiPalette::Text,
          DWRITE_TEXT_ALIGNMENT_LEADING);
      }
    }

    // Footer --------------------------------------------------------------
    line(layout.footer.x, layout.footer.y - 8.0f * scale, layout.footer.right(),
      layout.footer.y - 8.0f * scale, UiPalette::Line, 1.0f);
    text(FontSlot::Small,
      view.tfRootAvailable ? uiText(UiTextId::TfFolderPrefix) + view.tfRootLine
                           : std::wstring(uiText(UiTextId::TfFolderMissing)),
      UiRectF{layout.footer.x, layout.footer.y, layout.footer.w * 0.62f,
        16.0f * scale},
      view.tfRootAvailable ? UiPalette::Text : UiPalette::Muted,
      DWRITE_TEXT_ALIGNMENT_LEADING);
    text(FontSlot::Small, uiText(UiTextId::FontPrefix) + buildSource + L" / " + secondarySource,
      UiRectF{layout.footer.x + layout.footer.w * 0.62f, layout.footer.y,
        layout.footer.w * 0.38f, 16.0f * scale},
      UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_TRAILING);

  }

  // The five tracks, the banner and the player column are composed by
  // timeline_hud.cpp and composedWorkspace(): this only paints the shapes it is
  // handed, so a pixel here is the same pixel the HUD would have drawn and the
  // hit test in hitTestWorkspace() reads the geometry that was painted.
  void drawHudShapes(const std::vector<TimelineHudShape>& shapes,
      float scale) {
    for (const TimelineHudShape& shape : shapes) {
      const UiRectF rect{shape.x, shape.y, shape.w, shape.h};
      if (!rect.valid()) continue;
      if (shape.kind == TimelineHudShape::Kind::Rect) {
        fillRgb(rect, shape.colour);
      } else if (shape.kind == TimelineHudShape::Kind::Triangle) {
        fillTriangleRgb(rect, shape.colour);
      } else {
        // The composer states its size in device pixels (it also feeds the HUD,
        // which never scales). The strip body already carries the DPI scale in
        // its rects, so the label follows the same scale here.
        const float size = shape.pixelSize > 0.0f ? shape.pixelSize * scale
          : slotBaseSize(FontSlot::Label) * scale;
        textSized(widenUtf8(shape.text), rect, size, shape.colour,
          DWRITE_TEXT_ALIGNMENT_LEADING);
      }
    }
  }

  void drawPlayerPanel(const WorkspaceLayout& layout,
      const D2dWorkspaceModel& model) {
    if (!layout.playerPanel.valid()) return;
    const float scale = layout.scale;
    fill(layout.playerPanel, UiPalette::Panel);
    stroke(layout.playerPanel, UiPalette::Line, 1.0f, false);
    const UiRectF heading{layout.playerPanel.x + 8.0f * scale,
      layout.playerPanel.y + 6.0f * scale,
      layout.playerPanel.w - 16.0f * scale, 18.0f * scale};
    const std::wstring playerHeading = model.broadcaster.empty()
      ? uiText(UiTextId::PanelColPlayer) : uiText(UiTextId::BroadcasterPrefix) + widenUtf8(model.broadcaster);
    text(FontSlot::Label, playerHeading, heading, UiPalette::Muted,
      DWRITE_TEXT_ALIGNMENT_LEADING);
    // 6s/HL Medic Uber Advantage readout in panel header when both Medics are known.
    int redBestUber = -1;
    int bluBestUber = -1;
    for (const auto& p : model.players) {
      if (!p.alive || p.cls != 5 || !p.uberKnown) continue;
      const int pct = std::clamp(static_cast<int>(p.uberPercent), 0, 100);
      if (p.team == 2 && pct > redBestUber) redBestUber = pct;
      else if (p.team == 3 && pct > bluBestUber) bluBestUber = pct;
    }
    if (redBestUber >= 0 && bluBestUber >= 0) {
      const int diff = redBestUber - bluBestUber;
      std::wstring advText;
      const float* advCol = kTeamNeutralColour;
      if (diff >= 5) {
        advText = L"RED +" + std::to_wstring(diff) + L"%";
        advCol = kTeamRedColour;
      } else if (diff <= -5) {
        advText = L"BLU +" + std::to_wstring(-diff) + L"%";
        advCol = kTeamBluColour;
      } else {
        advText = uiEnglish() ? L"UBER EVEN" : L"Uber 均势";
      }
      textRgb(FontSlot::Small, advText, heading, advCol, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
    const std::vector<UiRectF> rows = workspacePlayerRows(layout, model.players);
    for (std::size_t index = 0; index < rows.size(); ++index) {
      const D2dPlayerRow& player = model.players[index];
      const UiRectF& row = rows[index];
      const bool followed = player.entity >= 0
        && player.entity == model.followedEntity;
      if (followed) fill(row, UiPalette::Highlight);
      // 2 is RED and 3 is BLU in the demo's own team numbering; anything else is
      // unassigned and gets the neutral ink rather than a made-up colour.
      const float* team = player.team == 2 ? kTeamRedColour
        : (player.team == 3 ? kTeamBluColour : kTeamNeutralColour);
      if ((index == 0 || model.players[index - 1].team != player.team)
          && (player.team == 2 || player.team == 3)) {
        const UiRectF header{row.x, row.y - row.h, row.w, row.h};
        const auto alive = std::count_if(model.players.begin(), model.players.end(), [&](const auto& p) {
          return p.team == player.team && p.alive;
        });
        const auto total = std::count_if(model.players.begin(), model.players.end(), [&](const auto& p) {
          return p.team == player.team;
        });
        fillRgb({header.x, header.y + 3.0f * scale, 3.0f * scale, header.h - 6.0f * scale}, team);
        text(FontSlot::Label, player.team == 2 ? L"  RED" : L"  BLU", header,
          UiPalette::Text, DWRITE_TEXT_ALIGNMENT_LEADING);
        text(FontSlot::Small, uiText(UiTextId::AlivePrefix) + std::to_wstring(alive) + L" / " + std::to_wstring(total),
          header, UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_TRAILING);
      }
      const UiRectF mark{row.x + 2.0f * scale, row.y + 4.0f * scale,
        3.0f * scale, row.h - 8.0f * scale};
      const bool outOfPvs = model.isPovDemo && player.alive && !player.inPvs;
      if (outOfPvs) {
        const float v = uiThemeIsDark(uiTheme()) ? 0.08f : 0.84f;
        const float dimRow[4]{v, v + 0.01f, v + 0.03f, 0.35f};
        fillRgb({row.x, row.y, row.w, row.h}, dimRow);
      }
      fillRgb(mark, team);
      const wchar_t* classes[] = {L"", L"SCT", L"SNI", L"SOL", L"DEM", L"MED",
        L"HVY", L"PYR", L"SPY", L"ENG"};
      const auto classIndex = std::clamp(player.cls, 0, 9);
      const UiRectF classRect{row.x + 8.0f * scale, row.y + scale,
        27.0f * scale, row.h - 3.0f * scale};
      stroke(classRect, UiPalette::Line, 1.0f, false);
      text(FontSlot::Small, classes[classIndex], classRect, UiPalette::Muted,
        DWRITE_TEXT_ALIGNMENT_CENTER);
      const bool showUber = player.alive && player.cls == 5 && player.uberKnown;
      const float badgeReserve = (outOfPvs ? 132.0f : 86.0f) * scale + (showUber ? 42.0f * scale : 0.0f);
      const float nameWidth = (std::max)(0.0f, row.w - badgeReserve);
      const UiRectF nameRect{row.x + 40.0f * scale, row.y, nameWidth, row.h - 2.0f * scale};
      text(FontSlot::Small, widenUtf8(player.name), nameRect,
        (player.alive && !outOfPvs) ? UiPalette::Text : UiPalette::Muted,
        DWRITE_TEXT_ALIGNMENT_LEADING);
      if (outOfPvs) {
        const UiRectF badgeRect{row.x + row.w - (showUber ? 136.0f : 94.0f) * scale, row.y, 48.0f * scale, row.h};
        const bool darkTheme = uiThemeIsDark(uiTheme());
        const float amber[4]{darkTheme ? 0.96f : 0.74f, darkTheme ? 0.62f : 0.40f,
          darkTheme ? 0.04f : 0.02f, darkTheme ? 0.92f : 0.96f};
        textRgb(FontSlot::Small, uiEnglish() ? L"[OOV]" : L"[\u89c6\u91ce\u5916]",
          badgeRect, amber, DWRITE_TEXT_ALIGNMENT_TRAILING);
      }
      if (showUber) {
        const UiRectF uberRect{row.x + row.w - 94.0f * scale, row.y, 48.0f * scale, row.h};
        const wchar_t* gunTag = player.medigunKind == 1 ? L"K "
          : (player.medigunKind == 2 ? L"QF " : (player.medigunKind == 3 ? L"V " : L""));
        const std::wstring uberText = std::wstring(gunTag)
          + std::to_wstring(std::clamp(player.uberPercent, 0, 100)) + L"%";
        const bool fullUber = player.uberPercent >= 100 || player.uberActive;
        const bool darkTheme = uiThemeIsDark(uiTheme());
        const float uberColor[4] = {
          fullUber ? 1.00f : (darkTheme ? 0.45f : 0.10f),
          fullUber ? 0.84f : (darkTheme ? 0.86f : 0.52f),
          fullUber ? 0.24f : (darkTheme ? 0.96f : 0.72f),
          1.0f
        };
        textRgb(FontSlot::Small, uberText, uberRect, uberColor, DWRITE_TEXT_ALIGNMENT_TRAILING);
      }
      const UiRectF healthRect{row.x + row.w - 44.0f * scale, row.y,
        38.0f * scale, row.h};
      const std::wstring health = player.alive
        ? std::to_wstring(player.health)
        : std::wstring(uiText(UiTextId::PanelStatusDead));
      text(FontSlot::Small, health, healthRect, UiPalette::Muted,
        DWRITE_TEXT_ALIGNMENT_TRAILING);
      if (player.alive && player.maxHealth > 0 && nameRect.w > 0.0f) {
        const float hp = std::clamp(static_cast<float>(player.health) / player.maxHealth, 0.0f, 1.0f);
        fill({nameRect.x, row.bottom() - 2.0f * scale, nameRect.w, 2.0f * scale},
          UiPalette::Background);
        fill({nameRect.x, row.bottom() - 2.0f * scale, nameRect.w * hp, 2.0f * scale},
          player.health > player.maxHealth ? UiPalette::Accent : UiPalette::Text);
      }
    }
  }

  // Step 5: the one control in the bar. Filled and outlined so it reads as a
  // button on a bar that is otherwise text, and the only way back to the launcher
  // that exists on the picture itself.
  void drawReturnButton(const WorkspaceLayout& layout) {
    if (!layout.returnButton.valid()) return;
    fill(layout.returnButton, UiPalette::Panel);
    stroke(layout.returnButton, UiPalette::Line, 1.0f, false);
    text(FontSlot::Small, resultsOpen ? uiText(UiTextId::CloseResults) : uiText(UiTextId::AnalysisResults), layout.returnButton, UiPalette::Text,
      DWRITE_TEXT_ALIGNMENT_CENTER);
  }

  // Task B: how far the match table can scroll inside a host rectangle. The
  // workspace panel and the launcher overlay share table metrics, so both the wheel
  std::size_t matchStatsMaxScroll(const UiRectF& host, float scale,
      const DemoMatchStats& stats) {
    const auto visible = static_cast<std::size_t>((std::max)(0.0f,
      std::floor((host.h - 132.0f * scale) / (29.0f * scale))));
    std::size_t extra = 0;
    for (const auto& player : stats.players) {
      if (!isPlayerExpanded(player.userId)) continue;
      for (std::size_t cls = 1; cls < player.classes.size(); ++cls) {
        const auto& detail = player.classes[cls];
        if (!(detail.playedTicks || detail.kills || detail.assists || detail.deaths || detail.damage || detail.shots)) continue;
        ++extra;
        std::size_t aimCount = 0;
        for (const auto& w : detail.weapons) {
          if (w.aimTracked && w.shots > 0) ++aimCount;
        }
        if (aimCount > 0) extra += 1 + aimCount;
      }
    }
    std::size_t medicRows = 0;
    for (const auto& p : stats.players) {
      if (p.healing > 0 || p.ubers > 0 || p.drops > 0) {
        medicRows += 6 + (p.healTargets.empty() ? 0 : 1 + (std::min<std::size_t>)(p.healTargets.size(), 8u));
      }
    }
    std::size_t killerRows = 0;
    for (const auto& p : stats.players) {
      if (p.kills > 0) ++killerRows;
    }
    const std::size_t count = stats.players.size() + extra + 12
      + (stats.rounds.empty() ? 0 : stats.rounds.size() + 3)
      + (medicRows > 0 ? medicRows + 2 : 0)
      + (killerRows > 0 ? killerRows + 3 : 0);
    return count > visible ? count - visible : 0;
  }

  void drawMatchStats(const UiRectF& host, float scale, const DemoMatchStats& stats,
      const std::wstring& map, const std::wstring& duration, double secondsPerTick = 1.0 / kResultTickRate) {
    matchStatsHits.clear();
    matchStatsHoverRects.clear();
    const float margin = 20.0f * scale;
    const UiRectF panel{host.x + margin, host.y + margin, host.w - 2.0f * margin,
      host.h - 2.0f * margin};
    if (!panel.valid()) return;
    fill(panel, UiPalette::StatsPaper);

    const float width = (std::min)(panel.w - 2.0f * margin, 1080.0f * scale);
    const float left = panel.x + (panel.w - width) * 0.5f;
    const float half = width * 0.5f;
    const UiRectF title{left, panel.y + 6.0f * scale, width, 26.0f * scale};
    text(FontSlot::Label, map.empty() ? uiText(UiTextId::MatchStats) : uiText(UiTextId::MatchStatsMap) + map,
      {left, title.y, width * 0.68f, title.h}, UiPalette::StatsInk, DWRITE_TEXT_ALIGNMENT_LEADING);
    text(FontSlot::Small, duration,
      {left + width * 0.68f, title.y, width * 0.32f, title.h},
      UiPalette::StatsInk, DWRITE_TEXT_ALIGNMENT_TRAILING);
    const float scoreY = title.bottom() + 8.0f * scale;
    const float scoreHeight = 42.0f * scale;
    fill({left, scoreY, half, scoreHeight}, UiPalette::StatsBlu);
    fill({left + half, scoreY, half, scoreHeight}, UiPalette::StatsRed);
    const auto scoreText = [&](const std::wstring& value, float x, float w,
                               DWRITE_TEXT_ALIGNMENT alignment) {
      text(FontSlot::Title, value, {x, scoreY, w, scoreHeight}, UiPalette::StatsWhite, alignment);
    };
    scoreText(L"BLU", left + margin, half * 0.45f, DWRITE_TEXT_ALIGNMENT_LEADING);
    scoreText(std::to_wstring(stats.bluWins), left + half * 0.5f, half * 0.5f - margin,
      DWRITE_TEXT_ALIGNMENT_TRAILING);
    scoreText(std::to_wstring(stats.redWins), left + half + margin, half * 0.45f,
      DWRITE_TEXT_ALIGNMENT_LEADING);
    scoreText(L"RED", left + half * 1.5f, half * 0.5f - margin, DWRITE_TEXT_ALIGNMENT_TRAILING);

    const float rowHeight = 29.0f * scale;
    const float tableTop = scoreY + scoreHeight + 14.0f * scale;
    const float tableBottom = panel.bottom() - margin;
    const auto first = (std::min)(static_cast<std::size_t>(matchStatsScroll),
      matchStatsMaxScroll(host, scale, stats));
    matchStatsScroll = static_cast<int>(first);
    const POINT cursor = matchStatsPointer;
    const DemoMatchClassStats* hovered = nullptr;
    const DemoMatchPlayerStats* hoverPlayer = nullptr;
    std::size_t hoveredClass = 0;
    UiRectF hoverIcon{};
    std::size_t rowIndex = 0;
    const auto row = [&](const auto& fields, const auto& fractions, bool header,
                         UiPalette team = UiPalette::StatsPaper, std::size_t lead = 1,
                         const DemoMatchPlayerStats* player = nullptr) {
      const std::size_t index = rowIndex++;
      if (index < first) return;
      const float y = tableTop + static_cast<float>(index - first) * rowHeight;
      if (y + rowHeight > tableBottom) return;
      fill({left, y, width, rowHeight}, header || index % 2 == 0
        ? UiPalette::StatsStripe : UiPalette::StatsPaper);
      float x = left;
      for (std::size_t column = 0; column < fields.size(); ++column) {
        const float cellWidth = width * fractions[column];
        const bool teamCell = column == 0 && team != UiPalette::StatsPaper;
        if (teamCell) {
          fill({x + 2.0f * scale, y + 3.0f * scale, (std::max)(4.0f, cellWidth - 4.0f * scale),
            (std::max)(4.0f, rowHeight - 6.0f * scale)}, team);
        }
        if (player && column == 2) {
          const float step = (std::min)(20.0f * scale, (cellWidth - 4.0f * scale) / static_cast<float>((std::max)(std::size_t{1},
            static_cast<std::size_t>(std::count_if(player->classes.begin() + 1, player->classes.end(),
              [](const auto& item) { return item.playedTicks || item.kills || item.assists || item.deaths || item.damage; })))));
          const float size = (std::min)(16.0f * scale, step - 1.0f);
          float iconX = x + 2.0f * scale;
          for (std::size_t cls = 1; cls < player->classes.size(); ++cls) {
            const auto& detail = player->classes[cls];
            if (!(detail.playedTicks || detail.kills || detail.assists || detail.deaths || detail.damage)) continue;
            const UiRectF icon{iconX, y + (rowHeight - size) * 0.5f, size, size};
            std::vector<OverviewClassChip> pixels;
            if (callbacks.matchClassIcon && callbacks.matchClassIcon(static_cast<std::int32_t>(cls), pixels)) {
              const float unit = size / 8.0f;
              for (const auto& pixel : pixels) {
                const D2D1_COLOR_F rgb = D2D1::ColorF(pixel.rgb);
                const float color[] = {rgb.r, rgb.g, rgb.b, rgb.a};
                fillRgb({icon.x + pixel.x * unit, icon.y + pixel.y * unit,
                  pixel.w * unit, pixel.h * unit}, color);
              }
            } else {
              text(FontSlot::Small, std::wstring(kPlayerClassNames[cls], 1), icon,
                UiPalette::StatsInk, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
            const UiRectF iconHit{iconX, y, step, rowHeight};
            matchStatsHoverRects.push_back(iconHit);
            if (iconHit.contains(
                static_cast<float>(cursor.x), static_cast<float>(cursor.y))) {
              hovered = &detail;
              hoverPlayer = player;
              hoveredClass = cls;
              hoverIcon = icon;
            }
            iconX += step;
          }
        }
        const bool leading = column == lead;
        const float inset = leading ? 10.0f * scale : 4.0f * scale;
        text(header ? FontSlot::Label : FontSlot::Small, fields[column],
          {x + inset, y, cellWidth - 2.0f * inset, rowHeight},
          teamCell ? UiPalette::StatsWhite : UiPalette::StatsInk,
          leading ? DWRITE_TEXT_ALIGNMENT_LEADING : DWRITE_TEXT_ALIGNMENT_CENTER);
        x += cellWidth;
      }
      line(left, y + rowHeight, left + width, y + rowHeight, UiPalette::StatsRule, 1.0f);
    };
    const auto spacer = [&]() { ++rowIndex; };
    const auto currentRowRect = [&](std::size_t targetRowIndex) -> UiRectF {
      if (targetRowIndex < first) return {};
      const float y = tableTop + static_cast<float>(targetRowIndex - first) * rowHeight;
      if (y + rowHeight > tableBottom) return {};
      return {left, y, width, rowHeight};
    };
    const auto heading = [&](const wchar_t* titleText) {
      row(std::array<std::wstring, 1>{titleText}, std::array<float, 1>{1.0f}, true,
        UiPalette::StatsPaper, 0);
    };
    const auto number = [](bool recorded, std::uint64_t value) {
      return recorded ? std::to_wstring(value) : std::wstring(L"—");
    };
    const auto teamColor = [](std::int32_t team) {
      return team == 3 ? UiPalette::StatsBlu : team == 2 ? UiPalette::StatsRed : UiPalette::StatsPaper;
    };
    const auto teamName = [](std::int32_t team) {
      return team == 3 ? L"BLU" : team == 2 ? L"RED" : L"—";
    };
    constexpr std::array<float, 18> playerWidths{0.050f, 0.140f, 0.095f,
      0.040f, 0.040f, 0.040f, 0.058f, 0.055f, 0.052f, 0.048f,
      0.058f, 0.054f, 0.036f, 0.036f, 0.036f, 0.054f, 0.062f, 0.046f};
    const double matchMinutes = stats.durationTicks * secondsPerTick / 60.0;
    const auto perMinute = [&](std::uint64_t value) -> std::wstring {
      if (!stats.damageRecorded || matchMinutes <= 0.0) return L"—";
      return std::to_wstring(std::llround(value / matchMinutes));
    };
    const auto ratio = [](std::uint64_t numerator, std::uint64_t deaths) -> std::wstring {
      if (deaths == 0) return L"—";
      wchar_t value[32]{};
      std::swprintf(value, std::size(value), L"%.1f", static_cast<double>(numerator) / deaths);
      return value;
    };
    heading(uiText(UiTextId::PlayerStats));
    row(std::array<std::wstring, 18>{uiText(UiTextId::PanelColTeam), uiText(UiTextId::PanelColPlayer), uiText(UiTextId::PanelColClass),
      L"K", L"A", L"D", L"DA", L"DA/M", L"KA/D", L"K/D", L"DT", L"DT/M", L"HP", L"BS", L"HS", L"HR", L"Acc%", L"CAP"}, playerWidths, true);
    std::array<DemoMatchPlayerStats, 2> totals{};
    for (const auto& player : stats.players) {
      std::wstring accText = L"—";
      if (player.shots > 0) {
        accText = std::to_wstring(std::llround(100.0 * static_cast<double>(player.hits) / static_cast<double>(player.shots))) + L"%";
        if (player.povInViewOnly) accText += L"*";
        if (player.hasHighAccuracyAnomaly) accText += L"!";
      }
      const std::size_t playerRowIdx = rowIndex;
      row(std::array<std::wstring, 18>{teamName(player.team), widenUtf8(player.name), L"",
        std::to_wstring(player.kills), std::to_wstring(player.assists), std::to_wstring(player.deaths),
        number(stats.damageRecorded, player.damage), perMinute(player.damage),
        ratio(player.kills + player.assists, player.deaths), ratio(player.kills, player.deaths),
        number(stats.damageRecorded, player.damageTaken), perMinute(player.damageTaken),
        number(stats.pickupsRecorded, player.healthPacks),
        number(stats.customKillsRecorded, player.backstabs),
        number(stats.customKillsRecorded, player.headshots),
        number(stats.healingRecorded, player.healingReceived),
        accText, number(stats.capturesRecorded, player.captures)}, playerWidths, false, teamColor(player.team), 1, &player);
      const UiRectF pRect = currentRowRect(playerRowIdx);
      if (pRect.valid()) {
        matchStatsHits.push_back({pRect, MatchStatsHitKind::PlayerExpand, player.userId});
      }
      if (isPlayerExpanded(player.userId)) {
        for (std::size_t cls = 1; cls < player.classes.size(); ++cls) {
          const auto& detail = player.classes[cls];
          if (!(detail.playedTicks || detail.kills || detail.assists || detail.deaths || detail.damage || detail.shots)) continue;
          const std::wstring clsTitle = L"  " + std::wstring(kPlayerClassNames[cls]) + L" · "
            + formatDuration(static_cast<float>(detail.playedTicks * secondsPerTick));
          const std::wstring clsAcc = detail.shots > 0
            ? std::to_wstring(std::llround(100.0 * static_cast<double>(detail.hits) / static_cast<double>(detail.shots))) + L"%"
            : L"—";
          constexpr std::array<float, 5> clsWidths{0.34f, 0.16f, 0.16f, 0.18f, 0.16f};
          row(std::array<std::wstring, 5>{clsTitle,
            L"K " + std::to_wstring(detail.kills),
            L"A/D " + std::to_wstring(detail.assists) + L"/" + std::to_wstring(detail.deaths),
            L"DA " + number(stats.damageRecorded, detail.damage),
            clsAcc}, clsWidths, true, UiPalette::StatsPaper, 0);
          std::vector<const DemoMatchWeaponStats*> aimWeapons;
          for (const auto& w : detail.weapons) {
            if (w.aimTracked && w.shots > 0) aimWeapons.push_back(&w);
          }
          if (!aimWeapons.empty()) {
            constexpr std::array<float, 5> wWidths{0.34f, 0.14f, 0.16f, 0.18f, 0.18f};
            row(std::array<std::wstring, 5>{
              std::wstring(L"    ") + uiText(UiTextId::Weapon), uiText(UiTextId::OverlayKillLabel),
              uiText(UiTextId::Damage), uiEnglish() ? L"Hits/Shots" : L"命中/开火",
              uiText(UiTextId::Accuracy)}, wWidths, true, UiPalette::StatsPaper, 0);
            for (const auto* w : aimWeapons) {
              std::wstring wName = L"    " + widenUtf8(w->name);
              if (w->headshots > 0) wName += L" (HS " + std::to_wstring(w->headshots) + L")";
              const double accPct = 100.0 * static_cast<double>(w->hits) / static_cast<double>(w->shots);
              std::wstring wAcc = std::to_wstring(std::llround(accPct)) + L"%";
              if (player.povInViewOnly) {
                wAcc += uiEnglish() ? L" (PVS)" : L" 仅视野内样本";
              }
              const std::size_t wRowIdx = rowIndex;
              row(std::array<std::wstring, 5>{
                wName, std::to_wstring(w->kills), number(stats.damageRecorded, w->damage),
                std::to_wstring(w->hits) + L" / " + std::to_wstring(w->shots), wAcc},
                wWidths, false, UiPalette::StatsPaper, 0);
              const UiRectF wRect = currentRowRect(wRowIdx);
              if (wRect.valid()) {
                const float accX = wRect.x + wRect.w * (wWidths[0] + wWidths[1] + wWidths[2] + wWidths[3]);
                const float accW = wRect.w * wWidths[4];
                const float barW = (std::max)(0.0f, (std::min)(1.0f, static_cast<float>(accPct / 100.0))) * (accW - 8.0f * scale);
                fill({accX + 4.0f * scale, wRect.bottom() - 3.0f * scale, barW, 2.0f * scale},
                  w->highAccuracyAnomaly ? UiPalette::Bad : UiPalette::Accent);
                if (w->highAccuracyAnomaly) {
                  const float badgeSize = 14.0f * scale;
                  const UiRectF badge{wRect.right() - badgeSize - 4.0f * scale,
                    wRect.y + (wRect.h - badgeSize) * 0.5f, badgeSize, badgeSize};
                  fill(badge, UiPalette::Bad);
                  text(FontSlot::Small, L"!", badge, UiPalette::StatsWhite, DWRITE_TEXT_ALIGNMENT_CENTER);
                  matchStatsHits.push_back({badge, MatchStatsHitKind::AnomalyBadge, player.userId});
                }
              }
            }
          }
        }
      }
      if (player.team == 2 || player.team == 3) {
        auto& total = totals[player.team - 2];
        total.kills += player.kills;
        total.assists += player.assists;
        total.deaths += player.deaths;
        total.damage += player.damage;
        total.damageTaken += player.damageTaken;
        total.healing += player.healing;
        total.ubers += player.ubers;
        total.drops += player.drops;
      }
    }
    // Section 2: Team Summary (logs.tf template: Team | Kills | Damage | Charges | Drops | Caps | Midfights)
    spacer();
    heading(uiText(UiTextId::TeamSummary));
    constexpr std::array<float, 7> teamWidths{0.14f, 0.13f, 0.17f, 0.14f, 0.14f, 0.14f, 0.14f};
    row(std::array<std::wstring, 7>{
      uiText(UiTextId::PanelColTeam), uiText(UiTextId::OverlayKillLabel),
      uiText(UiTextId::Damage), uiEnglish() ? L"Charges" : L"Uber",
      uiEnglish() ? L"Drops" : L"掉Uber", uiEnglish() ? L"Caps" : L"占点",
      uiEnglish() ? L"Midfights" : L"中点胜场"},
      teamWidths, true, UiPalette::StatsPaper, 1);
    for (const int team : {2, 3}) {
      const auto& total = totals[team - 2];
      const std::uint64_t teamCaps = team == 2 ? stats.redCaps : stats.bluCaps;
      const std::uint64_t teamMids = team == 2 ? stats.redMidfights : stats.bluMidfights;
      row(std::array<std::wstring, 7>{teamName(team), std::to_wstring(total.kills),
        number(stats.damageRecorded, total.damage),
        number(stats.ubersRecorded, total.ubers), number(stats.ubersRecorded, total.drops),
        number(stats.capturesRecorded, teamCaps),
        stats.rounds.empty() ? L"—" : std::to_wstring(teamMids)},
        teamWidths, false, teamColor(team), 1);
    }
    // Section 3: Per-Round Breakdown (logs.tf template: Round | Length | Score | BLU K | RED K | BLU UC | RED UC | BLU DA | RED DA | Midfight)
    if (!stats.rounds.empty()) {
      spacer();
      const std::wstring roundsTitle = std::wstring(uiText(UiTextId::Rounds))
        + (uiEnglish() ? L"  (Click to jump)" : L"  (点击跳转回合)");
      heading(roundsTitle.c_str());
      constexpr std::array<float, 10> roundWidths{0.07f, 0.10f, 0.10f, 0.08f, 0.08f, 0.08f, 0.08f, 0.14f, 0.14f, 0.13f};
      row(std::array<std::wstring, 10>{
        uiEnglish() ? L"Round" : L"回合", uiEnglish() ? L"Length" : L"时长",
        uiEnglish() ? L"Score" : L"比分", L"BLU K", L"RED K",
        L"BLU UC", L"RED UC", L"BLU DA", L"RED DA",
        uiEnglish() ? L"Midfight" : L"中点"},
        roundWidths, true, UiPalette::StatsPaper, 0);
      for (std::size_t index = 0; index < stats.rounds.size(); ++index) {
        const auto& round = stats.rounds[index];
        const std::size_t rRowIdx = rowIndex;
        row(std::array<std::wstring, 10>{
          std::to_wstring(index + 1),
          round.durationTicks >= 0 && secondsPerTick > 0.0
            ? formatDuration(static_cast<float>(round.durationTicks * secondsPerTick)) : L"—",
          std::to_wstring(round.bluWins) + L" - " + std::to_wstring(round.redWins),
          std::to_wstring(round.bluKills), std::to_wstring(round.redKills),
          std::to_wstring(round.bluUbers), std::to_wstring(round.redUbers),
          number(stats.damageRecorded, round.bluDamage),
          number(stats.damageRecorded, round.redDamage),
          round.midfightWinner == 2 ? L"RED" : (round.midfightWinner == 3 ? L"BLU" : L"—")},
          roundWidths, false, teamColor(round.winner), 1);
        const UiRectF rRect = currentRowRect(rRowIdx);
        if (rRect.valid() && round.startTick >= 0) {
          matchStatsHits.push_back({rRect, MatchStatsHitKind::RoundJump, round.startTick});
        }
      }
    }
    // Section 4: Per-Medic Detailed Cards + Heal Target Spread (logs.tf template)
    std::vector<const DemoMatchPlayerStats*> medics;
    for (const auto& p : stats.players) {
      if (p.healing > 0 || p.ubers > 0 || p.drops > 0) medics.push_back(&p);
    }
    if (!medics.empty()) {
      spacer();
      heading(uiEnglish() ? L"Medic Stats & Heal Spread (logs.tf)" : L"医生详细统计与治疗分配 (logs.tf)");
      constexpr std::array<float, 4> medKvWidths{0.32f, 0.24f, 0.24f, 0.20f};
      constexpr std::array<float, 4> htWidths{0.44f, 0.18f, 0.22f, 0.16f};
      for (const auto* med : medics) {
        if (med != medics.front()) spacer();
        const std::wstring healPerMin = (stats.healingRecorded && matchMinutes > 0.0)
          ? std::to_wstring(std::llround(med->healing / matchMinutes)) + L"/m" : L"—";
        const std::wstring buildText = med->avgUberBuildSec > 0.5
          ? std::to_wstring(std::llround(med->avgUberBuildSec)) + L"s" : L"—";
        row(std::array<std::wstring, 4>{
          teamName(med->team), widenUtf8(med->name),
          (uiEnglish() ? L"Healing: " : L"治疗: ") + number(stats.healingRecorded, med->healing) + L" (" + healPerMin + L")",
          L"UC " + number(stats.ubersRecorded, med->ubers) + L" / D " + number(stats.ubersRecorded, med->drops)},
          medKvWidths, false, teamColor(med->team), 1);
        row(std::array<std::wstring, 4>{
          uiEnglish() ? L"  Avg Build Time" : L"  平均攒Uber", buildText,
          uiEnglish() ? L"Deaths After Charge" : L"  交Uber后阵亡", std::to_wstring(med->deathsAfterCharge)},
          medKvWidths, true, UiPalette::StatsPaper, 0);
        if (!med->healTargets.empty()) {
          row(std::array<std::wstring, 4>{
            uiEnglish() ? L"  Heal Target" : L"  治疗对象",
            uiEnglish() ? L"Class" : L"兵种",
            uiEnglish() ? L"Heals" : L"治疗量", L"%"},
            htWidths, true, UiPalette::StatsPaper, 0);
          std::uint64_t totalTargetHeals = 0;
          for (const auto& ht : med->healTargets) totalTargetHeals += ht.healing;
          const std::size_t maxHt = (std::min<std::size_t>)(med->healTargets.size(), 8u);
          for (std::size_t hi = 0; hi < maxHt; ++hi) {
            const auto& ht = med->healTargets[hi];
            const std::wstring clsName = (ht.targetClass >= 1 && ht.targetClass <= 9)
              ? std::wstring(kPlayerClassNames[ht.targetClass]) : L"—";
            const std::wstring pct = totalTargetHeals > 0
              ? std::to_wstring(std::llround(100.0 * static_cast<double>(ht.healing) / static_cast<double>(totalTargetHeals))) + L"%"
              : L"—";
            row(std::array<std::wstring, 4>{
              L"  " + widenUtf8(ht.targetName), clsName,
              std::to_wstring(ht.healing), pct},
              htWidths, false, UiPalette::StatsPaper, 0);
          }
        }
      }
    }
    // Section 5: Class Matrix (logs.tf 3-tab switcher: Kills / Kills+Assists / Deaths)
    if (!stats.players.empty()) {
      const int activeTab = std::clamp(classMatrixTab, 0, 2);
      const auto matrixCell = [activeTab](const DemoMatchPlayerStats& p, std::size_t clsIdx) -> std::uint64_t {
        if (activeTab == 1) return p.killsByClass[clsIdx] + p.assistsByClass[clsIdx];
        if (activeTab == 2) return p.deathsByClass[clsIdx];
        return p.killsByClass[clsIdx];
      };
      const auto matrixTotal = [activeTab](const DemoMatchPlayerStats& p) -> std::uint64_t {
        if (activeTab == 1) return p.kills + p.assists;
        if (activeTab == 2) return p.deaths;
        return p.kills;
      };
      std::vector<const DemoMatchPlayerStats*> killers;
      for (const auto& p : stats.players) {
        if (matrixTotal(p) > 0) killers.push_back(&p);
      }
      if (!killers.empty()) {
        std::sort(killers.begin(), killers.end(), [&](const DemoMatchPlayerStats* a, const DemoMatchPlayerStats* b) {
          const auto ta = matrixTotal(*a);
          const auto tb = matrixTotal(*b);
          return ta != tb ? ta > tb : a->damage > b->damage;
        });
        spacer();
        heading(uiEnglish() ? L"Class Matrix (logs.tf)" : L"兵种对战矩阵 (logs.tf)");
        // 3 clickable tabs
        const std::size_t tabRowIdx = rowIndex;
        ++rowIndex;
        const UiRectF tabBar = currentRowRect(tabRowIdx);
        if (tabBar.valid()) {
          const wchar_t* tabLabels[3] = {
            uiEnglish() ? L"Kills" : L"击杀",
            uiEnglish() ? L"Kills+Assists" : L"击杀+助攻",
            uiEnglish() ? L"Deaths" : L"阵亡",
          };
          const float tabW = 104.0f * scale;
          const float tabGap = 6.0f * scale;
          for (int t = 0; t < 3; ++t) {
            const UiRectF tr{tabBar.x + static_cast<float>(t) * (tabW + tabGap),
              tabBar.y + 2.0f * scale, tabW, tabBar.h - 4.0f * scale};
            fill(tr, t == activeTab ? UiPalette::Accent : UiPalette::Line);
            text(FontSlot::Small, tabLabels[t], tr,
              t == activeTab ? UiPalette::StatsWhite : UiPalette::Text,
              DWRITE_TEXT_ALIGNMENT_CENTER);
            matchStatsHits.push_back({tr, MatchStatsHitKind::ClassMatrixTab, t});
          }
        }
        constexpr std::array<float, 12> ckWidths{0.07f, 0.21f, 0.07f, 0.07f, 0.07f, 0.07f, 0.07f, 0.07f, 0.07f, 0.07f, 0.07f, 0.09f};
        const wchar_t* totalCol = activeTab == 1 ? L"K+A" : (activeTab == 2 ? L"D" : L"K");
        row(std::array<std::wstring, 12>{
          uiText(UiTextId::PanelColTeam), uiText(UiTextId::PanelColPlayer),
          L"SCT", L"SOL", L"PYR", L"DEM", L"HVY", L"ENG", L"MED", L"SNP", L"SPY", totalCol},
          ckWidths, true, UiPalette::StatsPaper, 0);
        // TF2 class IDs: 1=Scout, 3=Soldier, 7=Pyro, 4=Demo, 6=Heavy, 9=Engi, 5=Medic, 2=Sniper, 8=Spy
        constexpr std::array<std::size_t, 9> kLogsTfClassOrder{1, 3, 7, 4, 6, 9, 5, 2, 8};
        for (const auto* kp : killers) {
          row(std::array<std::wstring, 12>{
            teamName(kp->team), widenUtf8(kp->name),
            std::to_wstring(matrixCell(*kp, kLogsTfClassOrder[0])),
            std::to_wstring(matrixCell(*kp, kLogsTfClassOrder[1])),
            std::to_wstring(matrixCell(*kp, kLogsTfClassOrder[2])),
            std::to_wstring(matrixCell(*kp, kLogsTfClassOrder[3])),
            std::to_wstring(matrixCell(*kp, kLogsTfClassOrder[4])),
            std::to_wstring(matrixCell(*kp, kLogsTfClassOrder[5])),
            std::to_wstring(matrixCell(*kp, kLogsTfClassOrder[6])),
            std::to_wstring(matrixCell(*kp, kLogsTfClassOrder[7])),
            std::to_wstring(matrixCell(*kp, kLogsTfClassOrder[8])),
            std::to_wstring(matrixTotal(*kp))},
            ckWidths, false, teamColor(kp->team), 1);
        }
      }
    }
    if (hovered) {
      const float cardWidth = (std::min)(310.0f * scale, width);
      const auto weaponCount = (std::min)({hovered->weapons.size(), std::size_t{6},
        static_cast<std::size_t>((std::max)(0.0f, std::floor(panel.h / rowHeight) - 5.0f))});
      const float cardHeight = (3.0f + (weaponCount ? 1.0f + weaponCount : 0.0f)) * rowHeight;
      const float cardX = std::clamp(hoverIcon.x - 10.0f * scale, left, left + width - cardWidth);
      const float cardY = hoverIcon.y - cardHeight - 5.0f * scale >= panel.y
        ? hoverIcon.y - cardHeight - 5.0f * scale
        : (std::min)(hoverIcon.bottom() + 5.0f * scale, panel.bottom() - cardHeight);
      const UiRectF card{cardX, cardY, cardWidth, cardHeight};
      fill(card, UiPalette::StatsPaper);
      fill({card.x, card.y, card.w, rowHeight}, teamColor(hoverPlayer->team));
      stroke(card, UiPalette::StatsRule, 1.0f, false);
      text(FontSlot::Label, std::wstring(kPlayerClassNames[hoveredClass]) + L"  ·  "
          + widenUtf8(hoverPlayer->name),
        {card.x + 8.0f * scale, card.y, card.w - 16.0f * scale, rowHeight},
        UiPalette::StatsWhite, DWRITE_TEXT_ALIGNMENT_LEADING);
      const auto detailRow = [&](float offset, const auto& cells, const auto& shares, bool header) {
        const float y = card.y + offset * rowHeight;
        if (header) fill({card.x, y, card.w, rowHeight}, UiPalette::StatsStripe);
        float x = card.x;
        for (std::size_t index = 0; index < cells.size(); ++index) {
          const float w = card.w * shares[index];
          text(FontSlot::Small, cells[index], {x + 3.0f, y, w - 6.0f, rowHeight},
            UiPalette::StatsInk, DWRITE_TEXT_ALIGNMENT_CENTER);
          x += w;
        }
      };
      constexpr std::array<float, 5> detailWidths{0.28f, 0.15f, 0.15f, 0.15f, 0.27f};
      detailRow(1, std::array<std::wstring, 5>{uiText(UiTextId::Duration), uiText(UiTextId::OverlayKillLabel), uiText(UiTextId::Assists), uiText(UiTextId::Deaths), uiText(UiTextId::Damage)},
        detailWidths, true);
      detailRow(2, std::array<std::wstring, 5>{
        formatDuration(static_cast<float>(hovered->playedTicks * secondsPerTick)),
        std::to_wstring(hovered->kills), std::to_wstring(hovered->assists),
        std::to_wstring(hovered->deaths), number(stats.damageRecorded, hovered->damage)},
        detailWidths, false);
      constexpr std::array<float, 4> weaponWidths{0.37f, 0.19f, 0.28f, 0.16f};
      const auto withShare = [](std::uint64_t value, std::uint64_t total) {
        auto result = std::to_wstring(value);
        if (total > 0) {
          result += L" (" + std::to_wstring(std::llround(100.0 * value / total)) + L"%)";
        }
        return result;
      };
      if (weaponCount) {
        detailRow(3, std::array<std::wstring, 4>{uiText(UiTextId::Weapon), uiText(UiTextId::OverlayKillLabel), uiText(UiTextId::Damage), uiText(UiTextId::Accuracy)}, weaponWidths, true);
        for (std::size_t index = 0; index < weaponCount; ++index) {
          const auto& weapon = hovered->weapons[index];
          detailRow(4.0f + static_cast<float>(index), std::array<std::wstring, 4>{
            weapon.name.empty() ? uiText(UiTextId::WeaponNumber) + std::to_wstring(weapon.weaponId) : widenUtf8(weapon.name),
            withShare(weapon.kills, hovered->kills),
            stats.damageRecorded ? withShare(weapon.damage, hovered->damage) : L"—",
            (weapon.aimTracked && weapon.shots > 0)
              ? (std::to_wstring(std::llround(100.0 * static_cast<double>(weapon.hits) / static_cast<double>(weapon.shots))) + L"%")
              : std::wstring(L"—")}, weaponWidths, false);
        }
      }
    }
  }

  void drawWorkspace(const UiSnapshot& snapshot,
      const WorkspaceLayout& layout, const D2dWorkspaceModel& model) {
    fill(layout.topBar, UiPalette::Background);
    line(layout.topBar.x, layout.topBar.bottom() - 1.0f, layout.topBar.right(),
      layout.topBar.bottom() - 1.0f, UiPalette::Line, 1.0f);
    const std::int32_t ticks = snapshot.ticks;
    const double elapsed = ticks > 0 ? snapshot.durationSeconds
      * static_cast<double>(std::clamp(snapshot.tick, 0, ticks)) / ticks : 0.0;
    const std::wstring time = (elapsed > 0.0 ? formatDuration(static_cast<float>(elapsed)) : L"0:00")
      + L" / " + formatDuration(static_cast<float>(snapshot.durationSeconds));
    const std::wstring clock = time + L"  ·  tick " + std::to_wstring(snapshot.tick)
      + (snapshot.playing ? uiText(UiTextId::PlayingSuffix) : uiText(UiTextId::PausedSuffix));
    std::wstring titleText = widenUtf8(snapshot.mapName);
    if (snapshot.mapUsedFallbackVersion && !snapshot.resolvedMapName.empty()) {
      titleText += uiEnglish()
        ? (L"  (nearby: " + widenUtf8(snapshot.resolvedMapName) + L")")
        : (L"  (\x5df2\x4f7f\x7528\x76f8\x8fd1\x7248\x672c: " + widenUtf8(snapshot.resolvedMapName) + L")");
    }
    text(FontSlot::Label, titleText, layout.title,
      UiPalette::Text, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!layout.transportTime.valid()) {
      text(FontSlot::Small, clock, layout.status, UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    const auto hoverBar = [&](const UiRectF& r) {
      return workspaceTimelinePointer.x >= 0 && r.contains(static_cast<float>(workspaceTimelinePointer.x), static_cast<float>(workspaceTimelinePointer.y));
    };
    if (layout.mapButton.valid() && callbacks.toggleMap) {
      const bool hv = hoverBar(layout.mapButton);
      fill(layout.mapButton, model.mapOpen ? UiPalette::Accent : (hv ? UiPalette::Highlight : UiPalette::Panel));
      stroke(layout.mapButton, hv || model.mapOpen ? UiPalette::Accent : UiPalette::Line, 1.0f, false);
      text(FontSlot::Small, uiText(UiTextId::Map), layout.mapButton, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    if (layout.splitButton.valid() && callbacks.toggleSplit) {
      const bool hv = hoverBar(layout.splitButton);
      const bool splitActive = model.splitEnabled || model.splitPopout;
      fill(layout.splitButton, splitActive ? UiPalette::Accent : (hv ? UiPalette::Highlight : UiPalette::Panel));
      stroke(layout.splitButton, hv || splitActive ? UiPalette::Accent : UiPalette::Line, 1.0f, false);
      text(FontSlot::Small, uiText(UiTextId::SplitPanes), layout.splitButton, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    if (layout.workspaceSettingsButton.valid() && callbacks.openWorkspaceSettings) {
      const bool hv = hoverBar(layout.workspaceSettingsButton);
      fill(layout.workspaceSettingsButton, hv ? UiPalette::Highlight : UiPalette::Panel);
      stroke(layout.workspaceSettingsButton, hv ? UiPalette::Accent : UiPalette::Line, 1.0f, false);
      text(FontSlot::Small, uiText(UiTextId::ToolSettings), layout.workspaceSettingsButton, UiPalette::Text,
        DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    if (layout.themeButton.valid() && (callbacks.setTheme || callbacks.openThemeMenu)) {
      const bool hv = hoverBar(layout.themeButton);
      const UiTheme activeTheme = uiTheme();
      const std::wstring themeLabel = uiThemeName(activeTheme, uiEnglish());
      fill(layout.themeButton, hv ? UiPalette::Highlight : UiPalette::Panel);
      stroke(layout.themeButton, UiPalette::Accent, 1.0f, false);
      text(FontSlot::Small, themeLabel, layout.themeButton, UiPalette::Text,
        DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    if (model.splitEnabled && !model.splitPopout && layout.viewport.valid()) {
      const float x = std::floor(layout.viewport.x + layout.viewport.w * model.splitFraction);
      line(x, layout.viewport.y, x, layout.viewport.bottom(), UiPalette::Line, 2.0f * layout.scale);
    }
    if (model.isPovDemo && layout.viewport.valid()) {
      if (model.povTargetLeftPvs) {
        const float edge = 18.0f * layout.scale;
        const float vig[4]{0.04f, 0.05f, 0.07f, 0.48f};
        fillRgb({layout.viewport.x, layout.viewport.y, layout.viewport.w, edge}, vig);
        fillRgb({layout.viewport.x, layout.viewport.bottom() - edge, layout.viewport.w, edge}, vig);
        fillRgb({layout.viewport.x, layout.viewport.y + edge, edge, (std::max)(0.0f, layout.viewport.h - 2.0f * edge)}, vig);
        fillRgb({layout.viewport.right() - edge, layout.viewport.y + edge, edge, (std::max)(0.0f, layout.viewport.h - 2.0f * edge)}, vig);
      }
      UiRectF povPill, povBtn;
      bool showPovBtn = false;
      if (computePovBannerRects(layout, model, povPill, povBtn, showPovBtn)) {
        const bool viewingOther = model.povRecorderEntity > 0 && model.followedEntity != model.povRecorderEntity;
        float fadeAlpha = 1.0f;
        if (!model.povTargetLeftPvs && !viewingOther && model.povBannerElapsedMs > 6000) {
          fadeAlpha = std::clamp(1.0f - static_cast<float>(model.povBannerElapsedMs - 6000) / 1000.0f, 0.0f, 1.0f);
        }
        if (fadeAlpha > 0.02f) {
          const float pillBg[4]{20.0f / 255.0f, 22.0f / 255.0f, 28.0f / 255.0f, 0.86f * fadeAlpha};
          const float pillBorder[4]{1.0f, 1.0f, 1.0f, 0.14f * fadeAlpha};
          const float dotColor[4]{0.96f, 0.62f, 0.04f, fadeAlpha};
          const float labelColor[4]{235.0f / 255.0f, 226.0f / 255.0f, 202.0f / 255.0f, fadeAlpha};
          const float btnBg[4]{207.0f / 255.0f, 106.0f / 255.0f, 50.0f / 255.0f, 0.90f * fadeAlpha};
          const float btnText[4]{1.0f, 1.0f, 1.0f, fadeAlpha};
          fillRgb(povPill, pillBg);
          strokeRgb(povPill, pillBorder, 1.0f);
          const float dotSize = 6.0f * layout.scale;
          fillRgb({povPill.x + 10.0f * layout.scale, povPill.y + (povPill.h - dotSize) * 0.5f, dotSize, dotSize},
            dotColor);
          const std::wstring recName = widenUtf8(model.povRecorderName.empty()
            ? ("#" + std::to_string(model.povRecorderEntity)) : model.povRecorderName);
          const std::wstring targetName = widenUtf8(model.povHeldTargetName.empty()
            ? ("#" + std::to_string(model.followedEntity)) : model.povHeldTargetName);
          std::wstring bannerText;
          if (model.povTargetLeftPvs) {
            if (model.povHeldTargetDead) {
              bannerText = uiEnglish()
                ? (L"Player [" + targetName + L"] died out of PVS (resumes after respawn & re-entry)")
                : (L"\u73a9\u5bb6 [" + targetName + L"] \u5df2\u9635\u4ea1\uff08\u91cd\u751f\u5e76\u91cd\u5165\u89c6\u91ce\u540e\u81ea\u52a8\u6062\u590d\u8ddf\u968f\uff09");
            } else {
              bannerText = uiEnglish()
                ? (L"Player [" + targetName + L"] left recorder PVS, view held (resumes on re-entry)")
                : (L"\u73a9\u5bb6 [" + targetName + L"] \u5df2\u79bb\u51fa\u5f55\u5236\u8005\u89c6\u91ce\uff0c\u955c\u5934\u5df2\u505c\u5728\u6700\u540e\u4f4d\u7f6e\uff08\u91cd\u65b0\u51fa\u73b0\u540e\u81ea\u52a8\u6062\u590d\u8ddf\u968f\uff09");
            }
          } else if (viewingOther) {
            bannerText = uiEnglish()
              ? (L"Viewing via " + recName + L" POV \u00b7 Out-of-PVS hidden")
              : (L"\u901a\u8fc7 " + recName + L" POV \u89c2\u770b \u00b7 \u4ec5\u663e\u793a\u5f55\u5236\u89c6\u91ce\u5185\u5b9e\u4f53");
          } else {
            bannerText = uiEnglish()
              ? (L"POV Recorder: " + recName + L" \u00b7 PVS culling active")
              : (L"POV \u5f55\u5236\u89c6\u89d2: " + recName + L" \u00b7 \u89c6\u91ce\u5916\u5b9e\u4f53\u5df2\u6309 PVS \u5254\u9664");
          }
          const float textLeft = povPill.x + 22.0f * layout.scale;
          const float textRight = showPovBtn ? (povBtn.x - 8.0f * layout.scale) : (povPill.right() - 10.0f * layout.scale);
          const UiRectF labelRect{textLeft, povPill.y, (std::max)(20.0f, textRight - textLeft), povPill.h};
          textRgb(FontSlot::Small, bannerText, labelRect, labelColor, DWRITE_TEXT_ALIGNMENT_LEADING);
          if (showPovBtn) {
            fillRgb(povBtn, btnBg);
            textRgb(FontSlot::Small, uiEnglish() ? L"Back to POV (R)" : L"\u8fd4\u56de\u5f55\u5236\u8005\u89c6\u89d2 (R)",
              povBtn, btnText, DWRITE_TEXT_ALIGNMENT_CENTER);
          }
        }
      }
    }
    drawReturnButton(layout);
    if (layout.launcherButton.valid()) {
      fill(layout.launcherButton, UiPalette::Panel);
      stroke(layout.launcherButton, UiPalette::Line, 1.0f, false);
      text(FontSlot::Small, uiText(UiTextId::ReturnToPlayer), layout.launcherButton,
        UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    drawPlayerPanel(layout, model);
    if (callbacks.matchStats && callbacks.matchStats(callbacks.user)) {
      fill(layout.matchStatsButton, matchStatsWindow ? UiPalette::Accent : UiPalette::Panel);
      stroke(layout.matchStatsButton, UiPalette::Accent, 1.5f, false);
      text(FontSlot::Small, uiText(UiTextId::MatchStats), layout.matchStatsButton,
        matchStatsWindow ? UiPalette::StatsWhite : UiPalette::Accent, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    if (layout.anomalyPanel.valid()) {
      const float scale = layout.scale;
      fill(layout.anomalyPanel, UiPalette::Panel);
      stroke(layout.anomalyPanel, UiPalette::Line, 1.0f, false);
      const UiRectF heading{layout.anomalyList.x, layout.anomalyPanel.y + 4.0f * scale,
        layout.anomalyList.w, 20.0f * scale};
      text(FontSlot::Label, resultsOpen ? uiText(UiTextId::AnalysisResults) : uiText(UiTextId::Anomalies), heading,
        UiPalette::Text, DWRITE_TEXT_ALIGNMENT_LEADING);
      if (resultsOpen && model.visibleAnomalies.empty()) {
        const wchar_t* status = snapshot.motionAnalysis.valid ? uiText(UiTextId::NoAnomalies)
          : (snapshot.skipMotionAnalysis ? uiText(UiTextId::AnalysisSkipped) : uiText(UiTextId::NoAnalysisResults));
        const UiRectF statusRow{layout.anomalyList.x, layout.anomalyList.y,
          layout.anomalyList.w, kWorkspacePlayerRowHeight * scale};
        text(FontSlot::Small, status, statusRow, UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_LEADING);
      }
      if (!model.visibleAnomalies.empty()) {
        fill(layout.reviewButton, UiPalette::Highlight);
        text(FontSlot::Small, model.review.active ? uiText(UiTextId::EndReview) : uiText(UiTextId::ReviewAnomalies),
          layout.reviewButton, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
      }
      const float rowHeight = kWorkspacePlayerRowHeight * scale;
      for (std::size_t index = 0; index < model.visibleAnomalies.size(); ++index) {
        const auto& anomaly = model.visibleAnomalies[index];
        const UiRectF row{layout.anomalyList.x, layout.anomalyList.y + index * rowHeight,
          layout.anomalyList.w, rowHeight};
        text(FontSlot::Small, anomalyKindLabel(anomaly.kind) + L" · tick "
            + std::to_wstring(anomaly.startTick - model.serverToEntryOffset),
          row, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_LEADING);
      }
    }
    if (layout.transport.valid()) {
      const UiRectF bottomPanel{0.0f, layout.transport.y, layout.transport.w,
        layout.client.bottom() - layout.transport.y};
      fill(bottomPanel, UiPalette::Background);
      const UiRectF language{layout.strip.x, layout.playButton.y, 38.0f * layout.scale, layout.playButton.h};
      fill(language, UiPalette::Panel);
      stroke(language, UiPalette::Line, 1.0f, false);
      text(FontSlot::Small, uiText(UiTextId::LanguageSwitch), language, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
      if (layout.transportTime.valid()) {
        for (int field = 1; field <= 2; ++field) {
          const auto& rect = field == 1 ? layout.transportTime : layout.transportTick;
          fill(rect, UiPalette::Panel);
          if (timelineEdit == field) stroke(rect, timelineEditInvalid ? UiPalette::Bad : UiPalette::Accent, 1, false);
          const auto value = field == 1 ? formatDuration(static_cast<float>(elapsed))
            : L"#" + std::to_wstring(snapshot.tick);
          text(FontSlot::Small, timelineEdit == field ? timelineEditValue + L"|" : value,
            rect, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
      }
      constexpr UiTextId zoomLabels[] = {UiTextId::ZoomFit, UiTextId::Zoom5m, UiTextId::Zoom1m,
        UiTextId::Zoom30s, UiTextId::Zoom10s};
      const auto timelineButton = [&](const UiRectF& rect, const wchar_t* label) {
        fill(rect, UiPalette::Panel);
        text(FontSlot::Small, label, rect, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
      };
      for (int i = 0; i < 5; ++i) timelineButton(layout.zoomPresets[i], uiText(zoomLabels[i]));
      timelineButton(layout.timelineMode, uiText(model.timelineFollow ? UiTextId::TimelineFollow : UiTextId::TimelineDrag));
      timelineButton(layout.returnToPlayhead, model.playheadInView ? L"↦"
        : model.overviewPlayheadX < model.overviewWindowX ? L"‹" : L"›");
      if (layout.overview.valid()) {
        constexpr float red[] = {0.49f, 0.19f, 0.18f, 1.0f};
        constexpr float blu[] = {0.18f, 0.31f, 0.49f, 1.0f};
        fill(layout.overview, UiPalette::Panel);
        for (const auto& [mark, kind] : model.overviewMarks) {
          if (kind == 2) fillRgb(mark, red);
          else if (kind == 3) fillRgb(mark, blu);
          else fill(mark, kind == 1 ? UiPalette::Bad : kind == 0 ? UiPalette::Highlight : UiPalette::Line);
        }
        stroke({model.overviewWindowX, layout.overview.y, model.overviewWindowW,
          layout.overview.h}, UiPalette::Text, 1, false);
      }
      if (timelineEditInvalid) {
        const auto& rect = timelineEdit == 1 ? layout.transportTime : layout.transportTick;
        const auto maxValue = timelineEdit == 1 ? formatDuration(snapshot.durationSeconds)
          : std::to_wstring(snapshot.ticks);
        const UiRectF hint{(std::max)(0.0f, rect.right() - 210.0f * layout.scale),
          rect.y - 23.0f * layout.scale, 210.0f * layout.scale, 22.0f * layout.scale};
        fill(hint, UiPalette::Panel);
        text(FontSlot::Small, uiText(timelineEdit == 1 ? UiTextId::TimeRangeHint : UiTextId::TickRangeHint)
          + std::wstring(L" · 0–") + maxValue, hint, UiPalette::Bad, DWRITE_TEXT_ALIGNMENT_CENTER);
      }
      for (int i = 0; i < 2; ++i) {
        const auto& button = layout.tickButtons[i];
        if (!button.valid()) continue;
        fill(button, UiPalette::Panel);
        stroke(button, UiPalette::Line, 1.0f, false);
        text(FontSlot::Small, i == 0 ? L"‹ tick" : L"tick ›", button, UiPalette::Text,
          DWRITE_TEXT_ALIGNMENT_CENTER);
      }
      fill(layout.playButton, UiPalette::Accent);
      stroke(layout.playButton, UiPalette::Line, 1.0f, false);
      text(FontSlot::Label, snapshot.playing ? L"Ⅱ" : L"▶",
        layout.playButton, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
      if (layout.broadcastButton.valid() && callbacks.toggleBroadcast) {
        fill(layout.broadcastButton, model.broadcastEnabled ? UiPalette::Highlight : UiPalette::Panel);
        stroke(layout.broadcastButton, UiPalette::Line, 1.0f, false);
        text(FontSlot::Small, uiText(UiTextId::BroadcastHud), layout.broadcastButton, UiPalette::Text,
          DWRITE_TEXT_ALIGNMENT_CENTER);
      }
      if (layout.speedSlowerButton.valid() && layout.speedReadout.valid()
          && layout.speedFasterButton.valid()) {
        fill(layout.speedSlowerButton, UiPalette::Panel);
        stroke(layout.speedSlowerButton, UiPalette::Line, 1.0f, false);
        text(FontSlot::Small, L"−", layout.speedSlowerButton, UiPalette::Text,
          DWRITE_TEXT_ALIGNMENT_CENTER);
        fill(layout.speedReadout, UiPalette::Line);
        text(FontSlot::Small, formatPlaybackSpeed(model.playbackSpeed),
          layout.speedReadout, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
        fill(layout.speedFasterButton, UiPalette::Panel);
        stroke(layout.speedFasterButton, UiPalette::Line, 1.0f, false);
        text(FontSlot::Small, L"+", layout.speedFasterButton, UiPalette::Text,
          DWRITE_TEXT_ALIGNMENT_CENTER);
      }
      for (int index = 0; index < 5; ++index) {
        const auto& button = layout.speedPresetButtons[index];
        if (!button.valid()) continue;
        const bool current = std::abs(model.playbackSpeed - kWorkspaceSpeedPresets[index]) < 0.001;
        fill(button, current ? UiPalette::Accent : UiPalette::Panel);
        stroke(button, UiPalette::Line, 1.0f, false);
        text(FontSlot::Small, formatPlaybackSpeed(kWorkspaceSpeedPresets[index]), button,
          current ? UiPalette::Background : UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_CENTER);
      }
      if (layout.volumeSlider.valid()) {
        const auto& slider = layout.volumeSlider;
        const float y = slider.y + slider.h * 0.5f - 1.5f * layout.scale;
        text(FontSlot::Small, uiText(UiTextId::Volume), {slider.x - 32.0f * layout.scale, slider.y,
          29.0f * layout.scale, slider.h}, UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_CENTER);
        fill({slider.x, y, slider.w, 3.0f * layout.scale}, UiPalette::Line);
        fill({slider.x, y, slider.w * std::clamp(model.volumePercent / 100.0f, 0.0f, 1.0f),
          3.0f * layout.scale}, UiPalette::Text);
      }
      if (layout.volumeButtons[1].valid()) {
        const std::wstring labels[] = {L"−",
          layout.volumeSlider.valid() ? (model.muted ? uiText(UiTextId::Unmute) : uiText(UiTextId::MenuPlayMute))
            : (model.muted ? uiText(UiTextId::MenuPlayMute) : uiText(UiTextId::VolumePrefix) + std::to_wstring(model.volumePercent) + L"%"),
          L"+"};
        for (int index = 0; index < 3; ++index) {
          const auto& button = layout.volumeButtons[index];
          if (!button.valid()) continue;
          fill(button, index == 1 && model.muted ? UiPalette::Highlight : UiPalette::Panel);
          stroke(button, UiPalette::Line, 1.0f, false);
          text(FontSlot::Small, labels[index], button, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
      }
    }
    if (layout.cameraButtons[0].valid()) {
      const wchar_t* labels[] = {uiText(UiTextId::StatusCamFirstPerson), uiText(UiTextId::StatusCamThirdPerson), uiText(UiTextId::StatusCamFreeLook)};
      for (int index = 0; index < 3; ++index) {
        const auto& button = layout.cameraButtons[index];
        const bool active = index == static_cast<int>(model.cameraMode);
        const bool hv = hoverBar(button);
        fill(button, active ? UiPalette::Accent : (hv ? UiPalette::Highlight : UiPalette::Panel));
        stroke(button, active || hv ? UiPalette::Accent : UiPalette::Line, 1.0f, false);
        text(FontSlot::Small, labels[index], button, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
      }
    }
    if (layout.outlineButton.valid()) {
      const bool hv = hoverBar(layout.outlineButton);
      fill(layout.outlineButton, model.outlineEnabled ? UiPalette::Accent : (hv ? UiPalette::Highlight : UiPalette::Panel));
      stroke(layout.outlineButton, hv || model.outlineEnabled ? UiPalette::Accent : UiPalette::Line, 1.0f, false);
      text(FontSlot::Small, uiText(UiTextId::Outline), layout.outlineButton,
        UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    if (layout.damageModeButton.valid()) {
      const bool hv = hoverBar(layout.damageModeButton);
      fill(layout.damageModeButton, hv ? UiPalette::Highlight : UiPalette::Panel);
      stroke(layout.damageModeButton, hv ? UiPalette::Accent : UiPalette::Line, 1.0f, false);
      text(FontSlot::Small, uiText(UiTextId::Display),
        layout.damageModeButton, UiPalette::Text, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    // The strip and then the banner: the banner is composed over the tracks, so
    // painting it last is what keeps its buttons clickable-looking at the top.
    std::wstring uberTooltip;
    if (model.tracksVisible && model.strip.focusValid) {
      drawHudShapes(model.strip.primitives, layout.scale);
    } else if (model.tracksVisible) {
      const auto& strip = model.strip;
      const float scale = layout.scale;
      const float w = strip.trackX1 - strip.trackX0;
      const float pitch = layout.strip.h / 4.0f;
      const wchar_t* labels[] = {uiText(UiTextId::Rounds), uiText(UiTextId::OverlayKillLabel),
        uiText(UiTextId::Anomalies), uiText(UiTextId::TurnRate)};
      for (int lane = 0; lane < 4; ++lane) {
        const float y = layout.strip.y + lane * pitch;
        fill({strip.trackX0, y, w, pitch - 3.0f * scale}, UiPalette::Panel);
        text(FontSlot::Small, labels[lane], {layout.strip.x, y, 60.0f * scale, pitch},
          UiPalette::Muted, DWRITE_TEXT_ALIGNMENT_LEADING);
      }
      // Round gaps leave the top win stripe open and shade the body interval in dark scrim.
      constexpr float kGapScrim[] = {0.0f, 0.0f, 0.0f, 0.35f};
      for (const auto& gap : model.roundGaps) {
        fillRgb({gap.x, layout.strip.y, gap.w, layout.strip.h}, kGapScrim);
      }
      constexpr float kWinRed[] = {224.0f / 255.0f, 76.0f / 255.0f, 71.0f / 255.0f, 1.0f};
      constexpr float kWinBlu[] = {74.0f / 255.0f, 144.0f / 255.0f, 226.0f / 255.0f, 1.0f};
      constexpr float kWinGrey[] = {107.0f / 255.0f, 114.0f / 255.0f, 128.0f / 255.0f, 1.0f};
      constexpr float kRoundFill[] = {0.19f, 0.21f, 0.23f, 1.0f};
      constexpr float kRoundHover[] = {0.25f, 0.28f, 0.32f, 1.0f};
      const float stripeH = std::clamp(4.0f * scale, 3.0f, pitch * 0.35f);
      for (const auto& bar : model.roundBars) {
        const UiRectF rect{bar.x, layout.strip.y, (std::max)(0.0f, bar.w - scale), pitch - 3.0f * scale};
        if (rect.w <= 0.0f) continue;
        fillRgb(rect, bar.hovered ? kRoundHover : kRoundFill);
        const float* winCol = bar.winnerTeam == 2 ? kWinRed : bar.winnerTeam == 3 ? kWinBlu : kWinGrey;
        fillRgb({rect.x, rect.y, rect.w, stripeH}, winCol);
        if (rect.w >= 18.0f * scale) {
          text(FontSlot::Small, L"R" + std::to_wstring(bar.index + 1),
            {rect.x + 4.0f * scale, rect.y + stripeH * 0.5f, (std::max)(0.0f, rect.w - 4.0f * scale), rect.h - stripeH * 0.5f},
            UiPalette::Text, DWRITE_TEXT_ALIGNMENT_LEADING);
        }
      }
      const float killMidline = layout.strip.y + 1.5f * pitch - 1.5f * scale;
      line(strip.trackX0, killMidline, strip.trackX1, killMidline, UiPalette::Muted, scale);
      for (const auto& mark : model.killTicks) {
        const float height = (pitch - 5.0f * scale) * (mark.focusedKill ? 0.5f : 0.36f);
        const float y = mark.above ? killMidline - height
          : mark.below ? killMidline : killMidline - scale;
        fill({mark.x, y, 1.5f * scale, mark.above || mark.below ? height : 2.0f * scale},
          mark.team == 2 ? UiPalette::Red : mark.team == 3 ? UiPalette::Blu : UiPalette::Muted);
      }
      // Gold Uber deployment / red-capped Uber drop markers on timeline kill track.
      if (callbacks.matchStats && model.viewTo > model.viewFrom) {
        if (const auto* ms = callbacks.matchStats(callbacks.user); ms && ms->valid && !ms->uberEvents.empty()) {
          const float spanTicks = static_cast<float>(model.viewTo - model.viewFrom);
          const float uberGold[4] = {1.0f, 0.84f, 0.18f, 0.96f};
          const float uberDrop[4] = {1.0f, 0.30f, 0.24f, 0.96f};
          const float trackTop = layout.strip.y + pitch + 2.0f * scale;
          const float trackH = pitch - 4.0f * scale;
          const bool pointerInStrip = layout.strip.contains(
            static_cast<float>(workspaceTimelinePointer.x),
            static_cast<float>(workspaceTimelinePointer.y));
          float bestUberDist = 7.0f * scale;
          for (const auto& ue : ms->uberEvents) {
            const std::int32_t serverTick = ue.tick - model.serverToEntryOffset;
            if (serverTick < model.viewFrom || serverTick > model.viewTo) continue;
            const float frac = static_cast<float>(serverTick - model.viewFrom) / spanTicks;
            const float ux = strip.trackX0 + frac * w;
            fillRgb({ux - 1.0f * scale, trackTop, 2.5f * scale, trackH}, ue.dropped ? uberDrop : uberGold);
            if (pointerInStrip) {
              const float dist = std::fabs(static_cast<float>(workspaceTimelinePointer.x) - ux);
              if (dist < bestUberDist) {
                bestUberDist = dist;
                const float tSec = model.timelineTickRate > 0.0
                  ? static_cast<float>(ue.tick / model.timelineTickRate) : 0.0f;
                std::wstring medicName;
                for (const auto& mp : ms->players) {
                  if (mp.userId == ue.medicUserId && !mp.name.empty()) {
                    medicName = widenUtf8(mp.name);
                    break;
                  }
                }
                const wchar_t* teamTag = ue.team == 2 ? L"RED" : (ue.team == 3 ? L"BLU" : L"MED");
                const wchar_t* kindTag = ue.dropped
                  ? (uiEnglish() ? L"UBER DROP" : L"掉 Uber")
                  : (uiEnglish() ? L"UBER" : L"交 Uber");
                uberTooltip = (tSec > 0.0f ? formatDuration(tSec) : L"0:00") + L"  "
                  + teamTag + (medicName.empty() ? L"" : (L" · " + medicName)) + L" · " + kindTag;
              }
            }
          }
        }
      }
      // A-B review loop highlight band & tick bookmark pins.
      if (model.viewTo > model.viewFrom) {
        const float spanTicks = static_cast<float>(model.viewTo - model.viewFrom);
        const auto tickToX = [&](std::int32_t playbackTick) -> float {
          const std::int32_t st = playbackTick - model.serverToEntryOffset;
          return strip.trackX0 + (static_cast<float>(st - model.viewFrom) / spanTicks) * w;
        };
        if (model.abLoopStartTick >= 0 && model.abLoopEndTick > model.abLoopStartTick) {
          const float ax = std::clamp(tickToX(model.abLoopStartTick), strip.trackX0, strip.trackX1);
          const float bx = std::clamp(tickToX(model.abLoopEndTick), strip.trackX0, strip.trackX1);
          if (bx > ax) {
            const float bandCol[4] = {0.20f, 0.85f, 0.95f, model.abLoopEnabled ? 0.16f : 0.07f};
            const float edgeCol[4] = {0.20f, 0.85f, 0.95f, model.abLoopEnabled ? 0.92f : 0.45f};
            fillRgb({ax, layout.strip.y, bx - ax, layout.strip.h}, bandCol);
            fillRgb({ax, layout.strip.y, 1.5f * scale, layout.strip.h}, edgeCol);
            fillRgb({bx - 1.5f * scale, layout.strip.y, 1.5f * scale, layout.strip.h}, edgeCol);
          }
        }
        if (!model.tickBookmarks.empty()) {
          const float bmCol[4] = {0.22f, 0.92f, 0.98f, 0.95f};
          for (const std::int32_t bmTick : model.tickBookmarks) {
            const std::int32_t st = bmTick - model.serverToEntryOffset;
            if (st < model.viewFrom || st > model.viewTo) continue;
            const float bx = tickToX(bmTick);
            fillRgb({bx - 1.0f * scale, layout.strip.y, 2.0f * scale, layout.strip.h}, bmCol);
            fillRgb({bx - 3.5f * scale, layout.strip.y, 7.0f * scale, 4.0f * scale}, bmCol);
          }
        }
      }
      const float aliveColour[] = {0.56f, 0.76f, 0.36f, 1.0f};
      for (const auto& [span, alive] : model.presenceSpans) {
        if (alive) fillRgb(span, aliveColour);
        else fill(span, UiPalette::Line);
      }
      for (const auto& mark : strip.marks) {
        fill({mark.x, layout.strip.y + 2.0f * pitch + 3.0f * scale, 2.0f * scale,
          pitch - 7.0f * scale}, mark.hint ? UiPalette::Accent : UiPalette::Bad);
      }
      const float curveBase = layout.strip.y + 4.0f * pitch - 3.0f * scale;
      const auto curveY = [&](float degrees) {
        return curveBase - std::clamp(degrees / 180.0f, 0.0f, 1.0f) * (pitch - 5.0f * scale);
      };
      for (std::size_t i = 1; i < model.turnPeaks.size(); ++i) {
        if (model.turnPeaks[i - 1] < 0.0f || model.turnPeaks[i] < 0.0f) continue;
        const float step = w / static_cast<float>(model.turnPeaks.size() - 1);
        line(strip.trackX0 + (i - 1) * step, curveY(model.turnPeaks[i - 1]),
          strip.trackX0 + i * step, curveY(model.turnPeaks[i]), UiPalette::Accent, scale);
      }
      if (strip.playheadServerTick >= 0) {
        line(strip.playheadX, layout.strip.y - 3.0f * scale, strip.playheadX,
          layout.strip.bottom(), UiPalette::Text, scale);
        const float badgeWidth = 47.0f * scale;
        const float badgeX = std::clamp(strip.playheadX - badgeWidth * 0.5f,
          layout.strip.x, layout.strip.right() - badgeWidth);
        const float badgeY = badgeX > layout.transport.x + 540.0f * scale
            && badgeX + badgeWidth < layout.broadcastButton.x
          ? layout.strip.y - 13.0f * scale : layout.strip.y;
        const UiRectF badge{badgeX, badgeY, badgeWidth, 13.0f * scale};
        fill(badge, UiPalette::Text);
        text(FontSlot::Small, elapsed > 0.0 ? formatDuration(static_cast<float>(elapsed)) : L"0:00",
          badge, UiPalette::Background, DWRITE_TEXT_ALIGNMENT_CENTER);
      }
    }
    if (model.tracksVisible && model.viewTo > model.viewFrom) {
      const auto span = model.viewTo - model.viewFrom;
      const auto rate = (std::max)(model.timelineTickRate, 1.0);
      const int step = span <= 12 * rate ? 1 : (std::max)(1, static_cast<int>(std::ceil(span / 12.0 / rate) * rate));
      const auto& strip = model.strip;
      for (int offset = 0; offset <= span; offset += step) {
        const float x = strip.trackX0 + (strip.trackX1 - strip.trackX0) * offset / span;
        line(x, layout.strip.bottom() - 4.0f * layout.scale, x, layout.strip.bottom(),
          UiPalette::Muted, 1.0f);
      }
    }
    if (model.review.active) drawHudShapes(model.review.primitives, layout.scale);
    const std::wstring& activeTooltip = !uberTooltip.empty() ? uberTooltip
      : (!model.killTooltip.empty() ? model.killTooltip : model.roundTooltip);
    if (!activeTooltip.empty()) {
      const float scale = layout.scale;
      const float width = (std::min)(layout.strip.w, 450.0f * scale);
      const float left = std::clamp(static_cast<float>(workspaceTimelinePointer.x) - 12.0f * scale,
        layout.strip.x, layout.strip.right() - width);
      const UiRectF tooltip{left, layout.strip.y - 31.0f * scale, width, 27.0f * scale};
      fill(tooltip, UiPalette::Panel);
      text(FontSlot::Small, activeTooltip,
        {tooltip.x + 8.0f * scale, tooltip.y, tooltip.w - 16.0f * scale, tooltip.h},
        UiPalette::Text, DWRITE_TEXT_ALIGNMENT_LEADING);
    }
  }

  bool isMatchStatsKey(WPARAM key) const {
    return callbacks.isMatchStatsKey ? callbacks.isMatchStatsKey(callbacks.user, key) : key == VK_F8;
  }

  void releaseStatsTarget() {
    for (auto& value : statsBrushes) value.Reset();
    statsScratch.Reset();
    statsTarget.Reset();
  }

  void closeMatchStats() {
    if (matchStatsWindow) DestroyWindow(matchStatsWindow);
  }

  void paintMatchStats(HWND popup) {
    const auto* stats = callbacks.matchStats ? callbacks.matchStats(callbacks.user) : nullptr;
    if (!stats || !stats->valid || !ensureFactories()) return;
    RECT area{};
    if (!GetClientRect(popup, &area) || area.right <= 0 || area.bottom <= 0) return;
    const auto size = D2D1::SizeU(static_cast<UINT>(area.right), static_cast<UINT>(area.bottom));
    if (!statsTarget) {
      const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(), 96.0f, 96.0f);
      if (FAILED(factory->CreateHwndRenderTarget(properties,
            D2D1::HwndRenderTargetProperties(popup, size, D2D1_PRESENT_OPTIONS_IMMEDIATELY),
            statsTarget.GetAddressOf()))) return;
      for (int index = 0; index < static_cast<int>(UiPalette::Count); ++index) {
        if (FAILED(statsTarget->CreateSolidColorBrush(paletteBrush(static_cast<UiPalette>(index)),
              statsBrushes[index].GetAddressOf()))) {
          releaseStatsTarget();
          return;
        }
      }
      if (FAILED(statsTarget->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White),
            statsScratch.GetAddressOf()))) {
        releaseStatsTarget();
        return;
      }
      appliedStatsBrushTheme = uiTheme();
    }
    syncBrushesForTheme();
    const auto snapshot = callbacks.snapshot(callbacks.user);
    if (!fontsLoaded) {
      fontRoot = snapshot.tfRoot.wstring();
      if (!loadFonts(fontRoot)) return;
      fontsLoaded = true;
    }
    const float scale = static_cast<float>(GetDpiForWindow(popup)) / 96.0f;
    if (!makeFormats(scale)) return;
    drawingStats = true;
    statsTarget->BeginDraw();
    statsTarget->Clear(paletteBrush(UiPalette::Background));
    drawMatchStats({0, 0, static_cast<float>(size.width), static_cast<float>(size.height)}, scale,
      *stats, widenUtf8(snapshot.mapName), formatDuration(static_cast<float>(snapshot.durationSeconds)),
      snapshot.ticks > 0 ? snapshot.durationSeconds / snapshot.ticks : 0.0);
    const HRESULT result = statsTarget->EndDraw();
    drawingStats = false;
    if (result == D2DERR_RECREATE_TARGET) releaseStatsTarget();
  }

  static LRESULT CALLBACK matchStatsProc(HWND popup, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
      const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(popup, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(popup, GWLP_USERDATA));
    if (!self) return DefWindowProcW(popup, message, wp, lp);
    switch (message) {
    case WM_PAINT: {
      PAINTSTRUCT paint{};
      BeginPaint(popup, &paint);
      self->paintMatchStats(popup);
      EndPaint(popup, &paint);
      return 0;
    }
    case WM_SIZE:
      if (self->statsTarget) self->releaseStatsTarget();
      InvalidateRect(popup, nullptr, FALSE);
      return 0;
    case WM_DPICHANGED: {
      const auto* rect = reinterpret_cast<const RECT*>(lp);
      SetWindowPos(popup, nullptr, rect->left, rect->top, rect->right - rect->left,
        rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
    case WM_MOUSEMOVE: {
      if (!self->matchStatsMouseTracking) {
        TRACKMOUSEEVENT track{sizeof(TRACKMOUSEEVENT), TME_LEAVE, popup, 0};
        self->matchStatsMouseTracking = TrackMouseEvent(&track) != FALSE;
      }
      const float mx = static_cast<float>(static_cast<short>(LOWORD(lp)));
      const float my = static_cast<float>(static_cast<short>(HIWORD(lp)));
      self->matchStatsPointer = {static_cast<LONG>(mx), static_cast<LONG>(my)};
      int hoverIdx = -1;
      for (std::size_t i = 0; i < self->matchStatsHoverRects.size(); ++i) {
        if (self->matchStatsHoverRects[i].contains(mx, my)) {
          hoverIdx = static_cast<int>(i);
          break;
        }
      }
      if (hoverIdx != self->lastMatchStatsHoverIndex) {
        self->lastMatchStatsHoverIndex = hoverIdx;
        InvalidateRect(popup, nullptr, FALSE);
      }
      return 0;
    }
    case WM_MOUSELEAVE:
      self->matchStatsMouseTracking = false;
      self->matchStatsPointer = {-1, -1};
      if (self->lastMatchStatsHoverIndex != -1) {
        self->lastMatchStatsHoverIndex = -1;
        InvalidateRect(popup, nullptr, FALSE);
      }
      return 0;
    case WM_MOUSEWHEEL:
      self->matchStatsScroll = (std::max)(0,
        self->matchStatsScroll - 3 * (GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA));
      InvalidateRect(popup, nullptr, FALSE);
      return 0;
    case WM_LBUTTONUP: {
      const float scale = static_cast<float>(GetDpiForWindow(popup)) / 96.0f;
      const float x = static_cast<float>(static_cast<short>(LOWORD(lp))) / (scale > 0.0f ? scale : 1.0f);
      const float y = static_cast<float>(static_cast<short>(HIWORD(lp))) / (scale > 0.0f ? scale : 1.0f);
      for (auto it = self->matchStatsHits.rbegin(); it != self->matchStatsHits.rend(); ++it) {
        if (!it->rect.contains(x, y)) continue;
        if (it->kind == MatchStatsHitKind::AnomalyBadge) {
          self->resultsOpen = true;
          self->workspaceAnomalyScroll = 0;
          if (!self->workspaceModel.visibleAnomalies.empty()
              && self->callbacks.activateAnomaly) {
            self->callbacks.activateAnomaly(self->callbacks.user, 0);
          }
          const HWND owner = GetWindow(popup, GW_OWNER);
          if (owner) {
            InvalidateRect(owner, nullptr, FALSE);
            SetForegroundWindow(owner);
          }
        } else if (it->kind == MatchStatsHitKind::RoundJump) {
          if (self->callbacks.seekTick && it->payload >= 0) {
            self->callbacks.seekTick(self->callbacks.user, it->payload);
            const HWND owner = GetWindow(popup, GW_OWNER);
            if (owner) {
              InvalidateRect(owner, nullptr, FALSE);
              SetForegroundWindow(owner);
            }
          }
        } else if (it->kind == MatchStatsHitKind::ClassMatrixTab) {
          self->classMatrixTab = std::clamp(it->payload, 0, 2);
          InvalidateRect(popup, nullptr, FALSE);
        } else {
          self->togglePlayerExpanded(it->payload);
          InvalidateRect(popup, nullptr, FALSE);
        }
        return 0;
      }
      break;
    }
    case WM_RBUTTONUP: {
      const float scale = static_cast<float>(GetDpiForWindow(popup)) / 96.0f;
      const float x = static_cast<float>(static_cast<short>(LOWORD(lp))) / (scale > 0.0f ? scale : 1.0f);
      const float y = static_cast<float>(static_cast<short>(HIWORD(lp))) / (scale > 0.0f ? scale : 1.0f);
      for (auto it = self->matchStatsHits.rbegin(); it != self->matchStatsHits.rend(); ++it) {
        if (!it->rect.contains(x, y)) continue;
        if (it->kind == MatchStatsHitKind::PlayerExpand && self->callbacks.followEntity) {
          for (const auto& pr : self->workspaceModel.players) {
            if (pr.userId == it->payload && pr.entity > 0) {
              self->callbacks.followEntity(self->callbacks.user, pr.entity);
              const HWND owner = GetWindow(popup, GW_OWNER);
              if (owner) {
                InvalidateRect(owner, nullptr, FALSE);
                SetForegroundWindow(owner);
              }
              return 0;
            }
          }
        }
        break;
      }
      break;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
      if ((lp & (1u << 30)) == 0u && (wp == VK_ESCAPE || self->isMatchStatsKey(wp))) {
        DestroyWindow(popup);
        return 0;
      }
      break;
    case WM_NCDESTROY: {
      self->matchStatsWindow = nullptr;
      self->matchStatsMouseTracking = false;
      self->releaseStatsTarget();
      const HWND owner = GetWindow(popup, GW_OWNER);
      if (owner) InvalidateRect(owner, nullptr, FALSE);
      break;
    }
    default:
      break;
    }
    return DefWindowProcW(popup, message, wp, lp);
  }

  bool toggleMatchStats(HWND owner) {
    if (matchStatsWindow) {
      closeMatchStats();
      return true;
    }
    const auto* stats = callbacks.matchStats ? callbacks.matchStats(callbacks.user) : nullptr;
    if (!stats || !stats->valid) return false;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    constexpr wchar_t className[] = L"TF2DemoMatchStatsWindow";
    WNDCLASSW type{};
    type.lpfnWndProc = matchStatsProc;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    type.lpszClassName = className;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
    const RECT& area = monitor.rcWork;
    const UINT dpi = GetDpiForWindow(owner);
    const int width = (std::min)(MulDiv(1160, dpi, 96), static_cast<int>(area.right - area.left));
    const int height = (std::min)(MulDiv(760, dpi, 96), static_cast<int>(area.bottom - area.top));
    matchStatsScroll = 0;
    expandedMatchPlayers.clear();
    matchStatsHoverRects.clear();
    lastMatchStatsHoverIndex = -1;
    matchStatsPointer = {-1, -1};
    matchStatsWindow = CreateWindowExW(WS_EX_TOOLWINDOW, className, uiText(UiTextId::MatchStats),
      WS_OVERLAPPEDWINDOW, area.left + (area.right - area.left - width) / 2,
      area.top + (area.bottom - area.top - height) / 2, width, height,
      owner, nullptr, instance, this);
    if (matchStatsWindow) {
      applyWindowThemeChrome(matchStatsWindow, uiTheme());
      ShowWindow(matchStatsWindow, SW_SHOW);
      InvalidateRect(owner, nullptr, FALSE);
    }
    return matchStatsWindow != nullptr;
  }

  bool draw(ID3D11Device* d3dDevice, IDXGISwapChain* swapChain,
      unsigned width, unsigned height, const UiSnapshot& snapshot) {
    if (!ensureDevice(d3dDevice, swapChain)) return false;
    const std::wstring requestedRoot = snapshot.tfRoot.wstring();
    if (!fontsLoaded || requestedRoot != fontRoot) {
      if (!loadFonts(requestedRoot)) {
        noteError(L"font load failed");
        return false;
      }
      fontRoot = requestedRoot;
      fontsLoaded = true;
      formatScale = -1.0f;
    }
    if (!ensureTarget(swapChain, width, height)) return false;

    float scale = 1.0f;
    if (window) {
      const UINT dpi = GetDpiForWindow(window);
      if (dpi >= 48u && dpi <= 768u) scale = static_cast<float>(dpi) / 96.0f;
    }
    if (!makeFormats(scale)) {
      noteError(L"text format creation failed");
      targetBitmap.Reset();
      return false;
    }
    // A new demo clears the view state: an old filter or scroll offset must not
    // carry onto another recording's list.
    const std::wstring demoPath = snapshot.demoPath.wstring();
    if (demoPath != lastDemoPath) {
      if (!lastDemoPath.empty()) closeMatchStats();
      lastDemoPath = demoPath;
      filter = AnomalyFilter::All;
      anomalyScroll = 0;
      interaction.pressAnomalyRow = -1;
      interaction.pressFilter = -1;
      pressWorkspaceRow = -1;
      pressWorkspaceSpeed = -1;
      pressWorkspaceButton = false;
      pressWorkspaceReturn = false;
      pressWorkspacePovReturn = false;
      pressWorkspaceStrip = false;
      workspaceModel = D2dWorkspaceModel{};
      resultsOpen = false;
      // A different recording is a different session: the latch that keeps the
      // launcher up belongs to the session that was open before it.
      launcherPinned = false;
    }

    StartupLayout layout;
    WorkspaceLayout workspace;
    D2dWorkspaceModel model;
    // Step 5: a session that is already open moves the shell into the workspace
    // on this very frame, instead of leaving the launcher up over a running demo
    // (the owner's 2026-12-04 report: the demo opened, played, and the launcher
    // stayed). The product has a recording loaded exactly when the controller is
    // on the player screen with a path for it, so no extra callback is needed --
    // and the latch keeps the user's own way back (Esc, or the bar button) from
    // being undone on the next frame by the same reading.
    if (stage == ShellStage::Startup && !launcherPinned
        && snapshot.screen == UiScreen::Player && !snapshot.demoPath.empty()) {
      stage = nextShellStage(stage, ShellEvent::SessionOpen);
    }
    StartupView view;
    std::vector<AnomalyRowView> allRows;
    std::vector<AnomalyRowView> shownRows;
    if (stage == ShellStage::Startup) {
      view = buildStartupView(snapshot, selectedRecent);
      layout = computeStartupLayout(width, height, scale, view.recent.size());
      if (!layout.valid) {
        noteError(L"startup layout is invalid");
        targetBitmap.Reset();
        return false;
      }
      allRows = buildAnomalyRows(buildResultRows(snapshot.motionAnalysis),
        snapshot.playerNames, AnomalyFilter::All);
      shownRows = filterAnomalyRows(allRows, filter);
    } else {
      workspace = computeWorkspaceLayout(width, height, scale, !snapshot.skipMotionAnalysis,
        playerPanelWidthDip, resultsOpen);
      if (!workspace.valid) {
        noteError(L"workspace layout is invalid");
        targetBitmap.Reset();
        return false;
      }
      // The shell asks the product for the timeline once per frame and composes
      // it here, so the geometry that is painted is the geometry handleMessage()
      // hit tests -- and a stale strip cannot outlive the demo it described.
      D2dWorkspaceInput input;
      if (callbacks.workspaceData) callbacks.workspaceData(callbacks.user, input);
      input.anomalyScroll = workspaceAnomalyScroll;
      input.timelinePointerX = static_cast<float>(workspaceTimelinePointer.x);
      input.timelinePointerY = static_cast<float>(workspaceTimelinePointer.y);
      input.durationSeconds = snapshot.durationSeconds;
      composeWorkspace(input, workspace, model, timelineFrom, timelineLength, timelineFollow);
      if (!timelineFollow && input.playing && !pressWorkspaceStrip && model.playheadInView) {
        timelineFrom = model.viewFrom;
      }
    }

    syncBrushesForTheme();
    syncChristmasTimer(window);
    context->SetTarget(targetBitmap.Get());
    context->BeginDraw();
    context->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    context->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    if (stage == ShellStage::Startup) {
      drawFrame(view, layout, interaction, scale, allRows, shownRows, filter,
        anomalyScroll);
      if (uiTheme() == UiTheme::Christmas && scratch) {
        drawChristmasFairyLightsFrame(context.Get(), scratch.Get(),
          static_cast<float>(width), static_cast<float>(height), scale, true);
        drawChristmasCartoonTf2Logo(context.Get(), scratch.Get(),
          26.0f * scale, 30.0f * scale, 15.0f * scale);
      }
    } else {
      if (uiTheme() == UiTheme::Christmas) {
        const float rim = 10.0f * scale;
        const float fw = static_cast<float>(width);
        const float fh = static_cast<float>(height);
        fill({0.0f, 0.0f, fw, rim}, UiPalette::Background);
        fill({0.0f, fh - rim, fw, rim}, UiPalette::Background);
        fill({0.0f, rim, rim, (std::max)(0.0f, fh - 2.0f * rim)}, UiPalette::Background);
        fill({fw - rim, rim, rim, (std::max)(0.0f, fh - 2.0f * rim)}, UiPalette::Background);
      }
      drawWorkspace(snapshot, workspace, model);
      if (uiTheme() == UiTheme::Christmas && scratch) {
        drawChristmasFairyLightsFrame(context.Get(), scratch.Get(),
          static_cast<float>(width), static_cast<float>(height), scale, true);
        drawChristmasCartoonTf2Logo(context.Get(), scratch.Get(),
          26.0f * scale, 30.0f * scale, 15.0f * scale);
      }
      if (showHotkeyCheatsheet && scratch && formats[0]) {
        const float cardW = 360.0f;
        const float cardH = 262.0f;
        const float cx = (std::max)(16.0f, (static_cast<float>(width) - cardW) * 0.5f);
        const float cy = (std::max)(56.0f, (static_cast<float>(height) - cardH) * 0.5f);
        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(cx, cy, cx + cardW, cy + cardH), 10.0f, 10.0f);
        const D2D1_COLOR_F cardBg = paletteBrush(UiPalette::Panel);
        const D2D1_COLOR_F cardBorder = paletteBrush(UiPalette::Accent);
        const D2D1_COLOR_F cardText = paletteBrush(UiPalette::Text);
        scratch->SetColor(D2D1::ColorF(cardBg.r, cardBg.g, cardBg.b, 0.95f));
        context->FillRoundedRectangle(rr, scratch.Get());
        scratch->SetColor(D2D1::ColorF(cardBorder.r, cardBorder.g, cardBorder.b, 0.90f));
        context->DrawRoundedRectangle(rr, scratch.Get(), 1.5f);
        scratch->SetColor(cardText);
        const wchar_t* helpText =
          L"快捷键速查 (按 H / ? 或 Esc 关闭)\n\n"
          L"Space          播放 / 暂停\n"
          L"← / →          单 Tick 步进 (Shift: ±1 秒)\n"
          L"[ / ] / PgUpDn 上一条 / 下一条异常帧\n"
          L"F12            进入 / 退出异常复查模式\n"
          L"F11 / Esc      全屏切换 / 退出全屏\n"
          L"M / Ctrl+M     小地图开关 / 静音\n"
          L"X              透视描边开关\n"
          L"鼠标滚轮       时间轴缩放";
        context->DrawText(helpText, static_cast<UINT32>(wcslen(helpText)), formats[0].Get(),
          D2D1::RectF(cx + 18.0f, cy + 16.0f, cx + cardW - 18.0f, cy + cardH - 14.0f), scratch.Get());
      }
      workspaceModel = std::move(model);
    }
    const HRESULT result = context->EndDraw();
    context->SetTarget(nullptr);
    // A flip-model swap chain must not be Presented while anything still holds
    // the back buffer, so the D2D bitmap is released every frame.
    targetBitmap.Reset();
    if (FAILED(result)) {
      if (result == D2DERR_RECREATE_TARGET) {
        releaseGraphics();
        noteError(L"target recreated (device lost)");
      } else {
        noteError(L"EndDraw failed");
      }
      return false;
    }
    ++frames;
    return true;
  }
};

D2dShellRuntime::D2dShellRuntime() : impl_(new Impl()) {}

D2dShellRuntime::~D2dShellRuntime() {
  if (impl_) {
    if (impl_->xmasTimerActive && impl_->window && IsWindow(impl_->window)) {
      KillTimer(impl_->window, Impl::kXmasTwinkleTimerId);
      impl_->xmasTimerActive = false;
    }
    impl_->closeMatchStats();
    impl_->releaseGraphics();
    delete impl_;
    impl_ = nullptr;
  }
}

bool D2dShellRuntime::enable(const D2dRuntimeCallbacks& callbacks, HWND window) {
  if (!impl_ || !callbacks.snapshot) return false;
  impl_->callbacks = callbacks;
  if (callbacks.getEnglish) setUiEnglish(callbacks.getEnglish(callbacks.user));
  if (callbacks.getTheme) setUiTheme(callbacks.getTheme(callbacks.user));
  impl_->timelineFollow = callbacks.timelineFollow;
  impl_->timelineLength = callbacks.timelineWindowTicks;
  impl_->window = window;
  impl_->enabled = true;
  return true;
}

void D2dShellRuntime::disable() {
  if (!impl_) return;
  if (impl_->xmasTimerActive && impl_->window && IsWindow(impl_->window)) {
    KillTimer(impl_->window, Impl::kXmasTwinkleTimerId);
    impl_->xmasTimerActive = false;
  }
  impl_->closeMatchStats();
  impl_->enabled = false;
  impl_->mouseTracking = false;
  impl_->interaction = StartupInteraction{};
  impl_->releaseGraphics();
}

bool D2dShellRuntime::enabled() const {
  return impl_ && impl_->enabled;
}

int D2dShellRuntime::selectedRecent() const {
  return impl_ ? impl_->selectedRecent : -1;
}

void D2dShellRuntime::setSelectedRecent(int index) {
  if (impl_) impl_->selectedRecent = index;
}

std::wstring D2dShellRuntime::lastError() const {
  return impl_ ? impl_->lastError : std::wstring();
}

unsigned D2dShellRuntime::frameCount() const {
  return impl_ ? impl_->frames : 0u;
}

unsigned D2dShellRuntime::drawErrorCount() const {
  return impl_ ? impl_->drawErrors : 0u;
}

float D2dShellRuntime::workspacePlayerPanelWidth() const {
  return impl_ ? impl_->playerPanelWidthDip : kWorkspacePlayerPanelWidth;
}

bool D2dShellRuntime::matchStatsOpen() const {
  return impl_ && impl_->matchStatsWindow;
}

bool D2dShellRuntime::toggleMatchStats(HWND owner) {
  return impl_ && impl_->toggleMatchStats(owner);
}

void D2dShellRuntime::render(ID3D11Device* device, ID3D11DeviceContext* /*context*/,
    IDXGISwapChain* swapChain, unsigned width, unsigned height) {
  if (!impl_ || !impl_->enabled || !impl_->callbacks.snapshot) return;
  const UiSnapshot snapshot = impl_->callbacks.snapshot(impl_->callbacks.user);
  // D2D step 3: the stage, not UiScreen, decides what this hook draws. Step 5
  // moves that stage into the workspace as soon as the session is open, so the
  // launcher is a place the user leaves by opening a recording -- not one they
  // sit in while the demo plays behind it.
  impl_->draw(device, swapChain, width, height, snapshot);
}

bool D2dShellRuntime::handleMessage(HWND window, UINT message, WPARAM wParam,
    LPARAM lParam) {
  if (!impl_ || !impl_->enabled || !impl_->callbacks.snapshot) return false;
  if (impl_->timelineEdit) {
    if (message == WM_KILLFOCUS || message == WM_LBUTTONDOWN
        || (message == WM_KEYDOWN && wParam == VK_ESCAPE)) {
      impl_->timelineEdit = 0;
      impl_->timelineEditInvalid = false;
      InvalidateRect(window, nullptr, FALSE);
      if (message == WM_KEYDOWN) return true;
    } else if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) {
      if (wParam != VK_RETURN) return true;
      const auto snapshot = impl_->callbacks.snapshot(impl_->callbacks.user);
      const auto& value = impl_->timelineEditValue;
      std::int64_t total = 0;
      int part = 0;
      int separators = 0;
      bool valid = !value.empty();
      bool hasDigit = false;
      for (const wchar_t ch : value) {
        if (ch >= L'0' && ch <= L'9' && part < 100000000) {
          part = part * 10 + ch - L'0';
          hasDigit = true;
        } else if (ch == L':' && hasDigit && separators < 2 && impl_->timelineEdit == 1
            && (separators == 0 || part < 60)) {
          total = total * 60 + part;
          part = 0;
          ++separators;
          hasDigit = false;
        } else {
          valid = false;
          break;
        }
      }
      valid = valid && hasDigit && (separators == 0 || part < 60);
      const double tick = (total * 60 + part)
        * (impl_->timelineEdit == 1 ? impl_->workspaceModel.timelineTickRate : 1.0);
      if (valid && std::isfinite(tick) && tick >= 0 && std::round(tick) <= snapshot.ticks
          && impl_->callbacks.seekTick) {
        const auto target = static_cast<int>(std::round(tick));
        if (impl_->callbacks.seekTick(impl_->callbacks.user, target)) {
          impl_->timelineEdit = 0;
          impl_->timelineFrom = target + impl_->workspaceModel.serverToEntryOffset
            - impl_->timelineLength / 2;
        }
      }
      impl_->timelineEditInvalid = impl_->timelineEdit != 0;
      InvalidateRect(window, nullptr, FALSE);
      return true;
    } else if (message == WM_CHAR) {
      if (wParam == VK_BACK && !impl_->timelineEditValue.empty()) impl_->timelineEditValue.pop_back();
      else if (((wParam >= '0' && wParam <= '9') || wParam == ':')
          && impl_->timelineEditValue.size() < 18) impl_->timelineEditValue.push_back(static_cast<wchar_t>(wParam));
      impl_->timelineEditInvalid = false;
      InvalidateRect(window, nullptr, FALSE);
      return true;
    }
  }
  if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && (lParam & (1u << 30)) == 0u
      && (impl_->isMatchStatsKey(wParam) || (wParam == VK_ESCAPE && impl_->matchStatsWindow))) {
    if (impl_->toggleMatchStats(window) || impl_->stage == ShellStage::Startup) return true;
  }
  // Task A: losing capture ends a splitter drag no matter who took it (another
  // window, a focus change), so a released mouse cannot leave the column stuck
  // to the cursor.
  if (message == WM_CAPTURECHANGED
      && (impl_->splitterDragging || impl_->pressWorkspaceStrip)) {
    const bool resume = impl_->timelineResume;
    impl_->timelineDragging = false;
    impl_->timelineResume = false;
    impl_->splitterDragging = false;
    impl_->pressWorkspaceStrip = false;
    if (resume && impl_->callbacks.togglePlayback
        && !impl_->callbacks.snapshot(impl_->callbacks.user).playing)
      impl_->callbacks.togglePlayback(impl_->callbacks.user);
    InvalidateRect(window, nullptr, FALSE);
    return true;
  }
  // Workspace: this shell owns Esc (back to the startup panel without destroying
  // the session), F12 (arm or disarm the review walk) and clicks that land on
  // geometry it painted. Everything else goes to the product so the playback
  // hotkeys keep working.
  if (impl_->stage == ShellStage::Workspace) {
    const bool hasMatch = impl_->callbacks.matchStats && impl_->callbacks.matchStats(impl_->callbacks.user);
    if (message == WM_KEYDOWN && (lParam & (1u << 30)) == 0u) {
      if (wParam == VK_ESCAPE && impl_->resultsOpen) {
        impl_->resultsOpen = false;
        impl_->workspaceAnomalyScroll = 0;
        InvalidateRect(window, nullptr, FALSE);
        return true;
      }
      if (wParam == VK_ESCAPE) {
        impl_->stage = ShellStage::Startup;
        impl_->launcherPinned = true;
        impl_->interaction = StartupInteraction{};
        impl_->pressWorkspaceRow = -1;
        impl_->pressWorkspaceButton = false;
        impl_->pressWorkspaceReturn = false;
        const bool stripCaptured = impl_->pressWorkspaceStrip;
        impl_->pressWorkspaceStrip = false;
        if (stripCaptured && GetCapture() == window) ReleaseCapture();
        InvalidateRect(window, nullptr, FALSE);
        return true;
      }
      if (wParam == VK_F12 && impl_->callbacks.toggleReview
          && !impl_->callbacks.snapshot(impl_->callbacks.user).skipMotionAnalysis) {
        impl_->callbacks.toggleReview(impl_->callbacks.user);
        InvalidateRect(window, nullptr, FALSE);
        return true;
      }
      return false;
    }
    if (message != WM_LBUTTONDOWN && message != WM_LBUTTONUP
        && message != WM_LBUTTONDBLCLK
        && message != WM_MOUSEMOVE && message != WM_MOUSEWHEEL
        && message != WM_MOUSELEAVE) return false;
    RECT workspaceClient{};
    if (!GetClientRect(window, &workspaceClient) || workspaceClient.right <= 0
        || workspaceClient.bottom <= 0) {
      return false;
    }
    const UINT workspaceDpi = GetDpiForWindow(window);
    const float workspaceScale = (workspaceDpi >= 48u && workspaceDpi <= 768u)
      ? static_cast<float>(workspaceDpi) / 96.0f : 1.0f;
    const auto snapshot = impl_->callbacks.snapshot(impl_->callbacks.user);
    const WorkspaceLayout workspaceLayout = computeWorkspaceLayout(
      static_cast<unsigned>(workspaceClient.right),
      static_cast<unsigned>(workspaceClient.bottom), workspaceScale,
      !snapshot.skipMotionAnalysis, impl_->playerPanelWidthDip, impl_->resultsOpen);
    if (!workspaceLayout.valid) return false;
    const float matchX = static_cast<float>(static_cast<short>(LOWORD(lParam)));
    const float matchY = static_cast<float>(static_cast<short>(HIWORD(lParam)));
    const auto& timeline = impl_->workspaceModel;
    const int viewSpan = timeline.viewTo - timeline.viewFrom;
    const int totalSpan = timeline.overviewLast - timeline.overviewFirst;
    const auto centerTimeline = [&](int tick) { impl_->timelineFrom = tick - impl_->timelineLength / 2; };
    if (message == WM_LBUTTONDOWN && totalSpan > 0) {
      const int playhead = snapshot.tick + timeline.serverToEntryOffset;
      if (workspaceLayout.transportTime.contains(matchX, matchY)
          || workspaceLayout.transportTick.contains(matchX, matchY)) {
        impl_->timelineEdit = workspaceLayout.transportTime.contains(matchX, matchY) ? 1 : 2;
        impl_->timelineEditInvalid = false;
        impl_->timelineEditValue.clear();
        if (snapshot.playing && impl_->callbacks.togglePlayback)
          impl_->callbacks.togglePlayback(impl_->callbacks.user);
      } else if (workspaceLayout.timelineMode.contains(matchX, matchY)) {
        impl_->timelineFrom = timeline.viewFrom;
        impl_->timelineFollow = !impl_->timelineFollow;
        impl_->saveTimelineState();
      } else if (workspaceLayout.returnToPlayhead.contains(matchX, matchY)) {
        centerTimeline(playhead);
      } else if (workspaceLayout.overview.contains(matchX, matchY)) {
        const auto tick = timeline.overviewFirst + static_cast<int>(std::lround(totalSpan
          * (matchX - workspaceLayout.overview.x) / workspaceLayout.overview.w));
        centerTimeline(tick);
        if (impl_->timelineFollow && impl_->callbacks.seekTick)
          impl_->callbacks.seekTick(impl_->callbacks.user, tick - timeline.serverToEntryOffset);
      } else {
        for (int i = 0; i < 5; ++i) {
          if (!workspaceLayout.zoomPresets[i].contains(matchX, matchY)) continue;
          impl_->timelineLength = static_cast<int>(std::lround(kTimelinePresetSeconds[i] * timeline.timelineTickRate));
          centerTimeline(playhead);
          impl_->saveTimelineState();
          InvalidateRect(window, nullptr, FALSE);
          return true;
        }
      }
      if (impl_->timelineEdit || workspaceLayout.timelineMode.contains(matchX, matchY)
          || workspaceLayout.returnToPlayhead.contains(matchX, matchY)
          || workspaceLayout.overview.contains(matchX, matchY)) {
        InvalidateRect(window, nullptr, FALSE);
        return true;
      }
    }
    const UiRectF language{workspaceLayout.strip.x, workspaceLayout.playButton.y,
      38.0f * workspaceScale, workspaceLayout.playButton.h};
    if ((message == WM_LBUTTONDOWN || message == WM_LBUTTONUP) && language.contains(matchX, matchY)) {
      if (message == WM_LBUTTONUP) {
        if (impl_->callbacks.setEnglish) impl_->callbacks.setEnglish(impl_->callbacks.user, !uiEnglish());
        if (impl_->matchStatsWindow) InvalidateRect(impl_->matchStatsWindow, nullptr, FALSE);
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    if (message == WM_MOUSELEAVE
        || (message == WM_MOUSEMOVE && !workspaceLayout.strip.contains(matchX, matchY))) {
      if (impl_->workspaceTimelinePointer.x >= 0) {
        impl_->workspaceTimelinePointer = {-1, -1};
        InvalidateRect(window, nullptr, FALSE);
      }
    } else if (message == WM_MOUSEMOVE && !impl_->splitterDragging) {
      if (impl_->workspaceTimelinePointer.x < 0) {
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, window, 0};
        TrackMouseEvent(&tracking);
      }
      impl_->workspaceTimelinePointer = {static_cast<LONG>(matchX), static_cast<LONG>(matchY)};
      InvalidateRect(window, nullptr, FALSE);
    }
    // Task A: the player-column splitter. The anchor is the screen-space cursor,
    // so the width tracks the mouse no matter where the client sits on screen.
    if (message == WM_MOUSEMOVE) {
      if (impl_->splitterDragging) {
        POINT cursor{static_cast<LONG>(static_cast<short>(LOWORD(lParam))),
          static_cast<LONG>(static_cast<short>(HIWORD(lParam)))};
        ClientToScreen(window, &cursor);
        const float deltaDip =
          (static_cast<float>(cursor.x) - impl_->splitterStartScreenX) / workspaceScale;
        impl_->playerPanelWidthDip = clampWorkspacePanelWidth(
          impl_->splitterStartDip - deltaDip, workspaceScale,
          static_cast<float>(workspaceClient.right));
        InvalidateRect(window, nullptr, FALSE);
        return true;
      }
      const D2dWorkspaceHit hover = hitTestWorkspace(workspaceLayout,
        impl_->workspaceModel, matchX, matchY);
      if (hover.kind == D2dWorkspaceHitKind::PanelSplitter) {
        // This tree does not define UNICODE, so IDC_SIZEWE is the LPSTR form;
        // LoadCursorW needs the same integer reinterpreted as a wide resource id.
        SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZEWE)));
        return true;
      }
      return false;
    }
    if (impl_->splitterDragging && message == WM_LBUTTONUP) {
      impl_->splitterDragging = false;
      if (GetCapture() == window) ReleaseCapture();
      InvalidateRect(window, nullptr, FALSE);
      return true;
    }
    if (message == WM_LBUTTONDBLCLK) {
      const D2dWorkspaceHit dblHit = hitTestWorkspace(workspaceLayout, timeline, matchX, matchY);
      const float lane0Bottom = workspaceLayout.strip.y + workspaceLayout.strip.h * 0.25f;
      if (dblHit.kind == D2dWorkspaceHitKind::StripTick
          && matchY >= workspaceLayout.strip.y && matchY < lane0Bottom) {
        for (const auto& bar : timeline.roundBars) {
          if (matchX >= bar.x && matchX <= bar.x + bar.w) {
            impl_->ignoreNextWorkspaceStripUp = true;
            impl_->pressWorkspaceStrip = false;
            impl_->timelineDragging = false;
            if (GetCapture() == window) ReleaseCapture();
            if (impl_->callbacks.seekTick) {
              const auto playbackTick = (std::max)(0, bar.startTick - timeline.serverToEntryOffset);
              impl_->callbacks.seekTick(impl_->callbacks.user, playbackTick);
            }
            InvalidateRect(window, nullptr, FALSE);
            return true;
          }
        }
      }
      return false;
    }
    if (message == WM_LBUTTONUP && impl_->ignoreNextWorkspaceStripUp) {
      impl_->ignoreNextWorkspaceStripUp = false;
      impl_->pressWorkspaceStrip = false;
      impl_->timelineDragging = false;
      if (GetCapture() == window) ReleaseCapture();
      return true;
    }
    if (message == WM_LBUTTONUP && impl_->pressWorkspaceStrip) {
      impl_->pressWorkspaceStrip = false;
      if (GetCapture() == window) ReleaseCapture();
      if (impl_->timelineDragging) {
        impl_->timelineDragging = false;
        if (impl_->timelineResume && !snapshot.playing && impl_->callbacks.togglePlayback)
          impl_->callbacks.togglePlayback(impl_->callbacks.user);
        impl_->timelineResume = false;
        return true;
      }
      const auto& model = impl_->workspaceModel;
      const auto& strip = model.strip;
      // T1.1: Left-click on timeline always maps linearly X -> tick unless
      // Alt is held on a Lane 0 round bar (or double-clicked on a round bar).
      const bool altHeld = (GetKeyState(VK_MENU) & 0x8000) != 0;
      const float lane0Bottom = workspaceLayout.strip.y + workspaceLayout.strip.h * 0.25f;
      if (altHeld && impl_->callbacks.seekTick
          && matchY >= workspaceLayout.strip.y && matchY < lane0Bottom) {
        for (const auto& bar : model.roundBars) {
          if (matchX >= bar.x && matchX <= bar.x + bar.w) {
            const auto playbackTick = (std::max)(0, bar.startTick - model.serverToEntryOffset);
            impl_->callbacks.seekTick(impl_->callbacks.user, playbackTick);
            InvalidateRect(window, nullptr, FALSE);
            return true;
          }
        }
      }
      std::int32_t tick = 0;
      const float axisX = std::clamp(matchX, strip.trackX0, strip.trackX1);
      const float axisY = matchY >= strip.y && matchY <= strip.y + strip.h
        ? matchY : strip.trackY;
      if (impl_->callbacks.seekTick && timelineStripTickAt(strip, axisX, axisY, tick)) {
        const auto playbackTick = (std::max)(0, tick - model.serverToEntryOffset);
        impl_->callbacks.seekTick(impl_->callbacks.user, playbackTick);
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    if (message == WM_MOUSEMOVE && impl_->pressWorkspaceStrip && viewSpan > 0) {
      const float dx = matchX - impl_->timelineDragX;
      if (!impl_->timelineDragging && std::abs(dx) >= 3.0f * workspaceScale) {
        impl_->timelineDragging = true;
        impl_->timelineResume = (impl_->timelineFollow || impl_->timelineDragPlayhead)
          && snapshot.playing && impl_->callbacks.togglePlayback;
        if (impl_->timelineResume) impl_->callbacks.togglePlayback(impl_->callbacks.user);
      }
      if (impl_->timelineDragging) {
        const auto& strip = timeline.strip;
        const int delta = static_cast<int>(std::lround(dx * viewSpan
          / (std::max)(1.0f, strip.trackX1 - strip.trackX0)));
        if (impl_->timelineFollow || impl_->timelineDragPlayhead) {
          if (impl_->callbacks.seekTick)
            impl_->callbacks.seekTick(impl_->callbacks.user, std::clamp(impl_->timelineDragTick
              + (impl_->timelineFollow ? -delta : delta), 0, snapshot.ticks));
        } else {
          impl_->timelineFrom = std::clamp(impl_->timelineDragFrom - delta,
            timeline.overviewFirst, timeline.overviewLast - viewSpan);
        }
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    if (hasMatch && message != WM_MOUSEWHEEL && workspaceLayout.matchStatsButton.contains(matchX, matchY)) {
      if (message == WM_LBUTTONUP) impl_->toggleMatchStats(window);
      return true;
    }
    if (message == WM_LBUTTONDOWN) {
      if (workspaceLayout.volumeSlider.contains(matchX, matchY)) {
        impl_->pressWorkspaceVolumeSlider = true;
        SetCapture(window);
        return true;
      }
      for (int i = 0; i < 2; ++i) {
        if (!workspaceLayout.tickButtons[i].contains(matchX, matchY)) continue;
        impl_->pressWorkspaceTick = i;
        SetCapture(window);
        return true;
      }
    }
    if (message == WM_LBUTTONUP && impl_->pressWorkspaceVolumeSlider) {
      impl_->pressWorkspaceVolumeSlider = false;
      if (GetCapture() == window) ReleaseCapture();
      const auto& slider = workspaceLayout.volumeSlider;
      if (slider.valid() && impl_->callbacks.changeVolume) {
        auto input = D2dWorkspaceInput{};
        if (impl_->callbacks.workspaceData) impl_->callbacks.workspaceData(impl_->callbacks.user, input);
        const auto percent = static_cast<int>(std::lround(
          std::clamp((matchX - slider.x) / slider.w, 0.0f, 1.0f) * 100.0f));
        const int delta = percent - input.volumePercent;
        if (delta != 0) impl_->callbacks.changeVolume(impl_->callbacks.user, delta);
      }
      return true;
    }
    if (message == WM_LBUTTONUP && impl_->pressWorkspaceTick >= 0) {
      const int i = impl_->pressWorkspaceTick;
      impl_->pressWorkspaceTick = -1;
      if (GetCapture() == window) ReleaseCapture();
      if (workspaceLayout.tickButtons[i].contains(matchX, matchY) && impl_->callbacks.seekTick) {
        const auto tick = std::clamp(snapshot.tick + (i == 0 ? -1 : 1), 0, snapshot.ticks);
        impl_->callbacks.seekTick(impl_->callbacks.user, tick);
      }
      return true;
    }
    if (message == WM_MOUSEWHEEL) {
      POINT position{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
      ScreenToClient(window, &position);
      if (viewSpan > 0 && totalSpan > 0 && workspaceLayout.strip.contains(
          static_cast<float>(position.x), static_cast<float>(position.y))) {
        const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        const int minimum = (std::min)(totalSpan, (std::max)(1,
          static_cast<int>(std::lround(5 * timeline.timelineTickRate))));
        const int length = std::clamp(static_cast<int>(std::lround(viewSpan
          * std::pow(1.25, -static_cast<double>(delta) / WHEEL_DELTA))), minimum, totalSpan);
        const auto& strip = timeline.strip;
        const float anchor = std::clamp((position.x - strip.trackX0)
          / (std::max)(1.0f, strip.trackX1 - strip.trackX0), 0.0f, 1.0f);
        impl_->timelineFrom = timeline.viewFrom + static_cast<int>(std::lround(anchor * (viewSpan - length)));
        impl_->timelineLength = length;
        impl_->saveTimelineState();
        InvalidateRect(window, nullptr, FALSE);
        return true;
      }
      if (!workspaceLayout.anomalyList.contains(static_cast<float>(position.x),
          static_cast<float>(position.y))) return false;
      impl_->workspaceAnomalyScroll = std::clamp(impl_->workspaceModel.firstAnomaly
          - GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA, 0, impl_->workspaceModel.maxAnomalyScroll);
      InvalidateRect(window, nullptr, FALSE);
      return true;
    }
    const float clickX = static_cast<float>(static_cast<short>(LOWORD(lParam)));
    const float clickY = static_cast<float>(static_cast<short>(HIWORD(lParam)));
    const D2dWorkspaceHit hit = hitTestWorkspace(workspaceLayout,
      impl_->workspaceModel, clickX, clickY);
    if ((message == WM_RBUTTONDOWN || message == WM_RBUTTONUP)
        && hit.kind == D2dWorkspaceHitKind::SplitButton && impl_->callbacks.openSplitMenu) {
      if (message == WM_RBUTTONUP) {
        impl_->callbacks.openSplitMenu(impl_->callbacks.user, window);
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    if ((message == WM_RBUTTONDOWN || message == WM_RBUTTONUP)
        && hit.kind == D2dWorkspaceHitKind::ThemeButton && impl_->callbacks.openThemeMenu) {
      if (message == WM_RBUTTONUP) {
        impl_->callbacks.openThemeMenu(impl_->callbacks.user, window);
        if (impl_->matchStatsWindow) {
          applyWindowThemeChrome(impl_->matchStatsWindow, uiTheme());
          InvalidateRect(impl_->matchStatsWindow, nullptr, FALSE);
        }
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    if (message == WM_LBUTTONDOWN) {
      if (hit.kind == D2dWorkspaceHitKind::PanelSplitter) {
        impl_->splitterDragging = true;
        POINT cursor{static_cast<LONG>(static_cast<short>(LOWORD(lParam))),
          static_cast<LONG>(static_cast<short>(HIWORD(lParam)))};
        ClientToScreen(window, &cursor);
        impl_->splitterStartScreenX = static_cast<float>(cursor.x);
        impl_->splitterStartDip = impl_->playerPanelWidthDip;
        SetCapture(window);
        return true;
      }
      impl_->pressWorkspaceViewControl = hit.kind == D2dWorkspaceHitKind::MapButton
        || hit.kind == D2dWorkspaceHitKind::SplitButton
        || hit.kind == D2dWorkspaceHitKind::ThemeButton
        || hit.kind == D2dWorkspaceHitKind::WorkspaceSettingsButton
        || hit.kind == D2dWorkspaceHitKind::LauncherButton
        ? hit.kind : D2dWorkspaceHitKind::None;
      if (impl_->pressWorkspaceViewControl != D2dWorkspaceHitKind::None) return true;
      impl_->pressWorkspaceDamageMode = hit.kind == D2dWorkspaceHitKind::DamageModeButton;
      if (impl_->pressWorkspaceDamageMode) return true;
      impl_->pressWorkspaceOutline = hit.kind == D2dWorkspaceHitKind::OutlineButton;
      if (impl_->pressWorkspaceOutline) return true;
      impl_->pressWorkspaceBroadcast = hit.kind == D2dWorkspaceHitKind::BroadcastButton;
      if (impl_->pressWorkspaceBroadcast) return true;
      impl_->pressWorkspacePlay = hit.kind == D2dWorkspaceHitKind::PlayButton;
      if (impl_->pressWorkspacePlay) return true;
      impl_->pressWorkspaceVolume = hit.kind == D2dWorkspaceHitKind::VolumeButton ? hit.index : -1;
      if (impl_->pressWorkspaceVolume >= 0) return true;
      impl_->pressWorkspaceSpeed = hit.kind == D2dWorkspaceHitKind::SpeedButton ? hit.index : -1;
      if (impl_->pressWorkspaceSpeed >= 0) return true;
      impl_->pressWorkspaceCamera = hit.kind == D2dWorkspaceHitKind::CameraButton ? hit.index : -1;
      if (impl_->pressWorkspaceCamera >= 0) return true;
      impl_->pressWorkspaceReviewStart = hit.kind == D2dWorkspaceHitKind::ReviewStart;
      if (impl_->pressWorkspaceReviewStart) return true;
      impl_->pressWorkspaceAnomaly = hit.kind == D2dWorkspaceHitKind::AnomalyRow ? hit.index : -1;
      if (impl_->pressWorkspaceAnomaly >= 0) return true;
      // Press state is kept so a press that drags off the control does not fire,
      // which is the same rule the startup panel follows.
      if (hit.kind == D2dWorkspaceHitKind::PlayerRow) {
        impl_->pressWorkspaceRow = hit.index;
        return true;
      }
      if (hit.kind == D2dWorkspaceHitKind::PovReturnButton) {
        impl_->pressWorkspacePovReturn = true;
        return true;
      }
      if (hit.kind == D2dWorkspaceHitKind::ReviewButton) {
        impl_->pressWorkspaceButton = true;
        return true;
      }
      if (hit.kind == D2dWorkspaceHitKind::ReturnButton) {
        impl_->pressWorkspaceReturn = true;
        return true;
      }
      if (hit.kind == D2dWorkspaceHitKind::StripTick) {
        impl_->ignoreNextWorkspaceStripUp = false;
        impl_->pressWorkspaceStrip = true;
        impl_->timelineDragX = matchX;
        impl_->timelineDragFrom = timeline.viewFrom;
        impl_->timelineDragTick = snapshot.tick;
        impl_->timelineDragging = false;
        impl_->timelineDragPlayhead = timeline.playheadInView
          && std::abs(matchX - timeline.strip.playheadX) < 5.0f * workspaceScale;
        SetCapture(window);
        return true;
      }
      return false;
    }
    const int pressedRow = impl_->pressWorkspaceRow;
    const bool pressedButton = impl_->pressWorkspaceButton;
    const bool pressedReturn = impl_->pressWorkspaceReturn;
    const auto pressedViewControl = impl_->pressWorkspaceViewControl;
    impl_->pressWorkspaceViewControl = D2dWorkspaceHitKind::None;
    if (pressedViewControl != D2dWorkspaceHitKind::None) {
      if (pressedViewControl == hit.kind) {
        if (hit.kind == D2dWorkspaceHitKind::LauncherButton) {
          if (snapshot.playing && impl_->callbacks.togglePlayback) {
            impl_->callbacks.togglePlayback(impl_->callbacks.user);
          }
          impl_->stage = nextShellStage(impl_->stage, ShellEvent::ReturnToStartup);
          impl_->launcherPinned = true;
          impl_->resultsOpen = false;
          impl_->interaction = StartupInteraction{};
          if (impl_->callbacks.returnToPlayer) impl_->callbacks.returnToPlayer(window);
        } else if (hit.kind == D2dWorkspaceHitKind::MapButton && impl_->callbacks.toggleMap) {
          impl_->callbacks.toggleMap(impl_->callbacks.user);
        } else if (hit.kind == D2dWorkspaceHitKind::SplitButton && impl_->callbacks.toggleSplit) {
          impl_->callbacks.toggleSplit(impl_->callbacks.user);
        } else if (hit.kind == D2dWorkspaceHitKind::ThemeButton
                   && impl_->callbacks.setTheme) {
          impl_->callbacks.setTheme(impl_->callbacks.user, nextUiTheme(uiTheme()));
          if (impl_->matchStatsWindow) {
            applyWindowThemeChrome(impl_->matchStatsWindow, uiTheme());
            InvalidateRect(impl_->matchStatsWindow, nullptr, FALSE);
          }
        } else if (hit.kind == D2dWorkspaceHitKind::WorkspaceSettingsButton
                   && impl_->callbacks.openWorkspaceSettings) {
          impl_->callbacks.openWorkspaceSettings(impl_->callbacks.user, window);
        }
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    const bool pressedPlay = impl_->pressWorkspacePlay;
    const int pressedVolume = impl_->pressWorkspaceVolume;
    impl_->pressWorkspaceVolume = -1;
    const int pressedSpeed = impl_->pressWorkspaceSpeed;
    impl_->pressWorkspaceSpeed = -1;
    const int pressedCamera = impl_->pressWorkspaceCamera;
    impl_->pressWorkspaceCamera = -1;
    const bool pressedOutline = impl_->pressWorkspaceOutline;
    impl_->pressWorkspaceOutline = false;
    const bool pressedBroadcast = impl_->pressWorkspaceBroadcast;
    impl_->pressWorkspaceBroadcast = false;
    const bool pressedDamageMode = impl_->pressWorkspaceDamageMode;
    impl_->pressWorkspaceDamageMode = false;
    const bool pressedReviewStart = impl_->pressWorkspaceReviewStart;
    const bool pressedPovReturn = impl_->pressWorkspacePovReturn;
    const int pressedAnomaly = impl_->pressWorkspaceAnomaly;
    impl_->pressWorkspacePlay = false;
    impl_->pressWorkspaceReviewStart = false;
    impl_->pressWorkspacePovReturn = false;
    impl_->pressWorkspaceAnomaly = -1;
    impl_->pressWorkspaceRow = -1;
    impl_->pressWorkspaceButton = false;
    impl_->pressWorkspaceReturn = false;
    impl_->pressWorkspaceStrip = false;
    if (pressedDamageMode) {
      if (hit.kind == D2dWorkspaceHitKind::DamageModeButton && impl_->callbacks.openWorkspaceDisplay) {
        impl_->callbacks.openWorkspaceDisplay(impl_->callbacks.user, window);
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    if (pressedOutline) {
      if (hit.kind == D2dWorkspaceHitKind::OutlineButton && impl_->callbacks.toggleOutline) {
        impl_->callbacks.toggleOutline(impl_->callbacks.user);
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    if (pressedBroadcast) {
      if (hit.kind == D2dWorkspaceHitKind::BroadcastButton && impl_->callbacks.toggleBroadcast) {
        impl_->callbacks.toggleBroadcast(impl_->callbacks.user);
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    if (pressedCamera >= 0) {
      if (hit.kind == D2dWorkspaceHitKind::CameraButton && hit.index == pressedCamera
          && impl_->callbacks.setCameraMode) {
        impl_->callbacks.setCameraMode(impl_->callbacks.user, static_cast<CameraMode>(pressedCamera));
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    if (pressedVolume >= 0) {
      if (hit.kind == D2dWorkspaceHitKind::VolumeButton && hit.index == pressedVolume
          && impl_->callbacks.changeVolume) {
        impl_->callbacks.changeVolume(impl_->callbacks.user, (pressedVolume - 1) * 5);
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    if (pressedSpeed >= 0) {
      // Task 7: the shell sends the step, not a number: the product's callback
      // binds it to the transport's own clamp and PlaybackRequest, so this button
      // and the +/- keys cannot drift apart.
      if (hit.kind == D2dWorkspaceHitKind::SpeedButton && hit.index == pressedSpeed
          && impl_->callbacks.changePlaybackSpeed) {
        const auto speed = impl_->workspaceModel.playbackSpeed;
        const double factor = pressedSpeed < 2 ? (pressedSpeed == 0 ? 0.5 : 2.0)
          : kWorkspaceSpeedPresets[pressedSpeed - 2] / (speed > 0.0 ? speed : 1.0);
        impl_->callbacks.changePlaybackSpeed(impl_->callbacks.user, factor);
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    if (pressedPlay) {
      if (hit.kind == D2dWorkspaceHitKind::PlayButton && impl_->callbacks.togglePlayback) {
        impl_->callbacks.togglePlayback(impl_->callbacks.user);
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    if (pressedReviewStart || pressedAnomaly >= 0) {
      if (pressedReviewStart && hit.kind == D2dWorkspaceHitKind::ReviewStart
          && impl_->callbacks.toggleReview) {
        impl_->callbacks.toggleReview(impl_->callbacks.user);
      } else if (pressedAnomaly >= 0 && hit.kind == D2dWorkspaceHitKind::AnomalyRow
          && hit.index == pressedAnomaly && impl_->callbacks.activateAnomaly) {
        impl_->callbacks.activateAnomaly(impl_->callbacks.user, hit.index);
        impl_->resultsOpen = false;
        impl_->workspaceAnomalyScroll = 0;
      }
      InvalidateRect(window, nullptr, FALSE);
      return true;
    }
    if (pressedPovReturn) {
      if (hit.kind == D2dWorkspaceHitKind::PovReturnButton && impl_->callbacks.backToPov) {
        impl_->callbacks.backToPov(impl_->callbacks.user);
        InvalidateRect(window, nullptr, FALSE);
      }
      return true;
    }
    if (hit.kind == D2dWorkspaceHitKind::ReturnButton && pressedReturn) {
      impl_->resultsOpen = !impl_->resultsOpen;
      impl_->workspaceAnomalyScroll = 0;
      InvalidateRect(window, nullptr, FALSE);
      return true;
    }
    if (hit.kind == D2dWorkspaceHitKind::ReviewButton && pressedButton
        && impl_->callbacks.reviewAction) {
      impl_->callbacks.reviewAction(impl_->callbacks.user, hit.index);
      InvalidateRect(window, nullptr, FALSE);
      return true;
    }
    if (hit.kind == D2dWorkspaceHitKind::PlayerRow && pressedRow == hit.index
        && hit.index >= 0
        && static_cast<std::size_t>(hit.index) < impl_->workspaceModel.players.size()
        && impl_->callbacks.followEntity) {
      const std::int32_t entity = impl_->workspaceModel.players[
        static_cast<std::size_t>(hit.index)].entity;
      if (entity >= 0) {
        impl_->callbacks.followEntity(impl_->callbacks.user, entity);
        InvalidateRect(window, nullptr, FALSE);
        return true;
      }
    }
    return false;
  }

  RECT client{};
  if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0) {
    return false;
  }
  const UINT dpi = GetDpiForWindow(window);
  const float scale = (dpi >= 48u && dpi <= 768u)
    ? static_cast<float>(dpi) / 96.0f : 1.0f;
  const UiSnapshot snapshot = impl_->callbacks.snapshot(impl_->callbacks.user);
  const StartupView view = buildStartupView(snapshot, impl_->selectedRecent);
  const StartupLayout layout = computeStartupLayout(
    static_cast<unsigned>(client.right), static_cast<unsigned>(client.bottom),
    scale, view.recent.size());
  if (!layout.valid) return false;
  const std::vector<AnomalyRowView> allRows = buildAnomalyRows(
    buildResultRows(snapshot.motionAnalysis), snapshot.playerNames,
    AnomalyFilter::All);
  const std::vector<AnomalyRowView> shownRows =
    filterAnomalyRows(allRows, impl_->filter);

  const float x = static_cast<float>(static_cast<short>(LOWORD(lParam)));
  const float y = static_cast<float>(static_cast<short>(HIWORD(lParam)));
  const auto anomalyHit = [&]() {
    return hitTestAnomalyPanel(layout, shownRows, impl_->anomalyScroll, x, y);
  };
  const bool analyzeAvailable = view.canAnalyzeDemo && impl_->callbacks.analyzeDemo;
  const bool playAvailable = view.canPlayDemo && impl_->callbacks.playDemo;
  // Task B: the launcher can only offer the match table once the timeline
  // produced a valid summary for the loaded demo.
  const DemoMatchStats* const matchStats =
    impl_->callbacks.matchStats ? impl_->callbacks.matchStats(impl_->callbacks.user) : nullptr;
  const bool hasMatch = matchStats != nullptr && matchStats->valid;
  const auto enterWorkspace = [&]() {
    if (!playAvailable || !impl_->callbacks.playDemo(impl_->callbacks.user)) return false;
    // Task B: entering the workspace always drops the launcher overlay.
    impl_->closeMatchStats();
    impl_->stage = nextShellStage(impl_->stage, ShellEvent::SessionOpen);
    impl_->launcherPinned = false;
    impl_->interaction = StartupInteraction{};
    InvalidateRect(window, nullptr, FALSE);
    return true;
  };
  switch (message) {
    case WM_LBUTTONDBLCLK: {
      const auto hit = hitTestStartup(layout, view.recent.size(), x, y);
      if (hit.kind == StartupHitKind::RecentRow && impl_->callbacks.openRecent) {
        impl_->callbacks.openRecent(impl_->callbacks.user, static_cast<std::size_t>(hit.index));
        return true;
      }
      return false;
    }
    case WM_MOUSEMOVE: {
      if (!impl_->mouseTracking) {
        TRACKMOUSEEVENT track{};
        track.cbSize = sizeof(track);
        track.dwFlags = TME_LEAVE;
        track.hwndTrack = window;
        if (TrackMouseEvent(&track)) impl_->mouseTracking = true;
      }
      const StartupHit hit = hitTestStartup(layout, view.recent.size(), x, y);
      const AnomalyPanelHit panel = anomalyHit();
      impl_->interaction.hoverOpen = hit.kind == StartupHitKind::OpenButton;
      impl_->interaction.hoverDrop = hit.kind == StartupHitKind::DropZone;
      impl_->interaction.hoverTheme = hit.kind == StartupHitKind::ThemeButton;
      impl_->interaction.hoverRecent =
        hit.kind == StartupHitKind::RecentRow ? hit.index : -1;
      impl_->interaction.hoverAnomalyRow =
        panel.kind == AnomalyPanelHit::Kind::Row ? panel.row : -1;
      impl_->interaction.hoverFilter =
        panel.kind == AnomalyPanelHit::Kind::FilterChip
          ? static_cast<int>(panel.filter) : -1;
      InvalidateRect(window, nullptr, FALSE);
      return true;
    }
    case WM_MOUSELEAVE:
      impl_->matchStatsPointer = {-1, -1};
      impl_->mouseTracking = false;
      impl_->interaction.hoverOpen = false;
      impl_->interaction.hoverDrop = false;
      impl_->interaction.hoverTheme = false;
      impl_->interaction.hoverRecent = -1;
      impl_->interaction.hoverAnomalyRow = -1;
      impl_->interaction.hoverFilter = -1;
      InvalidateRect(window, nullptr, FALSE);
      return true;
    case WM_MOUSEWHEEL: {
      POINT point{ static_cast<LONG>(static_cast<short>(LOWORD(lParam))),
        static_cast<LONG>(static_cast<short>(HIWORD(lParam))) };
      ScreenToClient(window, &point);
      if (!layout.anomalyPanel.contains(static_cast<float>(point.x),
            static_cast<float>(point.y))) {
        return false;
      }
      const AnomalyListLayout list = computeAnomalyListLayout(layout,
        shownRows.size(), impl_->anomalyScroll);
      const int notches = GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
      const int next = impl_->anomalyScroll
        - (notches > 0 ? 1 : (notches < 0 ? -1 : 0));
      impl_->anomalyScroll = next < 0 ? 0
        : (next > static_cast<int>(list.maxScroll)
          ? static_cast<int>(list.maxScroll) : next);
      InvalidateRect(window, nullptr, FALSE);
      return true;
    }
    case WM_LBUTTONDOWN: {
      SetCapture(window);
      const StartupHit hit = hitTestStartup(layout, view.recent.size(), x, y);
      const AnomalyPanelHit panel = anomalyHit();
      impl_->interaction.pressOpen = hit.kind == StartupHitKind::OpenButton;
      impl_->interaction.pressAnalyzeDemo = analyzeAvailable && layout.analyzeDemoButton.contains(x, y);
      impl_->interaction.pressPlayDemo = playAvailable && layout.playDemoButton.contains(x, y);
      impl_->interaction.pressRecent =
        hit.kind == StartupHitKind::RecentRow ? hit.index : -1;
      impl_->interaction.pressAnomalyRow =
        panel.kind == AnomalyPanelHit::Kind::Row ? panel.row : -1;
      impl_->interaction.pressFilter =
        panel.kind == AnomalyPanelHit::Kind::FilterChip
          ? static_cast<int>(panel.filter) : -1;
      InvalidateRect(window, nullptr, FALSE);
      return true;
    }
    case WM_TIMER: {
      if (wParam == Impl::kXmasTwinkleTimerId) {
        if (uiTheme() == UiTheme::Christmas && impl_->stage == ShellStage::Startup) {
          InvalidateRect(window, nullptr, FALSE);
        } else {
          impl_->syncChristmasTimer(window);
        }
        return true;
      }
      return false;
    }
    case WM_RBUTTONUP: {
      const StartupHit hit = hitTestStartup(layout, view.recent.size(), x, y);
      if (hit.kind == StartupHitKind::ThemeButton && impl_->callbacks.openThemeMenu) {
        impl_->callbacks.openThemeMenu(impl_->callbacks.user, window);
        if (impl_->matchStatsWindow) {
          applyWindowThemeChrome(impl_->matchStatsWindow, uiTheme());
          InvalidateRect(impl_->matchStatsWindow, nullptr, FALSE);
        }
        InvalidateRect(window, nullptr, FALSE);
        return true;
      }
      return false;
    }
    case WM_LBUTTONUP: {
      // Read the press state and hit-test BEFORE ReleaseCapture: losing the
      // capture sends WM_CAPTURECHANGED straight back into this window, and the
      // handler below clears every press field. Releasing first made every
      // click look like a press on nothing.
      const StartupHit hit = hitTestStartup(layout, view.recent.size(), x, y);
      const AnomalyPanelHit panel = anomalyHit();
      if (hit.kind == StartupHitKind::ThemeButton && impl_->callbacks.setTheme) {
        if (GetCapture() == window) ReleaseCapture();
        impl_->callbacks.setTheme(impl_->callbacks.user, nextUiTheme(uiTheme()));
        if (impl_->matchStatsWindow) {
          applyWindowThemeChrome(impl_->matchStatsWindow, uiTheme());
          InvalidateRect(impl_->matchStatsWindow, nullptr, FALSE);
        }
        InvalidateRect(window, nullptr, FALSE);
        return true;
      }
      if (hit.kind == StartupHitKind::LanguageButton && impl_->callbacks.setEnglish) {
        impl_->callbacks.setEnglish(impl_->callbacks.user, !uiEnglish());
        if (impl_->matchStatsWindow) InvalidateRect(impl_->matchStatsWindow, nullptr, FALSE);
        InvalidateRect(window, nullptr, FALSE);
      }
      const bool pressedOpen = impl_->interaction.pressOpen;
      const bool pressedAnalyzeDemo = impl_->interaction.pressAnalyzeDemo;
      const bool pressedPlayDemo = impl_->interaction.pressPlayDemo;
      const int pressedRecent = impl_->interaction.pressRecent;
      const int pressedRow = impl_->interaction.pressAnomalyRow;
      const int pressedFilter = impl_->interaction.pressFilter;
      impl_->interaction.pressOpen = false;
      impl_->interaction.pressAnalyzeDemo = false;
      impl_->interaction.pressPlayDemo = false;
      impl_->interaction.pressRecent = -1;
      impl_->interaction.pressAnomalyRow = -1;
      impl_->interaction.pressFilter = -1;
      ReleaseCapture();
      InvalidateRect(window, nullptr, FALSE);
      if (hasMatch && layout.matchStatsButton.contains(x, y)) {
        impl_->toggleMatchStats(window);
        return true;
      }
      if (impl_->missingMapBtnRect.valid() && impl_->missingMapBtnRect.contains(x, y)) {
        ShellExecuteW(nullptr, L"open",
          L"https://github.com/elo6371/tf2-comp-maps/releases/tag/v2026.12",
          nullptr, nullptr, SW_SHOWNORMAL);
        return true;
      }
      if (pressedAnalyzeDemo && layout.analyzeDemoButton.contains(x, y) && analyzeAvailable) {
        impl_->callbacks.analyzeDemo(impl_->callbacks.user, view.selectedRecent);
        return true;
      }
      if (layout.analyzeMatchButton.contains(x, y) && impl_->callbacks.toggleMatchAnalysis) {
        impl_->callbacks.toggleMatchAnalysis(impl_->callbacks.user);
        return true;
      }
      if (pressedPlayDemo && layout.playDemoButton.contains(x, y)) {
        (void)enterWorkspace();
        return true;
      }
      if (pressedFilter >= 0 && panel.kind == AnomalyPanelHit::Kind::FilterChip
          && pressedFilter == static_cast<int>(panel.filter)) {
        impl_->filter = panel.filter;
        impl_->anomalyScroll = 0;
        return true;
      }
      // A row click is the one action that leaves the startup panel. The
      // product's activateRow seeks start-200 and follows the player; the
      // workspace is entered only when that path accepted the request.
      if (view.canPlayDemo && pressedRow >= 0 && panel.kind == AnomalyPanelHit::Kind::Row
          && pressedRow == panel.row
          && panel.row >= 0 && static_cast<std::size_t>(panel.row) < shownRows.size()
          && impl_->callbacks.activateRow) {
        const int sourceIndex = shownRows[static_cast<std::size_t>(panel.row)].sourceIndex;
        if (sourceIndex >= 0
            && impl_->callbacks.activateRow(impl_->callbacks.user,
              static_cast<std::size_t>(sourceIndex))) {
          impl_->stage = nextShellStage(impl_->stage, ShellEvent::ActivateRow);
          impl_->launcherPinned = false;
          impl_->interaction = StartupInteraction{};
          impl_->closeMatchStats();
        }
        return true;
      }
      if (pressedOpen && hit.kind == StartupHitKind::OpenButton) {
        if (impl_->callbacks.openFile) impl_->callbacks.openFile(impl_->callbacks.user);
        return true;
      }
      if (pressedRecent >= 0 && hit.kind == StartupHitKind::RecentRow
          && pressedRecent == hit.index) {
        impl_->selectedRecent = hit.index;
        if (impl_->callbacks.selectRecent) {
          impl_->callbacks.selectRecent(impl_->callbacks.user, static_cast<std::size_t>(hit.index));
        } else if (impl_->callbacks.openRecent) {
          impl_->callbacks.openRecent(impl_->callbacks.user, static_cast<std::size_t>(hit.index));
        }
        return true;
      }
      return true;
    }
    case WM_CAPTURECHANGED:
      impl_->interaction.pressOpen = false;
      impl_->interaction.pressAnalyzeDemo = false;
      impl_->interaction.pressPlayDemo = false;
      impl_->interaction.pressRecent = -1;
      impl_->interaction.pressAnomalyRow = -1;
      impl_->interaction.pressFilter = -1;
      return false;
    case WM_KEYDOWN: {
      if (wParam == VK_SPACE || wParam == 'P') return true;
      const bool repeat = (lParam & (1u << 30)) != 0u;
      if (repeat) return false;
      if (wParam == VK_ESCAPE) {
        const bool importing = snapshot.importStatus == ImportStatus::ReadingHeader
          || snapshot.importStatus == ImportStatus::Indexing
          || snapshot.importStatus == ImportStatus::CancelRequested;
        if (importing) {
          if (impl_->callbacks.cancelImport) {
            impl_->callbacks.cancelImport(impl_->callbacks.user);
          }
        } else if (impl_->callbacks.closeWindow) {
          impl_->callbacks.closeWindow(impl_->callbacks.user);
        }
        return true;
      }
      if (wParam == VK_RETURN) {
        if (playAvailable) (void)enterWorkspace();
        else if (impl_->callbacks.openFile) impl_->callbacks.openFile(impl_->callbacks.user);
        return true;
      }
      return false;
    }
    default:
      return false;
  }
}

ShellStage D2dShellRuntime::stage() const {
  return impl_ ? impl_->stage : ShellStage::Startup;
}

AnomalyFilter D2dShellRuntime::anomalyFilter() const {
  return impl_ ? impl_->filter : AnomalyFilter::All;
}

}  // namespace tf2::native
