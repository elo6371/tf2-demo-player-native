// T76 (2026-10-29): the T51 HUD product layer, moved verbatim out of main.cpp
// (main.cpp:1728-2112 before the move). The bodies, the comments and every
// hud: trace line are the shipped bytes; only the surrounding namespace and
// the state's linkage changed -- the three objects are defined here and declared
// extern in main_hud.h so main.cpp's argument scan and windowProc keep reaching
// the same instances.
//
// Moved as motion, not as a rewrite: no line of a function body below differs
// from the one in the pre-split main.cpp.

#include "main_hud.h"

#include <Windows.h>
#include <objbase.h>
#include <shlobj.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "asset_lookup.h"
#include "asset_root.h"
#include "broadcast_hud.h"
#include "crosshair_overlay.h"
#include "entity_dormant.h"
#include "entity_model.h"
#include "gameplay_effects.h"
#include "hud_font.h"
#include "hud_import.h"
#include "mod_textures.h"
#include "ini_section.h"
#include "map_basemap.h"
#include "map_catalog.h"
#include "hud_state.h"
#include "hud_panel.h"
#include "keybinds.h"
#include "minimap.h"
#include "settings_panel.h"
#include "minimap_linework.h"
#include "map_overview.h"
#include "main_internal.h"
#include "native_renderer.h"
#include "native_ui.h"
#include "playback_control.h"
#include "timeline_hud.h"

// ---------------------------------------------------------------------------
// E9 (2026-11-13): the minimap panel's inputs.
//
// main.cpp hands the panel the camera pose it is about to draw, as a value. Nothing
// here points back into the frame loop, so the panel cannot outlive the tick that
// produced it. Two accessors keep the storage private: a translation unit that never
// pushed a frame (a run without --hud-minimap) is indistinguishable from one that
// never linked the panel at all.
// ---------------------------------------------------------------------------
namespace tf2::native {

namespace {
MinimapHudFrame g_minimapHudFrame;
bool g_minimapHudFramePushed = false;
}  // namespace

void minimapHudSetFrame(const MinimapHudFrame& frame) {
  g_minimapHudFrame = frame;
  g_minimapHudFramePushed = true;
}

bool minimapHudFramePushed() { return g_minimapHudFramePushed; }

const MinimapHudFrame& minimapHudFrameRef() { return g_minimapHudFrame; }

// N14/U3a: the basemap geometry, pushed once per run and never mutated after. The
// counter rather than a bool, because the same process can load a second demo --
// the geometry then changes even though "something was pushed" stays true, and a
// cached rectangle list keyed on a bool would keep drawing the first map's floors.
namespace {
std::vector<MinimapFloorTriangle> g_minimapFloorGeometry;
std::size_t g_minimapFloorGeometryRevision = 0;
}  // namespace

void minimapHudSetFloorGeometry(std::vector<MinimapFloorTriangle> triangles) {
  g_minimapFloorGeometry = std::move(triangles);
  ++g_minimapFloorGeometryRevision;
}

std::size_t minimapHudFloorGeometryRevision() { return g_minimapFloorGeometryRevision; }

const std::vector<MinimapFloorTriangle>& minimapHudFloorGeometryRef() {
  return g_minimapFloorGeometry;
}

// 2026-11-22: --hud-minimap-bounds table|bsp. false (table) is the default and
// keeps an untabulated map at bounds-not-tabulated, byte-identical to before.
namespace {
bool g_minimapBoundsFromFloor = false;
}  // namespace

void minimapHudSetBoundsFromFloor(bool enabled) { g_minimapBoundsFromFloor = enabled; }

bool minimapHudBoundsFromFloor() { return g_minimapBoundsFromFloor; }

namespace {
bool g_minimapAvoidStatus = false;
}  // namespace

void minimapHudSetAvoidStatus(bool enabled) { g_minimapAvoidStatus = enabled; }

bool minimapHudAvoidStatus() { return g_minimapAvoidStatus; }

}  // namespace tf2::native

namespace tf2::native::main_internal {

namespace {

// T97: whether the live readout has primitives in the renderer right now. It is
// declared up here because hudApplyRects -- which comes first in this file -- needs
// it for the pass-enable rule; the rest of the readout's state is defined with the
// readout itself, further down.
bool g_hudLiveActive = false;
// T97: the readout's own primitive list, kept here for the same reason: the
// capture path (main.cpp, right before the frame it writes) and every WM_SIZE
// re-run the layout pass, and setHudRects REPLACES the renderer's list. Without a
// copy the text would be deleted on exactly the frame a gate captures, so the
// layout pass merges this list back in instead of overwriting it.
std::vector<tf2::native::Renderer::HudPrimitive> g_hudLivePrimitives;
// The panel shapes (minimap / map-overview) are stored apart from the text: on a
// window resize only the text has to be re-centred, and the panel is recomposed
// by the next hudApplyLive with the new client size.
std::vector<tf2::native::Renderer::HudPrimitive> g_hudLiveExtraPrimitives;
// The three readout lines, kept so a resize can rebuild their primitives without
// waiting for the next reading (a captured frame can arrive first).
std::string g_hudLiveLastLines[3];
// Where the heading goes, in client pixels. Lines 1-2 (time, score) are centred
// on the client; line 3 (name/HP) stays at the left margin because it is the
// watched player's reading, not the score, and the user asked only for the time
// and score to sit at the top centre. Published so the gate can assert it.
struct HudLiveLayout {
  int lineX[3] = {0, 0, 0};
  int lineW[3] = {0, 0, 0};
  int headerX = 0;
  int headerW = 0;
  int nameX = 0;
  int nameW = 0;
  bool nameUsesUiFont = false;
  int regionX = 0;
  int regionW = 0;
};
HudLiveLayout hudLiveLayoutFor(HWND window, const std::string lines[3]);

// T120 §17.3: the crosshair-centred health/ammo readout. The rect type is
// complete here because hudApplyRects (:630) composes one before the helpers
// defined with the HUD-live constants (:833) are in scope on a resize.
struct HudVitalsRect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
};
std::string hudVitalsLine(const tf2::native::PlaybackHudState& target, char unknown);
void hudVitalsRectFor(HWND window, const std::string& text, HudVitalsRect& rect);
void hudAppendVitalsReadout(const std::string& text, const HudVitalsRect& rect,
  std::vector<tf2::native::Renderer::HudPrimitive>& out);

// A17 (2026-12-02): first-person seekerOL crosshair state. Integrated here so
// setHudPrimitives() never clobbers imported panels or the live readout, and so
// the crosshair still draws when --hud-live is off (unless suppressed).
bool g_hudCrosshairActive = false;
bool g_hudCrosshairNeedsPush = false;
int g_hudCrosshairLastClientW = 0;
int g_hudCrosshairLastClientH = 0;
bool g_hudCrosshairTraceHasState = false;
bool g_hudCrosshairTraceActive = false;
int g_hudCrosshairTraceW = 0;
int g_hudCrosshairTraceH = 0;
RECT g_hudCrosshairViewport{};
// T120 §17.3: the text the crosshair readout last published. hudApplyRects
// rebuilds the frame from scratch on a resize and this line's x depends on the
// client width, so the string is kept here to recompose it. Both live-teardown
// branches clear it, so a later resize cannot resurrect a reading the run is no
// longer publishing.
std::string g_hudVitalsLastText;

void hudClientDimensions(HWND window, int& outW, int& outH) {
  RECT client{};
  if (window != nullptr && GetClientRect(window, &client)
      && client.right > 0 && client.bottom > 0) {
    outW = static_cast<int>(client.right);
    outH = static_cast<int>(client.bottom);
  } else {
    outW = 1280;
    outH = 720;
  }
}

void hudCrosshairBounds(HWND window, int& outX, int& outY, int& outW, int& outH) {
  if (g_hudCrosshairViewport.right > g_hudCrosshairViewport.left
      && g_hudCrosshairViewport.bottom > g_hudCrosshairViewport.top) {
    outX = static_cast<int>(g_hudCrosshairViewport.left);
    outY = static_cast<int>(g_hudCrosshairViewport.top);
    outW = static_cast<int>(g_hudCrosshairViewport.right - g_hudCrosshairViewport.left);
    outH = static_cast<int>(g_hudCrosshairViewport.bottom - g_hudCrosshairViewport.top);
    return;
  }
  outX = 0;
  outY = 0;
  hudClientDimensions(window, outW, outH);
}

void hudAppendCrosshair(HWND window, std::vector<tf2::native::Renderer::HudPrimitive>& out) {
  g_hudCrosshairNeedsPush = false;
  if (!g_hudCrosshairActive) return;
  int vpX = 0;
  int vpY = 0;
  int w = 1280;
  int h = 720;
  hudCrosshairBounds(window, vpX, vpY, w, h);
  std::vector<tf2::native::Renderer::HudPrimitive> ch =
    tf2::native::buildCrosshairPrimitives(w, h);
  if (vpX != 0 || vpY != 0) {
    for (auto& p : ch) {
      p.x += static_cast<float>(vpX);
      p.y += static_cast<float>(vpY);
    }
  }
  out.insert(out.end(), ch.begin(), ch.end());
  g_hudCrosshairLastClientW = w;
  g_hudCrosshairLastClientH = h;
  if (!g_hudCrosshairTraceHasState || !g_hudCrosshairTraceActive
      || g_hudCrosshairTraceW != w || g_hudCrosshairTraceH != h) {
    g_hudCrosshairTraceHasState = true;
    g_hudCrosshairTraceActive = true;
    g_hudCrosshairTraceW = w;
    g_hudCrosshairTraceH = h;
    const tf2::native::CrosshairMetrics m = tf2::native::computeCrosshairMetrics(w, h);
    traceFmt("hud: crosshair active=1 primitives=%zu size=%d center=%d,%d box=%d,%d,%d,%d client=%dx%d",
      ch.size(), m.sizePx, vpX + m.centerX, vpY + m.centerY,
      vpX + m.boxX, vpY + m.boxY, m.boxW, m.boxH, w, h);
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// T51: the custom HUD, at the product level.
//
// The split is deliberate and mirrors hud_import.h / hud_state.h: the pure rules
// (paths, documents, coordinates) live in hud_import.cpp and are asserted by
// hud_probe without a window; the settings round trip lives in hud_state.cpp;
// only the two things that need a window -- a folder picker and pushing
// rectangles at the renderer -- are here.
//
// Every state change funnels through hudPublishTrace(), which prints the hud:
// lines the gate reads. A reading is printed even when the answer is "nothing
// happened", because a gate that only sees lines when something works cannot
// tell "off" from "broken".
// ---------------------------------------------------------------------------

tf2::native::HudState g_hud;
// T67: --hud-text-test draws the fixed primitive list instead of the imported
// layout. A file-scope flag because both the argument scan and the resize path
// (hudApplyRects) need the same answer.
bool g_hudTextTest = false;
// F0 (2026-11-23): --hud-font-test, the DirectWrite text card (hudApplyFontTest).
bool g_hudFontTest = false;
// The discovered document is kept in g_hud.settings().layout, which is the value
// that gets persisted -- a second copy here would be a second thing that can
// disagree with what the settings file says was imported.
bool g_hudTraceEnabled = true;


// The action a key press maps to, or empty. Modifiers come from GetKeyState
// rather than the message because WM_KEYDOWN does not carry them.
std::string hudActionForKey(WPARAM key) {
  tf2::native::KeyChord chord;
  chord.vk = static_cast<unsigned>(key);
  chord.ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
  chord.alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
  chord.shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
  const auto* action = g_keybinds.actionForKey(chord);
  if (!action) return {};
  return *action;
}

// A folder picker. GetOpenFileNameW cannot select a directory, which is the
// whole reason this is a second helper rather than a flag on the existing one.
bool chooseHudFolder(HWND owner, std::filesystem::path& result) {
  BROWSEINFOW browse{};
  browse.hwndOwner = owner;
  browse.lpszTitle = L"Select the folder that contains the HUD (the one with resource/ui)";
  browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
  PIDLIST_ABSOLUTE idList = SHBrowseForFolderW(&browse);
  if (!idList) return false;
  wchar_t path[MAX_PATH]{};
  const bool ok = SHGetPathFromIDListW(idList, path) != FALSE;
  // SHBrowseForFolderW returns a PIDLIST_ABSOLUTE allocated with CoTaskMemAlloc,
  // so it is freed with CoTaskMemFree and not with ILFree (which is for the
  // shell item's child pidls). Getting this wrong leaks one small block per
  // dialog; the gate opens the dialog zero times, so the leak would be invisible
  // in every reading -- stated here instead of discovered later.
  CoTaskMemFree(idList);
  if (!ok) return false;
  result = std::filesystem::path(path);
  return true;
}

// Which document inside the folder is the HUD. The candidates are ordered from
// most specific to least, and the answer is reported so a user whose folder has
// three .res files can see which one was taken.
std::string discoverHudLayout(const std::filesystem::path& root, std::string& detail) {
  std::error_code error;
  const char* candidates[] = {
    "resource/ui/hudlayout.res",
    "scripts/hudlayout.res",
    "ui/hudlayout.res",
    "hudlayout.res",
  };
  for (const char* candidate : candidates) {
    const auto file = root / std::filesystem::u8path(candidate);
    if (std::filesystem::is_regular_file(file, error)) {
      detail = std::string("candidate:") + candidate;
      return candidate;
    }
  }
  // Fall back to an enumeration: the single .res under resource/ui, then the
  // single .res anywhere under the folder. More than one is refused rather than
  // guessed -- picking the alphabetically first of fifteen panels is not "the
  // HUD", and a silently-wrong pick is exactly the kind of claim this task
  // forbids.
  std::vector<std::string> found;
  const auto collect = [&](const std::filesystem::path& directory, bool recursive) {
    std::error_code scanError;
    if (!std::filesystem::is_directory(directory, scanError)) return;
    if (recursive) {
      for (const auto& entry : std::filesystem::recursive_directory_iterator(directory, scanError)) {
        if (scanError) break;
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() != ".res") continue;
        if (found.size() < 64u) found.push_back(entry.path().lexically_relative(root).generic_u8string());
      }
    } else {
      for (const auto& entry : std::filesystem::directory_iterator(directory, scanError)) {
        if (scanError) break;
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() != ".res") continue;
        if (found.size() < 64u) found.push_back(entry.path().lexically_relative(root).generic_u8string());
      }
    }
  };
  collect(root / "resource" / "ui", false);
  if (found.size() == 1u) { detail = "unique:resource/ui"; return found.front(); }
  found.clear();
  collect(root, true);
  if (found.size() == 1u) { detail = "unique:recursive"; return found.front(); }
  detail = "ambiguous:" + std::to_string(found.size()) + "-documents";
  return {};
}

void hudPublishTrace(HWND window) {
  if (!g_hudTraceEnabled) return;
  const auto& settings = g_hud.settings();
  const auto unionRect = g_hud.unionRect();
  traceFmt("hud: settings enabled=%d scale=%d preview=%d root=%s layout=%s imported=%d",
    settings.enabled ? 1 : 0, settings.scalePercent, settings.preview ? 1 : 0,
    settings.root.empty() ? "-" : settings.root.c_str(),
    settings.layout.empty() ? "-" : settings.layout.c_str(),
    g_hud.imported() ? 1 : 0);
  traceFmt("hud: layout ok=%d document=%s panels=%zu refused=%zu nesting=%zu"
    " unknownKeys=%zu duplicates=%zu includes=%zu",
    g_hud.layout().ok ? 1 : 0,
    g_hud.layout().documentName.empty() ? "-" : g_hud.layout().documentName.c_str(),
    g_hud.layout().panels.size(), g_hud.layout().refusedPanels,
    g_hud.layout().nestingDepth, g_hud.layout().unknownKeys,
    g_hud.layout().duplicateNames, g_hud.layout().includeCount);
  // Three counts, named for what they measure. `resolved` counts geometry that
  // came out; `visible` counts what will actually be drawn; `invalid` counts the
  // panels whose geometry failed. Collapsing them is how "it resolved 5 panels"
  // and "it drew 4" become the same sentence.
  traceFmt("hud: rects resolved=%zu visible=%zu invalid=%zu union=%d,%d,%d,%d empty=%d",
    g_hud.resolvedPanels(), g_hud.visiblePanels(), g_hud.invalidPanels(),
    unionRect.x, unionRect.y, unionRect.w, unionRect.h, unionRect.empty ? 1 : 0);
  traceFmt("hud: refuse accepted=%d refused=%d lastReason=%s detail=%s",
    g_hud.acceptedImports(), g_hud.refusedImports(),
    tf2::native::hudRefusalName(g_hud.lastRefusal()),
    g_hud.lastRefusalDetail().empty() ? "-" : g_hud.lastRefusalDetail().c_str());
  if (g_hud.repaired()) traceFmt("hud: repaired detail=%s", g_hud.repairDetail().c_str());
  // The draw reading. It is emitted on every publish so a run whose HUD is off
  // says so out loud instead of leaving the gate to infer it from a missing line.
  if (g_renderer) {
    traceFmt("hud: draw drawn=%zu rects=%zu ordinal=%zu scissor=%d region=%d,%d,%d,%d",
      g_renderer->hudDrawnRects(), g_renderer->hudRectCount(),
      g_renderer->hudPassOrdinal(), g_renderer->hudScissorApplied() ? 1 : 0,
      g_renderer->hudLastRegion().x, g_renderer->hudLastRegion().y,
      g_renderer->hudLastRegion().w, g_renderer->hudLastRegion().h);
  }
  (void)window;
}


// T51: where ui.ini is. native_ui.cpp's uiSettingsPath() is in an anonymous
// namespace inside that translation unit, and the [hud] section has to go into
// the SAME file as [ui] -- a second path computed here that drifted from that
// one would produce a HUD that never persists. It mirrors the same rule and is
// cross-checked by the gate, which reads the path out of the trace and checks the
// file exists.
// T51: where ui.ini is. The path itself lives in native_ui.cpp (that file owns
// it, and the [hud] section has to be in the SAME file as [ui]); this wrapper
// only turns "no path" into a reading, because a silent empty path would look
// like a HUD that simply did not persist.
std::filesystem::path uiSettingsFilePath(std::string& status) {
  const auto path = tf2::native::uiSettingsPath();
  status = path.empty() ? "no-ui-settings-path" : "ok";
  return path;
}

// T67: the fixed primitive list the --hud-text-test run draws. It is a probe,
// not a layout: the coordinates are constants so a gate can compare the frame
// against the same numbers. The last character is non-ASCII on purpose -- it has
// no glyph, so it must take the fallback cell and be counted as unmapped, which
// is what makes "unmapped text has a visible placeholder" a reading.
void hudApplyTextTest() {
  if (!g_renderer) return;
  std::vector<tf2::native::Renderer::HudPrimitive> primitives;
  tf2::native::Renderer::HudPrimitive text;
  text.kind = tf2::native::Renderer::HudPrimitiveKind::Text;
  text.x = 40.0f;
  text.y = 60.0f;
  // 22 codepoints (21 ASCII + one non-ASCII), 8x8 cells at scale 2.
  text.w = 22.0f * 8.0f * 2.0f;
  text.h = 8.0f * 2.0f;
  text.scale = 2.0f;
  text.colour[0] = 1.0f; text.colour[1] = 1.0f; text.colour[2] = 1.0f; text.colour[3] = 1.0f;
  text.text = "TF2 0:00 RED 12 BLU 7\xE4\xB8\xAD";
  primitives.push_back(text);
  tf2::native::Renderer::HudPrimitive panel;
  panel.kind = tf2::native::Renderer::HudPrimitiveKind::Rect;
  panel.x = 40.0f; panel.y = 120.0f; panel.w = 240.0f; panel.h = 40.0f;
  panel.filled = true;
  panel.colour[0] = 0.12f; panel.colour[1] = 0.28f; panel.colour[2] = 0.65f; panel.colour[3] = 1.0f;
  primitives.push_back(panel);
  tf2::native::Renderer::HudPrimitive red;
  red.kind = tf2::native::Renderer::HudPrimitiveKind::Circle;
  red.x = 60.0f; red.y = 200.0f; red.w = 24.0f; red.h = 24.0f;
  red.colour[0] = 1.0f; red.colour[1] = 0.0f; red.colour[2] = 0.0f; red.colour[3] = 1.0f;
  primitives.push_back(red);
  tf2::native::Renderer::HudPrimitive blue;
  blue.kind = tf2::native::Renderer::HudPrimitiveKind::Circle;
  blue.x = 120.0f; blue.y = 200.0f; blue.w = 24.0f; blue.h = 24.0f;
  blue.colour[0] = 0.1f; blue.colour[1] = 0.4f; blue.colour[2] = 1.0f; blue.colour[3] = 1.0f;
  primitives.push_back(blue);
  g_renderer->setHudPrimitives(primitives);
  g_renderer->setHudEnabled(true);
}

// F0 (2026-11-23): the --hud-font-test card. A layout probe for the DirectWrite
// text path, built like the broadcast HUD's team column (docs/UI-SHELL-DESIGN
// section 7) so the picture answers "does it read like the reference": a header,
// a medic row, player rows with right-aligned health (normal / overheal / low),
// a dead row with a respawn timer, an ellipsized long name, a Cyrillic and a CJK
// name, and a size ladder. Fixed coordinates and fixed strings, like the T67
// card above, so two runs on one machine draw the same frame. One trace line
// per run with the engine's own readings.
void hudApplyFontTest() {
  if (!g_renderer) return;
  using tf2::native::HudTextAlign;
  using tf2::native::HudTextFont;
  using Primitive = tf2::native::Renderer::HudPrimitive;
  using Kind = tf2::native::Renderer::HudPrimitiveKind;
  std::vector<Primitive> primitives;
  const auto rect = [&](float x, float y, float w, float h, float r, float g, float b, float a) {
    Primitive p;
    p.kind = Kind::Rect;
    p.filled = true;
    p.x = x; p.y = y; p.w = w; p.h = h;
    p.colour[0] = r; p.colour[1] = g; p.colour[2] = b; p.colour[3] = a;
    primitives.push_back(p);
  };
  const auto text = [&](const char* utf8, HudTextFont font, float px, float x, float y,
      HudTextAlign align, float maxWidth, float r, float g, float b) {
    Primitive p;
    p.kind = Kind::Text;
    p.font = font;
    p.pixelSize = px;
    p.align = align;
    p.maxWidth = maxWidth;
    p.x = x; p.y = y; p.w = 0.0f; p.h = 0.0f;
    p.colour[0] = r; p.colour[1] = g; p.colour[2] = b; p.colour[3] = 1.0f;
    p.text = utf8;
    primitives.push_back(p);
  };
  // Header strip.
  rect(300.0f, 0.0f, 680.0f, 38.0f, 0.055f, 0.063f, 0.075f, 0.82f);
  rect(560.0f, 0.0f, 40.0f, 38.0f, 0.235f, 0.490f, 0.651f, 1.0f);
  rect(760.0f, 0.0f, 40.0f, 38.0f, 0.710f, 0.216f, 0.227f, 1.0f);
  text("Harbor Lights", HudTextFont::UiSemiBold, 22.0f, 548.0f, 6.0f, HudTextAlign::Right, 240.0f, 0.50f, 0.71f, 0.85f);
  text("1", HudTextFont::UiBold, 26.0f, 580.0f, 4.0f, HudTextAlign::Center, 0.0f, 1.0f, 1.0f, 1.0f);
  text("4:12", HudTextFont::UiSemiBold, 24.0f, 680.0f, 5.0f, HudTextAlign::Center, 0.0f, 1.0f, 1.0f, 1.0f);
  text("0", HudTextFont::UiBold, 26.0f, 780.0f, 4.0f, HudTextAlign::Center, 0.0f, 1.0f, 1.0f, 1.0f);
  text("Quarry Unit", HudTextFont::UiSemiBold, 22.0f, 812.0f, 6.0f, HudTextAlign::Left, 240.0f, 0.90f, 0.45f, 0.46f);
  // Team column, BLU, rows 25 px with a 2 px gap.
  struct Row { const char* name; const char* hp; float fill; int tone; bool dead; };
  const Row rows[] = {
    {"Medi Gun", "82", 0.82f, 3, false},
    {"lolevont", "125", 1.0f, 0, false},
    {"Spoon bad-dragon.com", "200", 1.0f, 0, false},
    {"Clav bad-dragon.com", "44", 0.25f, 2, false},
    {"walker \xD0\xBF\xD0\xBB\xD0\xBE\xD1\x85\xD0\xBE-\xD0\xB4\xD1\x80\xD0\xB0\xD0\xBA\xD0\xBE\xD0\xBD.", "358", 1.0f, 1, false},
    {"\xE4\xB8\xAD\xE6\x96\x87\xE5\x90\x8D\xE7\x8E\xA9\xE5\xAE\xB6", "115", 0.92f, 0, false},
    {"dkt bad-dragon.com", "150", 1.0f, 0, false},
    {"broken", "7s", 0.0f, 0, true},
    {"yucca", "72", 0.58f, 0, false},
  };
  float y = 148.0f;
  for (const Row& row : rows) {
    const float h = row.tone == 3 ? 27.0f : 25.0f;
    rect(0.0f, y, 24.0f, h, 0.055f, 0.063f, 0.075f, 0.55f);
    rect(24.0f, y, 181.0f, h, 0.055f, 0.063f, 0.075f, row.dead ? 0.45f : 0.62f);
    if (!row.dead && row.fill > 0.0f) rect(24.0f, y, 181.0f * row.fill, h, 0.235f, 0.490f, 0.651f, 1.0f);
    const float tr = row.dead ? 0.70f : 0.95f;
    text(row.name, HudTextFont::UiSemiBold, 16.0f, 30.0f, y + 3.0f, HudTextAlign::Left, 128.0f, tr, tr, tr);
    float hr = 1.0f, hg = 1.0f, hb = 1.0f;
    if (row.tone == 1) { hr = 0.49f; hg = 0.88f; hb = 0.48f; }
    if (row.tone == 2) { hr = 0.95f; hg = 0.66f; hb = 0.23f; }
    text(row.hp, row.dead ? HudTextFont::UiSemiBold : HudTextFont::UiBold, row.dead ? 14.0f : 17.0f,
      199.0f, y + (row.dead ? 5.0f : 3.0f), HudTextAlign::Right, 0.0f, hr, hg, hb);
    y += h + 2.0f + (row.tone == 3 ? 6.0f : 0.0f);
  }
  // Size ladder.
  const float sizes[] = {12.0f, 14.0f, 18.0f, 22.0f, 28.0f, 36.0f};
  float ladderY = 460.0f;
  for (const float px : sizes) {
    char line[64];
    std::snprintf(line, sizeof(line), "%.0f px  Medic 150  UBER 27%%", static_cast<double>(px));
    text(line, HudTextFont::UiSemiBold, px, 320.0f, ladderY, HudTextAlign::Left, 0.0f, 1.0f, 1.0f, 1.0f);
    ladderY += px * 1.35f;
  }
  g_renderer->setHudPrimitives(primitives);
  g_renderer->setHudEnabled(true);
  const tf2::native::HudTextStats stats = tf2::native::hudTextStats();
  traceFmt("hud: font-test available=%d reason=%s semibold=\"%s\" bold=\"%s\" faces=%zu primitives=%zu"
    " lastDraw uiText=%zu uiGlyphs=%zu missing=%zu fromFallback=%zu bitmapFallbacks=%zu relayouts=%zu"
    " atlasRevision=%llu uploaded=%llu glyphs=%zu resets=%zu",
    stats.available ? 1 : 0, stats.reason.c_str(), stats.semiBoldFamily.c_str(), stats.boldFamily.c_str(),
    stats.faces, primitives.size(), g_renderer->hudUiTextQuads(), g_renderer->hudUiGlyphs(),
    g_renderer->hudUiMissing(), g_renderer->hudUiFromFallback(), g_renderer->hudUiBitmapFallbacks(),
    g_renderer->hudUiRelayouts(), static_cast<unsigned long long>(stats.revision),
    static_cast<unsigned long long>(g_renderer->hudUiAtlasRevisionUploaded()), stats.glyphsCached, stats.resets);
}

// ---- panel label text -----------------------------------------------------
//
// WHAT A PANEL'S labelText BECOMES. The document's own string, with the tokens
// this build can answer replaced by the value the frame actually carries. The
// numbers are readPlaybackHud's and the words are the live readout's own tables
// (hudLiveTeamName / hudLiveClassName), so a panel and the readout cannot say two
// different things about the same frame.
//
// A TOKEN WITH NO VALUE IS LEFT EXACTLY AS THE DOCUMENT WROTE IT, and counted.
// "%MaxHealth%" printed on the panel is a visible limitation; a substituted
// number that was never measured would read as data, which is the one failure the
// rest of this file refuses over and over (see the '?' rules in the readout).
struct HudPanelValues {
  std::string health;    // "%Health%"
  std::string clip;      // "%Clip%" and "%Clip1%" (the same reading, two spellings)
  std::string team;      // "%Team%"  (RED / BLU, the readout's own words)
  std::string className; // "%Class%" (the readout's own words)
};
HudPanelValues g_hudPanelValues;

// One panel block plus, when the document gave the panel a label, the text that
// answers it. `drawn` is what hudDrawnRects() counts (Rect primitives only), so
// the gate's "drawn == visible" rule is unchanged by the text.
struct HudPanelDraw {
  std::size_t drawn = 0;
  std::size_t labelled = 0;
  std::size_t glyphs = 0;
  std::size_t truncated = 0;
  std::size_t unresolved = 0;    // %Tokens% this build had no value for
  std::size_t unknownPanels = 0; // rect.panel out of range: never expected, counted
};

std::string hudPanelExpandLabel(const std::string& labelText, std::size_t& unresolved) {
  std::string out;
  out.reserve(labelText.size());
  for (std::size_t index = 0; index < labelText.size();) {
    if (labelText[index] != '%') { out.push_back(labelText[index++]); continue; }
    const std::size_t close = labelText.find('%', index + 1);
    if (close == std::string::npos) { out.append(labelText.substr(index)); break; }
    const std::string token = labelText.substr(index + 1, close - index - 1);
    const std::string* value = nullptr;
    if (token == "Health") value = &g_hudPanelValues.health;
    else if (token == "Clip" || token == "Clip1") value = &g_hudPanelValues.clip;
    else if (token == "Team") value = &g_hudPanelValues.team;
    else if (token == "Class") value = &g_hudPanelValues.className;
    if (value && !value->empty()) out.append(*value);
    else { ++unresolved; out.append(labelText, index, close - index + 1); }
    index = close + 1;
  }
  return out;
}

HudPanelDraw hudPanelPrimitives(std::vector<tf2::native::Renderer::HudPrimitive>& out) {
  // Colours are per-panel and fixed: the colour is what lets a reviewer name a
  // block from a screenshot, and a stable palette makes two runs comparable.
  static const float kPalette[][4] = {
    {0.16f, 0.35f, 0.55f, 0.72f},
    {0.20f, 0.50f, 0.28f, 0.72f},
    {0.55f, 0.35f, 0.14f, 0.72f},
    {0.45f, 0.20f, 0.45f, 0.72f},
  };
  HudPanelDraw draw;
  const auto& panels = g_hud.layout().panels;
  std::size_t index = 0;
  for (const auto& rect : g_hud.rects()) {
    // Hidden panels keep their geometry but are not drawn; the index is advanced
    // anyway so a panel's colour depends on the document, not on which of its
    // siblings happen to be hidden in this frame.
    if (!rect.valid || !rect.visible) { ++index; continue; }
    tf2::native::Renderer::HudPrimitive block;
    block.kind = tf2::native::Renderer::HudPrimitiveKind::Rect;
    block.x = static_cast<float>(rect.x);
    block.y = static_cast<float>(rect.y);
    block.w = static_cast<float>(rect.w);
    block.h = static_cast<float>(rect.h);
    const float* colour = kPalette[index % 4u];
    for (int channel = 0; channel < 4; ++channel) block.colour[channel] = colour[channel];
    // filled=false keeps the bordered-block look every earlier reading was taken
    // against; the text below is what the block was always missing.
    block.filled = false;
    out.push_back(block);
    ++draw.drawn;
    ++index;
    if (rect.panel >= panels.size()) { ++draw.unknownPanels; continue; }
    const tf2::native::HudPanel& panel = panels[rect.panel];
    std::string label = hudPanelExpandLabel(panel.labelText, draw.unresolved);
    if (label.empty()) continue;
    // The renderer clips glyphs to the CLIENT, not to the primitive, so a label
    // wider than its panel would paint outside the rectangle the layout owns --
    // and outside the union rectangle a capture gate compares pixel for pixel.
    // Scale down first, then shorten, so a long value stays inside its own block.
    float scale = rect.h >= 24 ? 2.0f : 1.0f;
    if (scale > 1.0f && static_cast<int>(label.size()) * 16 + 8 > rect.w) scale = 1.0f;
    const std::size_t cell = static_cast<std::size_t>(8.0f * scale);
    const std::size_t room = rect.w > 8 ? (static_cast<std::size_t>(rect.w) - 8) / cell : 0;
    if (label.size() > room) { label.resize(room); ++draw.truncated; }
    if (label.empty()) continue;
    tf2::native::Renderer::HudPrimitive text;
    text.kind = tf2::native::Renderer::HudPrimitiveKind::Text;
    text.w = static_cast<float>(label.size() * cell);
    text.h = static_cast<float>(cell);
    text.scale = scale;
    text.colour[0] = 1.0f;
    text.colour[1] = 1.0f;
    text.colour[2] = 1.0f;
    text.colour[3] = 1.0f;
    // "center" is the one alignment the documents this build has been tested
    // against use (the fixture's HealthValue is a CExLabel with centre text);
    // anything else keeps the left margin rather than guessing.
    int x = rect.x + 4;
    if (panel.textAlignment == "center") {
      x = rect.x + (rect.w - static_cast<int>(text.w)) / 2;
    }
    int y = rect.y + (rect.h - static_cast<int>(cell)) / 2;
    if (x < rect.x) x = rect.x;
    if (y < rect.y) y = rect.y;
    text.x = static_cast<float>(x);
    text.y = static_cast<float>(y);
    text.text = label;
    out.push_back(text);
    ++draw.labelled;
    draw.glyphs += label.size();
  }
  return draw;
}

// Pushes the current layout at the renderer for the window's current client size.
void hudApplyRects(HWND window) {
  if (!g_renderer) return;
  if (g_hudTextTest) { hudApplyTextTest(); return; }
  if (g_hudFontTest) { hudApplyFontTest(); return; }
  if (tf2::native::main_internal::uiShellFullscreenActive()
      && !tf2::native::main_internal::uiShellFullscreenHudVisible()) {
    g_hudCrosshairNeedsPush = false;
    g_renderer->setHudPrimitives({});
    g_renderer->setHudEnabled(false);
    return;
  }
  RECT client{};
  if (!window || !GetClientRect(window, &client)) { client.right = 1280; client.bottom = 720; }
  const float dpiScale = window ? static_cast<float>(GetDpiForWindow(window)) / 96.0f : 1.0f;
  g_hud.layoutFor(client.right, client.bottom, dpiScale);
  std::vector<tf2::native::Renderer::HudPrimitive> primitives;
  const HudPanelDraw panels = hudPanelPrimitives(primitives);
  // A panel's label is a reading like any other: report how many blocks carry
  // text, how many codepoints that is, and how many tokens this build could not
  // answer -- and print it when the composition CHANGES, not once per frame,
  // because the capture path calls this every frame.
  static std::string lastPanelKey;
  {
    std::string key = std::to_string(panels.drawn) + "|" + std::to_string(panels.labelled)
      + "|" + std::to_string(panels.glyphs) + "|" + std::to_string(panels.truncated)
      + "|" + std::to_string(panels.unresolved) + "|" + std::to_string(panels.unknownPanels);
    if (key != lastPanelKey) {
      lastPanelKey = key;
      traceFmt("hud: panels drawn=%zu labelled=%zu glyphs=%zu truncated=%zu unresolved=%zu unknown=%zu",
        panels.drawn, panels.labelled, panels.glyphs, panels.truncated,
        panels.unresolved, panels.unknownPanels);
    }
  }
  const bool importedActive = g_hud.settings().enabled && panels.drawn > 0;
  if (g_hudLiveActive) {
    // setHudPrimitives() replaces the whole primitive list, so publishing the
    // layout alone would delete the readout: the panels go underneath, the
    // readout's text on top.
    std::vector<tf2::native::Renderer::HudPrimitive> merged = std::move(primitives);
    // Rebuild the three text lines for the CURRENT client width before appending
    // the panel shapes. setHudPrimitives replaces the list, so without this a
    // resize would leave the centred header at its old x until the next reading.
    const HudLiveLayout layout = hudLiveLayoutFor(window, g_hudLiveLastLines);
    for (int lineIndex = 0; lineIndex < 3; ++lineIndex) {
      if (tf2::native::main_internal::uiShellFullscreenActive()
          || g_hudLiveLastLines[lineIndex].empty()) continue;
      tf2::native::Renderer::HudPrimitive primitive;
      primitive.kind = tf2::native::Renderer::HudPrimitiveKind::Text;
      primitive.x = static_cast<float>(layout.lineX[lineIndex]);
      primitive.y = 24.0f + 22.0f * static_cast<float>(lineIndex);
      primitive.w = static_cast<float>(layout.lineW[lineIndex]);
      primitive.h = 16.0f;
      primitive.scale = 2.0f;
      primitive.colour[0] = 1.0f;
      primitive.colour[1] = 1.0f;
      primitive.colour[2] = 1.0f;
      primitive.colour[3] = 1.0f;
      if (lineIndex == 2 && layout.nameUsesUiFont) {
        primitive.font = tf2::native::HudTextFont::UiSemiBold;
        primitive.pixelSize = primitive.h;
      }
      primitive.text = g_hudLiveLastLines[lineIndex];
      merged.push_back(primitive);
    }
    merged.insert(merged.end(), g_hudLiveExtraPrimitives.begin(),
      g_hudLiveExtraPrimitives.end());
    hudAppendCrosshair(window, merged);
    // §17.3: recompose the crosshair readout at the new client width. The text is
    // cached rather than the primitive because the string, not the old rect, is
    // the durable record of what the run is publishing.
    if (!g_hudVitalsLastText.empty()) {
      HudVitalsRect vitalsRect;
      hudVitalsRectFor(window, g_hudVitalsLastText, vitalsRect);
      hudAppendVitalsReadout(g_hudVitalsLastText, vitalsRect, merged);
    }
    g_renderer->setHudPrimitives(merged);
  } else if (g_hudCrosshairActive) {
    std::vector<tf2::native::Renderer::HudPrimitive> merged;
    if (importedActive) {
      merged = std::move(primitives);
    }
    hudAppendCrosshair(window, merged);
    g_renderer->setHudPrimitives(merged);
  } else {
    g_hudCrosshairNeedsPush = false;
    g_renderer->setHudPrimitives(primitives);
  }
  // The pass draws only when there is something to draw: the user enabled the
  // imported layout AND the document produced rectangles, or the live readout has
  // primitives in the renderer, or the first-person crosshair is active.
  g_renderer->setHudEnabled(importedActive || g_hudLiveActive || g_hudCrosshairActive);
}

void hudUpdateStatus(HWND window) {
  if (!g_uiHudStatus) return;
  const auto& settings = g_hud.settings();
  std::wstring text = L"HUD: none";
  if (g_hud.imported()) {
    text = L"HUD: " + std::wstring(g_hud.layout().documentName.begin(), g_hud.layout().documentName.end())
      + L" | panels=" + std::to_wstring(g_hud.visiblePanels())
      + L" | scale=" + std::to_wstring(settings.scalePercent) + L"%"
      + (settings.enabled ? L" | on" : L" | off");
    if (g_hud.layout().refusedPanels != 0 || g_hud.invalidPanels() != 0) {
      text += L" | refused=" + std::to_wstring(g_hud.layout().refusedPanels + g_hud.invalidPanels());
    }
  } else if (g_hud.lastRefusal() != tf2::native::HudRefusal::None) {
    const char* reason = tf2::native::hudRefusalName(g_hud.lastRefusal());
    text = L"HUD refused: " + std::wstring(reason, reason + std::strlen(reason));
  }
  SetWindowTextW(g_uiHudStatus, text.c_str());
  if (g_uiHudPreview) {
    SendMessageW(g_uiHudPreview, BM_SETCHECK, settings.preview ? BST_CHECKED : BST_UNCHECKED, 0);
  }
  if (g_uiHudScale) SendMessageW(g_uiHudScale, TBM_SETPOS, TRUE, settings.scalePercent);
  if (window) InvalidateRect(window, nullptr, FALSE);
}

void hudImportInteractive(HWND window) {
  std::filesystem::path folder;
  if (!chooseHudFolder(window, folder)) {
    traceFmt("hud: import action=cancelled");
    return;
  }
  std::string detail;
  const std::string layout = discoverHudLayout(folder, detail);
  traceFmt("hud: import root=%s discover=%s", folder.u8string().c_str(), detail.c_str());
  if (layout.empty()) {
    // Nothing to import: report the discovery result as the refusal rather than
    // silently doing nothing, because "I clicked Import and nothing happened" is
    // the failure mode this whole feature exists to avoid.
    const bool ambiguous = detail.compare(0, 10, "ambiguous:") == 0;
    traceFmt("hud: import refused reason=%s", ambiguous ? "ambiguous-document" : "missing");
    if (g_uiHudStatus) {
      g_hud.noteDiscoveryRefusal(ambiguous ? "ambiguous-document" : "missing");
      SetWindowTextW(g_uiHudStatus, ambiguous
        ? L"HUD refused: several documents; pick a folder with one"
        : L"HUD refused: no .res document in that folder");
    }
    return;
  }
  RECT client{};
  GetClientRect(window, &client);
  const float dpiScale = static_cast<float>(GetDpiForWindow(window)) / 96.0f;
  tf2::native::HudImportRequest request;
  request.root = folder;
  request.layout = layout;
  const auto result = g_hud.import(request, client.right, client.bottom, dpiScale);
  traceFmt("hud: import result=%s document=%s", tf2::native::hudApplyResultName(result),
    layout.c_str());
  if (result == tf2::native::HudApplyResult::Applied) {
    hudApplyRects(window);
  }
  hudUpdateStatus(window);
  hudPublishTrace(window);
}

void hudTogglePreview(HWND window) {
  const bool checked = g_uiHudPreview
    && SendMessageW(g_uiHudPreview, BM_GETCHECK, 0, 0) == BST_CHECKED;
  // The checkbox is the feature switch, not a second "enabled": it drives
  // hud.enabled, which is the one key the contract gives this feature.
  g_hud.setEnabled(checked);
  g_hud.setPreview(checked);
  traceFmt("hud: toggle enabled=%d", checked ? 1 : 0);
  hudApplyRects(window);
  hudUpdateStatus(window);
  hudPublishTrace(window);
}

void hudResetToDefault(HWND window) {
  const auto result = g_hud.resetToDefault();
  traceFmt("hud: reset result=%s", tf2::native::hudApplyResultName(result));
  // The renderer is told there is nothing to draw BEFORE the status line is
  // updated, so a reset cannot leave a frame with a stale HUD on it.
  if (g_renderer) {
    g_renderer->setHudRects({});
    g_renderer->setHudEnabled(false);
  }
  hudUpdateStatus(window);
  hudPublishTrace(window);
}

// ------------------------------------------------------------- T97: live readout
//
// WHY THIS EXISTS. Every number the product drew before this was a probe: the
// --hud-text-test list is constants, and the panels come from a .res document a
// user has to import by hand. A player who just launches the demo sees a picture
// and no readings at all. This is the frame-loop half of the answer: it turns the
// state main.cpp already computes into three lines of text and hands them to the
// renderer as HUD primitives.
//
// EVERY VALUE IS READ, NONE IS CHOSEN. The clock comes from the CTeamRoundTimer
// entity when the demo carries one and from the transport (tick / tickRate) when
// it does not, and the source is published so "8:42" is never ambiguous. The
// score comes from the two CTeam entities (classId 125 on this build; the class is
// matched by schema NAME, not by that number, because a hard-coded id is exactly
// the sort of accidental constant this project keeps having to retire). The
// target's health/class/team come from readPlaybackHud, which is the same reader
// the rest of the product uses.
//
// WHAT IS NOT KNOWN IS SAID OUT LOUD. The player name now comes from the demo's
// own userinfo string table (T100: one verbatim player_info_t per client slot,
// slot -> entity index == slot + 1, gated by userinfo-check.sh), so the third
// line carries the server's name for the entity the camera is watching -- at the
// tick being played, not at the tick the demo was decoded to. When that table has
// no observation for the slot at or before that tick (or the camera is not on a
// player, or no userinfo arrived at all) the line carries "NAME ?" and the trace
// carries name=unavailable with nameReason=no-userinfo-slot | no-userinfo-tick |
// no-userinfo-empty | no-tick, plus a counter. A placeholder that looked like a
// name would be worse than the question mark; so would a name from a later tick.
namespace {

constexpr float kHudLiveX = 24.0f;
constexpr float kHudLiveY = 24.0f;
constexpr float kHudLiveLineHeight = 22.0f;
constexpr float kHudLiveScale = 2.0f;
constexpr float kHudLiveCell = 8.0f * kHudLiveScale;

// T120 §17.3: the health/ammo sentence, composed ONCE for both sites that show
// it -- the fullscreen overlay above the killfeed (:2678-2700) and the windowed
// readout under the crosshair. Wording, order and the three-space separator live
// here and nowhere else; the only thing a caller chooses is the token that
// spells a value the demo never carried: '-' on the fullscreen overlay, which
// has always spelled it that way, '?' on the crosshair readout, where the task
// asks for a self-explaining placeholder.
//
// Both halves are always present, including the AMMO half when neither the clip
// nor the reserve was read: a line that silently changes shape between ticks is
// harder to read at a glance than "AMMO ? / ?".
std::string hudVitalsLine(const tf2::native::PlaybackHudState& target, char unknown) {
  const std::string missing(1, unknown);
  std::string text = "HP ";
  text += target.healthKnown ? std::to_string(target.health) : missing;
  text += "   AMMO ";
  text += target.clipKnown ? std::to_string(target.clip) : missing;
  text += " / ";
  text += target.reserveAmmoKnown ? std::to_string(target.reserveAmmo) : missing;
  return text;
}

// The readout's box is derived from the crosshair's own measured geometry
// (crosshair_overlay.cpp:112-140, the same pure function its fills are drawn
// from) rather than from a screen fraction: centred on the crosshair centre,
// starting half a text cell below the bottom of its box, one cell tall. At the
// gate's 1264x681 client that is centreX 632, box (615,327,35,28), so the line
// lands at y=363. Width is one 16px cell per character, the same pitch the
// three-line readout uses, so the gate can predict it from the published text.
void hudVitalsRectFor(HWND window, const std::string& text, HudVitalsRect& rect) {
  int vpX = 0;
  int vpY = 0;
  int clientW = 1280;
  int clientH = 720;
  hudCrosshairBounds(window, vpX, vpY, clientW, clientH);
  const tf2::native::CrosshairMetrics metrics =
    tf2::native::computeCrosshairMetrics(clientW, clientH);
  rect.w = static_cast<int>(text.size()) * static_cast<int>(kHudLiveCell);
  rect.h = static_cast<int>(kHudLiveCell);
  rect.x = vpX + metrics.centerX - rect.w / 2;
  rect.y = vpY + metrics.boxY + metrics.boxH + static_cast<int>(kHudLiveCell) / 2;
}

// Appends the readout as one white text primitive. It rides the same primitive
// list as the crosshair (both hudApplyRects and the publish path call this right
// after hudAppendCrosshair), so it inherits the crosshair's visibility rules and
// survives a resize: hudApplyRects recomposes it from g_hudVitalsLastText.
void hudAppendVitalsReadout(const std::string& text, const HudVitalsRect& rect,
    std::vector<tf2::native::Renderer::HudPrimitive>& out) {
  tf2::native::Renderer::HudPrimitive primitive;
  primitive.kind = tf2::native::Renderer::HudPrimitiveKind::Text;
  primitive.x = static_cast<float>(rect.x);
  primitive.y = static_cast<float>(rect.y);
  primitive.w = static_cast<float>(rect.w);
  primitive.h = static_cast<float>(rect.h);
  primitive.scale = kHudLiveScale;
  primitive.colour[0] = 1.0f;
  primitive.colour[1] = 1.0f;
  primitive.colour[2] = 1.0f;
  primitive.colour[3] = 1.0f;
  primitive.text = text;
  out.push_back(std::move(primitive));
}

// Lines 1-2 (time, score) are centred on the client; line 3 (name/HP) stays at
// kHudLiveX. The centring is clamped to the left margin so a window narrower than
// the text keeps the line readable instead of running off the edge. Integer
// arithmetic: the gate checks |x - (cw - chars*16)/2| <= tolerance, so truncating
// a half pixel is inside tolerance and avoids a float-vs-int mismatch.
HudLiveLayout hudLiveLayoutFor(HWND window, const std::string lines[3]) {
  HudLiveLayout layout;
  int clientW = 0;
  if (window) {
    RECT client{};
    if (GetClientRect(window, &client)) {
      clientW = static_cast<int>(client.right - client.left);
    }
  }
  for (int index = 0; index < 3; ++index) {
    layout.lineW[index] = static_cast<int>(lines[index].size()) * static_cast<int>(kHudLiveCell);
    layout.lineX[index] = static_cast<int>(kHudLiveX);
    if (index < 2 && clientW > 0) {
      int x = (clientW - layout.lineW[index]) / 2;
      if (x < static_cast<int>(kHudLiveX)) x = static_cast<int>(kHudLiveX);
      layout.lineX[index] = x;
    }
  }
  layout.headerX = std::min(layout.lineX[0], layout.lineX[1]);
  const int headerRight = std::max(layout.lineX[0] + layout.lineW[0],
    layout.lineX[1] + layout.lineW[1]);
  layout.headerW = headerRight - layout.headerX;
  layout.nameUsesUiFont = std::any_of(lines[2].begin(), lines[2].end(),
    [](unsigned char ch) { return ch >= 0x80u; });
  if (layout.nameUsesUiFont) {
    layout.lineW[2] = static_cast<int>(std::ceil(tf2::native::hudTextMeasure(
      lines[2], tf2::native::HudTextFont::UiSemiBold, kHudLiveCell)));
  }
  layout.nameX = layout.lineX[2];
  layout.nameW = layout.lineW[2];
  layout.regionX = std::min(layout.headerX, layout.nameX);
  const int regionRight = std::max(headerRight, layout.nameX + layout.nameW);
  layout.regionW = regionRight - layout.regionX;
  return layout;
}

// g_hudLiveActive is defined near the top of the file (hudApplyRects reads it).
// g_hudLiveOffReported covers both ways of being off (a switch or an evidence run):
// one process has one of them, and each is published exactly once.
bool g_hudLiveOffReported = false;
std::string g_hudLiveLastKey;
std::size_t g_hudLiveUpdates = 0;
std::size_t g_hudLiveSkips = 0;
std::size_t g_hudLiveNameMissing = 0;
std::size_t g_hudLiveTargetAbsent = 0;
std::size_t g_hudLiveScoreMissing = 0;
std::size_t g_hudLiveTimerFallback = 0;
// T126: the name is resolved for the player the RELAY is watching, and the two
// readings below say which way it went. g_hudLiveNameFallbacks counts the frames
// that had to stand the demo's view entity back in (no relay decision yet, or no
// userinfo sample for the relay's player at this tick); the four g_hudName*
// values are the last "hud: name" line's tuple, printed on change because the
// relay holds one target for thousands of ticks.
std::size_t g_hudLiveNameFallbacks = 0;
bool g_hudNameHaveReading = false;
std::int32_t g_hudNameLastEntity = -2;
std::int32_t g_hudNameLastSlot = -2;
int g_hudNameLastKnown = -1;
int g_hudNameLastFallback = -1;
// T97: the counters above are read off the PUBLISH line, and that line is only
// written when the reading changes. So a run that publishes once publishes
// skips=0 even if it called this function a thousand times: the number is a
// snapshot taken at the first publish, not a tally. The skip half of the rule
// ("an unchanged frame is not re-uploaded") therefore needs a reading written at
// the END of the run, which is what hudLiveSummaryAtExit is for -- registered
// once, on the first call, and written from std::atexit so the trace file
// (never closed by openTrace) is still open.
std::size_t g_hudLiveCalls = 0;
std::size_t g_hudLivePublished = 0;
bool g_hudLiveSummaryRegistered = false;
std::string g_hudLiveLastSource;

void hudLiveSummaryAtExit();

void hudLiveRegisterSummary() {
  if (g_hudLiveSummaryRegistered) return;
  g_hudLiveSummaryRegistered = true;
  std::atexit(&hudLiveSummaryAtExit);
}

// Written once, at process exit. Every number is a tally over the whole run, so
// "updates" and "skips" here cannot be a snapshot of one frame, and the last
// reading is repeated so a run whose text never changed still says what it showed.
void hudLiveSummaryAtExit() {
  traceFmt("hud: live summary calls=%zu updates=%zu skips=%zu published=%zu"
    " nameMissing=%zu targetAbsent=%zu scoreMissing=%zu timerFallback=%zu"
    " nameFallbackCalls=%zu"
    " lastSource=%s lastText1=\"%s\" lastText2=\"%s\" lastText3=\"%s\"",
    g_hudLiveCalls, g_hudLiveUpdates, g_hudLiveSkips, g_hudLivePublished,
    g_hudLiveNameMissing, g_hudLiveTargetAbsent, g_hudLiveScoreMissing,
    g_hudLiveTimerFallback, g_hudLiveNameFallbacks, g_hudLiveLastSource.c_str(),
    g_hudLiveLastLines[0].c_str(), g_hudLiveLastLines[1].c_str(),
    g_hudLiveLastLines[2].c_str());
}

struct HudLiveReading {
  bool roundTimerKnown = false;
  double roundTimerSeconds = 0.0;
  bool roundTimerPaused = false;
  bool redKnown = false;
  std::int32_t red = 0;
  bool bluKnown = false;
  std::int32_t blu = 0;
  std::string redTeamName;
  std::string bluTeamName;
};

struct HudLiveText {
  std::string time;
  std::string score;
  std::string target;
  std::string source;
};

// The property lookup rule is the one playback_hud.cpp already uses: an exact
// name, else a name that is the dotted tail of the stored one (a flattened
// table stores "DT_Team.m_iScore", not "m_iScore"). It is repeated here, and not
// shared, because the original lives in that file's anonymous namespace; a
// second copy of four lines is a smaller risk than exporting a helper that only
// two call sites want. The gate cross-checks the numbers this picks against the
// ones readPlaybackHud reports for the same frame, so the two rules cannot drift
// without a red assertion.
const tf2::native::EntityPropertyValue* hudLiveFind(const tf2::native::EntityState& state,
    const char* key) {
  const std::string token = key;
  const tf2::native::EntityPropertyValue* exact = nullptr;
  const tf2::native::EntityPropertyValue* dotted = nullptr;
  for (const auto& entry : state.properties) {
    if (entry.first == token) {
      exact = &entry.second;
    } else if (entry.first.size() > token.size()
        && entry.first[entry.first.size() - token.size() - 1] == '.'
        && entry.first.compare(entry.first.size() - token.size(), token.size(), token) == 0) {
      dotted = &entry.second;
    }
  }
  return exact ? exact : dotted;
}

bool hudLiveInt(const tf2::native::EntityState& state, const char* key, std::int32_t& out) {
  const tf2::native::EntityPropertyValue* value = hudLiveFind(state, key);
  if (!value || value->type != tf2::native::SendPropType::Int) return false;
  out = static_cast<std::int32_t>(value->intValue);
  return true;
}

// classId -> schema name, by id. The vector is indexed by class id on every
// corpus this product has read, but the lookup compares ids anyway: an index that
// happens to line up today is not a contract.
const std::string* hudLiveSchemaName(const tf2::native::DemoNetworkSummary& summary,
    std::int32_t classId) {
  if (classId < 0) return nullptr;
  const auto wanted = static_cast<std::uint16_t>(classId);
  for (const auto& schema : summary.serverClassSchemas) {
    if (schema.id == wanted) return &schema.name;
  }
  return nullptr;
}

const char* hudLiveClassName(std::int32_t playerClass) {
  // [S] tf_shareddefs.h:203-213 (TFClassType)
  switch (playerClass) {
    case 1: return "SCOUT";
    case 2: return "SNIPER";
    case 3: return "SOLDIER";
    case 4: return "DEMOMAN";
    case 5: return "MEDIC";
    case 6: return "HEAVY";
    case 7: return "PYRO";
    case 8: return "SPY";
    case 9: return "ENGINEER";
    default: return "?";
  }
}

const char* hudLiveTeamName(std::int32_t team) {
  if (team == 2) return "RED";
  if (team == 3) return "BLU";
  return "?";
}

// M:SS. A clock is the one number where rounding has to be decided once: 0.5s
// rounds up so a countdown never displays the second it has already left.
std::string hudLiveClock(double seconds) {
  if (!(seconds > 0.0)) seconds = 0.0;
  const long total = static_cast<long>(seconds + 0.5);
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%ld:%02ld", total / 60, total % 60);
  return buffer;
}

HudLiveReading hudLiveRead(const std::vector<tf2::native::EntityState>& states,
    const tf2::native::DemoNetworkSummary& summary, std::int32_t serverTick, double tickRate) {
  HudLiveReading reading;
  const auto clock = tf2::native::readPlaybackRoundClock(states, summary, serverTick, tickRate);
  reading.roundTimerKnown = clock.known;
  reading.roundTimerSeconds = clock.seconds;
  reading.roundTimerPaused = clock.paused;
  std::int32_t teamClass = -1;
  std::int32_t tfTeamClass = -1;
  for (const auto& schema : summary.serverClassSchemas) {
    if (schema.name == "CTeam") teamClass = schema.id;
    if (schema.name == "CTFTeam") tfTeamClass = schema.id;
  }
  for (const auto& state : states) {
    if (state.classId >= 0 && (state.classId == teamClass || state.classId == tfTeamClass)) {
      std::int32_t team = 0;
      std::int32_t score = 0;
      if (!hudLiveInt(state, "m_iTeamNum", team)) continue;
      const bool scoreKnown = hudLiveInt(state, "m_iScore", score);
      const auto* teamName = hudLiveFind(state, "m_szTeamname");
      if (team == 2) {
        reading.redKnown = scoreKnown;
        reading.red = score;
        if (teamName) reading.redTeamName = teamName->stringValue();
      } else if (team == 3) {
        reading.bluKnown = scoreKnown;
        reading.blu = score;
        if (teamName) reading.bluTeamName = teamName->stringValue();
      }
    }
  }
  return reading;
}

// T100 WIRING: the player's name is userinfo -- the demo carries it as the
// 'userinfo' string table, one verbatim player_info_t per client slot -- so the
// readout can say a name instead of a question mark. What it must never do is
// invent one: every way of having no name still ends in '?', and the trace says
// which way it was. The block comment above the readout has the long version.
struct HudLiveName {
  bool known = false;
  const char* reason = "no-userinfo-slot";
  std::int32_t tick = -1;
  std::int32_t entity = -1;
  std::int32_t slot = -1;
  std::string display;
  std::string slug;
  std::string rawHex;
};

// Keep UTF-8 names readable while removing controls and preserving the
// two-space separator used in the HUD trace. The trace also carries the raw bytes.
constexpr std::size_t kHudLiveMaxNameChars = 24;

// TF2 sends KOTH through the control-point game type with a separate flag
// (or via m_hRedKothTimer/m_hBlueKothTimer EHandles on CTFGameRulesProxy).
const char* hudGameMode(const std::vector<tf2::native::EntityState>& states,
    const tf2::native::DemoNetworkSummary& summary, const std::string& mapName) {
  for (const auto& state : states) {
    const auto* schema = hudLiveSchemaName(summary, state.classId);
    if (!schema || *schema != "CTeamTrainWatcher") continue;
    std::int32_t disabled = 0;
    if (!hudLiveInt(state, "m_bDisabled", disabled) || disabled == 0) return "Payload";
  }
  for (const auto& state : states) {
    const auto* schema = hudLiveSchemaName(summary, state.classId);
    if (!schema || *schema != "CTFGameRulesProxy") continue;
    std::int32_t koth = 0;
    if (hudLiveInt(state, "m_bPlayingKoth", koth) && koth != 0) return "KOTH";
    std::int32_t kothTimer = 0;
    const auto validHandle = [&](const char* propName) {
      if (!hudLiveInt(state, propName, kothTimer)) return false;
      const std::int32_t idx = kothTimer & 2047;
      return idx > 0 && idx != 2047 && static_cast<std::size_t>(idx) < states.size();
    };
    if (validHandle("m_hRedKothTimer") || validHandle("m_hBlueKothTimer")) return "KOTH";
    std::int32_t type = 0;
    if (!hudLiveInt(state, "m_nGameType", type)) continue;
    switch (type) {
      case 1: return "CTF";
      case 2: return "Control Points";
      case 3: return "Payload";
      case 4: return "Arena";
      case 5: return "Mann vs. Machine";
      case 6: return "Robot Destruction";
      case 7: return "PASS Time";
      case 8: return "Player Destruction";
      default: break;
    }
  }
  const std::string map = tf2::native::minimapNormalizeMapName(mapName);
  if (map.rfind("koth_", 0) == 0) return "KOTH";
  if (map.rfind("cp_", 0) == 0) return "Control Points";
  if (map.rfind("pl_", 0) == 0 || map.rfind("plr_", 0) == 0) return "Payload";
  if (map.rfind("ctf_", 0) == 0) return "CTF";
  if (map.rfind("arena_", 0) == 0) return "Arena";
  return "";
}

std::string hudShortModeBadge(std::string_view mode, std::size_t cpCount) {
  if (mode == "KOTH") return "KOTH";
  if (mode == "Payload") return "PAYLOAD";
  if (mode == "Control Points") {
    if (cpCount >= 2 && cpCount <= 8) return std::to_string(cpCount) + "CP";
    return "CP";
  }
  return std::string(mode);
}

std::vector<tf2::native::UiShellPayloadCart> hudReadPayloadCarts(
    const std::vector<tf2::native::EntityState>& states,
    const tf2::native::DemoNetworkSummary& summary,
    std::int32_t serverTick, double tickRate) {
  const auto watchers = tf2::native::readPayloadWatchers(states, summary, serverTick, tickRate);
  std::vector<tf2::native::UiShellPayloadCart> carts;
  if (watchers.empty()) return carts;
  std::vector<tf2::native::UiShellPayloadCheckpoint> checkpoints;
  for (const auto& entity : states) {
    std::int32_t count = 0;
    if (!hudLiveInt(entity, "m_iNumControlPoints", count) || count < 1 || count > 8) continue;
    for (int i = 0; i < count; ++i) {
      const std::string suffix = ".00" + std::to_string(i);
      const auto* dist = hudLiveFind(entity, ("m_flPathDistance" + suffix).c_str());
      if (!dist || dist->type != tf2::native::SendPropType::Float || !std::isfinite(dist->x)) {
        continue;
      }
      tf2::native::UiShellPayloadCheckpoint cp;
      cp.pathDistance = std::clamp(dist->x, 0.0f, 1.0f);
      hudLiveInt(entity, ("m_iOwner" + suffix).c_str(), cp.ownerTeam);
      std::int32_t blocked = 0;
      if (hudLiveInt(entity, ("m_bBlocked" + suffix).c_str(), blocked)) cp.blocked = blocked != 0;
      checkpoints.push_back(cp);
    }
    break;
  }
  for (const auto& watcher : watchers) {
    tf2::native::UiShellPayloadCart cart;
    cart.valid = watcher.valid;
    cart.team = watcher.team;
    cart.progress = watcher.progress;
    cart.speedLevel = watcher.speedLevel;
    cart.numCappers = watcher.numCappers;
    cart.recedeSeconds = watcher.recedeSeconds;
    cart.blocked = (watcher.numCappers > 0 && watcher.speedLevel == 0);
    cart.checkpoints = checkpoints;
    for (const auto& cp : checkpoints) {
      if (cp.ownerTeam != cart.team && cp.blocked) {
        cart.blocked = true;
        break;
      }
    }
    carts.push_back(std::move(cart));
  }
  return carts;
}

std::vector<tf2::native::UiShellControlPoint> hudReadControlPoints(
    const std::vector<tf2::native::EntityState>& states, const std::string& mapName,
    std::string_view mode) {
  std::vector<tf2::native::UiShellControlPoint> points;
  for (const auto& entity : states) {
    std::int32_t count = 0;
    if (!hudLiveInt(entity, "m_iNumControlPoints", count) || count < 1 || count > 8) continue;
    points.resize(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
      const std::string suffix = ".00" + std::to_string(i);
      auto& point = points[i];
      std::int32_t locked = 0;
      hudLiveInt(entity, ("m_iOwner" + suffix).c_str(), point.team);
      hudLiveInt(entity, ("m_bCPLocked" + suffix).c_str(), locked);
      point.locked = locked != 0;
      const auto* capping = hudLiveFind(entity, ("m_iCappingTeam" + suffix).c_str());
      const auto* remaining = hudLiveFind(entity, ("m_flLazyCapPerc" + suffix).c_str());
      if (capping && capping->type == tf2::native::SendPropType::Int
          && remaining && remaining->type == tf2::native::SendPropType::Float
          && remaining->lastWriteTick >= capping->lastWriteTick && std::isfinite(remaining->x)) {
        point.cappingTeam = static_cast<int>(capping->intValue);
        point.progress = std::clamp(1.0f - remaining->x, 0.0f, 1.0f);
      }
    }
    return points;
  }
  if (const auto* row = tf2::native::minimapFindMapRow(mapName)) {
    points.resize(row->pointCount);
  } else if (mode == "KOTH") {
    points.resize(1);
  } else if (mode == "Control Points") {
    const tf2::native::ParsedMapVersion parsed = tf2::native::parseMapVersion(mapName);
    for (const std::string_view base : {
        "cp_process", "cp_gullywash", "cp_snakewater", "cp_sunshine", "cp_metalworks",
        "cp_granary", "cp_granary_pro", "cp_sultry", "cp_reckoner",
        "cp_badlands", "cp_prolands", "cp_villa", "cp_steel"}) {
      if (parsed.baseName == base || parsed.canonicalFamily == base) {
        points.resize(5);
        break;
      }
    }
  }
  return points;
}

void hudLiveProjectName(const std::string& raw, HudLiveName& name) {
  std::wstring wide;
  tf2::native::utf8ToWide(raw, wide);
  std::wstring display;
  for (std::size_t i = 0; i < wide.size() && name.slug.size() < kHudLiveMaxNameChars; ++i) {
    const wchar_t ch = wide[i];
    if (ch == L' ' && !display.empty() && display.back() == L' ') continue;
    const bool control = ch < 0x20 || (ch >= 0x7f && ch <= 0x9f);
    display.push_back(control ? L'?' : ch);
    if (ch >= 0xd800 && ch <= 0xdbff && i + 1 < wide.size()) {
      display.push_back(wide[++i]);
    }
    const bool safe = (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z')
      || (ch >= L'0' && ch <= L'9') || ch == L'.' || ch == L'_' || ch == L'-';
    name.slug.push_back(safe ? static_cast<char>(ch) : '_');
  }
  if (!display.empty() && display.back() == L' ') {
    display.pop_back();
    name.slug.pop_back();
  }
  tf2::native::wideToUtf8(display, name.display);
  if (name.slug.empty()) name.slug = "unnamed";
  char hex[3];
  for (const char ch : raw) {
    std::snprintf(hex, sizeof(hex), "%02x", static_cast<unsigned>(static_cast<unsigned char>(ch)));
    name.rawHex += hex;
  }
}

// entity -> slot -> (slot, tick) -> name. No userid anywhere: the demo's own
// table is keyed by client slot, DemoUserInfoEntry::entityIndex is the decoder's
// derivation of the entity that slot drives (slot + 1 -- an engine convention the
// demo cannot confirm, since userid is a different namespace), and
// findUserInfoAtTick is a pure function of (summary, tick) so a seek backwards
// returns the name the tick really had. Recomputing the slot as entity - 1 here
// would be a second copy of an assumption; reading the decoder's field is not.
HudLiveName hudLiveResolveName(const tf2::native::DemoNetworkSummary& summary,
    std::int32_t viewEntity, std::int32_t playbackTick) {
  HudLiveName name;
  name.entity = viewEntity;
  if (viewEntity < 1) return name;
  if (summary.firstDataEntryTick < 0) {
    name.reason = "no-tick";
    return name;
  }
  const tf2::native::DemoUserInfoEntry* slot = nullptr;
  for (const auto& entry : summary.userInfos) {
    if (entry.entityIndex == static_cast<std::uint32_t>(viewEntity)) {
      slot = &entry;
      break;
    }
  }
  if (slot == nullptr) return name;
  name.slot = static_cast<std::int32_t>(slot->entryIndex);
  // The samples are stamped with the *server* tick that was in force when their
  // packet was decoded (svc_NetTick), not with the demo's entry tick: on the nine
  // demos T100 measured, entry ticks run 1..N while a slot's first observation
  // lands at server tick 16349/25595/35176, and this gate's own demo puts its
  // first observation at 10319 (D73 window step 2)
  // (evidence/t100-userinfo/MEASURED.md:137-142). Asking in firstDataEntryTick +
  // playback tick answers '?' for the first net_minus_entry ticks of every demo
  // -- about 10318 of snakewater's 64352 -- and then goes stale. packetServerTicks
  // is already indexed by playback tick (demo_header.h:609-621) and main.cpp:
  // 9788-9805 resolves the scene tick through the same table and the same ladder.
  if (playbackTick < 0
      || static_cast<std::size_t>(playbackTick) >= summary.packetServerTicks.size()) {
    name.reason = "no-tick";  // no data packet at this playback tick
    return name;
  }
  if (summary.packetServerTickKnown[playbackTick] == 0) {
    name.reason = "no-tick";  // before the first recorded packet: not inferred
    return name;
  }
  name.tick = summary.packetServerTicks[playbackTick];
  tf2::native::DemoUserInfoEntry resolved;
  if (!tf2::native::findUserInfoAtTick(summary, name.tick, slot->entryIndex, resolved)) {
    name.reason = "no-userinfo-tick";
    return name;
  }
  if (resolved.name.empty()) {
    name.reason = "no-userinfo-empty";
    return name;
  }
  name.known = true;
  name.reason = "ok";
  hudLiveProjectName(resolved.name, name);
  return name;
}

HudLiveText hudLiveCompose(const tf2::native::main_internal::PlaybackState& playback,
    const tf2::native::PlaybackHudState& target, const HudLiveReading& reading,
    const HudLiveName& name) {
  HudLiveText text;
  if (reading.roundTimerKnown) {
    text.source = "round-timer";
    text.time = "TIME ";
    text.time += hudLiveClock(reading.roundTimerSeconds);
    if (reading.roundTimerPaused) text.time += " PAUSED";
  } else if (playback.tickRate > 0.0 && playback.endTick > 0) {
    // The transport fallback is the same arithmetic the title bar uses. It is
    // labelled "playback-clock" in the trace precisely because it is NOT the
    // round clock: it counts the recording down, not the round.
    text.source = "playback-clock";
    text.time = "TIME ";
    text.time += hudLiveClock((static_cast<double>(playback.endTick - playback.tick))
      / playback.tickRate);
    if (playback.paused) text.time += " PAUSED";
  } else {
    text.source = "none";
    text.time = "TIME ?";
  }
  text.score = "RED ";
  text.score += reading.redKnown ? std::to_string(reading.red) : "?";
  text.score += "  BLU ";
  text.score += reading.bluKnown ? std::to_string(reading.blu) : "?";
  // The name is the one field on this line that is text, so it is the one field
  // that can be wrong in a way no counter notices: it is either the demo's name
  // for this slot at this tick or a question mark, never a placeholder.
  text.target = "NAME ";
  text.target += name.known ? name.display.c_str() : "?";
  text.target += "  HP ";
  text.target += target.healthKnown ? std::to_string(target.health) : "?";
  text.target += "  ";
  text.target += target.classKnown ? hudLiveClassName(target.playerClass) : "?";
  text.target += "  ";
  text.target += target.teamKnown ? hudLiveTeamName(target.team) : "?";
  return text;
}

// ---------------------------------------------------------------------------
// E9 (2026-11-13): the minimap panel -- what it draws, and why it draws it there.
//
// WHAT A PANEL IS. One measured world rectangle (the map's own bounds) projected
// equal-aspect into a 160-pixel square, plus the control points measured on that
// map, the viewer's position, and a three-dot arrow along the camera yaw. No bitmap
// is involved: none of the seven supported maps ships a radar overview (T135
// MINIMAP-DATA-REPORT.md section 4 looked in the pakfile, the VPKs and the loose
// files), so a map here is geometry and points, not an image.
//
// WHY THE TABLE IS COMPILED IN. Bounds and control points are the map's design, not
// a row the BSP exposes -- BspMap carries no entity list -- so at load time there is
// nothing to read a control point's origin from. minimapFindMapRow() is the lookup;
// a map that is not in the table draws NOTHING and publishes the reason, because an
// unknown map rendered as an empty panel is a canvas nobody can tell from a map with
// no objectives (the T65 failure).
//
// WHY THESE COLOURS ARE OPAQUE. The gate compares a --hud-minimap frame against a
// frame without the switch, then reads the rings' own colours back out of the
// bitmap; a blend of two primitives would make both readings ambiguous.
// ---------------------------------------------------------------------------
namespace {

constexpr float kMinimapRadius = 4.0f;       // control-point ring, in pixels
constexpr float kMinimapViewerHalf = 1.5f;   // the viewer dot is 3x3 pixels
constexpr float kMinimapArrowStart = 4.0f;   // first arrow dot, from the centre
constexpr float kMinimapArrowStep = 1.0f;
constexpr int kMinimapArrowDots = 3;
constexpr float kMinimapArrowHalf = 1.0f;    // each arrow dot is 2x2 pixels
constexpr float kMinimapBorderWidth = 2.0f;
constexpr float kMinimapBackgroundColour[4] = {0.05f, 0.06f, 0.08f, 1.0f};
constexpr float kMinimapBorderColour[4] = {0.62f, 0.64f, 0.66f, 1.0f};
// The three team colours live in timeline_hud.h as kTeamRedColour / kTeamBluColour /
// kTeamNeutralColour: the minimap rings and the timeline's kill marks are in the same
// frame, and a gate reads both, so there is one definition rather than two that agree
// until someone edits one.
constexpr float kMinimapViewerColour[4] = {0.10f, 1.00f, 0.30f, 1.0f};
// The basemap is a line, not a surface: it sits between the background and the
// border in brightness so the objective rings still win the contrast, and it is
// NOT team-coloured. A filled silhouette was the alternative and it was rejected
// in N14 7.2 -- on a multi-storey map a fill reads as one floor.
constexpr float kMinimapFloorColour[4] = {0.30f, 0.34f, 0.38f, 1.0f};
// A merged rectangle costs one primitive. The list is bounded rather than trusted:
// N14 7.2 measured 235-570 rectangles across the seven tabulated maps, so a list
// that blows past this bound is a build bug and not a map, and it is reported
// instead of uploaded.
constexpr std::size_t kMinimapLineworkMaxRects = 4000;

void minimapPushRect(std::vector<tf2::native::Renderer::HudPrimitive>& into, float x,
    float y, float w, float h, const float colour[4]) {
  tf2::native::Renderer::HudPrimitive primitive;
  primitive.kind = tf2::native::Renderer::HudPrimitiveKind::Rect;
  primitive.x = x;
  primitive.y = y;
  primitive.w = w;
  primitive.h = h;
  primitive.filled = true;
  for (int channel = 0; channel < 4; ++channel) primitive.colour[channel] = colour[channel];
  into.push_back(primitive);
}

// A circle primitive is its BOUNDING BOX: the HUD shader discards outside half the
// box (native_renderer_shaders.cpp, kind 3), so w == h == 2r, the centre is the box
// centre, and the rim is hard -- there is no antialiasing to average the colour the
// gate samples.
void minimapPushCircle(std::vector<tf2::native::Renderer::HudPrimitive>& into, float x,
    float y, float diameter, const float colour[4]) {
  tf2::native::Renderer::HudPrimitive primitive;
  primitive.kind = tf2::native::Renderer::HudPrimitiveKind::Circle;
  primitive.x = x;
  primitive.y = y;
  primitive.w = diameter;
  primitive.h = diameter;
  for (int channel = 0; channel < 4; ++channel) primitive.colour[channel] = colour[channel];
  into.push_back(primitive);
}

const float* minimapTeamColour(int team) {
  if (team == 2) return tf2::native::kTeamRedColour;
  if (team == 3) return tf2::native::kTeamBluColour;
  return tf2::native::kTeamNeutralColour;
}

// Whether a point's ring fits inside the panel with its radius to spare. The HUD
// pass scissors to the union of the primitives it was handed, not to this panel, so a
// shape that hung over the edge would paint on top of the world outside the panel --
// and the gate's "nothing outside the panel changed" half would then be red for a
// reason that had nothing to do with projection.
bool minimapPointFits(const tf2::native::MinimapPoint& pixel,
    const tf2::native::HudPanelRect& panel, float halfExtent) {
  // E10/U3b (2026-11-16): the spare is measured on the panel's own width and its
  // own height. One number for both axes is only right while the panel is square;
  // a narrow client clamps the width and keeps the height, and this cull then
  // dropped markers that were still inside the panel.
  return pixel.inside
    && tf2::native::hudPanelPointInside(panel, pixel.px, pixel.py, halfExtent);
}

struct HudMinimapDraw {
  bool active = false;      // a frame was pushed: the switch is on for this run
  bool ready = false;       // a tabulated map, this frame's pose, and a placed panel
  const char* reason = "no-frame";
  const tf2::native::MinimapMapRow* row = nullptr;
  tf2::native::MinimapBounds bounds;
  tf2::native::MinimapProjection projection;
  tf2::native::HudPanelRect rect;
  float angle = 0.0f;
  float viewerPx = 0.0f;
  float viewerPy = 0.0f;
  bool viewerInside = false;
  int arrowDots = 0;
  std::size_t pointsDrawn = 0;
  // N14/U3a: the basemap. The rectangle list is the built result for this panel
  // size and this geometry revision; the counters beside it describe what it was
  // built from, because "no basemap" and "a basemap with nothing in it" are
  // different readings and the trace has to be able to say which one happened.
  bool lineworkReady = false;
  const char* lineworkReason = "no-geometry";
  std::size_t floorTriangles = 0;   // triangles handed over by main.cpp
  std::size_t floorFaces = 0;       // distinct surfaces among them
  std::size_t floorKept = 0;        // triangles whose face cleared the thresholds
  std::size_t floorFacesKept = 0;   // distinct faces that cleared them
  std::size_t floorBands = 0;
  std::size_t lineworkRuns = 0;
  std::size_t lineworkRects = 0;
  // The number of those rectangles this publish actually PUSHED into primitives.
  // lineworkRects is what the builder built; this is what the panel handed over.
  // They differ when the budget refused the plan (reason=rect-budget), and the trace
  // has to be able to say which of the two happened.
  std::size_t floorRectsPushed = 0;
  std::string signature;
  std::vector<tf2::native::Renderer::HudPrimitive> primitives;
};

// The panel rectangle comes from the same rule the hud_panel self-test pins --
// top-right, 160x160, 4 pixels inside the 8-pixel inset -- and is not arithmetic
// repeated here: the gate recomputes the expected rectangle from the client size on
// its own and compares it with the published one, so a drifted panel is caught by two
// independent computations instead of being agreed with by one.
tf2::native::HudPanelRect hudMinimapPanelRect(HWND window) {
  RECT client{};
  if (!window || !GetClientRect(window, &client)) {
    client.right = 1280;
    client.bottom = 720;
  }
  std::vector<tf2::native::HudPanelSpec> specs;
  specs.push_back(tf2::native::hudMinimapPanelSpec());
  const tf2::native::HudPanelLayout layout = tf2::native::hudLayoutPanels(specs,
    static_cast<int>(client.right), static_cast<int>(client.bottom),
    tf2::native::kHudPanelSafeInset);
  if (tf2::native::main_internal::uiShellFullscreenActive()) {
    const auto bar = tf2::native::layoutUiShellFullscreenBar(client.right, client.bottom);
    const int bottom = bar.barY - 24;
    const int side = (std::min)(160, (std::max)(0, bottom - 12));
    return {"minimap", 12, bottom - side, side, side, bar.valid && side > 0};
  }
  if (layout.panels.empty()) return tf2::native::HudPanelRect{};
  tf2::native::HudPanelRect rect = layout.panels.front();
  // 2026-11-22: --hud-minimap-avoid-status. The native UI's status line is laid
  // out by planUiLayout at y = 12 dip, 28 dip tall, across the window -- the same
  // band the panel starts in (docs/N15-DPI-LAYOUT-2026-11-15.md section 2.1). The
  // status rectangle is taken from that planner rather than restated here, so the
  // two cannot drift. Off by default: this block is skipped and the rectangle is
  // exactly the one the layout rule produced.
  if (rect.placed && tf2::native::minimapHudAvoidStatus()) {
    const float dpiScale = window ? static_cast<float>(GetDpiForWindow(window)) / 96.0f : 1.0f;
    const UiLayoutPlan ui = planUiLayout(static_cast<int>(client.right),
      static_cast<int>(client.bottom), dpiScale > 0.0f ? dpiScale : 1.0f);
    const UiRect& status = ui.rects[static_cast<std::size_t>(UiControlId::Status)];
    const bool overlaps = status.w > 0 && status.h > 0
      && rect.x < status.x + status.w && status.x < rect.x + rect.w
      && rect.y < status.y + status.h && status.y < rect.y + rect.h;
    if (overlaps) {
      const int top = status.y + status.h + static_cast<int>(tf2::native::kHudMinimapPanelMargin);
      const int bottomLimit = static_cast<int>(client.bottom) - tf2::native::kHudPanelSafeInset;
      int height = rect.h;
      if (top + height > bottomLimit) height = bottomLimit - top;
      // A panel squeezed below a usable size keeps its original place: an overlap
      // is a cosmetic defect, a 10-pixel map is not a map.
      if (height >= 48) {
        rect.y = top;
        rect.h = height;
      }
    }
  }
  return rect;
}

// N14/U3a: the basemap, built once per (geometry revision, panel size).
//
// The build is a scanline fill of every floor triangle plus one pass per storey
// band, and none of its inputs change between frames, so paying it per frame would
// be paying it sixty times a second for the same picture. The cache key is the
// geometry REVISION and not a bool: a process that loads a second demo pushes a
// second geometry, and a bool would keep drawing the first map's floors on the
// second map.
namespace {
struct MinimapLineworkCache {
  std::size_t revision = 0;
  int width = 0;
  int height = 0;
  bool built = false;
  tf2::native::MinimapLinework linework;
};
MinimapLineworkCache g_minimapLineworkCache;
}  // namespace

const tf2::native::MinimapLinework& hudMinimapLineworkFor(
    const tf2::native::MinimapProjection& projection, int width, int height) {
  const std::size_t revision = tf2::native::minimapHudFloorGeometryRevision();
  MinimapLineworkCache& cache = g_minimapLineworkCache;
  if (cache.built && cache.revision == revision && cache.width == width
      && cache.height == height) {
    return cache.linework;
  }
  cache.linework = tf2::native::minimapBuildLinework(
    tf2::native::minimapHudFloorGeometryRef(), projection, width, height);
  cache.revision = revision;
  cache.width = width;
  cache.height = height;
  cache.built = true;
  return cache.linework;
}

// 2026-11-22: the stand-in row for an untabulated map under
// --hud-minimap-bounds bsp. Rebuilt only when the geometry revision or the map
// changes; the trace line is printed once per rebuild so a run says where its
// rectangle came from. The row's map pointer refers to the cache's own string.
struct MinimapDerivedRowCache {
  bool built = false;
  bool valid = false;
  std::size_t revision = 0;
  std::string map;
  tf2::native::MinimapMapRow row;
};
MinimapDerivedRowCache g_minimapDerivedRow;

const tf2::native::MinimapMapRow* hudMinimapDerivedRow(const std::string& mapName) {
  const std::size_t revision = tf2::native::minimapHudFloorGeometryRevision();
  MinimapDerivedRowCache& cache = g_minimapDerivedRow;
  const std::string name = tf2::native::minimapNormalizeMapName(mapName);
  if (revision == 0) {
    tf2::native::BasemapBounds fallbackBounds;
    if (!tf2::native::basemapGetBspFallbackBounds(mapName, fallbackBounds)) return nullptr;
    cache.built = true;
    cache.revision = 0;
    cache.map = name;
    cache.valid = fallbackBounds.valid;
    cache.row = tf2::native::MinimapMapRow{};
    cache.row.map = cache.map.c_str();
    cache.row.minX = static_cast<float>(fallbackBounds.minX);
    cache.row.minY = static_cast<float>(fallbackBounds.minY);
    cache.row.maxX = static_cast<float>(fallbackBounds.maxX);
    cache.row.maxY = static_cast<float>(fallbackBounds.maxY);
    return cache.valid ? &cache.row : nullptr;
  }
  if (!cache.built || cache.revision != revision || cache.map != name) {
    const tf2::native::MinimapDerivedBounds derived =
      tf2::native::minimapBoundsFromFloor(tf2::native::minimapHudFloorGeometryRef());
    cache.built = true;
    cache.revision = revision;
    cache.map = name;
    cache.valid = derived.valid;
    cache.row = tf2::native::MinimapMapRow{};
    cache.row.map = cache.map.c_str();
    cache.row.minX = derived.minX;
    cache.row.minY = derived.minY;
    cache.row.maxX = derived.maxX;
    cache.row.maxY = derived.maxY;
    if (!cache.valid) {
      tf2::native::BasemapBounds fallbackBounds;
      if (tf2::native::basemapGetBspFallbackBounds(mapName, fallbackBounds)) {
        cache.row.minX = static_cast<float>(fallbackBounds.minX);
        cache.row.minY = static_cast<float>(fallbackBounds.minY);
        cache.row.maxX = static_cast<float>(fallbackBounds.maxX);
        cache.row.maxY = static_cast<float>(fallbackBounds.maxY);
        cache.valid = fallbackBounds.valid;
      }
    }
    traceFmt("minimap: bounds source=floor map=%s valid=%d triangles=%zu area=%.0f"
      " min=%.1f,%.1f max=%.1f,%.1f cps=0",
      name.c_str(), cache.valid ? 1 : 0, derived.triangles, derived.area,
      static_cast<double>(cache.row.minX), static_cast<double>(cache.row.minY),
      static_cast<double>(cache.row.maxX), static_cast<double>(cache.row.maxY));
  }
  return cache.valid ? &cache.row : nullptr;
}

std::string g_nearbyMapRequested;
std::string g_nearbyMapResolved;

HudMinimapDraw hudMinimapCompose(HWND window) {
  HudMinimapDraw draw;
  if (!tf2::native::minimapHudFramePushed()) return draw;
  draw.active = true;
  const tf2::native::MinimapHudFrame& frame = tf2::native::minimapHudFrameRef();

  // The signature is what the change key publishes on: the map, the panel, and the
  // camera's projection of the viewer. The tick is deliberately NOT in it -- two
  // ticks with the same camera draw the same picture, and republishing them would be
  // an upload nobody can see (the readout it rides on exists to say "the reading
  // changed").
  draw.signature = "minimap|";
  draw.signature += frame.mapName;
  draw.signature += '|';
  draw.signature += frame.valid ? "camera" : "held";

  draw.row = tf2::native::minimapFindMapRow(frame.mapName);
  if (draw.row == nullptr) {
    // T4.4: Also match versioned/aliased families in kMinimapMaps before BSP floor bounds.
    const tf2::native::ParsedMapVersion reqVer = tf2::native::parseMapVersion(frame.mapName);
    for (std::size_t idx = 0; idx < tf2::native::kMinimapMapCount; ++idx) {
      const tf2::native::ParsedMapVersion rowVer =
        tf2::native::parseMapVersion(tf2::native::kMinimapMaps[idx].map);
      if ((!reqVer.baseName.empty() && reqVer.baseName == rowVer.baseName)
          || (!reqVer.canonicalFamily.empty() && reqVer.canonicalFamily == rowVer.canonicalFamily)) {
        draw.row = &tf2::native::kMinimapMaps[idx];
        draw.signature += "|family";
        break;
      }
    }
  }
  if (draw.row == nullptr) {
    draw.row = hudMinimapDerivedRow(frame.mapName);
    if (draw.row == nullptr) {
      draw.reason = (tf2::native::minimapHudBoundsFromFloor()
        || tf2::native::main_internal::uiShellFullscreenActive())
        ? "bounds-not-derivable" : "bounds-not-tabulated";
      return draw;
    }
    draw.signature += "|floor";
  }
  if (!frame.valid) {
    // Without this frame's pose the rings would be a real map drawn at the last
    // camera's place, and the panel would be lying by one frame. Not drawing is the
    // honest answer, and the reading says which case this is.
    draw.reason = "no-camera-pose";
    return draw;
  }
  draw.rect = hudMinimapPanelRect(window);
  if (!draw.rect.placed) {
    draw.reason = "panel-not-placed";
    return draw;
  }
  draw.bounds = tf2::native::minimapBoundsForRow(*draw.row, draw.rect.w, draw.rect.h);
  draw.projection = tf2::native::minimapPanelProjection(draw.bounds);
  if (!draw.projection.valid) {
    draw.reason = "no-projection";
    return draw;
  }
  draw.ready = true;
  draw.reason = "ok";

  // Everything below is panel-LOCAL pixels; the panel's origin is added once, when a
  // primitive is handed to the renderer.
  const tf2::native::MinimapPoint viewer = tf2::native::minimapPanelPoint(draw.bounds,
    draw.projection, frame.eyeX, frame.eyeY);
  draw.viewerPx = viewer.px;
  draw.viewerPy = viewer.py;
  draw.viewerInside = minimapPointFits(viewer, draw.rect, kMinimapViewerHalf);
  draw.angle = tf2::native::minimapScreenAngleDegrees(frame.yawDegrees);

  {
    char numbers[192];
    std::snprintf(numbers, sizeof(numbers), "|%d,%d,%d|%.2f,%.2f|%d|%.2f|%.2f",
      draw.rect.x, draw.rect.y, draw.rect.w, static_cast<double>(draw.viewerPx),
      static_cast<double>(draw.viewerPy), draw.viewerInside ? 1 : 0,
      static_cast<double>(frame.yawDegrees), static_cast<double>(draw.angle));
    draw.signature += numbers;
  }

  // N14/U3a: the basemap. Admission is deliberately NOT "does geometry exist" --
  // it is the same tabulated-map lookup that got us this far, plus a pushed
  // geometry, because an untabulated map must stay byte-identical to a frame drawn
  // without the switch (gate A11) and drawing floors under a panel whose bounds
  // nobody measured would put a real map in a wrong rectangle.
  draw.floorTriangles = tf2::native::minimapHudFloorGeometryRef().size();
  if (tf2::native::minimapHudFloorGeometryRevision() == 0) {
    draw.lineworkReason = "no-geometry";
  } else {
    const tf2::native::MinimapLinework& linework =
      hudMinimapLineworkFor(draw.projection, draw.rect.w, draw.rect.h);
    draw.lineworkReady = linework.valid;
    draw.lineworkReason = linework.valid ? "ok" : "not-built";
    draw.floorKept = linework.kept;
    draw.floorFaces = linework.faces;
    draw.floorFacesKept = linework.facesKept;
    draw.floorBands = linework.bands;
    draw.lineworkRuns = linework.runs;
    draw.lineworkRects = linework.rects.size();
    if (linework.rects.size() > kMinimapLineworkMaxRects) {
      // Reported, not drawn: a rectangle list this long means the build went
      // wrong, and uploading it would cost every later frame for a picture that
      // cannot be read anyway.
      draw.lineworkReady = false;
      draw.lineworkReason = "rect-budget";
    }
  }

  const float originX = static_cast<float>(draw.rect.x);
  const float originY = static_cast<float>(draw.rect.y);
  // E10/U3b (2026-11-16): the frame's four edges come from the panel's own width
  // and height. The product used to take rect.w for both, which is only right
  // while the panel is square: on a narrow client the bottom edge and both side
  // edges sat at the width's distance, with the floor plan below them.
  const tf2::native::HudPanelFrame panelFrame =
    tf2::native::hudPanelFrame(draw.rect, kMinimapBorderWidth);
  minimapPushRect(draw.primitives, panelFrame.background.x, panelFrame.background.y,
    panelFrame.background.w, panelFrame.background.h, kMinimapBackgroundColour);
  minimapPushRect(draw.primitives, panelFrame.top.x, panelFrame.top.y,
    panelFrame.top.w, panelFrame.top.h, kMinimapBorderColour);
  minimapPushRect(draw.primitives, panelFrame.bottom.x, panelFrame.bottom.y,
    panelFrame.bottom.w, panelFrame.bottom.h, kMinimapBorderColour);
  minimapPushRect(draw.primitives, panelFrame.left.x, panelFrame.left.y,
    panelFrame.left.w, panelFrame.left.h, kMinimapBorderColour);
  minimapPushRect(draw.primitives, panelFrame.right.x, panelFrame.right.y,
    panelFrame.right.w, panelFrame.right.h, kMinimapBorderColour);
  // The floor plan sits between the frame and the markers: under the rings, so a
  // ring on a wall is still a ring, and over the background, so the outline is
  // read against the dark panel and not against the world.
  if (draw.lineworkReady) {
    const tf2::native::MinimapLinework& linework = hudMinimapLineworkFor(draw.projection,
      draw.rect.w, draw.rect.h);
    for (const tf2::native::MinimapLineRect& box : linework.rects) {
      minimapPushRect(draw.primitives, originX + static_cast<float>(box.x0),
        originY + static_cast<float>(box.y0),
        static_cast<float>(box.x1 - box.x0), static_cast<float>(box.y1 - box.y0),
        kMinimapFloorColour);
      ++draw.floorRectsPushed;
    }
  }
  for (std::size_t index = 0; index < draw.row->pointCount; ++index) {
    const tf2::native::MinimapControlPointRow& point = draw.row->points[index];
    const tf2::native::MinimapPoint pixel = tf2::native::minimapPanelPoint(draw.bounds,
      draw.projection, point.x, point.y);
    if (!minimapPointFits(pixel, draw.rect, kMinimapRadius)) continue;
    ++draw.pointsDrawn;
    minimapPushCircle(draw.primitives, originX + pixel.px - kMinimapRadius,
      originY + pixel.py - kMinimapRadius, kMinimapRadius * 2.0f,
      minimapTeamColour(point.team));
  }
  // The rings first, the viewer last: the dot a reader looks for must never be buried
  // under an objective it happens to stand on.
  if (draw.viewerInside) {
    minimapPushRect(draw.primitives, originX + draw.viewerPx - kMinimapViewerHalf,
      originY + draw.viewerPy - kMinimapViewerHalf, kMinimapViewerHalf * 2.0f,
      kMinimapViewerHalf * 2.0f, kMinimapViewerColour);
    // World yaw is counter-clockwise from +x with +y north; the panel is +x right and
    // +y DOWN. The heading of a yaw in panel space is therefore (cos, -sin) -- the
    // minus IS the flip, and it is the one sign a wrong implementation gets wrong.
    const double radians =
      static_cast<double>(frame.yawDegrees) * 3.14159265358979323846 / 180.0;
    const float forwardX = static_cast<float>(std::cos(radians));
    const float forwardY = -static_cast<float>(std::sin(radians));
    for (int dot = 0; dot < kMinimapArrowDots; ++dot) {
      const float distance = kMinimapArrowStart + kMinimapArrowStep * static_cast<float>(dot);
      const float px = draw.viewerPx + distance * forwardX;
      const float py = draw.viewerPy + distance * forwardY;
      if (!tf2::native::hudPanelPointInside(draw.rect, px, py, kMinimapArrowHalf)) {
        continue;
      }
      ++draw.arrowDots;
      minimapPushRect(draw.primitives, originX + px - kMinimapArrowHalf,
        originY + py - kMinimapArrowHalf, kMinimapArrowHalf * 2.0f,
        kMinimapArrowHalf * 2.0f, kMinimapViewerColour);
    }
  }
  return draw;
}

// The panel's readings: one line per publish plus one line per control point. A gate
// reads a pixel and this number together, so the ring it samples is the ring the
// product says it drew; a human reads where a ring went without a debugger.
//
// Two primitive counts, not one. `shapes` is every primitive the panel handed over,
// which since N14/U3a includes the basemap's rectangles (1230 of the 1243 on
// pl_upward_f12); `markers` is that same list minus the pushed basemap rectangles,
// i.e. the frame + rings + viewer + heading dots, which is the number a reader means
// by "thirteen shapes". The gate asserts `markers` plus the composition
// shapes == markers + floorRects plus floorRects == rects, so the basemap's size is
// never pinned as a constant and a plan that stops being pushed is still caught.
void hudMinimapTrace(const HudMinimapDraw& draw) {
  if (!draw.active) return;
  const tf2::native::MinimapHudFrame& frame = tf2::native::minimapHudFrameRef();
  traceFmt("minimap: hud state=%s map=%s reason=%s panel=%d,%d,%d,%d"
    " scale=%.6f offsetX=%.6f offsetY=%.6f angle=%.2f yaw=%.2f eye=%.1f,%.1f"
    " viewerPx=%.2f viewerPy=%.2f viewerInside=%d arrowDots=%d cps=%zu drawn=%zu"
    " shapes=%zu markers=%zu floorRects=%zu lw=%s floor=%zu faces=%zu kept=%zu"
    " fkept=%zu bands=%zu runs=%zu rects=%zu tick=%d",
    draw.ready ? "ready" : "unavailable", frame.mapName.c_str(), draw.reason,
    draw.rect.x, draw.rect.y, draw.rect.w, draw.rect.h,
    static_cast<double>(draw.projection.scale),
    static_cast<double>(draw.projection.offsetX),
    static_cast<double>(draw.projection.offsetY),
    static_cast<double>(draw.angle), static_cast<double>(frame.yawDegrees),
    static_cast<double>(frame.eyeX), static_cast<double>(frame.eyeY),
    static_cast<double>(draw.viewerPx), static_cast<double>(draw.viewerPy),
    draw.viewerInside ? 1 : 0, draw.arrowDots,
    draw.row ? draw.row->pointCount : static_cast<std::size_t>(0), draw.pointsDrawn,
    draw.primitives.size(), draw.primitives.size() - draw.floorRectsPushed,
    draw.floorRectsPushed, draw.lineworkReason, draw.floorTriangles, draw.floorFaces,
    draw.floorKept, draw.floorFacesKept, draw.floorBands, draw.lineworkRuns,
    draw.lineworkRects, frame.tick);
  if (!draw.ready) return;
  for (std::size_t index = 0; index < draw.row->pointCount; ++index) {
    const tf2::native::MinimapControlPointRow& point = draw.row->points[index];
    const tf2::native::MinimapPoint pixel = tf2::native::minimapPanelPoint(draw.bounds,
      draw.projection, point.x, point.y);
    traceFmt("minimap: cp name=%s index=%d team=%d world=%.1f,%.1f px=%.2f,py=%.2f"
      " inside=%d drawn=%d",
      point.name, point.index, point.team, static_cast<double>(point.x),
      static_cast<double>(point.y), static_cast<double>(pixel.px),
      static_cast<double>(pixel.py), pixel.inside ? 1 : 0,
      minimapPointFits(pixel, draw.rect, kMinimapRadius) ? 1 : 0);
  }
}

}  // namespace

}  // namespace

void hudSetNearbyMapVersionNotice(const std::string& requestedMap, const std::string& resolvedMap) {
  g_nearbyMapRequested = requestedMap;
  g_nearbyMapResolved = resolvedMap;
}

// N13 step 1 (2026-11-15): the follow trace line names the player it pinned.
//
// The name is already resolved for the HUD readout by hudLiveResolveName, above,
// and the pinned player is by definition the player the readout is watching once
// the pin agrees with the relay -- so this reuses that resolution instead of
// building a second one against the same user-info table. Nothing here is a new
// lookup and hudLiveResolveName is neither moved nor changed; HudLiveName lives
// in the anonymous namespace closed just above, which is still visible here.
FollowNameInfo hudFollowResolveName(const DemoNetworkSummary& summary,
    std::int32_t entityIndex, std::int32_t playbackTick) {
  FollowNameInfo out;
  const HudLiveName name = hudLiveResolveName(summary, entityIndex, playbackTick);
  out.known = name.known;
  out.display = name.display;
  // The only source this resolution has today is the user-info table, so a
  // resolved name is "userinfo" and anything else says so instead of implying a
  // source that does not exist.
  out.source = name.known ? "userinfo" : "none";
  out.reason = name.reason != nullptr ? name.reason : "no-userinfo-slot";
  return out;
}

// T97, lead ruling 2026-11-09: a readout that is on by default must not deform the
// frames this tree treats as evidence. Every pixel gate here launches the product
// with --capture-frame and compares the captured bitmap byte-for-byte against a pin
// committed in the repository; three lines of white text on one of those frames
// would turn gates red that are measuring world geometry, weapons or materials --
// and the alternative, teaching twenty-odd scripts a new switch, would mean editing
// files that two other lanes are editing in this same window. So the readout has
// three states, and the mode is decided from PARSED flags only:
//
//   --hud-off    never draw. reason=cli-hud-off. The strongest switch wins.
//   --hud-live   always draw, mode=forced. This is how a gate asks for the pixels
//                on purpose; hud-live-check.sh runs its whole positive half so.
//   neither      an evidence run (--capture-frame armed) suppresses the readout and
//                publishes reason=evidence-run once; a plain interactive launch
//                draws it with mode=interactive.
//
// --hud-text-test outranks all three: the T67 probe owns the primitive list.
// I6 step 2 (2026-11-23): the match timeline strip's report.
//
// It arrives as a value from main.cpp's startup analysis, like the minimap frame, so
// this file never reaches into the scan and the two cannot disagree about which demo
// the strip describes. The revision is what makes a second scan republish: the strip's
// key would otherwise be identical and the frame would keep the first match forever.
namespace {
tf2::native::MatchTimelineReport g_hudMatchTimeline;
// A3: the exception track's marks, from the same scan as the report above. Set by the
// same call site, so the two revisions move together and a stale lane is impossible.
std::vector<tf2::native::TimelineHudAnomaly> g_hudTimelineAnomalies;
// A3b: which of those the per-tick row is unfolded around, and the strip the last frame
// composed. The hit test measures THAT strip, not a recomputation: a resize between the
// click and the frame would otherwise move every cell out from under the pointer.
int g_hudTimelineFocusIndex = -1;
tf2::native::TimelineHudStrip g_hudTimelineStrip;
// A4: the census the scan produced, and the entity the client follows right now. The
// history the strip draws is derived from these two on demand: deriving it inside the
// scan would need a second scan to look at a different player, and following a spectator
// means switching target without rescanning. Revision is bumped by both setters so the
// derivation runs once per change, never per frame.
tf2::native::DemoMotionCensus g_hudTimelineCensus;
bool g_hudTimelineCensusValid = false;
std::uint64_t g_hudTimelineCensusRevision = 0;
std::int32_t g_hudTimelineFollowEntity = -1;
tf2::native::MotionViewHistory g_hudTimelineView;
std::uint64_t g_hudTimelineViewRevision = 0;
tf2::native::TimelineHudView g_hudTimelineHudView;
std::uint64_t g_hudTimelineHudViewSeq = 0;
std::uint64_t g_hudTimelineHudViewBuiltRevision = 0;
std::int32_t g_hudTimelineHudViewBuiltEntity = -1;
std::int32_t g_hudTimelineHudViewBuiltFirst = 0;
std::int32_t g_hudTimelineHudViewBuiltLast = 0;
// Section 9 line 238's "jump to three seconds before", in ticks. The recording runs at
// seconds is 200 ticks -- the same number the design's strip gates use for 3 s.
constexpr std::int32_t kTimelineFocusLeadTicks = 200;
std::uint64_t g_hudMatchTimelineRevision = 0;
// Change-driven trace state, the same rule as the minimap's: geometry only changes on
// a resize or a reload, so a line per frame would be noise around 60 identical rows.
struct HudTimelineTraceState {
  std::uint64_t revision = 0;
  int clientW = 0;
  int clientH = 0;
  int visible = -1;
  std::size_t bands = 0;
  // A4: the follow layers change without any geometry change (the spectator switches
  // player, or the census arrives), so they are part of what makes a reading republish.
  int viewEntity = -2;
  std::size_t presenceRuns = 0;
  std::size_t viewTurns = 0;
};
HudTimelineTraceState g_hudTimelineTrace;
// A5 (section 9.2, 逐条复查): the review's banner. The view is the machine's, replaced every
// frame; the overlay is composed in the publish path because the buttons are laid out against
// the client width. Cached rather than recomposed at click time for the reason the strip is:
// a resize between the click and the frame must not move the buttons under the pointer.
tf2::native::TimelineReviewView g_hudTimelineReviewView;
tf2::native::TimelineReviewOverlay g_hudTimelineReviewOverlay;
// The review republishes its line on a READING change, not every frame. Its phase clock runs at
// 60 Hz and the countdown changes once a second, so a line per frame would be 59 identical rows
// around every readable one -- the same rule the minimap and the strip follow.
struct HudReviewTraceState {
  int active = -1;
  int index = -1;
  int phase = -1;
  int countdown = -1;
  int autoNext = -1;
  int kind = -1;
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  std::int32_t savedTick = 0;
  int clientW = 0;
};
HudReviewTraceState g_hudReviewTrace;
}  // namespace

void hudSetMatchTimeline(const tf2::native::MatchTimelineReport& report) {
  g_hudMatchTimeline = report;
  ++g_hudMatchTimelineRevision;
}

void hudSetTimelineAnomalies(const std::vector<tf2::native::TimelineHudAnomaly>& anomalies) {
  g_hudTimelineAnomalies = anomalies;
  // A new list invalidates the selection: the index would otherwise point at a different
  // anomaly than the one the user picked.
  g_hudTimelineFocusIndex = -1;
  ++g_hudMatchTimelineRevision;
}

void hudSetTimelineMotionCensus(const tf2::native::DemoMotionCensus& census) {
  g_hudTimelineCensus.playerSpans = census.playerSpans;
  g_hudTimelineCensus.lifeEdges = census.lifeEdges;
  g_hudTimelineCensus.turnRates = census.turnRates;
  g_hudTimelineCensusValid = true;
  // A new census invalidates the derived view, not the selection: the anomaly list came
  // from its own setter and that one already cleared the focus.
  ++g_hudTimelineCensusRevision;
}

void hudSetTimelineFollowEntity(std::int32_t entity) {
  if (entity == g_hudTimelineFollowEntity) return;
  g_hudTimelineFollowEntity = entity;
  ++g_hudTimelineCensusRevision;
}

void hudSetTimelineFocusIndex(int index) {
  const int next = (index >= 0 && index < static_cast<int>(g_hudTimelineAnomalies.size()))
      ? index : -1;
  if (next == g_hudTimelineFocusIndex) return;
  g_hudTimelineFocusIndex = next;
  ++g_hudMatchTimelineRevision;
}

int hudTimelineFocusIndex() {
  return g_hudTimelineFocusIndex;
}

std::size_t hudTimelineAnomalyCount() {
  return g_hudTimelineAnomalies.size();
}

int hudTimelineStepFocus(int direction, std::int32_t playbackTick,
                         std::int32_t& jumpPlaybackTick) {
  jumpPlaybackTick = -1;
  if (direction == 0 || g_hudTimelineAnomalies.empty()) {
    hudSetTimelineFocusIndex(-1);
    return -1;
  }
  // "Next" is next on the AXIS, not next in the vector: blocks and hints arrive as two
  // lists, so the vector is not tick-ordered once a hint precedes a block.
  std::vector<std::size_t> order(g_hudTimelineAnomalies.size());
  for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
  std::stable_sort(order.begin(), order.end(), [](std::size_t a, std::size_t b) {
    return g_hudTimelineAnomalies[a].startTick < g_hudTimelineAnomalies[b].startTick;
  });
  // The anchor is the current selection when there is one, otherwise the playhead: with a
  // row open, PgDn means "the next one after the one I am looking at".
  const std::int32_t offset = g_hudMatchTimeline.valid ? g_hudMatchTimeline.serverToEntryOffset : 0;
  std::int32_t cursor = playbackTick + offset;
  if (g_hudTimelineFocusIndex >= 0
      && g_hudTimelineFocusIndex < static_cast<int>(g_hudTimelineAnomalies.size())) {
    cursor = g_hudTimelineAnomalies[static_cast<std::size_t>(g_hudTimelineFocusIndex)].startTick;
  }
  int chosen = -1;
  if (direction > 0) {
    for (std::size_t i = 0; i < order.size(); ++i) {
      if (g_hudTimelineAnomalies[order[i]].startTick > cursor) {
        chosen = static_cast<int>(order[i]);
        break;
      }
    }
    if (chosen < 0) chosen = static_cast<int>(order.front());  // wrap to the first
  } else {
    for (std::size_t i = order.size(); i > 0; --i) {
      if (g_hudTimelineAnomalies[order[i - 1]].startTick < cursor) {
        chosen = static_cast<int>(order[i - 1]);
        break;
      }
    }
    if (chosen < 0) chosen = static_cast<int>(order.back());  // wrap to the last
  }
  hudSetTimelineFocusIndex(chosen);
  std::int32_t seek = g_hudTimelineAnomalies[static_cast<std::size_t>(chosen)].startTick
      - kTimelineFocusLeadTicks - offset;
  if (seek < 0) seek = 0;
  jumpPlaybackTick = seek;
  return chosen;
}

bool hudTimelineHitTest(int clientX, int clientY, std::int32_t& playbackTick) {
  playbackTick = -1;
  std::int32_t serverTick = 0;
  if (!tf2::native::timelineStripTickAt(g_hudTimelineStrip, static_cast<float>(clientX),
                                        static_cast<float>(clientY), serverTick)) {
    return false;
  }
  const std::int32_t offset = g_hudMatchTimeline.valid ? g_hudMatchTimeline.serverToEntryOffset : 0;
  playbackTick = serverTick - offset;
  if (playbackTick < 0) playbackTick = 0;
  return true;
}

// A5 (section 9.2, 逐条复查): the machine decides WHEN each item plays and routes its commands
// through the playback ledger like a key press; the widget only remembers what it drew, so a
// click can be answered from the geometry the user actually saw.
void hudSetTimelineReviewView(const tf2::native::TimelineReviewView& view) {
  g_hudTimelineReviewView = view;
}

int hudTimelineReviewButtonAt(int clientX, int clientY) {
  if (!g_hudTimelineReviewOverlay.active) return tf2::native::kTimelineReviewButtonCount;
  return tf2::native::reviewButtonAt(g_hudTimelineReviewOverlay,
      static_cast<float>(clientX), static_cast<float>(clientY));
}

// Step 4: the D2D workspace draws the same three layers this file composes for the
// HUD. It reads them back rather than composing its own copy, so the tracks, the
// marks and the banner cannot describe a different recording than the HUD's.
const std::vector<tf2::native::TimelineHudAnomaly>& hudTimelineAnomalies() {
  return g_hudTimelineAnomalies;
}

tf2::native::TimelineHudFocus hudTimelineFocus() {
  tf2::native::TimelineHudFocus focus;
  if (g_hudTimelineFocusIndex < 0
      || g_hudTimelineFocusIndex >= static_cast<int>(g_hudTimelineAnomalies.size())) {
    return focus;
  }
  const tf2::native::TimelineHudAnomaly& focused =
      g_hudTimelineAnomalies[static_cast<std::size_t>(g_hudTimelineFocusIndex)];
  focus.valid = true;
  focus.kind = focused.kind;
  focus.startTick = focused.startTick;
  focus.endTick = focused.endTick;
  return focus;
}

// The follow-only layers, derived the way the publish path derives them: only when
// the census revision or the followed entity changed, because the derivation walks
// every tick of the recording.
const tf2::native::TimelineHudView& hudTimelineViewRef() {
  if (!g_hudTimelineCensusValid || g_hudTimelineFollowEntity < 0
      || !g_hudMatchTimeline.valid
      || g_hudMatchTimeline.lastServerTick <= g_hudMatchTimeline.firstServerTick) {
    if (g_hudTimelineHudView.valid || g_hudTimelineHudViewBuiltEntity != -1) {
      g_hudTimelineHudView = tf2::native::TimelineHudView{};
      g_hudTimelineHudViewBuiltEntity = -1;
      ++g_hudTimelineHudViewSeq;
    }
    return g_hudTimelineHudView;
  }
  const bool needRebuild = (g_hudTimelineViewRevision != g_hudTimelineCensusRevision
      || g_hudTimelineView.entity != g_hudTimelineFollowEntity
      || g_hudTimelineHudViewBuiltRevision != g_hudTimelineCensusRevision
      || g_hudTimelineHudViewBuiltEntity != g_hudTimelineFollowEntity
      || g_hudTimelineHudViewBuiltFirst != g_hudMatchTimeline.firstServerTick
      || g_hudTimelineHudViewBuiltLast != g_hudMatchTimeline.lastServerTick);
  if (needRebuild) {
    g_hudTimelineView = tf2::native::buildMotionViewHistory(g_hudTimelineCensus,
        g_hudTimelineFollowEntity, g_hudMatchTimeline.firstServerTick,
        g_hudMatchTimeline.lastServerTick);
    g_hudTimelineViewRevision = g_hudTimelineCensusRevision;
    g_hudTimelineHudView = tf2::native::timelineHudViewFromHistory(g_hudTimelineView);
    g_hudTimelineHudViewBuiltRevision = g_hudTimelineCensusRevision;
    g_hudTimelineHudViewBuiltEntity = g_hudTimelineFollowEntity;
    g_hudTimelineHudViewBuiltFirst = g_hudMatchTimeline.firstServerTick;
    g_hudTimelineHudViewBuiltLast = g_hudMatchTimeline.lastServerTick;
    ++g_hudTimelineHudViewSeq;
  }
  return g_hudTimelineHudView;
}

std::uint64_t hudTimelineViewSeq() {
  (void)hudTimelineViewRef();
  return g_hudTimelineHudViewSeq;
}

tf2::native::TimelineHudView hudTimelineView() {
  return hudTimelineViewRef();
}

// H1 (2026-11-23, UI shell design section 7): the broadcast overlay's switch and
// its gameplay-FX input.
//
// The switch is process-wide like --hud-minimap's: the request arrives from
// main.cpp's parsed flags and the frame that draws it runs here. The FX pointer is
// the frame's own GameplayFxReading (main.cpp g_gameplayFxReading), handed over
// rather than recomputed -- the overlay must show the charge the world pass is
// already drawing beams for, and a second readGameplayFx call would be a second
// answer to the same question in the same frame.
namespace {
bool g_hudBroadcast = false;
RECT g_hudBroadcastViewport{};
std::vector<tf2::native::Renderer::HudPrimitive> g_workspaceBroadcastPrimitives;
std::vector<tf2::native::Renderer::HudPrimitive> g_workspaceMapPrimitives;
const tf2::native::GameplayFxReading* g_hudBroadcastFx = nullptr;
// H1b (2026-11-23): when each medic's gun started firing, so the overlay can count
// the 8 s down without the effects reader carrying a per-tick history. Keyed by the
// owner (a player has one medigun) and dropped the moment the release flag falls.
// A backwards clock jump means a seek: the recorded tick then describes a timeline
// the remux no longer follows, so the map is emptied rather than carried across.
std::map<std::int32_t, std::int32_t> g_hudUberStartedTick;
std::int32_t g_hudUberLastServerTick = -1;
int g_shellFsLastActive = -1;
std::string g_shellFsLastReason;
int g_shellFsLastBarPct = -1;
std::size_t g_shellFsLastKf = 0;
std::int32_t g_workspaceObservedEntity = -1;
float g_workspaceBroadcastAvoidLeft = 0.0f;
struct BroadcastHudHitRow {
  std::int32_t entity = -1;
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;
};
std::vector<BroadcastHudHitRow> g_broadcastHudHitRows;
std::vector<tf2::native::UiShellKillfeedHitRect> g_killfeedHitRects;

bool g_killfeedAssetsInit = false;
bool g_killfeedAssetsOk = false;
std::unique_ptr<tf2::native::AssetStoreChain> g_killfeedChain;
tf2::native::ModTextureIndex g_modTextureIndex;
tf2::native::KillIconAtlas g_killIconAtlas;
std::size_t g_killfeedAtlasSig = static_cast<std::size_t>(-1);
std::string g_killfeedAtlasTag;

void ensureKillfeedIconsLoaded(const tf2::native::MatchTimelineReport& timeline,
    tf2::native::Renderer* renderer) {
  if (!g_killfeedAssetsInit) {
    g_killfeedAssetsInit = true;
    std::string err;
    auto assets = tf2::native::AssetRoot::findInstalled(
        tf2::native::main_internal::autoTfRootCandidates({}, {}));
    if (assets.valid()) {
      g_killfeedChain = std::make_unique<tf2::native::AssetStoreChain>(assets.tfDirectory);
      std::size_t refused = 0;
      tf2::native::main_internal::mountReplayArchives(assets, *g_killfeedChain, refused);
      const auto mergeModIndex = [](tf2::native::ModTextureIndex& dst,
          const tf2::native::ModTextureIndex& src) {
        for (const auto& entry : src.entries) {
          std::string lower = entry.key;
          for (char& ch : lower) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
          }
          if (dst.byKey.find(lower) != dst.byKey.end()) continue;
          dst.byKey.emplace(std::move(lower), dst.entries.size());
          dst.entries.push_back(entry);
        }
      };
      const auto resolveRelativeVirtualPath = [](std::string_view baseFile, std::string_view rel) {
        std::string r(rel);
        for (char& ch : r) { if (ch == '\\') ch = '/'; }
        std::string dir;
        const std::size_t slash = baseFile.rfind('/');
        if (slash != std::string_view::npos) dir = std::string(baseFile.substr(0, slash + 1));
        std::string joined = (!r.empty() && r.front() == '/') ? r.substr(1) : (dir + r);
        std::vector<std::string> parts;
        std::size_t pos = 0;
        while (pos <= joined.size()) {
          const std::size_t next = joined.find('/', pos);
          const std::string part = joined.substr(pos, next == std::string::npos ? next : next - pos);
          if (part == "..") { if (!parts.empty()) parts.pop_back(); }
          else if (!part.empty() && part != ".") parts.push_back(part);
          if (next == std::string::npos) break;
          pos = next + 1;
        }
        std::string out;
        for (std::size_t i = 0; i < parts.size(); ++i) {
          if (i > 0) out.push_back('/');
          out += parts[i];
        }
        return out;
      };
      std::vector<std::string> visited;
      auto loadWithBase = [&](auto&& self, const tf2::native::AssetStoreChain& chain,
          const std::string& virtualPath) -> void {
        if (visited.size() >= 32) return;
        std::string lowerPath = virtualPath;
        for (char& ch : lowerPath) {
          if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        }
        for (const auto& seen : visited) { if (seen == lowerPath) return; }
        visited.push_back(lowerPath);
        const auto lookup = chain.lookup(virtualPath);
        if (!lookup.found() || lookup.bytes.empty()) return;
        const std::string_view text(
            reinterpret_cast<const char*>(lookup.bytes.data()), lookup.bytes.size());
        std::size_t lineStart = 0;
        while (lineStart < text.size()) {
          std::size_t lineEnd = text.find('\n', lineStart);
          if (lineEnd == std::string_view::npos) lineEnd = text.size();
          std::string_view line = text.substr(lineStart, lineEnd - lineStart);
          lineStart = (lineEnd < text.size()) ? lineEnd + 1 : text.size();
          while (!line.empty() && (line.front() == ' ' || line.front() == '\t' || line.front() == '\r')) line.remove_prefix(1);
          auto startsWithBaseCi = [](std::string_view sv) {
            if (sv.size() < 5 || sv[0] != '#') return false;
            const char ref[5] = {'#', 'b', 'a', 's', 'e'};
            for (std::size_t k = 1; k < 5; ++k) {
              char c = sv[k];
              if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
              if (c != ref[k]) return false;
            }
            return sv.size() == 5 || sv[5] == ' ' || sv[5] == '\t' || sv[5] == '"';
          };
          if (startsWithBaseCi(line)) {
            const std::size_t q1 = line.find('"', 5);
            const std::size_t q2 = (q1 != std::string_view::npos) ? line.find('"', q1 + 1) : std::string_view::npos;
            if (q1 != std::string_view::npos && q2 != std::string_view::npos && q2 > q1 + 1) {
              const std::string nextPath = resolveRelativeVirtualPath(virtualPath, line.substr(q1 + 1, q2 - q1 - 1));
              if (!nextPath.empty()) self(self, chain, nextPath);
            }
          }
        }
        tf2::native::ModTextureIndex parsed;
        std::string parseErr;
        if (tf2::native::parseModTextures(text, parsed, &parseErr)) {
          mergeModIndex(g_modTextureIndex, parsed);
        }
      };
      loadWithBase(loadWithBase, *g_killfeedChain, "scripts/mod_textures.txt");
      // Fallback: merge official VPK scripts/mod_textures.txt if custom HUD omitted icons or used unresolvable #base.
      if (g_modTextureIndex.empty() || !g_modTextureIndex.find("skull")) {
        tf2::native::AssetStoreChain vpkOnlyChain(assets.tfDirectory);
        for (const auto& vpkName : {"tf2_misc_dir.vpk", "tf2_textures_dir.vpk"}) {
          const auto vpkPath = assets.tfDirectory / vpkName;
          std::error_code ec;
          if (std::filesystem::is_regular_file(vpkPath, ec) && !ec) {
            auto arc = std::make_shared<tf2::native::VpkArchive>();
            if (arc->open(vpkPath, nullptr)) vpkOnlyChain.addArchive(arc, vpkPath);
          }
        }
        const auto vpkLookup = vpkOnlyChain.lookup("scripts/mod_textures.txt");
        if (vpkLookup.found() && !vpkLookup.bytes.empty()) {
          const std::string_view vpkText(
              reinterpret_cast<const char*>(vpkLookup.bytes.data()), vpkLookup.bytes.size());
          tf2::native::ModTextureIndex vpkParsed;
          if (tf2::native::parseModTextures(vpkText, vpkParsed, nullptr)) {
            mergeModIndex(g_modTextureIndex, vpkParsed);
          }
        }
      }
      g_killfeedAssetsOk = !g_modTextureIndex.empty();
    }
  }
  if (!g_killfeedAssetsOk || !g_killfeedChain) return;
  const std::size_t sig = timeline.kills.size() * 131u + timeline.objectKills.size() + 1u;
  if (g_killfeedAtlasSig != sig) {
    g_killfeedAtlasSig = sig;
    std::vector<std::string> keys;
    keys.reserve(timeline.kills.size() + timeline.objectKills.size() + 1);
    for (const auto& k : timeline.kills) {
      keys.push_back(tf2::native::resolveKillIconKey(k.weaponRaw, k.weapon, k.customKill, g_modTextureIndex));
    }
    for (const auto& k : timeline.objectKills) {
      keys.push_back(tf2::native::resolveKillIconKey(k.weaponRaw, k.weapon, k.customKill, g_modTextureIndex));
    }
    std::string err;
    if (tf2::native::buildKillIconAtlas(g_modTextureIndex, keys, *g_killfeedChain, g_killIconAtlas, &err)) {
      g_killfeedAtlasTag = "killfeed-atlas#" + std::to_string(sig);
    } else {
      g_killIconAtlas = tf2::native::KillIconAtlas{};
      g_killfeedAtlasTag.clear();
    }
  }
  if (renderer != nullptr && !g_killIconAtlas.empty() && !g_killfeedAtlasTag.empty() &&
      renderer->hudImageTextureTag() != g_killfeedAtlasTag) {
    std::string err;
    renderer->setHudImageTexture(g_killIconAtlas.width, g_killIconAtlas.height,
        g_killIconAtlas.rgba.data(), g_killfeedAtlasTag, &err);
  }
}

void appendUiShellShapes(const std::vector<tf2::native::UiShellOverlayShape>& shapes,
    std::vector<tf2::native::Renderer::HudPrimitive>& out) {
  for (const auto& s : shapes) {
    tf2::native::Renderer::HudPrimitive p;
    if (s.isText) {
      p.kind = tf2::native::Renderer::HudPrimitiveKind::Text;
    } else if (s.isImage) {
      p.kind = tf2::native::Renderer::HudPrimitiveKind::Image;
      for (int i = 0; i < 4; ++i) p.uv[i] = s.uv[i];
    } else if (s.isCircle) {
      p.kind = tf2::native::Renderer::HudPrimitiveKind::Circle;
    } else {
      p.kind = tf2::native::Renderer::HudPrimitiveKind::Rect;
    }
    p.x = s.x;
    p.y = s.y;
    p.w = s.w;
    p.h = s.h;
    for (int ch = 0; ch < 4; ++ch) p.colour[ch] = s.colour[ch];
    p.filled = s.filled;
    p.text = s.text;
    if (s.isText) {
      if (s.font == tf2::native::UiShellOverlayFont::UiBold) {
        p.font = tf2::native::HudTextFont::UiBold;
      } else if (s.font == tf2::native::UiShellOverlayFont::Bitmap8) {
        p.font = tf2::native::HudTextFont::Bitmap8;
      } else {
        p.font = tf2::native::HudTextFont::UiSemiBold;
      }
      p.pixelSize = s.pixelSize;
      if (s.align == tf2::native::UiShellOverlayAlign::Center) {
        p.align = tf2::native::HudTextAlign::Center;
      } else if (s.align == tf2::native::UiShellOverlayAlign::Right) {
        p.align = tf2::native::HudTextAlign::Right;
      } else {
        p.align = tf2::native::HudTextAlign::Left;
      }
      p.maxWidth = s.maxWidth;
    }
    out.push_back(std::move(p));
  }
}
}  // namespace

std::vector<HudDamageEvent> hudCollectDamageEvents(const DemoNetworkSummary& summary) {
  std::vector<HudDamageEvent> damageEvents;
  for (const auto& event : summary.gameEvents) {
    const bool playerVictim = event.name == "player_hurt";
    if (!playerVictim && event.name != "npc_hurt") continue;
    const char* victimKey = playerVictim ? "userid" : "entindex";
    const char* attackerKey = playerVictim ? "attacker" : "attacker_player";
    HudDamageEvent damage{event.tick, 0, 0, 0, playerVictim};
    for (const auto& [key, value] : event.fields) {
      if (key == "crit") {
        damage.crit = (value == "1" || value == "true");
        continue;
      }
      if (key == "minicrit") {
        damage.minicrit = (value == "1" || value == "true");
        continue;
      }
      auto* field = key == victimKey ? &damage.victim : key == attackerKey ? &damage.attacker
        : key == "damageamount" ? &damage.amount : nullptr;
      if (!field) continue;
      const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), *field);
      if (error != std::errc{} || end != value.data() + value.size()) *field = 0;
    }
    if (damage.victim > 0 && damage.amount > 0) damageEvents.push_back(damage);
  }
  const std::size_t rawEventCount = damageEvents.size();
  // SourceTV fallback: synthesize victim damage numbers from living player m_iHealth drops
  // when the demo carries no player_hurt game events.
  if (damageEvents.empty() && !summary.packetServerTicks.empty() && summary.firstDataEntryTick >= 0) {
    tf2::native::ServerTickToRowIndex serverToRow;
    serverToRow.build(summary.packetServerTicks, summary.packetServerTickKnown);
    auto serverToEntryTick = [&](std::int32_t srvTick) -> std::int32_t {
      return summary.firstDataEntryTick + serverToRow.lookupRow(srvTick);
    };
    // Prefer the full-match playerHealthDrops recorded during entity decode before any
    // entityHistoryEvents flush/eviction so early- and mid-match hits never disappear.
    if (!summary.playerHealthDrops.empty()) {
      for (const auto& hd : summary.playerHealthDrops) {
        if (hd.entityIndex == 0u || hd.drop <= 0) continue;
        tf2::native::DemoUserInfoEntry uinfo;
        if (tf2::native::findUserInfoAtTick(summary, hd.serverTick,
              static_cast<std::uint32_t>(hd.entityIndex - 1u), uinfo)
            && uinfo.userId > 0) {
          damageEvents.push_back(HudDamageEvent{
            serverToEntryTick(hd.serverTick), static_cast<std::int32_t>(uinfo.userId),
            0, hd.drop, true, false, false, true});
        }
      }
      traceFmt("hud: damage-fallback-stream drops=%zu emitted=%zu",
        summary.playerHealthDrops.size(), damageEvents.size());
    }
    if (damageEvents.empty()) {
    auto readPropInt = [](const tf2::native::EntityPropertyValue& v, std::int32_t& out) -> bool {
      if (v.type == tf2::native::SendPropType::Int) {
        out = static_cast<std::int32_t>(v.intValue);
        return true;
      }
      if (v.type == tf2::native::SendPropType::Float) {
        out = static_cast<std::int32_t>(v.x);
        return true;
      }
      return false;
    };
    std::int32_t playerClassId = -1;
    // Match schema.id directly; serverClassNames is only positional wire order and may be empty.
    for (const auto& schema : summary.serverClassSchemas) {
      if (schema.name == "CTFPlayer") {
        playerClassId = static_cast<std::int32_t>(schema.id);
        break;
      }
    }
    if (playerClassId < 0) {
      for (std::size_t cid = 0; cid < summary.serverClassNames.size(); ++cid) {
        if (summary.serverClassNames[cid] == "CTFPlayer") {
          playerClassId = static_cast<std::int32_t>(cid);
          break;
        }
      }
    }
    std::int32_t hpPropIdx = -1;
    std::int32_t lsPropIdx = -1;
    if (playerClassId >= 0 && static_cast<std::size_t>(playerClassId) < summary.sendTableIndexByClass.size()) {
      const std::size_t stIdx = summary.sendTableIndexByClass[static_cast<std::size_t>(playerClassId)];
      if (stIdx < summary.sendTableSchemas.size()) {
        const auto& fp = summary.sendTableSchemas[stIdx].flattenedProps;
        for (std::size_t pi = 0; pi < fp.size(); ++pi) {
          if (fp[pi].name == "m_iHealth") hpPropIdx = static_cast<std::int32_t>(pi);
          else if (fp[pi].name == "m_lifeState") lsPropIdx = static_cast<std::int32_t>(pi);
        }
      }
    }
    std::size_t dbgSeenPlayer = 0, dbgSeenHp = 0, dbgSeenLs = 0, dbgDrop = 0, dbgUiOk = 0;
    // Start lifeState as unknown (-1): SourceTV deltas rarely resend m_lifeState=0 for living players.
    struct HealthTrack { std::int32_t health = -1; std::int32_t lifeState = -1; std::int32_t tick = -1; };
    std::array<HealthTrack, 35> tracks{};
    if (playerClassId >= 0) {
      tf2::native::forEachEntityHistoryEventInRange(summary, static_cast<std::uint16_t>(tracks.size() - 1u),
          [&](const tf2::native::EntityHistoryEvent& ev) {
        if (ev.entityIndex == 0 || ev.entityIndex >= tracks.size()) return;
        if (ev.removed || ev.dormant) { tracks[ev.entityIndex] = {}; return; }
        const auto* fullSt = ev.fullState ? ev.resolvedState() : nullptr;
        const std::int32_t evClass = ev.fullState
          ? (fullSt && fullSt->classId >= 0 ? fullSt->classId : ev.classId)
          : ev.classId;
        if (evClass != playerClassId) return;
        ++dbgSeenPlayer;
        std::int32_t hp = 0; bool hasHp = false;
        std::int32_t ls = 0; bool hasLs = false;
        if (ev.fullState) {
          if (fullSt) {
            const auto& props = fullSt->properties;
            auto itHp = props.find("m_iHealth");
            if (itHp != props.end()) hasHp = readPropInt(itHp->second, hp);
            auto itLs = props.find("m_lifeState");
            if (itLs != props.end()) hasLs = readPropInt(itLs->second, ls);
          }
        } else {
          for (const auto& ch : ev.changes) {
            const std::int32_t pidx = static_cast<std::int32_t>(ch.propIndex);
            if (hpPropIdx >= 0 && pidx == hpPropIdx) hasHp = readPropInt(ch.value, hp);
            else if (lsPropIdx >= 0 && pidx == lsPropIdx) hasLs = readPropInt(ch.value, ls);
          }
        }
        if (hasHp) ++dbgSeenHp;
        if (hasLs) ++dbgSeenLs;
        if (!hasHp && !hasLs) return;
        auto& tr = tracks[ev.entityIndex];
        const std::int32_t prevHp = tr.health;
        const std::int32_t prevLs = tr.lifeState;
        const std::int32_t curLs = hasLs ? ls : prevLs;
        if (hasLs) tr.lifeState = ls;
        else if (hasHp && hp > 0 && prevHp <= 0) tr.lifeState = 0;
        if (hasHp) tr.health = hp;
        tr.tick = ev.tick;
        if (!hasHp || prevHp <= 0 || prevLs > 0) return;
        const std::int32_t clampedNew = hp < 0 ? 0 : hp;
        const std::int32_t drop = prevHp - clampedNew;
        if (drop <= 0 || drop > 450) return;
        // Suppress 1-2 HP overheal decay whether m_lifeState is explicitly 0 or still unknown (-1).
        if (drop <= 2 && curLs <= 0 && clampedNew > 0) return;
        ++dbgDrop;
        tf2::native::DemoUserInfoEntry uinfo;
        if (tf2::native::findUserInfoAtTick(summary, ev.tick, static_cast<std::uint32_t>(ev.entityIndex - 1u), uinfo)
            && uinfo.userId > 0) {
          ++dbgUiOk;
          damageEvents.push_back(HudDamageEvent{
            serverToEntryTick(ev.tick), static_cast<std::int32_t>(uinfo.userId), 0, drop, true, false, false, true});
        }
      });
    }
    traceFmt("hud: damage-fallback playerCls=%d hpIdx=%d lsIdx=%d seenPlayer=%zu seenHp=%zu seenLs=%zu drop=%zu uiOk=%zu",
      static_cast<int>(playerClassId), static_cast<int>(hpPropIdx), static_cast<int>(lsPropIdx),
      dbgSeenPlayer, dbgSeenHp, dbgSeenLs, dbgDrop, dbgUiOk);
    }
  }
  std::stable_sort(damageEvents.begin(), damageEvents.end(),
    [](const auto& a, const auto& b) { return a.tick < b.tick; });
  traceFmt("hud: damage-collect raw=%zu total=%zu archivedWindows=%zu liveEvents=%zu packets=%zu firstEntry=%d firstTick=%d lastTick=%d",
    rawEventCount, damageEvents.size(), summary.archivedEntityHistory.size(),
    summary.entityHistoryEvents.size(), summary.packetServerTicks.size(),
    static_cast<int>(summary.firstDataEntryTick),
    damageEvents.empty() ? -1 : static_cast<int>(damageEvents.front().tick),
    damageEvents.empty() ? -1 : static_cast<int>(damageEvents.back().tick));
  // Collect green heal numbers: (1) medkit pickups for every player, and
  // (2) Medic Crusader's Crossbow teammate heals.
  if (!summary.packetServerTicks.empty() && summary.firstDataEntryTick >= 0) {
    tf2::native::ServerTickToRowIndex healServerToRow;
    healServerToRow.build(summary.packetServerTicks, summary.packetServerTickKnown);
    auto healServerToEntryTick = [&](std::int32_t srvTick) -> std::int32_t {
      return summary.firstDataEntryTick + healServerToRow.lookupRow(srvTick);
    };
    auto entryToServerTick = [&](std::int32_t entryTick) -> std::int32_t {
      const std::int64_t row = static_cast<std::int64_t>(entryTick) - summary.firstDataEntryTick;
      if (row >= 0 && static_cast<std::size_t>(row) < summary.packetServerTicks.size()
          && summary.packetServerTickKnown[static_cast<std::size_t>(row)] != 0) {
        return summary.packetServerTicks[static_cast<std::size_t>(row)];
      }
      return -1;
    };
    auto parseEventInt = [](const tf2::native::DemoGameEvent& ev, const char* key) -> std::int32_t {
      for (const auto& [k, v] : ev.fields) {
        if (k != key) continue;
        std::int32_t out = 0;
        const auto [end, err] = std::from_chars(v.data(), v.data() + v.size(), out);
        if (err == std::errc{} && end == v.data() + v.size()) return out;
        return 0;
      }
      return 0;
    };
    auto parseEventStr = [](const tf2::native::DemoGameEvent& ev, const char* key) -> std::string_view {
      for (const auto& [k, v] : ev.fields) {
        if (k == key) return v;
      }
      return {};
    };
    const auto& gains = summary.playerHealthGains;
    std::vector<std::uint8_t> gainUsed(gains.size(), 0u);
    std::vector<HudDamageEvent> healEvents;
    auto addUniqueHeal = [&](std::int32_t entryTick, std::int32_t patientUid,
                             std::int32_t healerUid, std::int32_t amount) {
      if (patientUid <= 0 || amount <= 0) return;
      for (const auto& existing : healEvents) {
        if (existing.victim == patientUid && std::abs(existing.tick - entryTick) <= 3) return;
      }
      HudDamageEvent ev{entryTick, patientUid, healerUid, amount, true, false, false, false, true};
      healEvents.push_back(ev);
    };
    // 1. Medkit / health pack pickups for every player.
    for (const auto& ge : summary.gameEvents) {
      if (ge.name != "item_pickup") continue;
      const std::string_view item = parseEventStr(ge, "item");
      const bool isMedkit = item.rfind("medkit_", 0) == 0 || item == "tf_health_pack";
      if (!isMedkit) continue;
      const std::int32_t uid = parseEventInt(ge, "userid");
      if (uid <= 0) continue;
      const std::int32_t srvTick = entryToServerTick(ge.tick);
      std::int32_t amount = 0;
      if (srvTick >= 0 && !gains.empty()) {
        std::uint16_t playerEnt = 0;
        for (const auto& ui : tf2::native::userInfosAtTick(summary, srvTick)) {
          if (ui.userId == static_cast<std::uint32_t>(uid)) {
            playerEnt = static_cast<std::uint16_t>(ui.entityIndex);
            break;
          }
        }
        if (playerEnt > 0) {
          auto it = std::lower_bound(gains.begin(), gains.end(), srvTick - 2,
            [](const auto& g, std::int32_t t) { return g.serverTick < t; });
          std::size_t bestIdx = gains.size();
          std::int32_t bestDist = 100;
          for (; it != gains.end() && it->serverTick <= srvTick + 6; ++it) {
            const std::size_t idx = static_cast<std::size_t>(it - gains.begin());
            if (gainUsed[idx] || it->entityIndex != playerEnt) continue;
            const std::int32_t dist = std::abs(it->serverTick - srvTick);
            if (dist < bestDist) {
              bestDist = dist;
              bestIdx = idx;
            }
          }
          if (bestIdx < gains.size()) {
            gainUsed[bestIdx] = 1u;
            amount = gains[bestIdx].drop;
          }
        }
      }
      if (amount <= 0 && gains.empty()) {
        if (item == "medkit_small") amount = 30;
        else if (item == "medkit_large") amount = 150;
        else amount = 75;
      }
      if (amount > 0) {
        addUniqueHeal(ge.tick, uid, 0, amount);
      }
    }
    // 2. Collect player_healed events indexed by tick for Crossbow matching.
    struct RawHealedEvent {
      std::int32_t tick = 0;
      std::int32_t patient = 0;
      std::int32_t healer = 0;
      std::int32_t amount = 0;
    };
    std::vector<RawHealedEvent> rawHeals;
    for (const auto& ge : summary.gameEvents) {
      if (ge.name != "player_healed") continue;
      const std::int32_t patient = parseEventInt(ge, "patient");
      const std::int32_t healer = parseEventInt(ge, "healer");
      const std::int32_t amount = parseEventInt(ge, "amount");
      if (patient > 0 && healer > 0 && patient != healer && amount > 0) {
        rawHeals.push_back({ge.tick, patient, healer, amount});
      }
    }
    // 3. Medic Crusader's Crossbow teammate hits (matched via CTFProjectile_HealingBolt endTick).
    for (const auto& fe : summary.weaponFireEvents) {
      if (fe.source != 3u || fe.weaponClass != "CTFProjectile_HealingBolt") continue;
      if (fe.endTick < fe.tick || fe.playerEntity == 0u) continue;
      const std::int32_t boltEndSrv = fe.endTick;
      const std::int32_t boltEndEntry = healServerToEntryTick(boltEndSrv);
      tf2::native::DemoUserInfoEntry medicUi{};
      std::int32_t medicUid = 0;
      if (tf2::native::findUserInfoAtTick(summary, boltEndSrv,
            static_cast<std::uint32_t>(fe.playerEntity - 1u), medicUi)
          && medicUi.userId > 0) {
        medicUid = static_cast<std::int32_t>(medicUi.userId);
      }
      bool matched = false;
      if (medicUid > 0 && !rawHeals.empty()) {
        for (const auto& rh : rawHeals) {
          if (rh.healer == medicUid && std::abs(rh.tick - boltEndEntry) <= 6 && rh.amount >= 15) {
            addUniqueHeal(rh.tick, rh.patient, medicUid, rh.amount);
            matched = true;
            break;
          }
        }
      }
      if (!matched && !gains.empty()) {
        auto it = std::lower_bound(gains.begin(), gains.end(), boltEndSrv - 2,
          [](const auto& g, std::int32_t t) { return g.serverTick < t; });
        std::size_t bestIdx = gains.size();
        std::int32_t bestDist = 100;
        for (; it != gains.end() && it->serverTick <= boltEndSrv + 6; ++it) {
          const std::size_t idx = static_cast<std::size_t>(it - gains.begin());
          if (gainUsed[idx] || it->entityIndex == 0u || it->entityIndex == fe.playerEntity) continue;
          if (it->drop < 15 || it->drop > 155) continue;
          const std::int32_t dist = std::abs(it->serverTick - boltEndSrv);
          if (dist < bestDist) {
            bestDist = dist;
            bestIdx = idx;
          }
        }
        if (bestIdx < gains.size()) {
          gainUsed[bestIdx] = 1u;
          tf2::native::DemoUserInfoEntry patientUi{};
          if (tf2::native::findUserInfoAtTick(summary, gains[bestIdx].serverTick,
                static_cast<std::uint32_t>(gains[bestIdx].entityIndex - 1u), patientUi)
              && patientUi.userId > 0) {
            addUniqueHeal(healServerToEntryTick(gains[bestIdx].serverTick),
              static_cast<std::int32_t>(patientUi.userId), medicUid, gains[bestIdx].drop);
          }
        }
      }
    }
    // 4. Backup for POV demos when a crossbow bolt originated outside PVS:
    //    a player_healed burst (>= 65 HP) coinciding with an unconsumed single-tick HP jump (>= 60 HP).
    if (!rawHeals.empty() && !gains.empty()) {
      for (const auto& rh : rawHeals) {
        if (rh.amount < 65 || rh.amount > 155) continue;
        const std::int32_t srvTick = entryToServerTick(rh.tick);
        if (srvTick < 0) continue;
        std::uint16_t patientEnt = 0;
        for (const auto& ui : tf2::native::userInfosAtTick(summary, srvTick)) {
          if (ui.userId == static_cast<std::uint32_t>(rh.patient)) {
            patientEnt = static_cast<std::uint16_t>(ui.entityIndex);
            break;
          }
        }
        if (patientEnt == 0) continue;
        auto it = std::lower_bound(gains.begin(), gains.end(), srvTick - 3,
          [](const auto& g, std::int32_t t) { return g.serverTick < t; });
        for (; it != gains.end() && it->serverTick <= srvTick + 3; ++it) {
          const std::size_t idx = static_cast<std::size_t>(it - gains.begin());
          if (!gainUsed[idx] && it->entityIndex == patientEnt && it->drop >= 60 && it->drop <= 155) {
            gainUsed[idx] = 1u;
            addUniqueHeal(rh.tick, rh.patient, rh.healer, rh.amount);
            break;
          }
        }
      }
    }
    if (!healEvents.empty()) {
      damageEvents.insert(damageEvents.end(), healEvents.begin(), healEvents.end());
      std::stable_sort(damageEvents.begin(), damageEvents.end(),
        [](const auto& a, const auto& b) { return a.tick < b.tick; });
    }
  }
  return damageEvents;
}

namespace {
DemoRecordingClassification s_hudRecordingClassification{};
bool s_hudRecordingClassificationSet = false;
}  // namespace

void hudSetRecordingClassification(const DemoRecordingClassification& recording) {
  s_hudRecordingClassification = recording;
  s_hudRecordingClassificationSet = true;
}

void hudClearRecordingClassification() {
  s_hudRecordingClassification = {};
  s_hudRecordingClassificationSet = false;
}

const DemoRecordingClassification* hudRecordingClassification() {
  return s_hudRecordingClassificationSet ? &s_hudRecordingClassification : nullptr;
}

void hudUpdateSceneText(Renderer& renderer, const DemoNetworkSummary& demoNetworkSummary,
    const std::vector<EntityState>& currentEntityStates, const std::vector<HudDamageEvent>& damageEvents,
    std::int32_t sceneTick, std::int32_t sceneEntryTick, std::int32_t firstPacketTick, double tickRate,
    bool showNames, bool stackDamageNumbers,
    bool (*readIntSlot)(const EntityState&, const char*, std::int32_t&),
    const std::function<PlayerVisibility(std::uint16_t)>& playerVisibilityAtTick,
    const DemoRecordingClassification* recordingOverride) {
  std::vector<Renderer::SceneText> sceneText;
  const auto damageEnd = renderer.settings().showDamageNumbers && tickRate > 0.0 && sceneEntryTick >= 0
    ? std::upper_bound(damageEvents.begin(), damageEvents.end(), sceneEntryTick,
        [](std::int32_t tick, const HudDamageEvent& event) { return tick < event.tick; })
    : damageEvents.begin();
  const auto damageStart = damageEnd != damageEvents.begin()
    ? std::upper_bound(damageEvents.begin(), damageEnd, sceneEntryTick - 0.9 * tickRate,
        [](double tick, const HudDamageEvent& event) { return tick < event.tick; })
    : damageEnd;
  if (!showNames && damageEnd == damageStart) {
    renderer.setSceneText({});
    return;
  }
  struct PlayerTextAnchor {
    std::uint32_t userId = 0;
    std::int32_t entity = -1;
    std::uint32_t entryIndex = 0;
    std::array<float, 3> origin{};
    bool valid = false;
  };
  std::array<PlayerTextAnchor, 65> playerAnchors{};
  static std::unordered_map<std::uint32_t, std::uint8_t> s_uidToSlot;
  static std::unordered_map<std::uint32_t, std::pair<std::uint32_t, std::int32_t>> s_uidToIdentity;
  const bool hasDamageWindow = (damageEnd != damageStart);
  if (hasDamageWindow) {
    s_uidToSlot.clear();
    s_uidToIdentity.clear();
  }
  const auto identities = tf2::native::userInfosAtTick(demoNetworkSummary, sceneTick);
  const DemoRecordingClassification fallbackRecording =
      (recordingOverride == nullptr && !s_hudRecordingClassificationSet)
      ? tf2::native::classifyDemoRecording({}, demoNetworkSummary)
      : DemoRecordingClassification{};
  const DemoRecordingClassification& recording =
      recordingOverride != nullptr ? *recordingOverride
      : (s_hudRecordingClassificationSet ? s_hudRecordingClassification : fallbackRecording);
  for (const auto& identity : identities) {
    const std::size_t entity = identity.entityIndex;
    if (hasDamageWindow && identity.userId > 0) {
      s_uidToIdentity[identity.userId] = {identity.entryIndex, static_cast<std::int32_t>(entity)};
    }
    if (entity == 0 || entity >= currentEntityStates.size()) continue;
    const auto& state = currentEntityStates[entity];
    if (state.classId < 0) continue;
    const auto pose = tf2::native::EntityModelResolver::extractTransform(state);
    if (!pose.hasOrigin || !pose.hasPlayerClass || !pose.hasTeam
        || (pose.team != 2 && pose.team != 3)) continue;
    std::int32_t ducked = 0;
    (void)readIntSlot(state, "m_bDucked", ducked);
    const std::array<float, 3> origin = {pose.origin[0], pose.origin[1],
      pose.origin[2] + (ducked != 0 ? 66.0f : 88.0f)};
    if (hasDamageWindow && entity < playerAnchors.size()) {
      playerAnchors[entity] = PlayerTextAnchor{
        identity.userId, static_cast<std::int32_t>(entity), identity.entryIndex, origin, true};
      if (identity.userId > 0) s_uidToSlot[identity.userId] = static_cast<std::uint8_t>(entity);
    }
    if (!showNames || identity.name.empty()) continue;
    std::int32_t lifeState = 0;
    std::int32_t health = 1;
    (void)readIntSlot(state, "m_lifeState", lifeState);
    (void)readIntSlot(state, "m_iHealth", health);
    if (lifeState != 0 || health <= 0
        || (recording.kind == tf2::native::DemoRecordingKind::Pov
            && tf2::native::isEntityCulledOutOfPvs(
              recording, demoNetworkSummary, entity, sceneTick, nullptr, &currentEntityStates))
        || playerVisibilityAtTick(static_cast<std::uint16_t>(entity))
          == tf2::native::PlayerVisibility::Hidden) continue;
    auto& label = sceneText.emplace_back();
    label.origin = origin;
    label.entity = static_cast<std::int32_t>(entity);
    label.text = identity.name;
    label.colour[0] = pose.team == 2 ? 1.0f : 0.42f;
    label.colour[1] = pose.team == 2 ? 0.4f : 0.72f;
    label.colour[2] = pose.team == 2 ? 0.4f : 1.0f;
    label.playerName = true;
  }
  if (hasDamageWindow) {
    auto next = damageEnd;
    const auto first = damageStart;
    std::array<std::pair<std::int32_t, unsigned>, 65> newerPlayerHits{};
    std::array<bool, 65> hasNewerPlayerHit{};
    std::unordered_map<std::int32_t, std::pair<std::int32_t, unsigned>> newerNpcHits;
    for (; next != first;) {
      const auto& event = *--next;
      const auto victim = event.victim;
      const auto attacker = event.attacker;
      const auto damage = event.amount;
      const bool playerDamage = event.playerVictim;
      const auto packetRow = static_cast<std::int64_t>(event.tick) - firstPacketTick;
      if (packetRow < 0 || static_cast<std::size_t>(packetRow)
          >= demoNetworkSummary.packetServerTicks.size()
          || !demoNetworkSummary.packetServerTickKnown[static_cast<std::size_t>(packetRow)]) continue;
      const auto hitServerTick = demoNetworkSummary.packetServerTicks[static_cast<std::size_t>(packetRow)];
      std::int32_t attackerEntity = -1;
      if (attacker > 0) {
        const auto ait = s_uidToIdentity.find(static_cast<std::uint32_t>(attacker));
        if (ait != s_uidToIdentity.end()) {
          if (hitServerTick == sceneTick) {
            attackerEntity = ait->second.second;
          } else {
            tf2::native::DemoUserInfoEntry hitIdentity;
            if (tf2::native::findUserInfoAtTick(demoNetworkSummary, hitServerTick,
                ait->second.first, hitIdentity) && hitIdentity.userId == static_cast<std::uint32_t>(attacker)) {
              attackerEntity = ait->second.second;
            }
          }
        }
      }
      PlayerTextAnchor npcAnchor;
      const PlayerTextAnchor* anchor = nullptr;
      if (playerDamage) {
        const auto vit = s_uidToSlot.find(static_cast<std::uint32_t>(victim));
        if (vit != s_uidToSlot.end()) {
          const PlayerTextAnchor& candidate = playerAnchors[vit->second];
          if (candidate.valid) {
            if (hitServerTick == sceneTick) {
              anchor = &candidate;
            } else {
              tf2::native::DemoUserInfoEntry hitIdentity;
              if (tf2::native::findUserInfoAtTick(demoNetworkSummary, hitServerTick,
                  candidate.entryIndex, hitIdentity) && hitIdentity.userId == candidate.userId) {
                anchor = &candidate;
              }
            }
          }
        }
      } else if (static_cast<std::size_t>(victim) < currentEntityStates.size()) {
        const auto& state = currentEntityStates[static_cast<std::size_t>(victim)];
        if (state.classId >= 0) {
          const auto pose = tf2::native::EntityModelResolver::extractTransform(state);
          if (pose.hasOrigin && !pose.hasPlayerClass) {
            npcAnchor.entity = victim;
            npcAnchor.origin = {pose.origin[0], pose.origin[1], pose.origin[2] + 54.0f};
            anchor = &npcAnchor;
          }
        }
      }
      if (!anchor) continue;
      const float age = static_cast<float>((sceneEntryTick - event.tick) / tickRate);
      float alpha = std::clamp((0.9f - age) / 0.2f, 0.0f, 1.0f);
      std::pair<std::int32_t, unsigned>* hitEntry = nullptr;
      bool newest = false;
      if (anchor->entity > 0 && static_cast<std::size_t>(anchor->entity) < newerPlayerHits.size()) {
        const std::size_t slot = static_cast<std::size_t>(anchor->entity);
        newest = !hasNewerPlayerHit[slot];
        if (newest) {
          hasNewerPlayerHit[slot] = true;
          newerPlayerHits[slot] = {event.tick, 0u};
        }
        hitEntry = &newerPlayerHits[slot];
      } else {
        auto [entry, ins] = newerNpcHits.try_emplace(anchor->entity, event.tick, 0u);
        newest = ins;
        hitEntry = &entry->second;
      }
      const unsigned column = hitEntry->second++;
      if (!stackDamageNumbers && !newest) {
        const float fadeAge = static_cast<float>((sceneEntryTick - hitEntry->first) / tickRate);
        alpha = (std::min)(alpha, std::clamp(1.0f - fadeAge / 0.1f, 0.0f, 1.0f));
      }
      hitEntry->first = event.tick;
      if (!(alpha > 0.0f)) continue;
      // TF2-style hud_combattext_batching: when stacking is off, accumulate rapid hits on the same target.
      bool mergedIntoBatch = false;
      if (!stackDamageNumbers && !event.isHeal) {
        for (auto& existing : sceneText) {
          if (existing.entity == anchor->entity && existing.attackerEntity == attackerEntity
              && existing.attackerUnknown == event.attackerUnknown
              && !existing.isHeal
              && !existing.text.empty() && (existing.text[0] == '-' || (existing.text[0] >= '0' && existing.text[0] <= '9'))) {
            int prevVal = 0;
            const char* numStart = existing.text[0] == '-' ? existing.text.data() + 1 : existing.text.data();
            const auto [pEnd, pErr] = std::from_chars(numStart, existing.text.data() + existing.text.size(), prevVal);
            if (pErr == std::errc{} && pEnd == existing.text.data() + existing.text.size()) {
              const int totalDmg = prevVal + damage;
              existing.text = "-" + std::to_string(totalDmg);
              if (event.crit || totalDmg >= 90) {
                existing.colour[0] = 1.0f; existing.colour[1] = 0.34f; existing.colour[2] = 0.22f;
              }
              existing.colour[3] = (std::max)(existing.colour[3], alpha * alpha * (3.0f - 2.0f * alpha));
              mergedIntoBatch = true;
              break;
            }
          }
        }
      }
      if (mergedIntoBatch) continue;
      auto& label = sceneText.emplace_back();
      label.origin = anchor->origin;
      label.entity = anchor->entity;
      label.attackerEntity = attackerEntity;
      label.attackerUnknown = event.attackerUnknown;
      label.isHeal = event.isHeal;
      if (event.isHeal) {
        label.text = "+" + std::to_string(damage);
        label.colour[0] = 0.28f; label.colour[1] = 0.96f; label.colour[2] = 0.42f;
      } else {
        label.text = "-" + std::to_string(damage);
        if (event.crit || damage >= 90) {
        label.colour[0] = 1.0f; label.colour[1] = 0.34f; label.colour[2] = 0.22f;
        } else if (event.minicrit) {
        label.colour[0] = 1.0f; label.colour[1] = 0.88f; label.colour[2] = 0.24f;
        } else {
        label.colour[0] = 1.0f; label.colour[1] = 0.82f; label.colour[2] = 0.42f;
        }
      }
      label.colour[3] = alpha * alpha * (3.0f - 2.0f * alpha);
      label.offsetY = -16.0f - age * 28.0f - 19.0f * static_cast<float>(column);
      if (!event.isHeal && renderer.settings().critHitText && (event.crit || event.minicrit)) {
        auto& critLabel = sceneText.emplace_back();
        critLabel.origin = anchor->origin;
        critLabel.entity = anchor->entity;
        critLabel.attackerEntity = attackerEntity;
        critLabel.attackerUnknown = event.attackerUnknown;
        critLabel.text = event.crit ? "CRITICAL HIT!" : "MINI-CRIT!";
        critLabel.colour[0] = event.crit ? 1.0f : 1.0f;
        critLabel.colour[1] = event.crit ? 0.22f : 0.85f;
        critLabel.colour[2] = event.crit ? 0.22f : 0.22f;
        critLabel.colour[3] = label.colour[3];
        critLabel.offsetY = label.offsetY - 16.0f;
      }
    }
  }
  renderer.setSceneText(std::move(sceneText));
}

void hudSetBroadcast(bool enabled) { g_hudBroadcast = enabled; }
void hudSetBroadcastViewport(const RECT& viewport) { g_hudBroadcastViewport = viewport; }
void hudSetCrosshairViewport(const RECT& viewport) { g_hudCrosshairViewport = viewport; }
static bool g_hudThirdPerson = false;
void hudSetThirdPerson(bool thirdPerson) { g_hudThirdPerson = thirdPerson; }
void hudApplyWorkspaceOverlays(HWND window, const PlaybackHudState* vitals,
    const DemoNetworkSummary& summary, std::int32_t observedEntity, std::int32_t playbackTick) {
  g_workspaceObservedEntity = observedEntity;
  if (!g_renderer) return;
  const bool overviewOpen = tf2::native::mapOverviewOpen();
  auto primitives = overviewOpen ? g_workspaceMapPrimitives
    : g_hudBroadcast ? g_workspaceBroadcastPrimitives
    : std::vector<tf2::native::Renderer::HudPrimitive>{};
  if (!overviewOpen) {
    const auto& timeline = tf2::native::main_internal::uiShellMatchTimeline();
    ensureKillfeedIconsLoaded(timeline, g_renderer);
    const auto feed = tf2::native::buildUiShellKillfeedRows(
      timeline, playbackTick, 66.6667, observedEntity, -1,
      g_killfeedAssetsOk ? &g_modTextureIndex : nullptr);
    const float vpH = static_cast<float>(g_hudBroadcastViewport.bottom - g_hudBroadcastViewport.top);
    const float kfScale = vpH > 100.0f ? std::clamp(vpH / 1080.0f, 0.72f, 1.0f) : 1.0f;
    tf2::native::UiShellKillfeedLayout kfLayout;
    kfLayout.anchorRight = static_cast<float>(g_hudBroadcastViewport.right) - 12.0f;
    kfLayout.startY = static_cast<float>(g_hudBroadcastViewport.top) + 12.0f;
    kfLayout.minLeft = static_cast<float>(g_hudBroadcastViewport.left) + 12.0f;
    kfLayout.avoidLeft = g_hudBroadcast ? g_workspaceBroadcastAvoidLeft : 0.0f;
    kfLayout.scale = kfScale;
    std::vector<tf2::native::UiShellOverlayShape> kfShapes;
    g_killfeedHitRects.clear();
    tf2::native::appendUiShellKillfeedShapes(kfShapes, feed, kfLayout,
      g_killIconAtlas.empty() ? nullptr : &g_killIconAtlas, &g_killfeedHitRects);
    appendUiShellShapes(kfShapes, primitives);
    hudAppendCrosshair(window, primitives);
  }
  if (vitals && !overviewOpen) {
    const auto name = hudLiveResolveName(summary, observedEntity, playbackTick);
    std::vector<tf2::native::UiShellOverlayShape> shapes;
    const RECT& viewport = g_hudCrosshairViewport.right > g_hudCrosshairViewport.left
      ? g_hudCrosshairViewport : g_hudBroadcastViewport;
    tf2::native::appendUiShellPlayerVitals(shapes, viewport, *vitals,
      name.known ? name.display : std::string{}, true, g_hudThirdPerson);
    appendUiShellShapes(shapes, primitives);
  }
  if (!primitives.empty()) g_renderer->setHudPrimitives(primitives);
  g_renderer->setHudEnabled(!primitives.empty());
}
bool hudBroadcastEnabled() { return g_hudBroadcast; }
std::int32_t hudBroadcastHitTestPlayer(int clientX, int clientY) {
  for (const auto& row : g_broadcastHudHitRows) {
    if (clientX >= row.left && clientX < row.right
        && clientY >= row.top && clientY < row.bottom) {
      return row.entity;
    }
  }
  return -1;
}
std::int32_t hudKillfeedHitTestPlayer(int clientX, int clientY, bool victim) {
  const float x = static_cast<float>(clientX);
  const float y = static_cast<float>(clientY);
  for (const auto& row : g_killfeedHitRects) {
    if (x >= row.left && x < row.right && y >= row.top && y < row.bottom) {
      if (victim) return row.victimEntity >= 1 ? row.victimEntity : row.attackerEntity;
      return row.attackerEntity >= 1 ? row.attackerEntity : row.victimEntity;
    }
  }
  return -1;
}
void hudSetBroadcastFx(const tf2::native::GameplayFxReading* reading) {
  g_hudBroadcastFx = reading;
}

void hudSetCrosshairActive(bool active, HWND window) {
  int vpX = 0;
  int vpY = 0;
  int w = 1280;
  int h = 720;
  hudCrosshairBounds(window, vpX, vpY, w, h);
  if (active != g_hudCrosshairActive) {
    g_hudCrosshairActive = active;
    g_hudCrosshairNeedsPush = true;
    if (!active && g_hudCrosshairTraceHasState && g_hudCrosshairTraceActive) {
      g_hudCrosshairTraceActive = false;
      traceFmt("hud: crosshair active=0 primitives=0");
    }
  } else if (active && (w != g_hudCrosshairLastClientW || h != g_hudCrosshairLastClientH)) {
    g_hudCrosshairNeedsPush = true;
  }
}

void hudApplyLive(HWND window, bool evidenceRun, bool hudOff, bool hudLive,
    const std::string& mapName,
    const tf2::native::main_internal::PlaybackState& playback,
    const tf2::native::PlaybackHudState& target,
    const std::vector<tf2::native::EntityState>& states,
    const tf2::native::DemoNetworkSummary& summary,
    std::int32_t relayEntity, bool relayValid, std::int32_t serverTick) {
  // window is used below: the minimap panel asks it for the client rectangle it
  // lays itself out in (E9). It was unused before the panel existed.
  if (!g_renderer) return;
  // While the T67 probe runs it owns the primitive list. Two writers would make
  // the probe's pixel assertions depend on whether this build also has a readout.
  if (g_hudTextTest || g_hudFontTest) return;
  const bool workspace = g_hudBroadcastViewport.right > g_hudBroadcastViewport.left;
  if (workspace && !g_hudBroadcast && !tf2::native::mapOverviewOpen()) {
    if (g_hudLiveActive) {
      g_hudLiveActive = false;
      g_hudLivePrimitives.clear();
      g_hudLiveExtraPrimitives.clear();
      g_hudLiveLastKey.clear();
    }
    return;
  }
  hudLiveRegisterSummary();
  ++g_hudLiveCalls;
  // The imported layout's label tokens are answered from the SAME reader the
  // readout prints, and they are filled BEFORE the suppression branch below: the
  // run that photographs an imported layout is exactly the run whose readout is
  // suppressed, and a panel that fell back to "%Health%" because the readout
  // happened to be off would be a reading that depended on an unrelated switch.
  g_hudPanelValues.health = target.healthKnown ? std::to_string(target.health) : std::string();
  g_hudPanelValues.clip = target.clipKnown ? std::to_string(target.clip) : std::string();
  g_hudPanelValues.team = target.teamKnown ? hudLiveTeamName(target.team) : std::string();
  g_hudPanelValues.className = target.classKnown ? hudLiveClassName(target.playerClass) : std::string();
  // The suppression is decided by the run's mode, never by "the last frame drew
  // something": a capture run has exactly one sampled frame, so a readout that was
  // painted on frame N-1 and cleared on frame N would still leave nothing on the
  // frame under comparison -- but only by accident. Here it is never painted.
  // An explicit --overview-open is a request for pixels on the same footing as
  // --hud-live: the map panel is the thing such a run exists to photograph, so
  // suppressing it would leave an evidence run with a blank screen. Every other
  // evidence run keeps the mode rule above. The readout rides along on these
  // runs, which is why only the overview gate passes the flag.
  // E9, 2026-11-21: --hud-minimap is on that same footing. The minimap panel is
  // the thing a `--hud-minimap` evidence run exists to photograph, and the frame it
  // draws is pushed ONLY when the switch was passed (main.cpp minimapHudSetFrame),
  // so minimapHudFramePushed() answers "this run asked for the panel". Before this
  // term the switch was silently dead in every capture run: the frame was pushed,
  // then the readout's suppression returned before hudMinimapCompose ever ran, and
  // the capture came out byte-identical to a run with no --hud-minimap at all
  // (measured: hd-hudminimap-pg-3000.bmp and hd-pg-3000.bmp, same md5
  // 9a798a63536660c85c664a726dec672d). The readout rides along, exactly as it does
  // for --overview-open.
  // H1 (2026-11-23): --hud-broadcast sits on that same footing. The overlay is the
  // thing such a run exists to photograph; suppressing it would leave a gate
  // comparing an empty screen against an empty screen.
  const bool shellFs = tf2::native::main_internal::uiShellFullscreenActive();
  const char* shellHideReason = hudOff ? "cli-hud-off" : "hud-toggle";
  if (shellFs && (hudOff || !tf2::native::main_internal::uiShellFullscreenHudVisible())) {
    if (g_shellFsLastActive != 0 || g_shellFsLastReason != shellHideReason) {
      g_shellFsLastActive = 0;
      g_shellFsLastReason = shellHideReason;
      traceFmt("ui: shell fullscreen-overlay active=0 reason=%s", shellHideReason);
    }
    if (g_hudCrosshairActive) hudSetCrosshairActive(false, window);
    const bool liveWasActive = g_hudLiveActive;
    if (g_hudLiveActive) {
      g_hudLiveActive = false;
      g_hudLivePrimitives.clear();
      g_hudLiveExtraPrimitives.clear();
      g_hudLiveLastKey.clear();
      g_hudVitalsLastText.clear();
    }
    if (liveWasActive || g_hudCrosshairNeedsPush || g_renderer->hudEnabled()) {
      hudApplyRects(window);
    }
    return;
  }
  const bool suppressed = hudOff || (evidenceRun && !hudLive
    && !tf2::native::mapOverviewOpen() && !tf2::native::minimapHudFramePushed()
    && !g_hudBroadcast && !shellFs);
  if (suppressed) {
    if (!g_hudLiveOffReported) {
      g_hudLiveOffReported = true;
      traceFmt("hud: live enabled=0 reason=%s drawn=0",
        hudOff ? "cli-hud-off" : "evidence-run");
    }
    if (hudOff && g_hudCrosshairActive) {
      hudSetCrosshairActive(false, window);
    }
    const bool liveWasActive = g_hudLiveActive;
    if (g_hudLiveActive) {
      g_hudLiveActive = false;
      g_hudLivePrimitives.clear();
      g_hudLiveLastKey.clear();
      g_hudVitalsLastText.clear();
    }
    if (liveWasActive || g_hudCrosshairNeedsPush) {
      hudApplyRects(window);
    }
    return;
  }
  const HudLiveReading reading = hudLiveRead(states, summary, serverTick, playback.tickRate);
  // Four counters, one per thing that can be missing from a frame. A frame that
  // shows "?" must be countable, or the question mark is decoration.
  if (!reading.roundTimerKnown) ++g_hudLiveTimerFallback;
  if (!reading.redKnown || !reading.bluKnown) ++g_hudLiveScoreMissing;
  if (!target.healthKnown && !target.teamKnown && !target.classKnown) ++g_hudLiveTargetAbsent;
  // T126: THE NAME BELONGS TO THE PLAYER THE CAMERA IS WATCHING, NOT TO THE
  // DEMO'S VIEW ENTITY. summary.lastViewEntity is written once, by the signon
  // svc_SetView (demo_header_net.cpp), so it names the recording's own view --
  // for a SourceTV demo that is the spectator, not the player on screen. Measured
  // on this gate's demo, the reading said name=MatchaTV at playback ticks 0 and
  // 1043 while the relay decision (native/include/spectate_target.h) had already
  // put the camera behind entity 2 (advance.trace:493 spectate target=2 vs :3033
  // nameEntity=1). The director is the frame's own answer to "who is being
  // watched", so main.cpp hands it in beside the rest of the frame state, and the
  // decoder lookup itself is untouched: entity -> slot -> (slot, tick) -> name.
  //
  // Falling back is a READING, not a silent rescue. When the relay has no target
  // yet, or has one the userinfo table cannot name at this tick, the readout keeps
  // the demo's view entity -- the only target the recording itself names -- and
  // says nameFallback=1. That is what lets a gate tell "the name follows the
  // camera" from "the name is lastViewEntity again" instead of inferring it from
  // the absence of a line.
  const bool relayUsable = relayValid && relayEntity >= 1;
  HudLiveName name = hudLiveResolveName(summary,
    relayUsable ? relayEntity : summary.lastViewEntity, playback.tick);
  bool nameFallback = false;
  if (!relayUsable) {
    // No relay decision on this frame (pre-snapshot): the view entity above is
    // exactly the fallback, and a gate should be able to see that it was taken.
    nameFallback = true;
  } else if (!name.known && static_cast<std::uint32_t>(relayEntity) != summary.lastViewEntity) {
    const HudLiveName viewName = hudLiveResolveName(summary, summary.lastViewEntity, playback.tick);
    if (viewName.known) {
      name = viewName;
      nameFallback = true;
    }
  }
  if (nameFallback) ++g_hudLiveNameFallbacks;
  // Printed on change, not per frame: the relay holds one target for thousands of
  // ticks, and this file's traces are change-driven for exactly that reason. The
  // tuple is what a reader needs -- which entity the name was asked of, which slot
  // the decoder assigned it, whether a name came back, and whether the view entity
  // had to stand in -- so a change in any one of the four is the line.
  const int nameKnownValue = name.known ? 1 : 0;
  const int nameFallbackValue = nameFallback ? 1 : 0;
  if (!g_hudNameHaveReading || name.entity != g_hudNameLastEntity
      || name.slot != g_hudNameLastSlot || nameKnownValue != g_hudNameLastKnown
      || nameFallbackValue != g_hudNameLastFallback) {
    g_hudNameHaveReading = true;
    g_hudNameLastEntity = name.entity;
    g_hudNameLastSlot = name.slot;
    g_hudNameLastKnown = nameKnownValue;
    g_hudNameLastFallback = nameFallbackValue;
    traceFmt("hud: name nameEntity=%d nameSlot=%d nameKnown=%d nameFallback=%d"
      " nameReason=%s nameSlug=%s nameDisplay=\"%s\" relay=%d relayValid=%d",
      static_cast<int>(name.entity), static_cast<int>(name.slot), nameKnownValue,
      nameFallbackValue, name.reason, name.slug.c_str(), name.display.c_str(),
      static_cast<int>(relayUsable ? relayEntity : -1), relayValid ? 1 : 0);
  }
  if (!name.known) ++g_hudLiveNameMissing;  // every frame that asks for a name and cannot have one
  const HudLiveText text = hudLiveCompose(playback, target, reading, name);
  // The three lines and where they go: lines 1-2 centred on the client, line 3 at
  // the left margin. Computed before the panel composes because the panel's
  // overlap rule needs the readout's rectangle as an input.
  const std::string lines[3] = { text.time, text.score, text.target };
  const HudLiveLayout layout = hudLiveLayoutFor(window, lines);
  // E9: the panel is composed from the same frame as the text, after the
  // suppression branch above -- a suppressed run never publishes a minimap
  // reading that a gate could mistake for pixels the frame does not have.
  // E11: the 250px map-overview panel supersedes the 160px panel while it is open,
  // so only one of the two ever contributes shapes. Composing the old panel and
  // then dropping its shapes would still cost the linework build every frame.
  const bool overviewOpen = tf2::native::mapOverviewOpen();
  HudMinimapDraw minimap;
  if (!overviewOpen && (!shellFs || tf2::native::fullscreenMinimapEnabled())) {
    minimap = hudMinimapCompose(window);
  }
  tf2::native::OverviewDraw overview;
  g_workspaceMapPrimitives.clear();
  if (overviewOpen) {
    const std::int32_t overviewServerTick =
      playback.tick + tf2::native::main_internal::uiShellMatchTimeline().serverToEntryOffset;
    tf2::native::OverviewInput overviewInput = tf2::native::mapOverviewBuildInput(
      states, summary, mapName, 0, 0, overviewServerTick, playback.tickRate,
      hudRecordingClassification());
    // The readout block, so the panel can drop itself rather than overlap it.
    overviewInput.sceneViewport = g_hudBroadcastViewport;
    if (shellFs) GetClientRect(window, &overviewInput.sceneViewport);
    overviewInput.readoutX = layout.regionX;
    overviewInput.readoutY = static_cast<int>(kHudLiveY);
    overviewInput.readoutW = layout.regionW;
    overviewInput.readoutH = static_cast<int>(kHudLiveLineHeight * 2.0f + kHudLiveCell);
    // g_renderer is the device the basemap texture uploads into; the compose
    // call is the only place that knows both the panel and the GPU.
    if (overviewInput.sceneViewport.right > overviewInput.sceneViewport.left) {
      overviewInput.readoutW = 0;
      overviewInput.readoutH = 0;
    }
    overview = tf2::native::mapOverviewCompose(window, overviewInput, g_renderer);
    g_workspaceMapPrimitives = overview.primitives;
  }
  // I6 step 2: the match timeline strip, along the bottom of the client. Composed
  // from THIS frame's playback tick, so the playhead is where the player is, and it
  // gives way to the minimap panel when that panel is on screen.
  int timelineClientW = 1280;
  int timelineClientH = 720;
  {
    RECT client{};
    if (window != nullptr && GetClientRect(window, &client)) {
      timelineClientW = static_cast<int>(client.right);
      timelineClientH = static_cast<int>(client.bottom);
    }
  }
  // H1 (2026-11-23, UI shell design section 7): the broadcast overlay. Composed
  // from THIS frame's overview rows -- mapOverviewBuildInput is the one reader of
  // player state -- and from the live readout's scores and clock, so the overlay
  // and the readout cannot disagree about a number. Never composed unless the
  // switch asked for it: a plain launch pays nothing and stays byte-identical.
  const std::string_view mode = (shellFs || g_hudBroadcast)
    ? hudGameMode(states, summary, mapName) : "";
  const auto controlPoints = (shellFs || g_hudBroadcast)
    ? hudReadControlPoints(states, mapName, mode) : std::vector<tf2::native::UiShellControlPoint>{};
  const auto payloadCarts = ((shellFs || g_hudBroadcast) && mode == "Payload")
    ? hudReadPayloadCarts(states, summary, serverTick, playback.tickRate)
    : std::vector<tf2::native::UiShellPayloadCart>{};
  tf2::native::BroadcastHudDraw broadcast;
  g_workspaceBroadcastPrimitives.clear();
  g_workspaceBroadcastAvoidLeft = 0.0f;
  g_broadcastHudHitRows.clear();
  if ((g_hudBroadcast || shellFs) && !overviewOpen) {
    tf2::native::BroadcastHudInput broadcastInput;
    broadcastInput.fullscreenLayout = shellFs;
    broadcastInput.clientWidth = timelineClientW;
    broadcastInput.clientHeight = timelineClientH;
    const bool workspaceBroadcast = g_hudBroadcastViewport.right > g_hudBroadcastViewport.left
      && g_hudBroadcastViewport.bottom > g_hudBroadcastViewport.top;
    if (workspaceBroadcast) {
      broadcastInput.clientWidth = g_hudBroadcastViewport.right - g_hudBroadcastViewport.left;
      broadcastInput.clientHeight = g_hudBroadcastViewport.bottom - g_hudBroadcastViewport.top;
    }
    broadcastInput.mapName = mapName;
    if (!mode.empty()) broadcastInput.modeHint = mapName + " | " + std::string(mode);
    broadcastInput.modeLabel = hudShortModeBadge(mode, controlPoints.size());
    if (shellFs) {
      broadcastInput.observedEntity = name.entity >= 1
        ? static_cast<std::int32_t>(name.entity) : -1;
      broadcastInput.showObservedCard = false;
      broadcastInput.observedNameKnown = name.known && !nameFallback;
      broadcastInput.observedName = broadcastInput.observedNameKnown ? name.display : std::string{};
      broadcastInput.observedClipKnown = target.clipKnown;
      broadcastInput.observedClip = target.clip;
      broadcastInput.observedReserveKnown = target.reserveAmmoKnown;
      broadcastInput.observedReserve = target.reserveAmmo;
      broadcastInput.observedClassLabel = target.classKnown
        ? hudLiveClassName(target.playerClass) : std::string{};
    } else if (workspaceBroadcast) {
      broadcastInput.observedEntity = g_workspaceObservedEntity;
      broadcastInput.showObservedCard = false;
    }
    broadcastInput.live.roundTimerKnown = reading.roundTimerKnown;
    broadcastInput.live.roundTimerSeconds = reading.roundTimerSeconds;
    broadcastInput.live.roundTimerPaused = reading.roundTimerPaused;
    broadcastInput.live.redKnown = reading.redKnown;
    broadcastInput.live.red = reading.red;
    broadcastInput.live.bluKnown = reading.bluKnown;
    broadcastInput.live.blu = reading.blu;
    if (shellFs) {
      broadcastInput.live.redTeamName = reading.redTeamName;
      broadcastInput.live.bluTeamName = reading.bluTeamName;
      const auto& timeline = tf2::native::main_internal::uiShellMatchTimeline();
      const auto tick = playback.tick + timeline.serverToEntryOffset;
      const auto round = std::upper_bound(timeline.rounds.begin(), timeline.rounds.end(), tick,
        [](std::int32_t value, const auto& candidate) { return value < candidate.startServerTick; });
      if (round != timeline.rounds.begin()) {
        broadcastInput.roundNumber = std::prev(round)->index + 1;
      }
    }
    const std::int32_t broadcastServerTick =
      playback.tick + tf2::native::main_internal::uiShellMatchTimeline().serverToEntryOffset;
    broadcastInput.players = tf2::native::mapOverviewBuildInput(states, summary, mapName,
      timelineClientW, timelineClientH, broadcastServerTick, playback.tickRate,
      hudRecordingClassification()).players;
    if (g_hudBroadcastFx != nullptr) {
      if (playback.tick < g_hudUberLastServerTick) g_hudUberStartedTick.clear();
      g_hudUberLastServerTick = playback.tick;
      broadcastInput.mediguns.reserve(g_hudBroadcastFx->mediguns.size());
      for (const tf2::native::FxMedigun& gun : g_hudBroadcastFx->mediguns) {
        tf2::native::BroadcastHudMedigun entry;
        entry.entity = gun.entity;
        entry.owner = gun.owner;
        entry.target = gun.target;
        entry.chargeRelease = gun.chargeRelease;
        entry.chargeKnown = gun.hasChargeLevel;
        entry.chargeLevel = gun.chargeLevel;
        entry.kind = static_cast<int>(gun.kind);
        // The countdown: an 8 s uber from the rising edge, clamped at zero for a
        // release flag that outlives the charge (the demo can hold it).
        const std::int32_t key = gun.owner >= 0 ? gun.owner : gun.entity;
        if (gun.chargeRelease) {
          auto started = g_hudUberStartedTick.find(key);
          if (started == g_hudUberStartedTick.end()) {
            started = g_hudUberStartedTick.emplace(key, playback.tick).first;
          }
          if (playback.tickRate > 1.0) {
            const double elapsed = static_cast<double>(playback.tick - started->second)
              / playback.tickRate;
            entry.uberSeconds = elapsed < 8.0 ? 8.0 - elapsed : 0.0;
          }
        } else {
          g_hudUberStartedTick.erase(key);
        }
        broadcastInput.mediguns.push_back(entry);
      }
    }
    broadcastInput.serverTick = playback.tick;
    broadcastInput.tickRate = playback.tickRate;
    broadcast = tf2::native::broadcastHudCompose(broadcastInput);
    if (broadcast.visible) {
      const int offsetX = workspaceBroadcast ? static_cast<int>(g_hudBroadcastViewport.left) : 0;
      const int offsetY = workspaceBroadcast ? static_cast<int>(g_hudBroadcastViewport.top) : 0;
      g_broadcastHudHitRows.reserve(broadcast.rows.size());
      for (const auto& row : broadcast.rows) {
        if (!row.placed || row.entity < 1) continue;
        g_broadcastHudHitRows.push_back({
          row.entity,
          offsetX + row.x,
          offsetY + row.y,
          offsetX + row.x + row.w,
          offsetY + row.y + row.h
        });
      }
    }
    if (workspaceBroadcast) {
      if (broadcast.visible && broadcast.redRows > 0) {
        g_workspaceBroadcastAvoidLeft =
          static_cast<float>(g_hudBroadcastViewport.left + broadcast.redX);
      }
      std::vector<tf2::native::UiShellOverlayShape> shapes;
      if (!payloadCarts.empty()) {
        tf2::native::appendUiShellPayloadTrack(shapes, payloadCarts, broadcastInput.clientWidth,
          broadcastInput.clientHeight, static_cast<float>(broadcastInput.clientHeight));
      } else {
        tf2::native::appendUiShellControlPoints(shapes, controlPoints, broadcastInput.clientWidth,
          broadcastInput.clientHeight, static_cast<float>(broadcastInput.clientHeight));
      }
      appendUiShellShapes(shapes, broadcast.primitives);
      g_workspaceBroadcastPrimitives = broadcast.primitives;
      for (auto& primitive : g_workspaceBroadcastPrimitives) {
        primitive.x += static_cast<float>(g_hudBroadcastViewport.left);
        primitive.y += static_cast<float>(g_hudBroadcastViewport.top);
      }
    }
  }
  tf2::native::TimelineHudStrip timelineStrip;
  if (g_hudMatchTimeline.valid && !shellFs) {
    tf2::native::TimelineHudAvoidRect timelineAvoid;
    if (!minimap.primitives.empty()) {
      const tf2::native::HudPanelRect panel = hudMinimapPanelRect(window);
      if (panel.placed) {
        timelineAvoid.x = static_cast<float>(panel.x);
        timelineAvoid.y = static_cast<float>(panel.y);
        timelineAvoid.w = static_cast<float>(panel.w);
        timelineAvoid.h = static_cast<float>(panel.h);
        timelineAvoid.placed = true;
      }
    }
    // A3b: the row's focus, or an unfocused strip (which draws exactly what A3 did).
    tf2::native::TimelineHudFocus timelineFocus;
    if (g_hudTimelineFocusIndex >= 0
        && g_hudTimelineFocusIndex < static_cast<int>(g_hudTimelineAnomalies.size())) {
      const tf2::native::TimelineHudAnomaly& focused =
          g_hudTimelineAnomalies[static_cast<std::size_t>(g_hudTimelineFocusIndex)];
      timelineFocus.valid = true;
      timelineFocus.kind = focused.kind;
      timelineFocus.startTick = focused.startTick;
      timelineFocus.endTick = focused.endTick;
    }
    // A4: the follow-only layers. The view is derived from the census for the entity
    // followed THIS frame, and only redone when the census or the entity changed: the
    // derivation walks every tick of the recording.
    tf2::native::TimelineHudView timelineView;
    if (g_hudTimelineCensusValid && g_hudTimelineFollowEntity >= 0
        && g_hudMatchTimeline.valid
        && g_hudMatchTimeline.lastServerTick > g_hudMatchTimeline.firstServerTick) {
      if (g_hudTimelineViewRevision != g_hudTimelineCensusRevision
          || g_hudTimelineView.entity != g_hudTimelineFollowEntity) {
        g_hudTimelineView = tf2::native::buildMotionViewHistory(g_hudTimelineCensus,
            g_hudTimelineFollowEntity, g_hudMatchTimeline.firstServerTick,
            g_hudMatchTimeline.lastServerTick);
        g_hudTimelineViewRevision = g_hudTimelineCensusRevision;
      }
      timelineView = tf2::native::timelineHudViewFromHistory(g_hudTimelineView);
    }
    timelineStrip = tf2::native::composeTimelineStrip(g_hudMatchTimeline,
        timelineClientW, timelineClientH, playback.tick, timelineAvoid, 0.0f,
        g_hudTimelineAnomalies, timelineFocus, timelineView);
    g_hudTimelineStrip = timelineStrip;
    if (timelineStrip.visible) {
      const HudTimelineTraceState& last = g_hudTimelineTrace;
      if (last.revision != g_hudMatchTimelineRevision || last.clientW != timelineClientW
          || last.clientH != timelineClientH || last.visible != 1
          || last.bands != timelineStrip.bands.size()
          || last.viewEntity != timelineStrip.viewEntity
          || last.presenceRuns != timelineStrip.presenceRuns
          || last.viewTurns != timelineStrip.viewTurns) {
        traceFmt("timeline: hud visible=1 revision=%llu client=%dx%d rounds=%zu"
          " shapes=%zu red=%zu blu=%zu unknown=%zu anomalies=%zu stalls=%zu"
          " teleports=%zu hints=%zu before=%zu after=%zu x=%d y=%d w=%d h=%d"
          " focus=%d cells=%zu anomalyCells=%zu hintCells=%zu cellW=%d cellsY=%d"
          " view=%d viewEntity=%d presenceRuns=%zu presenceAlive=%zu presenceDead=%zu"
          " turns=%zu turnsOver=%zu maxDeg=%d",
          static_cast<unsigned long long>(g_hudMatchTimelineRevision),
          timelineClientW, timelineClientH, timelineStrip.bands.size(),
          timelineStrip.shapes, timelineStrip.ticksRed, timelineStrip.ticksBlu,
          timelineStrip.ticksUnknown, timelineStrip.anomalyBlocks, timelineStrip.stalls,
          timelineStrip.teleports, timelineStrip.anomalyHints,
          timelineStrip.marksBefore, timelineStrip.marksAfter,
          static_cast<int>(timelineStrip.x),
          static_cast<int>(timelineStrip.y), static_cast<int>(timelineStrip.w),
          static_cast<int>(timelineStrip.h),
          timelineStrip.focusValid ? 1 : 0, timelineStrip.cells,
          timelineStrip.anomalyCells, timelineStrip.hintCells,
          static_cast<int>(std::lround(timelineStrip.cellW)),
          static_cast<int>(std::lround(timelineStrip.cellsY)),
          timelineStrip.viewValid ? 1 : 0, timelineStrip.viewEntity,
          timelineStrip.presenceRuns, timelineStrip.presenceAlive,
          timelineStrip.presenceDead, timelineStrip.viewTurns, timelineStrip.viewTurnsOver,
          static_cast<int>(std::lround(timelineStrip.viewMaxDegrees)));
        g_hudTimelineTrace.revision = g_hudMatchTimelineRevision;
        g_hudTimelineTrace.clientW = timelineClientW;
        g_hudTimelineTrace.clientH = timelineClientH;
        g_hudTimelineTrace.visible = 1;
        g_hudTimelineTrace.bands = timelineStrip.bands.size();
        g_hudTimelineTrace.viewEntity = timelineStrip.viewEntity;
        g_hudTimelineTrace.presenceRuns = timelineStrip.presenceRuns;
        g_hudTimelineTrace.viewTurns = timelineStrip.viewTurns;
      }
    }
  }
  std::string key = text.time;
  key += '\n';
  key += text.score;
  key += '\n';
  key += text.target;
  key += '\n';
  key += text.source;
  // E9: the panel joins the key only when the switch asked for it. With the switch
  // off the signature is empty and the key is byte-for-byte the one this readout
  // has always built; with it on, a camera move that changes no text still
  // republishes -- which is the whole point of a map beside a readout.
  if (!minimap.signature.empty()) {
    key += '\n';
    key += minimap.signature;
  }
  if (!overview.signature.empty()) {
    key += '\n';
    key += overview.signature;
  }
  // H1: the overlay's signature carries its scores, clock, roster and charges, so a
  // health tick or a charge percent republishes and a still frame does not.
  if (broadcast.active && !broadcast.signature.empty()) {
    key += '\n';
    key += "broadcast:";
    key += broadcast.signature;
  }
  // I6: a visible strip makes the playhead part of the frame, so the readout must
  // republish as it moves. Only a VISIBLE strip joins the key: with no analysis the
  // key is byte-for-byte the one this file built before the strip existed.
  if (timelineStrip.visible) {
    key += '\n';
    key += "timeline:";
    key += std::to_string(g_hudMatchTimelineRevision);
    key += ':';
    key += std::to_string(timelineStrip.playheadServerTick);
    key += ':';
    key += std::to_string(timelineClientW);
  }
  if (g_hudCrosshairActive) {
    int chW = 1280;
    int chH = 720;
    hudClientDimensions(window, chW, chH);
    key += '\n';
    key += "crosshair:1:";
    key += std::to_string(chW);
    key += 'x';
    key += std::to_string(chH);
  }
  // T120 §17.3: the health/ammo line under the crosshair. It is a function of
  // the observed player, not of the clock, so it joins the change key: without
  // this, a hit that changed only HP would leave the old number under the
  // crosshair until the clock moved. The rect joins the key too -- it is derived
  // from the crosshair's measured geometry, so a resize that moves the box has
  // to move the text with it. Fullscreen is excluded: the overlay at :2678 draws
  // this same reading centred on the crosshair, and stacking the two would print
  // it twice on top of itself.
  std::string vitalsText;
  HudVitalsRect vitalsRect;
  if (hudLive && !shellFs && !workspace && !overviewOpen) {
    vitalsText = hudVitalsLine(target, '?');
    hudVitalsRectFor(window, vitalsText, vitalsRect);
    key += "\nvitals:";
    key += vitalsText;
    key += ':';
    key += std::to_string(vitalsRect.x);
    key += ',';
    key += std::to_string(vitalsRect.y);
    key += ',';
    key += std::to_string(vitalsRect.w);
    key += 'x';
    key += std::to_string(vitalsRect.h);
  }
  tf2::native::UiShellFullscreenOverlayDraw fsOverlay;
  if (shellFs) {
    tf2::native::UiShellFullscreenOverlayInput fsIn;
    fsIn.clientW = timelineClientW;
    fsIn.clientH = timelineClientH;
    fsIn.hudVisible = true;
    fsIn.broadcastActive = overviewOpen || (broadcast.active && broadcast.visible);
    fsIn.playbackTick = playback.tick;
    fsIn.totalPlaybackTicks = playback.endTick;
    fsIn.tickRate = playback.tickRate;
    fsIn.playing = !playback.paused;
    fsIn.speed = playback.speed;
    fsIn.barIdleMs = evidenceRun ? 0 : tf2::native::main_internal::uiShellFullscreenBarIdleMs();
    fsIn.barPinnedVisible = evidenceRun
      || tf2::native::main_internal::uiShellFullscreenBarHoverPinned();
    fsIn.redScoreKnown = reading.redKnown;
    fsIn.redScore = reading.red;
    fsIn.bluScoreKnown = reading.bluKnown;
    fsIn.bluScore = reading.blu;
    fsIn.redTeamName = reading.redTeamName;
    fsIn.bluTeamName = reading.bluTeamName;
    key += "\nfullscreen-teams:" + reading.redTeamName + '\n' + reading.bluTeamName;
    fsIn.roundClockKnown = reading.roundTimerKnown;
    fsIn.roundClockSeconds = reading.roundTimerSeconds;
    fsIn.roundTimerPaused = reading.roundTimerPaused;
    fsIn.gameMode = std::string(mode);
    if (mode == "KOTH") {
      const auto koth = tf2::native::readKothClocks(states, summary, serverTick, playback.tickRate);
      fsIn.redKothClockKnown = koth.red.known;
      fsIn.redKothClockSeconds = koth.red.seconds;
      fsIn.redKothClockPaused = koth.red.paused;
      fsIn.bluKothClockKnown = koth.blu.known;
      fsIn.bluKothClockSeconds = koth.blu.seconds;
      fsIn.bluKothClockPaused = koth.blu.paused;
    }
    fsIn.payloadCarts = payloadCarts;
    for (const auto& entity : states) {
      std::int32_t awaiting = 0;
      if (hudLiveInt(entity, "m_bAwaitingReadyRestart", awaiting) && awaiting != 0) {
        std::int32_t ready = 0;
        if (hudLiveInt(entity, "m_bTeamReady.002", ready)) fsIn.redReady = ready != 0;
        if (hudLiveInt(entity, "m_bTeamReady.003", ready)) fsIn.bluReady = ready != 0;
      }
    }
    fsIn.controlPoints = controlPoints;
    key += "\nobjectives:" + fsIn.gameMode;
    if (fsIn.redKothClockKnown) {
      key += ":rk" + std::to_string(static_cast<int>(std::floor(fsIn.redKothClockSeconds)))
        + (fsIn.redKothClockPaused ? "p" : "r");
    }
    if (fsIn.bluKothClockKnown) {
      key += ":bk" + std::to_string(static_cast<int>(std::floor(fsIn.bluKothClockSeconds)))
        + (fsIn.bluKothClockPaused ? "p" : "r");
    }
    for (const auto& cart : fsIn.payloadCarts) {
      key += ":pl" + std::to_string(cart.team) + ':'
        + std::to_string(static_cast<int>(std::lround(cart.progress * 1000.0f))) + ':'
        + std::to_string(cart.speedLevel) + ':' + std::to_string(cart.numCappers) + ':'
        + std::to_string(static_cast<int>(std::ceil(cart.recedeSeconds))) + ':'
        + (cart.blocked ? "B" : "0");
    }
    if (fsIn.bluReady) key += *fsIn.bluReady ? '1' : '0';
    key += ':';
    if (fsIn.redReady) key += *fsIn.redReady ? '1' : '0';
    for (const auto& point : fsIn.controlPoints) {
      key += ':' + std::to_string(point.team) + (point.locked ? "L" : "")
        + ':' + std::to_string(point.cappingTeam) + ':' + std::to_string(point.progress);
    }
    if (!overviewOpen) fsIn.timeline = &tf2::native::main_internal::uiShellMatchTimeline();
    fsIn.markers = &tf2::native::main_internal::uiShellTimelineMarkers();
    std::string playerDetails = target.classKnown ? hudLiveClassName(target.playerClass) : "";
    tf2::native::DemoUserInfoEntry identity;
    if (fsIn.timeline && name.slot >= 0 && name.tick >= 0
        && tf2::native::findUserInfoAtTick(summary, name.tick,
          static_cast<std::uint32_t>(name.slot), identity) && identity.userId != 0) {
      const auto kills = std::count_if(fsIn.timeline->kills.begin(), fsIn.timeline->kills.end(),
        [&](const auto& kill) {
          return kill.attackerKnown && kill.attackerUserid == static_cast<std::int32_t>(identity.userId)
            && kill.playbackTick <= playback.tick;
        });
      fsIn.killCountLabel = "击杀 " + std::to_string(kills);
      if (!playerDetails.empty()) playerDetails += " · ";
      playerDetails += fsIn.killCountLabel;
    }
    if (fsIn.timeline != nullptr) {
      ensureKillfeedIconsLoaded(*fsIn.timeline, g_renderer);
      fsIn.observedEntity = name.entity >= 1 ? static_cast<std::int32_t>(name.entity) : -1;
      fsIn.modTextures = g_killfeedAssetsOk ? &g_modTextureIndex : nullptr;
      fsIn.killIconAtlas = g_killIconAtlas.empty() ? nullptr : &g_killIconAtlas;
      if (broadcast.active && broadcast.visible && broadcast.bluRows > 0) {
        fsIn.killfeedAvoidLeft = static_cast<float>(broadcast.bluX);
      }
    }
    fsOverlay = tf2::native::composeUiShellFullscreenOverlay(fsIn);
    const RECT fullscreenViewport{0, 0, timelineClientW, timelineClientH};
    const RECT& viewport = g_hudCrosshairViewport.right > g_hudCrosshairViewport.left
      ? g_hudCrosshairViewport : fullscreenViewport;
    const std::string observedName = name.known && !nameFallback ? name.display : std::string{};
    if (!overviewOpen) {
      tf2::native::appendUiShellPlayerVitals(fsOverlay.shapes, viewport, target, observedName,
        true, g_hudThirdPerson);
      key += "\nfullscreen-vitals:" + hudVitalsLine(target, '-') + '\n'
        + (target.uberKnown ? std::to_string(static_cast<int>(std::lround(target.uberCharge * 100.0f))) : "-")
        + (g_hudThirdPerson ? ":3p" : ":1p") + '\n'
        + observedName + '\n' + playerDetails;
    }
    key += ':' + std::to_string(viewport.right - viewport.left);
    key += 'x' + std::to_string(viewport.bottom - viewport.top);
    g_killfeedHitRects = fsOverlay.killfeedHits;
    tf2::native::main_internal::uiShellSetFullscreenBarLayout(
      fsOverlay.barLayout, fsOverlay.barAlpha);
    key += "\nshellfs:";
    key += std::to_string(playback.tick);
    key += ':';
    key += std::to_string(fsIn.totalPlaybackTicks);
    key += ':';
    key += playback.paused ? '1' : '0';
    key += ':';
    key += std::to_string(static_cast<int>(std::lround(playback.speed * 100.0)));
    key += ':';
    key += std::to_string(static_cast<int>(std::lround(fsOverlay.barAlpha * 100.0f)));
    key += ':';
    key += std::to_string(fsOverlay.killfeedCount);
    key += ':';
    key += std::to_string(timelineClientW);
    key += 'x';
    key += std::to_string(timelineClientH);
  } else if (g_shellFsLastActive == 1) {
    g_shellFsLastActive = 0;
    g_shellFsLastReason = "windowed";
    traceFmt("ui: shell fullscreen-overlay active=0 reason=windowed");
  }
  if (key == g_hudLiveLastKey) {
    ++g_hudLiveSkips;
    return;
  }
  g_hudLiveLastKey = key;
  g_hudVitalsLastText = vitalsText;
  ++g_hudLiveUpdates;
  ++g_hudLivePublished;
  g_hudLiveLastSource = text.source;
  g_hudLiveLastLines[0] = text.time;
  g_hudLiveLastLines[1] = text.score;
  g_hudLiveLastLines[2] = text.target;

  std::vector<tf2::native::Renderer::HudPrimitive> primitives;
  std::size_t glyphs = 0;
  float widest = 0.0f;
  // H1: while the broadcast overlay is visible its bar occupies the centred header
  // the readout's three lines use, so the text is measured (the trace still
  // publishes its glyph count) but not published: the overlay replaces the readout
  // rather than stacking on top of it.
  const bool readoutTextVisible = hudLive && !shellFs && !workspace && !overviewOpen
    && !(broadcast.active && broadcast.visible);
  for (std::size_t index = 0; index < 3; ++index) {
    tf2::native::Renderer::HudPrimitive primitive;
    primitive.kind = tf2::native::Renderer::HudPrimitiveKind::Text;
    primitive.x = static_cast<float>(layout.lineX[index]);
    primitive.y = kHudLiveY + kHudLiveLineHeight * static_cast<float>(index);
    primitive.w = static_cast<float>(layout.lineW[index]);
    primitive.h = kHudLiveCell;
    primitive.scale = kHudLiveScale;
    primitive.colour[0] = 1.0f;
    primitive.colour[1] = 1.0f;
    primitive.colour[2] = 1.0f;
    primitive.colour[3] = 1.0f;
    if (index == 2 && layout.nameUsesUiFont) {
      primitive.font = tf2::native::HudTextFont::UiSemiBold;
      primitive.pixelSize = kHudLiveCell;
      glyphs += tf2::native::hudUtf8Decode(lines[index]).size();
    } else {
      glyphs += lines[index].size();
    }
    primitive.text = lines[index];
    if (primitive.w > widest) widest = primitive.w;
    if (readoutTextVisible) primitives.push_back(primitive);
  }
  // §17.3: the vitals line is drawn beside the crosshair, outside this list, but
  // it still puts glyphs on the frame; the renderer's hudtext count covers every
  // primitive, so the publish line has to account for it or the two disagree.
  glyphs += vitalsText.size();
  // E9: the panel's shapes ride in the same list, after the text. hudApplyRects
  // rebuilds this list on every resize from g_hudLivePrimitives, so a window
  // resize keeps the panel without either module knowing about the other.
  // Panels are stored apart from the text: a resize rebuilds the text primitives
  // (their x depends on the client width) and appends the panel shapes unchanged.
  g_hudLiveExtraPrimitives.clear();
  g_hudLiveExtraPrimitives.insert(g_hudLiveExtraPrimitives.end(),
    minimap.primitives.begin(), minimap.primitives.end());
  g_hudLiveExtraPrimitives.insert(g_hudLiveExtraPrimitives.end(),
    overview.primitives.begin(), overview.primitives.end());
  // H1: the broadcast overlay rides above the panels it summarises and below the
  // timeline strip, so the strip's chrome stays legible over a roster row.
  g_hudLiveExtraPrimitives.insert(g_hudLiveExtraPrimitives.end(),
    broadcast.primitives.begin(), broadcast.primitives.end());
  // I6: the strip rides with the panels, after them, because it is chrome rather than
  // part of the readout's three lines. Shapes are converted here, at the one place
  // that knows both the pure composer and the renderer's primitive.
  for (const tf2::native::TimelineHudShape& shape : timelineStrip.primitives) {
    if (shape.kind == tf2::native::TimelineHudShape::Kind::Triangle) {
      // Crisp 3-row downward pixel triangle matching TL-2 top-edge anomaly markers.
      const float stepH = (std::max)(1.0f, shape.h / 3.0f);
      for (int row = 0; row < 3; ++row) {
        const float shrink = static_cast<float>(row) * (shape.w * 0.28f);
        const float rowW = (std::max)(1.5f, shape.w - 2.0f * shrink);
        tf2::native::Renderer::HudPrimitive slice;
        slice.kind = tf2::native::Renderer::HudPrimitiveKind::Rect;
        slice.x = shape.x + (shape.w - rowW) * 0.5f;
        slice.y = shape.y + static_cast<float>(row) * stepH;
        slice.w = rowW;
        slice.h = stepH;
        for (int ch = 0; ch < 4; ++ch) slice.colour[ch] = shape.colour[ch];
        slice.filled = true;
        g_hudLiveExtraPrimitives.push_back(std::move(slice));
      }
      continue;
    }
    tf2::native::Renderer::HudPrimitive primitive;
    const bool isText = shape.kind == tf2::native::TimelineHudShape::Kind::Text;
    primitive.kind = isText ? tf2::native::Renderer::HudPrimitiveKind::Text
                            : tf2::native::Renderer::HudPrimitiveKind::Rect;
    primitive.x = shape.x;
    primitive.y = shape.y;
    primitive.w = shape.w;
    primitive.h = shape.h;
    for (int channel = 0; channel < 4; ++channel) primitive.colour[channel] = shape.colour[channel];
    primitive.filled = !isText;
    primitive.text = shape.text;
    if (isText) {
      primitive.font = tf2::native::HudTextFont::UiSemiBold;
      primitive.pixelSize = shape.pixelSize;
      primitive.maxWidth = shape.w;
    }
    g_hudLiveExtraPrimitives.push_back(std::move(primitive));
  }
  // A5 (section 9.2, 逐条复查): the review banner rides OVER the strip, after its shapes so the
  // bar hides the lane underneath rather than being painted behind it. Composed here and not in
  // the setter because the five buttons are laid out against the client width, which only this
  // call knows; converted with the same rules as the strip so the two cannot disagree about what
  // a Text primitive means.
  g_hudTimelineReviewOverlay = tf2::native::composeReviewOverlay(g_hudTimelineReviewView,
      timelineClientW);
  if (!shellFs && g_hudTimelineReviewOverlay.active) {
    for (const tf2::native::TimelineHudShape& shape : g_hudTimelineReviewOverlay.primitives) {
      tf2::native::Renderer::HudPrimitive primitive;
      const bool isText = shape.kind == tf2::native::TimelineHudShape::Kind::Text;
      primitive.kind = isText ? tf2::native::Renderer::HudPrimitiveKind::Text
                              : tf2::native::Renderer::HudPrimitiveKind::Rect;
      primitive.x = shape.x;
      primitive.y = shape.y;
      primitive.w = shape.w;
      primitive.h = shape.h;
      for (int channel = 0; channel < 4; ++channel) {
        primitive.colour[channel] = shape.colour[channel];
      }
      primitive.filled = !isText;
      primitive.text = shape.text;
      if (isText) {
        primitive.font = tf2::native::HudTextFont::UiSemiBold;
        primitive.pixelSize = shape.pixelSize;
        primitive.maxWidth = shape.w;
      }
      g_hudLiveExtraPrimitives.push_back(std::move(primitive));
    }
  }
  {
    // One reading per change: the countdown decrements once a second and the phase moves a few
    // times per item, so "every frame" would bury the transitions the gate reads.
    const tf2::native::TimelineReviewView& view = g_hudTimelineReviewView;
    const HudReviewTraceState& last = g_hudReviewTrace;
    const int active = view.active ? 1 : 0;
    if (last.active != active || last.index != view.index
        || last.phase != static_cast<int>(view.phase) || last.countdown != view.countdown
        || last.autoNext != (view.autoNext ? 1 : 0) || last.kind != view.kind
        || last.startTick != view.startTick || last.endTick != view.endTick
        || last.savedTick != view.savedTick || last.clientW != timelineClientW) {
      g_hudReviewTrace.active = active;
      g_hudReviewTrace.index = view.index;
      g_hudReviewTrace.phase = static_cast<int>(view.phase);
      g_hudReviewTrace.countdown = view.countdown;
      g_hudReviewTrace.autoNext = view.autoNext ? 1 : 0;
      g_hudReviewTrace.kind = view.kind;
      g_hudReviewTrace.startTick = view.startTick;
      g_hudReviewTrace.endTick = view.endTick;
      g_hudReviewTrace.savedTick = view.savedTick;
      g_hudReviewTrace.clientW = timelineClientW;
      for (const std::string& line :
           tf2::native::formatTimelineReviewLines(view, g_hudTimelineReviewOverlay)) {
        traceFmt("%s", line.c_str());
      }
    }
  }
  // H1: the overlay's own lines, change-driven by the publish key above. They come
  // after the review lines because they are the last thing drawn under the strip.
  if (broadcast.active) {
    for (const std::string& line : tf2::native::formatBroadcastHudLines(broadcast)) {
      traceFmt("%s", line.c_str());
    }
  }
  if (shellFs && !fsOverlay.shapes.empty()) {
    appendUiShellShapes(fsOverlay.shapes, g_hudLiveExtraPrimitives);
    const int barPct = static_cast<int>(std::lround(fsOverlay.barAlpha * 100.0f));
    if (g_shellFsLastActive != 1 || barPct != g_shellFsLastBarPct
        || fsOverlay.killfeedCount != g_shellFsLastKf) {
      g_shellFsLastActive = 1;
      g_shellFsLastReason = "visible";
      g_shellFsLastBarPct = barPct;
      g_shellFsLastKf = fsOverlay.killfeedCount;
      traceFmt("ui: shell fullscreen-overlay active=1 shapes=%zu killfeed=%zu"
        " barAlpha=%.2f barH=%d client=%dx%d health=%d clip=%d reserve=%d",
        fsOverlay.shapes.size(), fsOverlay.killfeedCount, fsOverlay.barAlpha,
        fsOverlay.barLayout.barH, timelineClientW, timelineClientH,
        target.healthKnown ? target.health : -1, target.clipKnown ? target.clip : -1,
        target.reserveAmmoKnown ? target.reserveAmmo : -1);
    }
  }
  primitives.insert(primitives.end(), g_hudLiveExtraPrimitives.begin(),
    g_hudLiveExtraPrimitives.end());
  // g_hudLivePrimitives stays the READOUT only, so hudApplyRects can prepend the
  // panels without duplicating them when a resize rebuilds this list.
  g_hudLivePrimitives = primitives;
  {
    // The imported layout rides UNDER the readout. Until this, a republish replaced
    // the whole list and the panels vanished until the next resize rebuilt them --
    // an imported HUD that disappears whenever the clock ticks is not a HUD. The
    // panels are rebuilt here rather than cached because their labels answer from
    // this frame's values.
    std::vector<tf2::native::Renderer::HudPrimitive> withPanels;
    withPanels.reserve(primitives.size() + 8 + (g_hudCrosshairActive ? 64u : 0u));
    if (!overviewOpen) hudPanelPrimitives(withPanels);
    withPanels.insert(withPanels.end(), primitives.begin(), primitives.end());
    hudAppendCrosshair(window, withPanels);
    if (!vitalsText.empty()) hudAppendVitalsReadout(vitalsText, vitalsRect, withPanels);
    g_renderer->setHudPrimitives(withPanels);
  }
  g_hudLiveActive = true;
  // The pass is enabled by the readout itself: a plain launch has no imported
  // layout, so hudApplyRects' "panels AND enabled" rule would otherwise leave the
  // readout invisible until somebody imported a .res file. hudApplyRects was
  // taught the same fact (it ORs g_hudLiveActive in), so a resize mid-run cannot
  // switch the readout off.
  g_renderer->setHudEnabled(true);
  // Region: the union of the two published blocks (centred header + left-hand
  // name line), still 60px tall from y=24. It grows and shifts with the window
  // now, which is the honest reading of a centred heading.
  const int regionX = layout.regionX;
  const int regionY = static_cast<int>(kHudLiveY);
  const int regionW = layout.regionW;
  const int regionH = static_cast<int>(kHudLiveLineHeight * 2.0f + kHudLiveCell);
  // reason= says why this line exists (the reading changed); nameReason= says why
  // the name field is a question mark. Two different questions, so two fields --
  // folding them into one "reason" would have made either one unreadable.
  // name= is the gate-facing slug (a name is not in [A-Za-z0-9._-], the field is),
  // nameRawHex is the exact bytes and nameReason is why it is '?' when it is.
  // The nameTick/nameBaseTick/nameEntity/nameSlot fields are what make the reading
  // checkable from outside: the gate compares the sample clock (nameTick) with the
  // entry clock (nameBaseTick + tick) and looks the same slot up in
  // demo_open_probe.
  // E9: the panel's own readings go out before the readout summary, so the summary
  // stays the last line of a publish and a reader who greps for it is not skipped
  // over the panel.
  hudMinimapTrace(minimap);
  if (overview.open) tf2::native::mapOverviewTrace(overview);
  traceFmt("hud: live tick=%d enabled=1 mode=%s source=%s"
    " text1=\"%s\" text2=\"%s\" text3=\"%s\""
    " glyphs=%zu region=%d,%d,%d,%d updates=%zu skips=%zu name=%s"
    " reason=text-changed nameReason=%s nameMissing=%zu"
    " nameTick=%d nameBaseTick=%d nameEntity=%d nameSlot=%d nameRawHex=%s"
    " targetAbsent=%zu scoreMissing=%zu timerFallback=%zu red=%d blu=%d paused=%d"
    " lineX=%d,%d,%d lineW=%d,%d,%d header=%d,%d,%d,%d nameBlock=%d,%d,%d,%d"
    " vitals=%d,%d,%d,%d text4=\"%s\"",
    playback.tick, hudLive ? "forced" : "interactive", text.source.c_str(),
    text.time.c_str(), text.score.c_str(),
    text.target.c_str(), glyphs, regionX, regionY, regionW, regionH,
    g_hudLiveUpdates, g_hudLiveSkips,
    name.known ? name.slug.c_str() : "unavailable", name.reason,
    g_hudLiveNameMissing, name.tick, summary.firstDataEntryTick, name.entity, name.slot,
    name.rawHex.c_str(),
    g_hudLiveTargetAbsent, g_hudLiveScoreMissing, g_hudLiveTimerFallback,
    reading.redKnown ? reading.red : -1, reading.bluKnown ? reading.blu : -1,
    playback.paused ? 1 : 0,
    layout.lineX[0], layout.lineX[1], layout.lineX[2],
    layout.lineW[0], layout.lineW[1], layout.lineW[2],
    // header= is the two centred score lines only: 22px line pitch + one 16px
    // cell = 38px tall, so it stops at y=62 and can never touch the name line at
    // y=68. region= stays 60 tall because it is the union of header AND name.
    layout.headerX, static_cast<int>(kHudLiveY), layout.headerW,
    static_cast<int>(kHudLiveLineHeight + kHudLiveCell),
    layout.nameX, static_cast<int>(kHudLiveY + kHudLiveLineHeight * 2.0f), layout.nameW,
    static_cast<int>(kHudLiveCell),
    vitalsRect.x, vitalsRect.y, vitalsRect.w, vitalsRect.h, vitalsText.c_str());
}

}  // namespace tf2::native::main_internal
