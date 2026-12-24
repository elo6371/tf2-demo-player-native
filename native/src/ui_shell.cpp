#include "ui_shell.h"

#include "ini_section.h"
#include "mod_textures.h"
#include "ui_strings.h"

#include <commctrl.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace tf2::native {
namespace {

// ---------------------------------------------------------------------------
// S2b dark chrome (2026-12-03 13:55 owner feedback)
//
// The Win32 menu bar, toolbar and status bar are owner/custom drawn so the
// packaged build no longer shows the operating system's white chrome. All
// drawing is confined to this translation unit and only runs while
// --ui-shell on has created the shell (the subclass is installed by
// createUiShellChrome and removed by destroyUiShellChrome), which is what keeps
// --ui-shell off byte-identical to the pre-S2b build.
// ---------------------------------------------------------------------------

struct DarkMenuItemData {
  std::wstring label;
  bool barItem = false;
};

struct DarkToolbarItem {
  UINT commandId = 0;
  std::wstring label;
  bool separator = false;
};

std::vector<std::unique_ptr<DarkMenuItemData>> g_darkMenuItemData;
std::vector<DarkToolbarItem> g_darkToolbarItems;
COLORREF g_darkStatusColours[6] = {
  kUiShellColourText, kUiShellColourText, kUiShellColourText,
  kUiShellColourText, kUiShellColourText, kUiShellColourTextMuted,
};
HBRUSH g_darkMenuBrush = nullptr;
HFONT g_darkFont = nullptr;
UINT g_darkFontDpi = 0;
HWND g_darkWindow = nullptr;
UiShellChrome* g_darkChrome = nullptr;
constexpr UINT_PTR kDarkSubclassId = 0x54463244u;  // 'TF2D'

UINT darkDpi(HWND window) {
  const UINT dpi = window ? GetDpiForWindow(window) : 96u;
  return dpi ? dpi : 96u;
}

DarkMenuItemData* knownMenuItemData(ULONG_PTR raw) {
  if (!raw) return nullptr;
  auto* candidate = reinterpret_cast<DarkMenuItemData*>(raw);
  for (const auto& entry : g_darkMenuItemData) {
    if (entry.get() == candidate) return candidate;
  }
  return nullptr;
}

HFONT darkMenuFont(HWND window) {
  const UINT dpi = darkDpi(window);
  if (g_darkFont && g_darkFontDpi == dpi) return g_darkFont;
  if (g_darkFont) {
    DeleteObject(g_darkFont);
    g_darkFont = nullptr;
  }
  LOGFONTW lf{};
  NONCLIENTMETRICSW metrics{};
  metrics.cbSize = sizeof(metrics);
  if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0)) {
    lf = metrics.lfMenuFont;
  } else {
    lf.lfHeight = -MulDiv(12, static_cast<int>(dpi), 96);
    lf.lfWeight = FW_NORMAL;
    wcscpy_s(lf.lfFaceName, L"Segoe UI");
  }
  // The model view returned by SystemParametersInfo is scaled for the system
  // dpi; scale it to this window's monitor dpi so the chrome tracks per-monitor
  // scaling, but keep the face/weight the user's system already chose.
  lf.lfHeight = MulDiv(lf.lfHeight, static_cast<int>(dpi), 96);
  g_darkFont = CreateFontIndirectW(&lf);
  g_darkFontDpi = dpi;
  return g_darkFont;
}

void fillSolid(HDC dc, const RECT& rect, COLORREF colour) {
  if (!dc || rect.right <= rect.left || rect.bottom <= rect.top) return;
  HBRUSH brush = CreateSolidBrush(colour);
  if (!brush) return;
  FillRect(dc, &rect, brush);
  DeleteObject(brush);
}

void drawDarkText(HDC dc, RECT rect, const std::wstring& text, COLORREF colour, UINT format) {
  if (!dc || text.empty()) return;
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, colour);
  DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rect, format);
}

void splitMenuLabel(const std::wstring& label, std::wstring& main, std::wstring& shortcut) {
  const std::size_t tab = label.find(L'\t');
  if (tab == std::wstring::npos) {
    main = label;
    shortcut.clear();
  } else {
    main = label.substr(0, tab);
    shortcut = label.substr(tab + 1);
  }
}

void drawDarkCheck(HDC dc, const RECT& rect, COLORREF colour) {
  const int w = rect.right - rect.left;
  const int h = rect.bottom - rect.top;
  if (w < 4 || h < 4) return;
  const int stroke = (std::max)(1, h / 6);
  HPEN pen = CreatePen(PS_SOLID, stroke, colour);
  if (!pen) return;
  const HGDIOBJ oldPen = SelectObject(dc, pen);
  MoveToEx(dc, rect.left + w / 8, rect.top + h / 2, nullptr);
  LineTo(dc, rect.left + (w * 2) / 5, rect.bottom - h / 4);
  LineTo(dc, rect.right - w / 8, rect.top + h / 4);
  SelectObject(dc, oldPen);
  DeleteObject(pen);
}

void appendPopupItem(HMENU bar, HMENU popup, UiTextId textId) {
  auto data = std::make_unique<DarkMenuItemData>();
  data->label = uiText(textId);
  data->barItem = true;
  DarkMenuItemData* raw = data.get();
  g_darkMenuItemData.push_back(std::move(data));
  AppendMenuW(bar, MF_POPUP | MF_OWNERDRAW, reinterpret_cast<UINT_PTR>(popup),
    reinterpret_cast<LPCWSTR>(raw));
}

bool handleDarkMeasureItem(HWND window, MEASUREITEMSTRUCT* item, LRESULT& result) {
  if (!item || item->CtlType != ODT_MENU) return false;
  DarkMenuItemData* data = knownMenuItemData(item->itemData);
  if (!data) return false;

  const UINT dpi = darkDpi(window);
  const int padX = MulDiv(10, static_cast<int>(dpi), 96);
  const int padY = MulDiv(4, static_cast<int>(dpi), 96);
  const int checkW = MulDiv(20, static_cast<int>(dpi), 96);
  const int shortcutGap = MulDiv(24, static_cast<int>(dpi), 96);
  std::wstring main;
  std::wstring shortcut;
  splitMenuLabel(data->label, main, shortcut);

  HDC dc = GetDC(window);
  SIZE mainSize{};
  SIZE shortcutSize{};
  TEXTMETRICW metrics{};
  if (dc) {
    const HGDIOBJ oldFont = SelectObject(dc, darkMenuFont(window));
    GetTextExtentPoint32W(dc, main.c_str(), static_cast<int>(main.size()), &mainSize);
    if (!shortcut.empty()) {
      GetTextExtentPoint32W(dc, shortcut.c_str(), static_cast<int>(shortcut.size()),
        &shortcutSize);
    }
    GetTextMetricsW(dc, &metrics);
    SelectObject(dc, oldFont);
    ReleaseDC(window, dc);
  }
  const int textH = metrics.tmHeight > 0 ? metrics.tmHeight : MulDiv(16, static_cast<int>(dpi), 96);
  item->itemHeight = static_cast<UINT>(textH + padY * 2);
  if (data->barItem) {
    item->itemWidth = static_cast<UINT>(mainSize.cx + padX * 2);
  } else {
    int width = checkW + padX + mainSize.cx + padX;
    if (!shortcut.empty()) width += shortcutGap + shortcutSize.cx;
    item->itemWidth = static_cast<UINT>(width);
  }
  result = TRUE;
  return true;
}

bool handleDarkDrawItem(HWND window, DRAWITEMSTRUCT* draw, LRESULT& result) {
  if (!draw || draw->CtlType != ODT_MENU) return false;
  DarkMenuItemData* data = knownMenuItemData(draw->itemData);
  if (!data) return false;

  const UINT dpi = darkDpi(window);
  const int padX = MulDiv(10, static_cast<int>(dpi), 96);
  const int checkW = MulDiv(20, static_cast<int>(dpi), 96);
  const int shortcutGap = MulDiv(24, static_cast<int>(dpi), 96);
  const bool disabled = (draw->itemState & ODS_DISABLED) != 0u;
  const bool selected = (draw->itemState & ODS_SELECTED) != 0u;

  fillSolid(draw->hDC, draw->rcItem, selected ? kUiShellColourHover : kUiShellColourPanelMid);
  if (data->barItem && selected) {
    RECT underline = draw->rcItem;
    underline.top = (std::max)(underline.top, underline.bottom - MulDiv(2,
      static_cast<int>(dpi), 96));
    fillSolid(draw->hDC, underline, kUiShellColourWarning);
  }

  const HGDIOBJ oldFont = SelectObject(draw->hDC, darkMenuFont(window));
  std::wstring main;
  std::wstring shortcut;
  splitMenuLabel(data->label, main, shortcut);
  const COLORREF textColour = disabled ? kUiShellColourDisabled : kUiShellColourText;
  const COLORREF shortcutColour = disabled ? kUiShellColourDisabled : kUiShellColourTextMuted;

  RECT textRect = draw->rcItem;
  if (data->barItem) {
    InflateRect(&textRect, -padX, 0);
    drawDarkText(draw->hDC, textRect, main, textColour,
      DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  } else {
    textRect.left += checkW;
    textRect.right -= padX;
    if ((draw->itemState & ODS_CHECKED) != 0u) {
      RECT checkRect{};
      checkRect.left = draw->rcItem.left + MulDiv(4, static_cast<int>(dpi), 96);
      checkRect.right = checkRect.left + checkW - MulDiv(4, static_cast<int>(dpi), 96);
      checkRect.top = draw->rcItem.top;
      checkRect.bottom = draw->rcItem.bottom;
      drawDarkCheck(draw->hDC, checkRect, disabled ? kUiShellColourDisabled : kUiShellColourOk);
    }
    if (!shortcut.empty()) {
      SIZE shortcutSize{};
      GetTextExtentPoint32W(draw->hDC, shortcut.c_str(), static_cast<int>(shortcut.size()),
        &shortcutSize);
      RECT shortcutRect = textRect;
      shortcutRect.left = (std::max)(textRect.left,
        textRect.right - shortcutSize.cx - shortcutGap);
      drawDarkText(draw->hDC, shortcutRect, shortcut, shortcutColour,
        DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
      textRect.right = shortcutRect.left - shortcutGap;
    }
    drawDarkText(draw->hDC, textRect, main, textColour,
      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  }
  SelectObject(draw->hDC, oldFont);
  result = TRUE;
  return true;
}

const DarkToolbarItem* findDarkToolbarItem(UINT spec) {
  if (spec != 0) {
    for (const auto& item : g_darkToolbarItems) {
      if (!item.separator && item.commandId == spec) return &item;
    }
  }
  if (spec < g_darkToolbarItems.size()) return &g_darkToolbarItems[spec];
  return nullptr;
}

bool handleDarkToolbarCustomDraw(const NMTBCUSTOMDRAW* custom, LRESULT& result) {
  if (!custom) return false;
  const NMCUSTOMDRAW& nm = custom->nmcd;
  if (nm.dwDrawStage == CDDS_PREPAINT) {
    fillSolid(nm.hdc, nm.rc, kUiShellColourPanelDeep);
    result = CDRF_NOTIFYITEMDRAW;
    return true;
  }
  if ((nm.dwDrawStage & CDDS_ITEM) != 0u && (nm.dwDrawStage & CDDS_PREPAINT) != 0u) {
    const DarkToolbarItem* item = findDarkToolbarItem(static_cast<UINT>(nm.dwItemSpec));
    if (!item || item->separator) {
      fillSolid(nm.hdc, nm.rc, kUiShellColourPanelDeep);
      RECT seam = nm.rc;
      const int mid = (seam.left + seam.right) / 2;
      seam.left = mid;
      seam.right = mid + 1;
      seam.top += 4;
      seam.bottom -= 4;
      fillSolid(nm.hdc, seam, kUiShellColourSeam);
      result = CDRF_SKIPDEFAULT;
      return true;
    }
    const bool hot = (nm.uItemState & (CDIS_HOT | CDIS_SELECTED | CDIS_FOCUS)) != 0u;
    fillSolid(nm.hdc, nm.rc, hot ? kUiShellColourHover : kUiShellColourPanelMid);
    const UINT dpi = darkDpi(g_darkWindow);
    RECT textRect = nm.rc;
    InflateRect(&textRect, -MulDiv(8, static_cast<int>(dpi), 96), 0);
    const HGDIOBJ oldFont = SelectObject(nm.hdc, darkMenuFont(g_darkWindow));
    const COLORREF colour = (nm.uItemState & CDIS_DISABLED) != 0u
      ? kUiShellColourDisabled : kUiShellColourText;
    drawDarkText(nm.hdc, textRect, item->label, colour,
      DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(nm.hdc, oldFont);
    result = CDRF_SKIPDEFAULT;
    return true;
  }
  return false;
}

bool handleDarkStatusCustomDraw(const NMCUSTOMDRAW* nm, LRESULT& result) {
  if (!nm) return false;
  if (nm->dwDrawStage == CDDS_PREPAINT) {
    RECT client{};
    if (GetClientRect(nm->hdr.hwndFrom, &client)) {
      fillSolid(nm->hdc, client, kUiShellColourPanelDeep);
    } else {
      fillSolid(nm->hdc, nm->rc, kUiShellColourPanelDeep);
    }
    result = CDRF_NOTIFYITEMDRAW;
    return true;
  }
  if ((nm->dwDrawStage & CDDS_ITEM) != 0u && (nm->dwDrawStage & CDDS_PREPAINT) != 0u) {
    fillSolid(nm->hdc, nm->rc, kUiShellColourPanelMid);
    RECT seam = nm->rc;
    seam.bottom = (std::min)(seam.bottom, seam.top + 1);
    fillSolid(nm->hdc, seam, kUiShellColourSeam);

    wchar_t text[512]{};
    SendMessageW(nm->hdr.hwndFrom, SB_GETTEXTW, static_cast<WPARAM>(nm->dwItemSpec),
      reinterpret_cast<LPARAM>(text));
    const UINT dpi = darkDpi(g_darkWindow);
    RECT textRect = nm->rc;
    textRect.left += MulDiv(8, static_cast<int>(dpi), 96);
    textRect.right -= MulDiv(8, static_cast<int>(dpi), 96);
    const std::size_t part = static_cast<std::size_t>(nm->dwItemSpec);
    const COLORREF colour = part < 6 ? g_darkStatusColours[part] : kUiShellColourText;
    const HGDIOBJ oldFont = SelectObject(nm->hdc, darkMenuFont(g_darkWindow));
    drawDarkText(nm->hdc, textRect, text, colour,
      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(nm->hdc, oldFont);
    result = CDRF_SKIPDEFAULT;
    return true;
  }
  return false;
}

void destroyDarkThemeResources() {
  g_darkMenuItemData.clear();
  g_darkToolbarItems.clear();
  if (g_darkMenuBrush) {
    DeleteObject(g_darkMenuBrush);
    g_darkMenuBrush = nullptr;
  }
  if (g_darkFont) {
    DeleteObject(g_darkFont);
    g_darkFont = nullptr;
    g_darkFontDpi = 0;
  }
  g_darkWindow = nullptr;
  g_darkChrome = nullptr;
}

constexpr UINT_PTR kPlayerPanelSubclassId = 0x5446504Cu;  // 'TFPL'

// The ListView header is a child of the ListView, so its NM_CUSTOMDRAW goes to
// the ListView and never reaches the main window subclass. A small subclass on
// the panel paints the header with the same palette; the body is covered by
// ListView_SetBkColor/SetTextColor.
LRESULT CALLBACK playerPanelSubclassProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclassId, DWORD_PTR refData) {
  (void)subclassId;
  (void)refData;
  if (message == WM_NOTIFY && lParam && g_darkChrome) {
    auto* header = reinterpret_cast<NMHDR*>(lParam);
    const HWND headerWindow = reinterpret_cast<HWND>(
      SendMessageW(window, LVM_GETHEADER, 0, 0));
    if (header && header->code == NM_CUSTOMDRAW && header->hwndFrom == headerWindow) {
      auto* custom = reinterpret_cast<NMCUSTOMDRAW*>(lParam);
      if (custom->dwDrawStage == CDDS_PREPAINT) {
        RECT client{};
        if (GetClientRect(headerWindow, &client)) {
          fillSolid(custom->hdc, client, kUiShellColourPanelHigh);
        }
        return CDRF_NOTIFYITEMDRAW;
      }
      if ((custom->dwDrawStage & CDDS_ITEM) != 0u
          && (custom->dwDrawStage & CDDS_PREPAINT) != 0u) {
        fillSolid(custom->hdc, custom->rc, kUiShellColourPanelHigh);
        RECT seam = custom->rc;
        seam.left = (std::max)(seam.left, seam.right - 1);
        fillSolid(custom->hdc, seam, kUiShellColourSeam);
        wchar_t text[256]{};
        HDITEMW item{};
        item.mask = HDI_TEXT;
        item.pszText = text;
        item.cchTextMax = static_cast<int>(std::size(text) - 1u);
        SendMessageW(headerWindow, HDM_GETITEMW, static_cast<WPARAM>(custom->dwItemSpec),
          reinterpret_cast<LPARAM>(&item));
        const UINT dpi = darkDpi(g_darkWindow);
        RECT textRect = custom->rc;
        textRect.left += MulDiv(6, static_cast<int>(dpi), 96);
        textRect.right -= MulDiv(4, static_cast<int>(dpi), 96);
        const HGDIOBJ oldFont = SelectObject(custom->hdc, darkMenuFont(g_darkWindow));
        drawDarkText(custom->hdc, textRect, text, kUiShellColourText,
          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(custom->hdc, oldFont);
        return CDRF_SKIPDEFAULT;
      }
    }
  }
  return DefSubclassProc(window, message, wParam, lParam);
}

LRESULT CALLBACK darkChromeSubclassProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclassId, DWORD_PTR refData) {
  (void)subclassId;
  (void)refData;
  if (message == WM_MEASUREITEM && g_darkChrome) {
    LRESULT result = FALSE;
    if (handleDarkMeasureItem(window, reinterpret_cast<MEASUREITEMSTRUCT*>(lParam), result)) {
      return result;
    }
  } else if (message == WM_DRAWITEM && g_darkChrome) {
    LRESULT result = FALSE;
    if (handleDarkDrawItem(window, reinterpret_cast<DRAWITEMSTRUCT*>(lParam), result)) {
      return result;
    }
  } else if (message == WM_NOTIFY && g_darkChrome) {
    auto* header = reinterpret_cast<NMHDR*>(lParam);
    if (header && header->code == NM_CUSTOMDRAW) {
      LRESULT result = CDRF_DODEFAULT;
      if (header->hwndFrom == g_darkChrome->toolbar
          && handleDarkToolbarCustomDraw(reinterpret_cast<NMTBCUSTOMDRAW*>(lParam), result)) {
        return result;
      }
      if (header->hwndFrom == g_darkChrome->statusBar
          && handleDarkStatusCustomDraw(reinterpret_cast<NMCUSTOMDRAW*>(lParam), result)) {
        return result;
      }
    }
  }
  return DefSubclassProc(window, message, wParam, lParam);
}

std::string actionShortcut(const KeyBindTable* primary, const KeyBindTable* secondary,
    const char* action, const char* fallback) {
  if (action) {
    if (primary && primary->registered(action)) {
      return formatChord(primary->actionKey(action));
    }
    if (secondary && secondary->registered(action)) {
      return formatChord(secondary->actionKey(action));
    }
  }
  return fallback ? std::string(fallback) : std::string();
}

void appendItem(HMENU menu, UINT id, UiTextId textId, const std::string& shortcut) {
  auto data = std::make_unique<DarkMenuItemData>();
  data->label = formatMenuItemLabel(textId, shortcut);
  DarkMenuItemData* raw = data.get();
  g_darkMenuItemData.push_back(std::move(data));
  // MF_OWNERDRAW cannot be combined with MF_STRING; the label lives in the
  // item data and is painted by handleDarkDrawItem.
  AppendMenuW(menu, MF_OWNERDRAW, static_cast<UINT_PTR>(id),
    reinterpret_cast<LPCWSTR>(raw));
}

void modifyShortcut(HMENU menuBar, UINT id, UiTextId textId, const std::string& shortcut) {
  if (!menuBar) return;
  const std::wstring label = formatMenuItemLabel(textId, shortcut);
  MENUITEMINFOW ownerDraw{};
  ownerDraw.cbSize = sizeof(ownerDraw);
  ownerDraw.fMask = MIIM_FTYPE | MIIM_DATA;
  if (GetMenuItemInfoW(menuBar, id, FALSE, &ownerDraw)
      && (ownerDraw.fType & MF_OWNERDRAW) != 0u) {
    if (auto* data = knownMenuItemData(ownerDraw.dwItemData)) {
      data->label = label;
      return;
    }
  }
  MENUITEMINFOW info{};
  info.cbSize = sizeof(info);
  info.fMask = MIIM_STRING;
  info.dwTypeData = const_cast<LPWSTR>(label.c_str());
  SetMenuItemInfoW(menuBar, id, FALSE, &info);
}

struct MenuItemShortcutBinding {
  int commandId;
  UiTextId textId;
  const char* actionName;
  const char* staticShortcut;
};

constexpr MenuItemShortcutBinding kDynamicBindings[] = {
  {kMenuFileOpen, UiTextId::MenuFileOpen, nullptr, "Ctrl+O"},
  {kMenuPlayPause, UiTextId::MenuPlayPause, nullptr, "P"},
  {kMenuPlayStepBack, UiTextId::MenuPlayStepBack, nullptr, "Left"},
  {kMenuPlayStepForward, UiTextId::MenuPlayStepForward, nullptr, "Right"},
  {kMenuPlaySecBack, UiTextId::MenuPlaySecBack, nullptr, "Shift+Left"},
  {kMenuPlaySecForward, UiTextId::MenuPlaySecForward, nullptr, "Shift+Right"},
  {kMenuPlayJumpStart, UiTextId::MenuPlayJumpStart, nullptr, "Home"},
  {kMenuPlayJumpEnd, UiTextId::MenuPlayJumpEnd, nullptr, "End"},
  {kMenuPlayReverse, UiTextId::MenuPlayReverse, nullptr, "R"},
  {kMenuPlaySlower, UiTextId::MenuPlaySlower, nullptr, "-"},
  {kMenuPlayFaster, UiTextId::MenuPlayFaster, nullptr, "+"},
  {kMenuPlayVolumeDown, UiTextId::MenuPlayVolumeDown, nullptr, "["},
  {kMenuPlayVolUp, UiTextId::MenuPlayVolumeUp, nullptr, "]"},
  {kMenuPlayMute, UiTextId::MenuPlayMute, nullptr, "Ctrl+M"},
  {kMenuViewFullscreen, UiTextId::MenuViewFullscreen, nullptr, "F11"},
  {kMenuViewHudToggle, UiTextId::MenuViewHudToggle, "hud.toggle", "Shift+H"},
  {kMenuViewHudPreview, UiTextId::MenuViewHudPreview, "hud.preview", "Ctrl+P"},
  {kMenuViewHudReset, UiTextId::MenuViewHudReset, "hud.reset", "Ctrl+Shift+H"},
  {kMenuViewMinimap, UiTextId::MenuViewMinimap, "hud.overview", "M"},
  {kMenuViewOutline, UiTextId::MenuViewOutline, "hud.outline", "Q"},
  {kMenuViewPlayerPanel, UiTextId::MenuViewPlayerPanel, nullptr, "Tab"},
  {kMenuCamModeCycle, UiTextId::MenuCameraModeCycle, nullptr, "Space"},
  {kMenuCamFreeFly, UiTextId::MenuCameraFreeFly, "camera.freeFly", "F9"},
  {kMenuCamResetToPlayer, UiTextId::MenuCameraResetToPlayer, "camera.resetToPlayer", "F10"},
  {kMenuCamResetView, UiTextId::MenuCameraResetView, "camera.resetView", "Home"},
  {kMenuToolsSettings, UiTextId::MenuToolsSettings, nullptr, "Ctrl+,"},
};

void setMenuChecked(HMENU menu, UINT id, bool checked) {
  CheckMenuItem(menu, id, MF_BYCOMMAND | (checked ? MF_CHECKED : MF_UNCHECKED));
}

void setMenuEnabled(HMENU menu, UINT id, bool enabled) {
  EnableMenuItem(menu, id, MF_BYCOMMAND | (enabled ? MF_ENABLED : MF_GRAYED));
}

std::wstring widenAscii(const std::string& text) {
  std::wstring wide;
  wide.reserve(text.size());
  for (const unsigned char ch : text) {
    wide.push_back(static_cast<wchar_t>(ch));
  }
  return wide;
}

const wchar_t* classDisplayName(std::int32_t cls) {
  // [S] tf_shareddefs.h:203-213 (TFClassType)
  switch (cls) {
  case 1: return uiText(UiTextId::PanelClassScout);
  case 2: return uiText(UiTextId::PanelClassSniper);
  case 3: return uiText(UiTextId::PanelClassSoldier);
  case 4: return uiText(UiTextId::PanelClassDemoman);
  case 5: return uiText(UiTextId::PanelClassMedic);
  case 6: return uiText(UiTextId::PanelClassHeavy);
  case 7: return uiText(UiTextId::PanelClassPyro);
  case 8: return uiText(UiTextId::PanelClassSpy);
  case 9: return uiText(UiTextId::PanelClassEngineer);
  default: return uiText(UiTextId::PanelClassUnknown);
  }
}

std::uint64_t playerRowsSignature(const std::vector<UiShellPlayerRow>& rows,
    std::int32_t activeEntity) {
  std::uint64_t hash = 1469598103934665603ull;
  const auto mix = [&hash](std::uint64_t value) {
    hash ^= value;
    hash *= 1099511628211ull;
  };
  mix(static_cast<std::uint64_t>(rows.size()));
  mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(activeEntity)));
  for (const auto& r : rows) {
    mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(r.entity)));
    mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(r.team)));
    mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(r.cls)));
    mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(r.health)));
    mix(r.alive ? 1ull : 0ull);
    for (const unsigned char ch : r.name) mix(static_cast<std::uint64_t>(ch));
  }
  return hash;
}

}  // namespace

HMENU createUiShellMenuBar(const KeyBindTable* keybinds,
    const KeyBindTable* secondaryKeybinds) {
  HMENU bar = CreateMenu();
  if (!bar) return nullptr;

  HMENU fileMenu = CreatePopupMenu();
  appendItem(fileMenu, kMenuFileOpen, UiTextId::MenuFileOpen,
    actionShortcut(keybinds, secondaryKeybinds, nullptr, "Ctrl+O"));
  appendItem(fileMenu, kMenuFileConfirm, UiTextId::MenuFileConfirm, "");
  AppendMenuW(fileMenu, MF_SEPARATOR, 0, nullptr);
  appendItem(fileMenu, kMenuFileExit, UiTextId::MenuFileExit, "");
  appendPopupItem(bar, fileMenu, UiTextId::MenuFile);

  HMENU playMenu = CreatePopupMenu();
  appendItem(playMenu, kMenuPlayPause, UiTextId::MenuPlayPause, "P");
  appendItem(playMenu, kMenuPlayStop, UiTextId::MenuPlayStop, "");
  AppendMenuW(playMenu, MF_SEPARATOR, 0, nullptr);
  appendItem(playMenu, kMenuPlayStepBack, UiTextId::MenuPlayStepBack, "Left");
  appendItem(playMenu, kMenuPlayStepForward, UiTextId::MenuPlayStepForward, "Right");
  appendItem(playMenu, kMenuPlaySecBack, UiTextId::MenuPlaySecBack, "Shift+Left");
  appendItem(playMenu, kMenuPlaySecForward, UiTextId::MenuPlaySecForward, "Shift+Right");
  appendItem(playMenu, kMenuPlayJumpStart, UiTextId::MenuPlayJumpStart, "Home");
  appendItem(playMenu, kMenuPlayJumpEnd, UiTextId::MenuPlayJumpEnd, "End");
  AppendMenuW(playMenu, MF_SEPARATOR, 0, nullptr);
  appendItem(playMenu, kMenuPlayReverse, UiTextId::MenuPlayReverse, "R");
  appendItem(playMenu, kMenuPlaySlower, UiTextId::MenuPlaySlower, "-");
  appendItem(playMenu, kMenuPlayFaster, UiTextId::MenuPlayFaster, "+");
  AppendMenuW(playMenu, MF_SEPARATOR, 0, nullptr);
  appendItem(playMenu, kMenuPlayVolumeDown, UiTextId::MenuPlayVolumeDown, "[");
  appendItem(playMenu, kMenuPlayVolUp, UiTextId::MenuPlayVolumeUp, "]");
  appendItem(playMenu, kMenuPlayMute, UiTextId::MenuPlayMute, "Ctrl+M");
  appendPopupItem(bar, playMenu, UiTextId::MenuPlayback);

  HMENU viewMenu = CreatePopupMenu();
  appendItem(viewMenu, kMenuViewFullscreen, UiTextId::MenuViewFullscreen, "F11");
  appendItem(viewMenu, kMenuViewHudToggle, UiTextId::MenuViewHudToggle,
    actionShortcut(keybinds, secondaryKeybinds, "hud.toggle", "Shift+H"));
  appendItem(viewMenu, kMenuViewHudPreview, UiTextId::MenuViewHudPreview,
    actionShortcut(keybinds, secondaryKeybinds, "hud.preview", "Ctrl+P"));
  appendItem(viewMenu, kMenuViewHudReset, UiTextId::MenuViewHudReset,
    actionShortcut(keybinds, secondaryKeybinds, "hud.reset", "Ctrl+Shift+H"));
  AppendMenuW(viewMenu, MF_SEPARATOR, 0, nullptr);
  appendItem(viewMenu, kMenuViewMinimap, UiTextId::MenuViewMinimap,
    actionShortcut(keybinds, secondaryKeybinds, "hud.overview", "M"));
  appendItem(viewMenu, kMenuViewOutline, UiTextId::MenuViewOutline,
    actionShortcut(keybinds, secondaryKeybinds, "hud.outline", "Q"));
  appendItem(viewMenu, kMenuViewPaneSplit, UiTextId::MenuViewPaneSplit, "");
  appendItem(viewMenu, kMenuViewPlayerPanel, UiTextId::MenuViewPlayerPanel, "Tab");
  appendPopupItem(bar, viewMenu, UiTextId::MenuView);

  HMENU camMenu = CreatePopupMenu();
  appendItem(camMenu, kMenuCamModeCycle, UiTextId::MenuCameraModeCycle, "Space");
  appendItem(camMenu, kMenuCamFreeFly, UiTextId::MenuCameraFreeFly,
    actionShortcut(keybinds, secondaryKeybinds, "camera.freeFly", "F9"));
  appendItem(camMenu, kMenuCamResetToPlayer, UiTextId::MenuCameraResetToPlayer,
    actionShortcut(keybinds, secondaryKeybinds, "camera.resetToPlayer", "F10"));
  appendItem(camMenu, kMenuCamResetView, UiTextId::MenuCameraResetView,
    actionShortcut(keybinds, secondaryKeybinds, "camera.resetView", "Home"));
  AppendMenuW(camMenu, MF_SEPARATOR, 0, nullptr);
  appendItem(camMenu, kMenuCamBookmarkSave, UiTextId::MenuCameraBookmarkSave, "");
  appendItem(camMenu, kMenuCamBookmarkDelete, UiTextId::MenuCameraBookmarkDelete, "");
  appendPopupItem(bar, camMenu, UiTextId::MenuCamera);

  HMENU fxMenu = CreatePopupMenu();
  appendItem(fxMenu, kMenuFxGameplay, UiTextId::MenuFxGameplay, "");
  appendItem(fxMenu, kMenuFxProjectile, UiTextId::MenuFxProjectile, "");
  appendItem(fxMenu, kMenuFxBulletTracer, UiTextId::MenuFxBulletTracer, "");
  appendItem(fxMenu, kMenuFxCosmetics, UiTextId::MenuFxCosmetics, "");
  appendPopupItem(bar, fxMenu, UiTextId::MenuEffects);

  HMENU toolsMenu = CreatePopupMenu();
  appendItem(toolsMenu, kMenuToolsSettings, UiTextId::MenuToolsSettings, "Ctrl+,");
  AppendMenuW(toolsMenu, MF_SEPARATOR, 0, nullptr);
  appendItem(toolsMenu, kMenuToolsHudImport, UiTextId::MenuToolsHudImport, "");
  appendItem(toolsMenu, kMenuToolsHudReset, UiTextId::MenuToolsHudReset, "");
  appendItem(toolsMenu, kMenuToolsKeybindReset, UiTextId::MenuToolsKeybindReset, "");
  appendPopupItem(bar, toolsMenu, UiTextId::MenuTools);

  HMENU helpMenu = CreatePopupMenu();
  appendItem(helpMenu, kMenuHelpShortcuts, UiTextId::MenuHelpShortcuts, "");
  appendPopupItem(bar, helpMenu, UiTextId::MenuHelp);

  return bar;
}

COLORREF uiShellTeamColour(std::int32_t team) {
  if (team == 2) return kUiShellColourRed;
  if (team == 3) return kUiShellColourBlue;
  return kUiShellColourTextMuted;
}

std::wstring uiShellMenuItemLabel(HMENU menuBar, UINT id) {
  if (!menuBar) return {};
  MENUITEMINFOW info{};
  info.cbSize = sizeof(info);
  info.fMask = MIIM_FTYPE | MIIM_DATA;
  if (GetMenuItemInfoW(menuBar, id, FALSE, &info)
      && (info.fType & MF_OWNERDRAW) != 0u) {
    if (auto* data = knownMenuItemData(info.dwItemData)) return data->label;
  }
  wchar_t buffer[512]{};
  MENUITEMINFOW text{};
  text.cbSize = sizeof(text);
  text.fMask = MIIM_STRING;
  text.dwTypeData = buffer;
  text.cch = static_cast<UINT>(std::size(buffer) - 1u);
  if (GetMenuItemInfoW(menuBar, id, FALSE, &text)) return std::wstring(buffer);
  return {};
}

void refreshUiShellMenuShortcuts(HMENU menuBar, const KeyBindTable* keybinds,
    const KeyBindTable* secondaryKeybinds) {
  if (!menuBar) return;
  for (const auto& binding : kDynamicBindings) {
    if (!binding.actionName) continue;
    modifyShortcut(menuBar, static_cast<UINT>(binding.commandId), binding.textId,
      actionShortcut(keybinds, secondaryKeybinds, binding.actionName, binding.staticShortcut));
  }
}

void syncUiShellMenuChecks(HMENU menuBar, const UiShellMenuChecks& checks) {
  if (!menuBar) return;
  setMenuEnabled(menuBar, kMenuFileConfirm, checks.canConfirmImport);
  setMenuChecked(menuBar, kMenuPlayPause, checks.playing);
  setMenuChecked(menuBar, kMenuPlayReverse, checks.reverse);
  setMenuChecked(menuBar, kMenuPlayMute, checks.muted);
  setMenuChecked(menuBar, kMenuViewFullscreen, checks.fullscreen);
  setMenuChecked(menuBar, kMenuViewHudToggle, checks.hudVisible);
  setMenuChecked(menuBar, kMenuViewHudPreview, checks.hudPreview);
  setMenuChecked(menuBar, kMenuViewMinimap, checks.minimapOpen);
  setMenuChecked(menuBar, kMenuViewOutline, checks.outlineEnabled);
  setMenuChecked(menuBar, kMenuViewPaneSplit, checks.paneSplit);
  setMenuChecked(menuBar, kMenuViewPlayerPanel, checks.playerPanelVisible);
  setMenuChecked(menuBar, kMenuCamFreeFly, checks.freeFly);
  setMenuChecked(menuBar, kMenuFxGameplay, checks.gameplayFx);
  setMenuChecked(menuBar, kMenuFxProjectile, checks.projectileTrajectory);
  setMenuChecked(menuBar, kMenuFxBulletTracer, checks.bulletTracer);
  setMenuChecked(menuBar, kMenuFxCosmetics, checks.cosmetics);
}

bool createUiShellChrome(HWND window, HINSTANCE instance, const KeyBindTable* keybinds,
    const KeyBindTable* secondaryKeybinds, UiShellChrome& chrome, bool fullscreen) {
  if (!window || chrome.active) return false;
  INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES};
  InitCommonControlsEx(&icc);

  // S2b: without WS_CLIPCHILDREN the D3D present is not clipped out of the
  // child rectangles, so the game view paints over the toolbar, status bar and
  // player panel (measured: adding the style live turned the toolbar sample at
  // window (14,57) from the scene's 36,29,28 to #28231F). The parent window is
  // created WS_OVERLAPPEDWINDOW, which does not include this style.
  const LONG_PTR parentStyle = GetWindowLongPtrW(window, GWL_STYLE);
  if ((parentStyle & WS_CLIPCHILDREN) == 0) {
    SetWindowLongPtrW(window, GWL_STYLE, parentStyle | WS_CLIPCHILDREN);
    SetWindowPos(window, nullptr, 0, 0, 0, 0,
      SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  }

  // S2b: the owner-drawn menu needs WM_MEASUREITEM/WM_DRAWITEM and the two
  // bars need NM_CUSTOMDRAW, none of which the product window procedure routes.
  // A subclass keeps the whole dark theme in this file instead of adding a
  // main.cpp arm; it is installed only when --ui-shell on created the chrome,
  // so --ui-shell off never sees it.
  g_darkWindow = window;
  g_darkChrome = &chrome;
  SetWindowSubclass(window, darkChromeSubclassProc, kDarkSubclassId,
    reinterpret_cast<DWORD_PTR>(&chrome));
  g_darkMenuBrush = CreateSolidBrush(kUiShellColourPanelMid);

  chrome.menuBar = createUiShellMenuBar(keybinds, secondaryKeybinds);
  if (!chrome.menuBar) return false;
  {
    MENUINFO menuInfo{};
    menuInfo.cbSize = sizeof(menuInfo);
    menuInfo.fMask = MIM_BACKGROUND | MIM_APPLYTOSUBMENUS;
    menuInfo.hbrBack = g_darkMenuBrush;
    SetMenuInfo(chrome.menuBar, &menuInfo);
  }

  chrome.toolbar = CreateWindowExW(
    0,
    TOOLBARCLASSNAMEW,
    L"",
    WS_CHILD | TBSTYLE_FLAT | TBSTYLE_LIST | CCS_NORESIZE | CCS_NOPARENTALIGN | CCS_NODIVIDER,
    0, 0, 0, 0,
    window,
    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kUiShellToolbar)),
    instance,
    nullptr);
  if (chrome.toolbar) {
    SendMessageW(chrome.toolbar, TB_BUTTONSTRUCTSIZE, static_cast<WPARAM>(sizeof(TBBUTTON)), 0);
    struct ButtonSpec {
      int commandId;
      UiTextId textId;
      bool separatorBefore;
    };
    static constexpr ButtonSpec kButtons[] = {
      {kMenuFileOpen, UiTextId::ToolOpen, false},
      {kMenuPlayStepBack, UiTextId::ToolBack, true},
      {kMenuPlayPause, UiTextId::ToolPlayPause, false},
      {kMenuPlayStop, UiTextId::ToolStop, false},
      {kMenuPlayStepForward, UiTextId::ToolForward, false},
      {kMenuPlayReverse, UiTextId::ToolReverse, false},
      {kMenuCamModeCycle, UiTextId::ToolCamera, true},
      {kMenuCamResetToPlayer, UiTextId::ToolToPlayer, false},
      {kMenuViewMinimap, UiTextId::ToolMinimap, true},
      {kMenuViewPaneSplit, UiTextId::ToolSplit, false},
      {kMenuViewFullscreen, UiTextId::ToolFullscreen, false},
      {kMenuToolsSettings, UiTextId::ToolSettings, true},
    };
    std::vector<TBBUTTON> items;
    items.reserve(std::size(kButtons) * 2u);
    g_darkToolbarItems.clear();
    for (const auto& spec : kButtons) {
      if (spec.separatorBefore) {
        TBBUTTON sep{};
        sep.fsStyle = BTNS_SEP;
        items.push_back(sep);
        g_darkToolbarItems.push_back(DarkToolbarItem{0, L"", true});
      }
      TBBUTTON btn{};
      btn.iBitmap = I_IMAGENONE;
      btn.idCommand = spec.commandId;
      btn.fsState = TBSTATE_ENABLED;
      btn.fsStyle = BTNS_BUTTON | BTNS_AUTOSIZE | BTNS_SHOWTEXT;
      btn.iString = reinterpret_cast<INT_PTR>(uiText(spec.textId));
      items.push_back(btn);
      g_darkToolbarItems.push_back(DarkToolbarItem{
        static_cast<UINT>(spec.commandId), uiText(spec.textId), false});
    }
    SendMessageW(chrome.toolbar, TB_ADDBUTTONSW, static_cast<WPARAM>(items.size()),
      reinterpret_cast<LPARAM>(items.data()));
    SendMessageW(chrome.toolbar, TB_AUTOSIZE, 0, 0);
  }

  chrome.statusBar = CreateWindowExW(
    0,
    STATUSCLASSNAMEW,
    L"",
    WS_CHILD | CCS_NORESIZE | CCS_NOPARENTALIGN,
    0, 0, 0, 0,
    window,
    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kUiShellStatusBar)),
    instance,
    nullptr);

  chrome.playerPanel = CreateWindowExW(
    0,
    WC_LISTVIEWW,
    L"",
    WS_CHILD | WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
    0, 0, 0, 0,
    window,
    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kUiShellPlayerPanel)),
    instance,
    nullptr);
  if (chrome.playerPanel) {
    ListView_SetExtendedListViewStyle(chrome.playerPanel,
      LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    // S2b: the report body follows the panel palette. The header is a child
    // common control and keeps the system theme for now; the three bars the
    // owner called out are fully owner/custom drawn above.
    ListView_SetBkColor(chrome.playerPanel, kUiShellColourPanelMid);
    ListView_SetTextBkColor(chrome.playerPanel, kUiShellColourPanelMid);
    ListView_SetTextColor(chrome.playerPanel, kUiShellColourText);
    struct ColumnSpec {
      UiTextId textId;
      int width;
    };
    static constexpr ColumnSpec kCols[] = {
      {UiTextId::PanelColTeam, 40},
      {UiTextId::PanelColPlayer, 86},
      {UiTextId::PanelColClass, 48},
      {UiTextId::PanelColHealth, 42},
    };
    for (int col = 0; col < static_cast<int>(std::size(kCols)); ++col) {
      LVCOLUMNW lvc{};
      lvc.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
      lvc.fmt = LVCFMT_LEFT;
      lvc.cx = kCols[col].width;
      lvc.pszText = const_cast<LPWSTR>(uiText(kCols[col].textId));
      SendMessageW(chrome.playerPanel, LVM_INSERTCOLUMNW,
        static_cast<WPARAM>(col), reinterpret_cast<LPARAM>(&lvc));
    }
    SetWindowSubclass(chrome.playerPanel, playerPanelSubclassProc, kPlayerPanelSubclassId, 0);
  }

  if (!fullscreen) {
    SetMenu(window, chrome.menuBar);
    DrawMenuBar(window);
  }
  chrome.active = true;
  chrome.playerPanelPopulated = false;
  chrome.playerPanelSignature = 0;
  return true;
}

void destroyUiShellChrome(HWND window, UiShellChrome& chrome) {
  if (!chrome.active) return;
  if (window) {
    SetMenu(window, nullptr);
    RemoveWindowSubclass(window, darkChromeSubclassProc, kDarkSubclassId);
  }
  if (chrome.menuBar) {
    DestroyMenu(chrome.menuBar);
    chrome.menuBar = nullptr;
  }
  if (chrome.toolbar) {
    DestroyWindow(chrome.toolbar);
    chrome.toolbar = nullptr;
  }
  if (chrome.statusBar) {
    DestroyWindow(chrome.statusBar);
    chrome.statusBar = nullptr;
  }
  if (chrome.playerPanel) {
    RemoveWindowSubclass(chrome.playerPanel, playerPanelSubclassProc, kPlayerPanelSubclassId);
    DestroyWindow(chrome.playerPanel);
    chrome.playerPanel = nullptr;
  }
  destroyDarkThemeResources();
  chrome.active = false;
  chrome.playerPanelPopulated = false;
  chrome.playerPanelSignature = 0;
}

void layoutUiShellChrome(HWND window, UiShellChrome& chrome, const UiShellLayoutPlan& plan) {
  if (!chrome.active || !window || !plan.valid) return;
  const bool showBars = !plan.fullscreen;
  HMENU desiredMenu = showBars ? chrome.menuBar : nullptr;
  if (GetMenu(window) != desiredMenu) {
    SetMenu(window, desiredMenu);
    DrawMenuBar(window);
  }
  const auto& tb = plan.rects[static_cast<std::size_t>(UiShellRegionId::Toolbar)];
  if (chrome.toolbar) {
    MoveWindow(chrome.toolbar, tb.x, tb.y, tb.w, tb.h, TRUE);
    ShowWindow(chrome.toolbar, (showBars && tb.h > 0) ? SW_SHOW : SW_HIDE);
  }
  const auto& sb = plan.rects[static_cast<std::size_t>(UiShellRegionId::StatusBar)];
  if (chrome.statusBar) {
    MoveWindow(chrome.statusBar, sb.x, sb.y, sb.w, sb.h, TRUE);
    if (showBars && sb.h > 0 && sb.w > 0) {
      const int rightEdges[6] = {
        (sb.w * 20) / 100,
        (sb.w * 36) / 100,
        (sb.w * 54) / 100,
        (sb.w * 72) / 100,
        (sb.w * 84) / 100,
        -1,
      };
      SendMessageW(chrome.statusBar, SB_SETPARTS, 6, reinterpret_cast<LPARAM>(rightEdges));
    }
    ShowWindow(chrome.statusBar, (showBars && sb.h > 0) ? SW_SHOW : SW_HIDE);
  }
  const auto& panel = plan.rects[static_cast<std::size_t>(UiShellRegionId::PlayerPanel)];
  if (chrome.playerPanel) {
    const bool showPanel = showBars && plan.playerPanelVisible && panel.w > 0 && panel.h > 0;
    MoveWindow(chrome.playerPanel, panel.x, panel.y, panel.w, panel.h, TRUE);
    if (showPanel) {
      const int innerW = (std::max)(40, panel.w - 4);
      const int wTeam = (std::max)(32, (innerW * 18) / 100);
      const int wClass = (std::max)(36, (innerW * 22) / 100);
      const int wHealth = (std::max)(36, (innerW * 20) / 100);
      const int wPlayer = (std::max)(24, innerW - wTeam - wClass - wHealth);
      SendMessageW(chrome.playerPanel, LVM_SETCOLUMNWIDTH, 0, static_cast<LPARAM>(wTeam));
      SendMessageW(chrome.playerPanel, LVM_SETCOLUMNWIDTH, 1, static_cast<LPARAM>(wPlayer));
      SendMessageW(chrome.playerPanel, LVM_SETCOLUMNWIDTH, 2, static_cast<LPARAM>(wClass));
      SendMessageW(chrome.playerPanel, LVM_SETCOLUMNWIDTH, 3, static_cast<LPARAM>(wHealth));
    }
    ShowWindow(chrome.playerPanel, showPanel ? SW_SHOW : SW_HIDE);
  }
}

void updateUiShellStatusBar(const UiShellChrome& chrome, const UiShellStatusFields& fields,
    int statusBarWidth) {
  if (!chrome.active || !chrome.statusBar) return;
  if (statusBarWidth > 0) {
    const int rightEdges[6] = {
      (statusBarWidth * 20) / 100,
      (statusBarWidth * 36) / 100,
      (statusBarWidth * 54) / 100,
      (statusBarWidth * 72) / 100,
      (statusBarWidth * 84) / 100,
      -1,
    };
    SendMessageW(chrome.statusBar, SB_SETPARTS, 6, reinterpret_cast<LPARAM>(rightEdges));
  }

  wchar_t tickText[64]{};
  if (fields.hasDemo) {
    _snwprintf_s(tickText, _TRUNCATE, L"tick %d / %d", fields.tick, fields.totalTicks);
  } else {
    _snwprintf_s(tickText, _TRUNCATE, L"%s", uiText(UiTextId::StatusNoDemo));
  }

  const wchar_t* playState = fields.reverse
    ? uiText(UiTextId::StatusReverse)
    : (fields.playing ? uiText(UiTextId::StatusPlaying) : uiText(UiTextId::StatusPaused));
  wchar_t speedText[64]{};
  _snwprintf_s(speedText, _TRUNCATE, L"%s · %.2gx", playState, fields.speed);

  std::wstring camText;
  if (fields.cameraMode == 1) camText = uiText(UiTextId::StatusCamThirdPerson);
  else if (fields.cameraMode == 2) camText = uiText(UiTextId::StatusCamFreeLook);
  else camText = uiText(UiTextId::StatusCamFirstPerson);
  if (fields.freeFly) camText += uiText(UiTextId::StatusCamFreeFlySuffix);

  const std::wstring mapText = fields.mapName.empty()
    ? std::wstring(uiText(UiTextId::StatusNoDemo))
    : widenAscii(fields.mapName);
  const wchar_t* fxText = fields.fxEnabled
    ? uiText(UiTextId::StatusFxOn) : uiText(UiTextId::StatusFxOff);

  // S2b: colour roles for the custom-drawn parts. Reverse is the warning role,
  // active playback and enabled effects are the ok role, and absent data is
  // muted -- so the status bar carries the palette rather than one flat colour.
  g_darkStatusColours[0] = fields.hasDemo ? kUiShellColourText : kUiShellColourTextMuted;
  g_darkStatusColours[1] = fields.reverse ? kUiShellColourWarning
    : (fields.playing ? kUiShellColourOk : kUiShellColourTextMuted);
  g_darkStatusColours[2] = kUiShellColourText;
  g_darkStatusColours[3] = kUiShellColourText;
  g_darkStatusColours[4] = fields.fxEnabled ? kUiShellColourOk : kUiShellColourTextMuted;
  g_darkStatusColours[5] = kUiShellColourTextMuted;

  SendMessageW(chrome.statusBar, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(tickText));
  SendMessageW(chrome.statusBar, SB_SETTEXTW, 1, reinterpret_cast<LPARAM>(speedText));
  SendMessageW(chrome.statusBar, SB_SETTEXTW, 2, reinterpret_cast<LPARAM>(camText.c_str()));
  SendMessageW(chrome.statusBar, SB_SETTEXTW, 3, reinterpret_cast<LPARAM>(mapText.c_str()));
  SendMessageW(chrome.statusBar, SB_SETTEXTW, 4, reinterpret_cast<LPARAM>(fxText));
  SendMessageW(chrome.statusBar, SB_SETTEXTW, 5,
    reinterpret_cast<LPARAM>(uiText(UiTextId::StatusHintDefault)));
}

std::vector<UiShellPlayerRow> buildUiShellPlayerRows(const std::vector<OverviewPlayer>& players) {
  std::vector<UiShellPlayerRow> rows;
  rows.reserve(players.size());
  for (const auto& p : players) {
    if (p.entity < 0 || (p.team != 2 && p.team != 3)) continue;
    UiShellPlayerRow row;
    row.entity = p.entity;
    row.team = p.team;
    row.cls = p.cls;
    row.health = p.healthKnown ? p.health : 0;
    row.maxHealth = p.maxHealth;
    row.alive = p.alive;
    row.name = p.nameKnown && !p.name.empty()
      ? p.name : ("player " + std::to_string(p.entity));
    rows.push_back(std::move(row));
  }
  std::sort(rows.begin(), rows.end(), [](const UiShellPlayerRow& a, const UiShellPlayerRow& b) {
    if (a.team != b.team) return a.team < b.team;
    if (a.cls != b.cls) return a.cls < b.cls;
    return a.entity < b.entity;
  });
  return rows;
}

bool updateUiShellPlayerPanel(UiShellChrome& chrome, const std::vector<UiShellPlayerRow>& rows,
    std::int32_t activeEntity) {
  if (!chrome.active || !chrome.playerPanel) return false;
  const std::uint64_t sig = playerRowsSignature(rows, activeEntity);
  if (chrome.playerPanelPopulated && sig == chrome.playerPanelSignature) return false;
  chrome.playerPanelPopulated = true;
  chrome.playerPanelSignature = sig;

  SendMessageW(chrome.playerPanel, WM_SETREDRAW, FALSE, 0);
  SendMessageW(chrome.playerPanel, LVM_DELETEALLITEMS, 0, 0);
  for (int idx = 0; idx < static_cast<int>(rows.size()); ++idx) {
    const auto& r = rows[static_cast<std::size_t>(idx)];
    const wchar_t* teamText = (r.team == 2)
      ? uiText(UiTextId::PanelTeamRed) : uiText(UiTextId::PanelTeamBlu);
    LVITEMW item{};
    item.mask = LVIF_TEXT | LVIF_PARAM | LVIF_STATE;
    item.iItem = idx;
    item.pszText = const_cast<LPWSTR>(teamText);
    item.lParam = static_cast<LPARAM>(r.entity);
    if (r.entity == activeEntity) {
      item.state = LVIS_SELECTED | LVIS_FOCUSED;
      item.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
    }
    const int inserted = static_cast<int>(SendMessageW(
      chrome.playerPanel, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item)));
    if (inserted < 0) continue;

    std::wstring nameW;
    utf8ToWide(r.name, nameW);
    const wchar_t* clsW = classDisplayName(r.cls);
    wchar_t hpBuf[32]{};
    if (!r.alive) {
      _snwprintf_s(hpBuf, _TRUNCATE, L"%s", uiText(UiTextId::PanelStatusDead));
    } else {
      _snwprintf_s(hpBuf, _TRUNCATE, L"%d", r.health);
    }

    auto setCol = [&](int sub, const wchar_t* text) {
      LVITEMW subItem{};
      subItem.iSubItem = sub;
      subItem.pszText = const_cast<LPWSTR>(text);
      SendMessageW(chrome.playerPanel, LVM_SETITEMTEXTW,
        static_cast<WPARAM>(inserted), reinterpret_cast<LPARAM>(&subItem));
    };
    setCol(1, nameW.c_str());
    setCol(2, clsW);
    setCol(3, hpBuf);
  }
  SendMessageW(chrome.playerPanel, WM_SETREDRAW, TRUE, 0);
  return true;
}

std::int32_t uiShellPlayerPanelEntityAtRow(const UiShellChrome& chrome, int rowIndex) {
  if (!chrome.active || !chrome.playerPanel || rowIndex < 0) return -1;
  LVITEMW item{};
  item.mask = LVIF_PARAM;
  item.iItem = rowIndex;
  if (!SendMessageW(chrome.playerPanel, LVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&item))) {
    return -1;
  }
  return static_cast<std::int32_t>(item.lParam);
}

UiShellTimelineMarkerTable buildUiShellTimelineMarkers(
    const std::vector<DemoFxChargeEdge>& chargeEdges,
    std::int32_t serverToEntryOffset,
    const MatchTimelineReport& timeline,
    const CameraBookmarkStore* bookmarks,
    std::int32_t totalPlaybackTicks) {
  UiShellTimelineMarkerTable table;
  table.totalPlaybackTicks = totalPlaybackTicks > 0 ? totalPlaybackTicks : 0;
  table.uberCount = chargeEdges.size();
  table.killCount = timeline.kills.size();
  table.marks.reserve(table.uberCount + table.killCount + kCameraBookmarkSlots);

  for (const auto& edge : chargeEdges) {
    UiShellTimelineMark mark;
    mark.kind = UiShellTimelineMarkKind::Uber;
    mark.playbackTick = edge.tick - serverToEntryOffset;
    mark.team = edge.ownerTeam;
    mark.uberOn = edge.on;
    table.marks.push_back(mark);
  }
  for (const auto& kill : timeline.kills) {
    UiShellTimelineMark mark;
    mark.kind = UiShellTimelineMarkKind::Kill;
    mark.playbackTick = kill.playbackTick;
    mark.team = kill.attackerTeam;
    mark.uberOn = false;
    table.marks.push_back(mark);
  }
  if (bookmarks) {
    for (std::size_t slot = 1; slot <= kCameraBookmarkSlots; ++slot) {
      const CameraBookmark& bm = bookmarks->at(slot);
      if (!bm.saved || bm.tick < 0) continue;
      UiShellTimelineMark mark;
      mark.kind = UiShellTimelineMarkKind::Bookmark;
      mark.playbackTick = bm.tick;
      mark.team = -1;
      mark.uberOn = false;
      table.marks.push_back(mark);
      ++table.bookmarkCount;
    }
  }
  return table;
}

int computeUiShellMarkerX(std::int32_t playbackTick, std::int32_t totalPlaybackTicks,
    int channelLeft, int channelRight) {
  if (channelRight <= channelLeft) return channelLeft;
  if (totalPlaybackTicks <= 0) return channelLeft;
  const std::int64_t clamped = std::clamp<std::int64_t>(
    playbackTick, 0, static_cast<std::int64_t>(totalPlaybackTicks));
  const std::int64_t span = static_cast<std::int64_t>(channelRight - channelLeft);
  return channelLeft + static_cast<int>((clamped * span) / totalPlaybackTicks);
}

void drawUiShellTimelineMarkers(HDC hdc, const RECT& controlRect, const RECT& channelRect,
    const UiShellTimelineMarkerTable& table) {
  if (!hdc || table.marks.empty()) return;
  const int left = channelRect.right > channelRect.left ? channelRect.left : controlRect.left + 8;
  const int right = channelRect.right > channelRect.left ? channelRect.right : controlRect.right - 8;
  if (right <= left || controlRect.bottom <= controlRect.top) return;

  HBRUSH redBrush = CreateSolidBrush(kUiShellColourRed);
  HBRUSH bluBrush = CreateSolidBrush(kUiShellColourBlue);
  HBRUSH neutralBrush = CreateSolidBrush(kUiShellColourText);
  HBRUSH bookmarkBrush = CreateSolidBrush(kUiShellColourWarning);

  for (const auto& mark : table.marks) {
    const int x = computeUiShellMarkerX(mark.playbackTick, table.totalPlaybackTicks, left, right);
    RECT rect{};
    HBRUSH brush = neutralBrush;
    const int topPx = static_cast<int>(controlRect.top);
    const int botPx = static_cast<int>(controlRect.bottom);
    if (mark.kind == UiShellTimelineMarkKind::Bookmark) {
      brush = bookmarkBrush;
      rect = RECT{x - 1, topPx + 2, x + 2, (std::min)(botPx, topPx + 10)};
    } else if (mark.kind == UiShellTimelineMarkKind::Uber) {
      brush = (mark.team == 2) ? redBrush : ((mark.team == 3) ? bluBrush : neutralBrush);
      const int yTop = topPx + 2;
      const int yBot = (std::max)(yTop + 4, botPx - 2);
      rect = RECT{x - 1, yTop, x + (mark.uberOn ? 2 : 1), yBot};
    } else {
      brush = (mark.team == 2) ? redBrush : ((mark.team == 3) ? bluBrush : neutralBrush);
      const int midY = (topPx + botPx) / 2;
      const int yTop = (mark.team == 3) ? midY : topPx + 3;
      const int yBot = (mark.team == 3) ? botPx - 3 : midY;
      rect = RECT{x, yTop, x + 1, (std::max)(yTop + 2, yBot)};
    }
    if (brush) FillRect(hdc, &rect, brush);
  }

  if (redBrush) DeleteObject(redBrush);
  if (bluBrush) DeleteObject(bluBrush);
  if (neutralBrush) DeleteObject(neutralBrush);
  if (bookmarkBrush) DeleteObject(bookmarkBrush);
}

namespace {

void pushOverlayRect(std::vector<UiShellOverlayShape>& out, float x, float y, float w, float h,
    float r, float g, float b, float a) {
  if (w <= 0.0f || h <= 0.0f || a <= 0.005f) return;
  UiShellOverlayShape shape;
  shape.isText = false;
  shape.x = x;
  shape.y = y;
  shape.w = w;
  shape.h = h;
  shape.colour[0] = r;
  shape.colour[1] = g;
  shape.colour[2] = b;
  shape.colour[3] = a;
  shape.filled = true;
  out.push_back(std::move(shape));
}

void pushOverlayText(std::vector<UiShellOverlayShape>& out, float x, float y, float pixelSize,
    const std::string& text, float r, float g, float b, float a,
    UiShellOverlayAlign align = UiShellOverlayAlign::Left,
    float maxWidth = 0.0f,
    UiShellOverlayFont font = UiShellOverlayFont::UiSemiBold) {
  if (text.empty() || a <= 0.005f) return;
  UiShellOverlayShape shape;
  shape.isText = true;
  shape.x = x;
  shape.y = y;
  shape.w = maxWidth;
  shape.h = pixelSize;
  shape.colour[0] = r;
  shape.colour[1] = g;
  shape.colour[2] = b;
  shape.colour[3] = a;
  shape.text = text;
  shape.font = font;
  shape.pixelSize = pixelSize;
  shape.align = align;
  shape.maxWidth = maxWidth;
  out.push_back(std::move(shape));
}

void pushOverlayCircle(std::vector<UiShellOverlayShape>& out, float cx, float cy, float rx, float ry,
    float r, float g, float b, float a) {
  if (rx <= 0.0f || ry <= 0.0f || a <= 0.005f) return;
  UiShellOverlayShape shape;
  shape.isCircle = true;
  shape.x = cx - rx;
  shape.y = cy - ry;
  shape.w = rx * 2.0f;
  shape.h = ry * 2.0f;
  shape.colour[0] = r;
  shape.colour[1] = g;
  shape.colour[2] = b;
  shape.colour[3] = a;
  shape.filled = true;
  out.push_back(std::move(shape));
}

void pushOverlayImage(std::vector<UiShellOverlayShape>& out, float x, float y, float w, float h,
    const float uv[4], float a) {
  if (w <= 0.0f || h <= 0.0f || a <= 0.005f) return;
  UiShellOverlayShape shape;
  shape.isImage = true;
  shape.x = x;
  shape.y = y;
  shape.w = w;
  shape.h = h;
  for (int i = 0; i < 4; ++i) shape.uv[i] = uv[i];
  shape.colour[0] = 1.0f;
  shape.colour[1] = 1.0f;
  shape.colour[2] = 1.0f;
  shape.colour[3] = a;
  shape.filled = true;
  out.push_back(std::move(shape));
}

float estimateUtf8TextWidth(const std::string& text, float fontPx) {
  float units = 0.0f;
  for (std::size_t i = 0; i < text.size();) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c < 0x80) {
      units += (c == ' ') ? 0.30f : 0.54f;
      ++i;
    } else if ((c & 0xE0) == 0xC0) {
      units += 0.72f;
      i += 2;
    } else if ((c & 0xF0) == 0xE0) {
      units += 1.00f;
      i += 3;
    } else {
      units += 1.00f;
      i += 4;
    }
  }
  return units * fontPx;
}

void teamRgb(std::int32_t team, float& r, float& g, float& b) {
  const COLORREF colour = uiShellTeamColour(team);
  r = static_cast<float>(GetRValue(colour)) / 255.0f;
  g = static_cast<float>(GetGValue(colour)) / 255.0f;
  b = static_cast<float>(GetBValue(colour)) / 255.0f;
}

std::string formatTimeMmSs(double seconds) {
  const int totalSec = (std::max)(0, static_cast<int>(std::floor(seconds + 0.001)));
  char buf[32]{};
  std::snprintf(buf, sizeof(buf), "%d:%02d", totalSec / 60, totalSec % 60);
  return std::string(buf);
}

}  // namespace

float computeUiShellBarAlpha(std::uint64_t idleMs, bool paused, bool pinnedVisible) {
  constexpr std::uint64_t kFadeDelayMs = 2000;
  constexpr std::uint64_t kFadeDurationMs = 200;
  if (paused || pinnedVisible || idleMs <= kFadeDelayMs) return 1.0f;
  if (idleMs >= kFadeDelayMs + kFadeDurationMs) return 0.0f;
  const std::uint64_t remaining = (kFadeDelayMs + kFadeDurationMs) - idleMs;
  return static_cast<float>(remaining) / static_cast<float>(kFadeDurationMs);
}

std::vector<UiShellKillfeedEntry> buildUiShellKillfeedRows(
    const MatchTimelineReport& timeline,
    std::int32_t playbackTick,
    double tickRate,
    std::int32_t observedEntity,
    std::int32_t recorderEntity,
    const ModTextureIndex* modTextures) {
  constexpr double kKillfeedTtlSeconds = 6.0;
  constexpr double kKillfeedHighlightTtlSeconds = 10.0;
  constexpr double kKillfeedFadeSeconds = 0.6;
  constexpr std::size_t kMaxKillfeedRows = 6;

  const double rate = tickRate > 1.0 ? tickRate : 66.6667;
  std::vector<UiShellKillfeedEntry> active;

  const auto consider = [&](const MatchTimelineKill& kill) {
    if (kill.playbackTick > playbackTick) return;
    if (kill.silentKill) return;
    const double age = static_cast<double>(playbackTick - kill.playbackTick) / rate;
    const bool involvesObserved = observedEntity >= 1 &&
        (kill.attackerEntity == observedEntity || kill.victimEntity == observedEntity);
    const bool involvesRecorder = recorderEntity >= 1 &&
        (kill.attackerEntity == recorderEntity || kill.victimEntity == recorderEntity);
    const bool highlighted = involvesObserved || involvesRecorder;
    const double ttl = highlighted ? kKillfeedHighlightTtlSeconds : kKillfeedTtlSeconds;
    if (age > ttl) return;
    UiShellKillfeedEntry row;
    row.playbackTick = kill.playbackTick;
    row.attackerTeam = kill.attackerTeam;
    row.victimTeam = kill.victimTeam;
    row.attackerName = kill.attackerName;
    row.victimName = kill.victimName;
    row.weapon = kill.weapon;
    row.weaponRaw = kill.weaponRaw;
    row.customKill = kill.customKill;
    row.highlighted = highlighted;
    row.crit = kill.crit;
    row.miniCrit = kill.miniCrit;
    row.isObject = kill.isObject;
    row.objectType = kill.objectType;
    row.attackerEntity = kill.attackerEntity;
    row.victimEntity = kill.victimEntity;
    row.assisterTeam = kill.assisterTeam;
    row.assisterName = kill.assisterName;
    if (modTextures != nullptr && !modTextures->empty()) {
      row.iconKey = resolveKillIconKey(kill.weaponRaw, kill.weapon, kill.customKill, *modTextures);
    } else {
      row.iconKey = "skull";
    }
    row.ageSeconds = static_cast<float>(age);
    if (age <= (ttl - kKillfeedFadeSeconds)) {
      row.alpha = 1.0f;
    } else {
      const double rem = (std::max)(0.0, ttl - age);
      row.alpha = static_cast<float>(rem / kKillfeedFadeSeconds);
    }
    active.push_back(std::move(row));
  };

  for (std::size_t i = timeline.kills.size(); i > 0; --i) {
    consider(timeline.kills[i - 1]);
  }
  for (std::size_t i = timeline.objectKills.size(); i > 0; --i) {
    consider(timeline.objectKills[i - 1]);
  }
  std::stable_sort(active.begin(), active.end(),
      [](const UiShellKillfeedEntry& a, const UiShellKillfeedEntry& b) {
        return a.playbackTick > b.playbackTick;
      });
  if (active.size() > kMaxKillfeedRows) active.resize(kMaxKillfeedRows);
  return active;
}

void appendUiShellKillfeedShapes(
    std::vector<UiShellOverlayShape>& out,
    const std::vector<UiShellKillfeedEntry>& rows,
    const UiShellKillfeedLayout& layout,
    const KillIconAtlas* atlas,
    std::vector<UiShellKillfeedHitRect>* hitRectsOut) {
  if (rows.empty()) return;
  const float s = (std::max)(0.5f, layout.scale);
  const float rowH = std::round(28.0f * s);
  const float rowGap = std::round(4.0f * s);
  const float fontPx = std::round(14.0f * s);
  const float padX = std::round(10.0f * s);
  const float gap = std::round(6.0f * s);
  const float maxNameW = std::round(160.0f * s);
  const float iconTargetH = std::round(22.0f * s);
  const float rightEdge = (layout.avoidLeft > 0.0f)
      ? (std::min)(layout.anchorRight, layout.avoidLeft - std::round(12.0f * s))
      : layout.anchorRight;
  const float maxAvailW = (std::max)(120.0f * s, rightEdge - layout.minLeft);

  const auto teamTextColour = [](std::int32_t team, bool highlighted) -> std::array<float, 3> {
    if (highlighted) {
      if (team == 2) return {0.722f, 0.220f, 0.231f};
      if (team == 3) return {0.231f, 0.431f, 0.722f};
      return {0.16f, 0.14f, 0.12f};
    }
    if (team == 2) return {1.0f, 0.290f, 0.290f};
    if (team == 3) return {0.600f, 0.800f, 1.0f};
    return {0.92f, 0.92f, 0.92f};
  };

  float y = layout.startY;
  for (const auto& row : rows) {
    const float a = row.alpha;
    const std::string attacker = row.attackerName.empty() ? std::string{} : row.attackerName;
    const std::string assister = row.assisterName;
    const std::string victim = row.victimName.empty() ? std::string("?") : row.victimName;
    const float attackerW = attacker.empty()
        ? 0.0f : (std::min)(maxNameW, estimateUtf8TextWidth(attacker, fontPx));
    const float plusW = (!attacker.empty() && !assister.empty())
        ? estimateUtf8TextWidth(" + ", fontPx) : 0.0f;
    const float assisterW = (!attacker.empty() && !assister.empty())
        ? (std::min)(maxNameW, estimateUtf8TextWidth(assister, fontPx)) : 0.0f;
    const KillIconAtlasSlot* slot = (atlas != nullptr && !atlas->empty())
        ? atlas->findSlot(row.iconKey, row.highlighted) : nullptr;
    const std::string fallbackTag = row.weapon.empty()
        ? uiTextUtf8(UiTextId::OverlayKillLabel) : row.weapon;
    float iconW = 0.0f;
    if (slot != nullptr && slot->srcH > 0) {
      iconW = std::clamp(iconTargetH * static_cast<float>(slot->srcW) / static_cast<float>(slot->srcH),
          18.0f * s, 72.0f * s);
    } else {
      iconW = (std::min)(96.0f * s, estimateUtf8TextWidth(fallbackTag, fontPx * 0.9f));
    }
    const float victimW = (std::min)(maxNameW, estimateUtf8TextWidth(victim, fontPx));
    float totalW = padX * 2.0f + iconW + gap + victimW;
    if (!attacker.empty()) {
      totalW += attackerW + plusW + assisterW + gap;
    }
    totalW = (std::min)(totalW, maxAvailW);
    const float rx = rightEdge - totalW;
    if (hitRectsOut) {
      hitRectsOut->push_back({rx, y, rx + totalW, y + rowH, row.attackerEntity, row.victimEntity});
    }

    const float bgR = row.highlighted ? 0.922f : 0.157f;
    const float bgG = row.highlighted ? 0.886f : 0.141f;
    const float bgB = row.highlighted ? 0.792f : 0.129f;
    const float bgA = (row.highlighted ? 0.94f : 0.82f) * a;
    const float corner = std::round(3.0f * s);
    pushOverlayRect(out, rx + corner, y, totalW - corner * 2.0f, rowH, bgR, bgG, bgB, bgA);
    pushOverlayRect(out, rx, y + corner, corner, rowH - corner * 2.0f, bgR, bgG, bgB, bgA);
    pushOverlayRect(out, rx + totalW - corner, y + corner, corner, rowH - corner * 2.0f, bgR, bgG, bgB, bgA);

    float cursorX = rx + padX;
    const float textY = y + (rowH - fontPx) * 0.5f;
    if (!attacker.empty()) {
      const auto ac = teamTextColour(row.attackerTeam, row.highlighted);
      pushOverlayText(out, cursorX, textY, fontPx, attacker,
          ac[0], ac[1], ac[2], a, UiShellOverlayAlign::Left, maxNameW);
      cursorX += attackerW;
      if (!assister.empty()) {
        const float pc = row.highlighted ? 0.35f : 0.70f;
        pushOverlayText(out, cursorX, textY, fontPx, " + ",
            pc, pc, pc, a, UiShellOverlayAlign::Left, plusW + 4.0f);
        cursorX += plusW;
        const auto asc = teamTextColour(row.assisterTeam > 0 ? row.assisterTeam : row.attackerTeam,
            row.highlighted);
        pushOverlayText(out, cursorX, textY, fontPx, assister,
            asc[0], asc[1], asc[2], a, UiShellOverlayAlign::Left, maxNameW);
        cursorX += assisterW;
      }
      cursorX += gap;
    }

    if (row.crit) {
      const float glowCx = cursorX + iconW * 0.5f;
      const float glowCy = y + rowH * 0.5f;
      const float glowRx = iconW * 0.65f;
      const float glowRy = rowH * 0.42f;
      const float boost = row.highlighted ? 1.25f : 1.0f;
      pushOverlayCircle(out, glowCx, glowCy, glowRx, glowRy,
          1.0f, 0.125f, 0.125f, (std::min)(0.95f, 0.20f * boost * a));
      pushOverlayCircle(out, glowCx, glowCy, glowRx * 0.72f, glowRy * 0.72f,
          1.0f, 0.125f, 0.125f, (std::min)(0.95f, 0.32f * boost * a));
      pushOverlayCircle(out, glowCx, glowCy, glowRx * 0.45f, glowRy * 0.45f,
          1.0f, 0.18f, 0.18f, (std::min)(0.95f, 0.42f * boost * a));
    } else if (row.miniCrit) {
      const float glowCx = cursorX + iconW * 0.5f;
      const float glowCy = y + rowH * 0.5f;
      const float glowRx = iconW * 0.58f;
      const float glowRy = rowH * 0.38f;
      const float boost = row.highlighted ? 1.20f : 1.0f;
      pushOverlayCircle(out, glowCx, glowCy, glowRx, glowRy,
          1.0f, 0.80f, 0.18f, (std::min)(0.90f, 0.20f * boost * a));
      pushOverlayCircle(out, glowCx, glowCy, glowRx * 0.55f, glowRy * 0.55f,
          1.0f, 0.88f, 0.30f, (std::min)(0.90f, 0.36f * boost * a));
    }

    if (slot != nullptr) {
      const float iconY = y + (rowH - iconTargetH) * 0.5f;
      pushOverlayImage(out, cursorX, iconY, iconW, iconTargetH, slot->uv, a);
    } else {
      const float wc = row.highlighted ? 0.25f : 0.92f;
      pushOverlayText(out, cursorX, textY, fontPx * 0.9f, fallbackTag,
          wc, wc, wc, a, UiShellOverlayAlign::Left, iconW);
    }
    cursorX += iconW + gap;

    const auto vc = teamTextColour(row.victimTeam, row.highlighted);
    pushOverlayText(out, cursorX, textY, fontPx, victim,
        vc[0], vc[1], vc[2], a, UiShellOverlayAlign::Left, maxNameW);
    y += rowH + rowGap;
  }
}

UiShellFullscreenBarLayout layoutUiShellFullscreenBar(int clientW, int clientH) {
  UiShellFullscreenBarLayout layout;
  if (clientW < 320 || clientH < 240) return layout;

  const double scale = (std::clamp)(static_cast<double>(clientH) / 1080.0, 0.6667, 1.0);
  const int barH = static_cast<int>(std::lround(48.0 * scale));
  const int pad = static_cast<int>(std::lround(10.0 * scale));
  const int barW = (std::min)(clientW - 2 * pad, static_cast<int>(std::lround(770.0 * scale)));
  layout.valid = true;
  layout.barX = (clientW - barW) / 2;
  layout.barY = clientH - static_cast<int>(std::lround(166.0 * scale));
  layout.barW = barW;
  layout.barH = barH;
  const int btnY = layout.barY + pad;
  const int btnH = barH - 2 * pad;
  const int gap = (std::max)(3, barW / 120);
  const int btnW = (std::min)(barW / 9, static_cast<int>(std::lround(57.0 * scale)));
  int x = layout.barX + pad;
  for (const auto& [kind, label] : {
      std::pair{UiShellFullscreenHitKind::StepBack, "< tick"},
      std::pair{UiShellFullscreenHitKind::PlayPause, "▶"},
      std::pair{UiShellFullscreenHitKind::StepForward, "tick >"},
      std::pair{UiShellFullscreenHitKind::Slower, "- x"},
      std::pair{UiShellFullscreenHitKind::Faster, "+ x"}}) {
    layout.buttons.push_back({kind, x, btnY, btnW, btnH, label});
    x += btnW + gap;
  }
  const int exitW = barW / 7;
  layout.buttons.push_back({UiShellFullscreenHitKind::ExitFullscreen,
    layout.barX + barW - pad - exitW, btnY, exitW, btnH,
    uiTextUtf8(UiTextId::OverlayExitFullscreen)});
  return layout;
}

UiShellFullscreenHit hitTestUiShellFullscreenBar(
    const UiShellFullscreenBarLayout& layout,
    int x,
    int y,
    std::int32_t totalPlaybackTicks) {
  UiShellFullscreenHit hit;
  if (!layout.valid) return hit;

  for (const auto& btn : layout.buttons) {
    if (x >= btn.x && x < (btn.x + btn.w) && y >= btn.y && y < (btn.y + btn.h)) {
      hit.kind = btn.kind;
      return hit;
    }
  }

  (void)totalPlaybackTicks;
  return hit;
}

void appendUiShellPlayerVitals(std::vector<UiShellOverlayShape>& shapes,
    const RECT& viewport, const PlaybackHudState& vitals, const std::string& observedName,
    bool showNumbers, bool thirdPerson) {
  const float width = static_cast<float>(viewport.right - viewport.left);
  const float height = static_cast<float>(viewport.bottom - viewport.top);
  if (width <= 0 || height <= 0) return;
  const float numberPx = std::clamp(height * 0.066f, 22.0f, 80.0f);
  const float y = viewport.top + height * 0.75f;
  const auto draw = [&](float x, float top, float px, const std::string& value,
      UiShellOverlayAlign align, float maxWidth) {
    pushOverlayText(shapes, x + 2, top + 2, px, value, 0, 0, 0, 0.92f,
      align, maxWidth, UiShellOverlayFont::UiBold);
    pushOverlayText(shapes, x, top, px, value, 1, 1, 1, 1,
      align, maxWidth, UiShellOverlayFont::UiBold);
  };
  if (showNumbers && vitals.healthKnown) {
    draw(viewport.left + width * 0.29f, y, numberPx, std::to_string(vitals.health),
      UiShellOverlayAlign::Center, width * 0.22f);
  }
  const float ammoX = viewport.left + width * 0.7f;
  if (showNumbers && vitals.clipKnown && vitals.clip >= 0) {
    draw(ammoX, y, numberPx, std::to_string(vitals.clip),
      UiShellOverlayAlign::Right, width * 0.15f);
  }
  if (showNumbers && vitals.reserveAmmoKnown && vitals.reserveAmmo >= 0) {
    const bool hasClip = vitals.clipKnown && vitals.clip >= 0;
    draw(ammoX + (hasClip ? 5.0f : 0.0f), y + (hasClip ? numberPx * 0.37f : 0.0f),
      hasClip ? numberPx * 0.56f : numberPx, std::to_string(vitals.reserveAmmo),
      hasClip ? UiShellOverlayAlign::Left : UiShellOverlayAlign::Right, width * 0.14f);
  }
  const float nameY = viewport.top + height * (thirdPerson ? 0.77f : 0.58f);
  const float namePx = std::clamp(height * 0.032f, 15.0f, 32.0f);
  draw(viewport.left + width * 0.5f, nameY, namePx, observedName,
    UiShellOverlayAlign::Center, width * 0.45f);
  if (showNumbers && vitals.uberKnown) {
    const int uberPct = std::clamp(static_cast<int>(std::lround(vitals.uberCharge * 100.0f)), 0, 100);
    const float uberPx = std::clamp(height * 0.030f, 15.0f, 30.0f);
    const float uberY = nameY + namePx * (thirdPerson ? 1.15f : 1.22f);
    const std::string uberStr = "UBER " + std::to_string(uberPct) + "%";
    const bool full = uberPct >= 100;
    pushOverlayText(shapes, viewport.left + width * 0.5f + 2.0f, uberY + 2.0f, uberPx, uberStr,
      0.0f, 0.0f, 0.0f, 0.92f, UiShellOverlayAlign::Center, width * 0.35f, UiShellOverlayFont::UiBold);
    pushOverlayText(shapes, viewport.left + width * 0.5f, uberY, uberPx, uberStr,
      full ? 1.0f : 0.48f, full ? 0.86f : 0.90f, full ? 0.25f : 1.0f, 1.0f,
      UiShellOverlayAlign::Center, width * 0.35f, UiShellOverlayFont::UiBold);
  }
}

void appendUiShellFullscreenVitals(std::vector<UiShellOverlayShape>& shapes,
    const UiShellFullscreenBarLayout& bar, const PlaybackHudState& vitals,
    const std::string& name, const std::string& details) {
  if (!bar.valid || (name.empty() && !vitals.healthKnown && !vitals.clipKnown
      && !vitals.reserveAmmoKnown)) return;
  const float scale = bar.barH / 48.0f;
  const float w = (std::min)(390.0f * scale, static_cast<float>(bar.barW));
  const float h = 62.0f * scale;
  const float x = bar.barX + (bar.barW - w) * 0.5f;
  const float y = bar.barY + bar.barH + 7.0f * scale;
  const float pad = 12.0f * scale;
  pushOverlayRect(shapes, x, y, w, h, 0.12f, 0.10f, 0.09f, 0.90f);
  float r = 0.78f, g = 0.42f, b = 0.24f;
  if (vitals.teamKnown) teamRgb(vitals.team, r, g, b);
  pushOverlayRect(shapes, x, y + h - 2.0f, w, 2.0f, r, g, b, 1.0f);
  for (const float fraction : {0.44f, 0.73f}) {
    pushOverlayRect(shapes, x + w * fraction, y, 1.0f, h - 2.0f,
      0.48f, 0.42f, 0.36f, 0.65f);
  }
  const auto label = [&](float left, float top, float size, const std::string& value,
      float available, UiShellOverlayAlign align = UiShellOverlayAlign::Left) {
    pushOverlayText(shapes, left, y + top * scale, size * scale, value,
      0.95f, 0.91f, 0.82f, 1.0f, align, available, UiShellOverlayFont::UiBold);
  };
  label(x + pad, 10.0f, 21.0f, name, w * 0.44f - 2 * pad);
  label(x + pad, 36.0f, 13.0f, details, w * 0.44f - 2 * pad);
  if (vitals.healthKnown) {
    label(x + w * 0.585f, 17.0f, 28.0f, std::to_string(vitals.health),
      w * 0.27f, UiShellOverlayAlign::Center);
  }
  const bool clip = vitals.clipKnown && vitals.clip >= 0;
  const bool reserve = vitals.reserveAmmoKnown && vitals.reserveAmmo >= 0;
  if (clip || reserve) {
    const auto ammo = clip ? std::to_string(vitals.clip) : std::to_string(vitals.reserveAmmo);
    label(x + w * (clip && reserve ? 0.82f : 0.865f), 17.0f, 27.0f, ammo,
      w * 0.17f, UiShellOverlayAlign::Center);
    if (clip && reserve) label(x + w * 0.88f, 26.0f, 13.0f,
      "/ " + std::to_string(vitals.reserveAmmo), w * 0.12f);
  }
}

void appendUiShellControlPoints(std::vector<UiShellOverlayShape>& shapes,
    const std::vector<UiShellControlPoint>& points, int width, int height, float bottom) {
  const double scale = std::clamp(static_cast<double>(height) / 1080.0, 0.6667, 1.0);
  const float margin = static_cast<float>(std::lround(16.0 * scale));
  if (!points.empty()) {
    const float side = std::round(48.0f * static_cast<float>(scale));
    const float gap = side * 0.26f;
    const float rowW = (side + gap) * static_cast<float>(points.size()) - gap;
    float x = (static_cast<float>(width) - rowW) * 0.5f;
    const float y = bottom - side - margin * 0.5f;
    for (const auto& point : points) {
      const int team = point.team;
      float r = 0.27f, g = 0.29f, b = 0.31f;
      if (team == 2 || team == 3) teamRgb(team, r, g, b);
      pushOverlayRect(shapes, x, y, side, side, 0, 0, 0, 0.65f);
      pushOverlayRect(shapes, x + 1, y + 1, side - 2, side - 2, 1, 1, 1, 0.74f);
      pushOverlayRect(shapes, x + 2, y + 2, side - 4, side - 4, r, g, b, 0.93f);
      if (!point.locked && (point.cappingTeam == 2 || point.cappingTeam == 3)) {
        float capR = 0, capG = 0, capB = 0;
        teamRgb(point.cappingTeam, capR, capG, capB);
        const float fill = (side - 4) * std::clamp(point.progress, 0.0f, 1.0f);
        if (fill > 0) {
          pushOverlayRect(shapes, x + 2, y + side - 2 - fill, side - 4, fill,
            capR, capG, capB, 0.96f);
        }
      }
      if (point.locked) {
        const float lockX = x + side * 0.34f;
        const float lockY = y + side * 0.32f;
        const float lockW = side * 0.32f;
        pushOverlayRect(shapes, lockX + lockW * 0.18f, lockY, lockW * 0.64f,
          lockW * 0.6f, 0.92f, 0.87f, 0.72f, 1);
        pushOverlayRect(shapes, lockX + lockW * 0.36f, lockY + lockW * 0.16f,
          lockW * 0.28f, lockW * 0.43f, r, g, b, 1);
        pushOverlayRect(shapes, lockX, lockY + lockW * 0.55f, lockW,
          lockW * 0.58f, 0.92f, 0.87f, 0.72f, 1);
      }
      x += side + gap;
    }
  }
}

void appendUiShellPayloadTrack(std::vector<UiShellOverlayShape>& shapes,
    const std::vector<UiShellPayloadCart>& carts, int width, int height, float bottom) {
  if (carts.empty()) return;
  const double scale = std::clamp(static_cast<double>(height) / 1080.0, 0.6667, 1.0);
  const float fs = static_cast<float>(scale);
  const float trackW = std::round(380.0f * fs);
  const float trackH = std::round(12.0f * fs);
  const float rowH = std::round(36.0f * fs);
  const float gap = std::round(6.0f * fs);
  const float margin = static_cast<float>(std::lround(14.0 * scale));
  const float startX = (static_cast<float>(width) - trackW) * 0.5f;
  const float totalH = static_cast<float>(carts.size()) * rowH
    + static_cast<float>(carts.size() - 1) * gap;
  float y = bottom - totalH - margin * 0.5f;
  for (const auto& cart : carts) {
    if (!cart.valid) continue;
    float tr = 0.25f, tg = 0.56f, tb = 0.85f;
    teamRgb(cart.team == 2 ? 2 : 3, tr, tg, tb);
    const float railY = y + rowH - trackH - 4.0f * fs;
    pushOverlayRect(shapes, startX - 6.0f * fs, y, trackW + 12.0f * fs, rowH,
      0.06f, 0.06f, 0.08f, 0.72f);
    pushOverlayRect(shapes, startX, railY, trackW, trackH, 0.14f, 0.15f, 0.18f, 0.92f);
    const float clamped = std::clamp(cart.progress, 0.0f, 1.0f);
    pushOverlayRect(shapes, startX, railY, trackW * clamped, trackH, tr, tg, tb, 0.88f);
    for (const auto& cp : cart.checkpoints) {
      const float cpDist = std::clamp(cp.pathDistance, 0.0f, 1.0f);
      const float cpX = startX + trackW * cpDist;
      const float cpSize = trackH + 4.0f * fs;
      float cr = 0.65f, cg = 0.65f, cb = 0.68f;
      if (cp.ownerTeam == 2 || cp.ownerTeam == 3) teamRgb(cp.ownerTeam, cr, cg, cb);
      pushOverlayRect(shapes, cpX - cpSize * 0.5f, railY - 2.0f * fs, cpSize, cpSize,
        0.0f, 0.0f, 0.0f, 0.85f);
      pushOverlayRect(shapes, cpX - cpSize * 0.5f + 1.5f, railY - 0.5f * fs,
        cpSize - 3.0f, cpSize - 3.0f, cr, cg, cb, 0.96f);
    }
    const float cartSize = std::round(18.0f * fs);
    const float cartX = startX + trackW * clamped - cartSize * 0.5f;
    const float cartY = railY + (trackH - cartSize) * 0.5f;
    pushOverlayRect(shapes, cartX - 1.0f, cartY - 1.0f, cartSize + 2.0f, cartSize + 2.0f,
      1.0f, 1.0f, 1.0f, 0.92f);
    pushOverlayRect(shapes, cartX, cartY, cartSize, cartSize, tr, tg, tb, 1.0f);

    std::string status;
    float sr = 0.95f, sg = 0.94f, sb = 0.90f;
    if (cart.blocked || (cart.numCappers > 0 && cart.speedLevel == 0)) {
      status = "BLOCKED";
      sr = 1.0f; sg = 0.42f; sb = 0.36f;
    } else if (cart.speedLevel > 0) {
      status = ">> x" + std::to_string((std::max)(1, cart.speedLevel));
      sr = 0.96f; sg = 0.90f; sb = 0.54f;
    } else if (cart.speedLevel < 0) {
      status = "<<";
      sr = 0.96f; sg = 0.62f; sb = 0.30f;
    } else if (cart.recedeSeconds > 0.1) {
      status = "<< " + std::to_string(static_cast<int>(std::ceil(cart.recedeSeconds))) + "s";
      sr = 0.92f; sg = 0.72f; sb = 0.38f;
    } else {
      char pct[16]{};
      std::snprintf(pct, sizeof(pct), "%d%%", static_cast<int>(std::lround(clamped * 100.0f)));
      status = pct;
      sr = 0.78f; sg = 0.82f; sb = 0.88f;
    }
    pushOverlayText(shapes, startX + trackW * 0.5f, y + 2.0f * fs, 13.0f * fs,
      status, sr, sg, sb, 1.0f, UiShellOverlayAlign::Center, trackW,
      UiShellOverlayFont::UiBold);
    y += rowH + gap;
  }
}

UiShellFullscreenOverlayDraw composeUiShellFullscreenOverlay(
    const UiShellFullscreenOverlayInput& input) {
  UiShellFullscreenOverlayDraw draw;
  if (!input.hudVisible || input.clientW < 320 || input.clientH < 240) {
    return draw;
  }

  draw.barLayout = layoutUiShellFullscreenBar(input.clientW, input.clientH);
  draw.barAlpha = computeUiShellBarAlpha(input.barIdleMs, !input.playing, input.barPinnedVisible);
  const double scale = (std::clamp)(static_cast<double>(input.clientH) / 1080.0, 0.6667, 1.0);
  const float margin = static_cast<float>(std::lround(16.0 * scale));
  const double rate = input.tickRate > 1.0 ? input.tickRate : 66.6667;

  const float headerH = std::round(34.0f * static_cast<float>(scale));
  if (!input.broadcastActive) {
    const float width = static_cast<float>(input.clientW);
    const float center = width * 0.5f;
    const float font = headerH * 0.58f;
    pushOverlayRect(draw.shapes, 0, 0, center, headerH, 0.29f, 0.46f, 0.56f, 0.96f);
    pushOverlayRect(draw.shapes, center, 0, width - center, headerH, 0.68f, 0.18f, 0.19f, 0.96f);
    pushOverlayRect(draw.shapes, center - 1, 0, 2, headerH, 1, 1, 1, 0.9f);
    const auto teamText = [&](float x, const std::string& label, UiShellOverlayAlign align) {
      pushOverlayText(draw.shapes, x, (headerH - font) * 0.5f, font,
        label, 1, 1, 1, 1, align, width * 0.32f, UiShellOverlayFont::UiBold);
    };
    teamText(margin, input.bluTeamName.empty() ? "BLU" : input.bluTeamName,
      UiShellOverlayAlign::Left);
    teamText(width - margin, input.redTeamName.empty() ? "RED" : input.redTeamName,
      UiShellOverlayAlign::Right);
    const auto teamStatus = [](std::optional<bool> ready, bool scoreKnown, int score) {
      if (ready) return std::string(*ready ? "Ready" : "Not Ready");
      return scoreKnown ? std::to_string(score) : std::string{};
    };
    teamText(center - margin, teamStatus(input.bluReady, input.bluScoreKnown, input.bluScore),
      UiShellOverlayAlign::Right);
    teamText(center + margin, teamStatus(input.redReady, input.redScoreKnown, input.redScore),
      UiShellOverlayAlign::Left);
    if (input.roundClockKnown) {
      const auto clock = formatTimeMmSs(input.roundClockSeconds);
      pushOverlayText(draw.shapes, center, headerH + 5, font, clock, 1, 1, 1, 1,
        UiShellOverlayAlign::Center, width * 0.2f, UiShellOverlayFont::UiBold);
    }
  }

  // 2. Top-right killfeed (up to 6 recent kills, 6s/10s TTL, VPK icons, crit glow).
  if (input.timeline) {
    const auto rows = buildUiShellKillfeedRows(*input.timeline, input.playbackTick, rate,
        input.observedEntity, input.recorderEntity, input.modTextures);
    draw.killfeedCount = rows.size();
    const float fs = static_cast<float>(scale);
    const float broadcastTop = std::round(14.0f * fs) + std::round(44.0f * fs) + 4.0f * fs;
    UiShellKillfeedLayout kfLayout;
    kfLayout.anchorRight = static_cast<float>(input.clientW) - margin;
    kfLayout.startY = (std::max)(headerH, input.broadcastActive ? broadcastTop : 0.0f) + margin * 0.45f;
    kfLayout.minLeft = margin;
    kfLayout.avoidLeft = input.killfeedAvoidLeft;
    kfLayout.scale = fs;
    appendUiShellKillfeedShapes(draw.shapes, rows, kfLayout, input.killIconAtlas, &draw.killfeedHits);
  }

  // Dual KOTH team countdown clocks placed cleanly under the top scoreboard wings.
  if (input.broadcastActive && (input.redKothClockKnown || input.bluKothClockKnown)) {
    const float fs = static_cast<float>(scale);
    const float kothY = 64.0f * fs;
    const float pillW = 86.0f * fs;
    const float pillH = 26.0f * fs;
    const float centerGap = 148.0f * fs;
    const auto drawKothPill = [&](int team, float cx, bool known, double seconds, bool paused) {
      if (!known) return;
      float r = 0.3f, g = 0.3f, b = 0.35f;
      teamRgb(team, r, g, b);
      const float px = cx - pillW * 0.5f;
      pushOverlayRect(draw.shapes, px, kothY, pillW, pillH,
        paused ? 0.08f : r * 0.45f, paused ? 0.09f : g * 0.45f, paused ? 0.11f : b * 0.45f,
        paused ? 0.78f : 0.92f);
      pushOverlayRect(draw.shapes, px, kothY, pillW, 2.0f * fs, r, g, b, paused ? 0.45f : 1.0f);
      const float fontPx = 15.0f * fs;
      pushOverlayText(draw.shapes, cx, kothY + (pillH - fontPx) * 0.5f, fontPx,
        formatTimeMmSs(seconds), paused ? 0.65f : 0.96f, paused ? 0.68f : 0.96f,
        paused ? 0.72f : 0.97f, 1.0f, UiShellOverlayAlign::Center, pillW - 8.0f * fs,
        UiShellOverlayFont::UiBold);
    };
    drawKothPill(2, static_cast<float>(input.clientW) * 0.5f - centerGap,
      input.redKothClockKnown, input.redKothClockSeconds, input.redKothClockPaused);
    drawKothPill(3, static_cast<float>(input.clientW) * 0.5f + centerGap,
      input.bluKothClockKnown, input.bluKothClockSeconds, input.bluKothClockPaused);
  }

  const float objectiveBottom = input.broadcastActive
    ? static_cast<float>(input.clientH) - 10.0f * static_cast<float>(scale)
    : static_cast<float>(138.0 * scale);
  if (!input.payloadCarts.empty()) {
    appendUiShellPayloadTrack(draw.shapes, input.payloadCarts, input.clientW, input.clientH,
      objectiveBottom);
  } else {
    appendUiShellControlPoints(draw.shapes, input.controlPoints, input.clientW, input.clientH,
      objectiveBottom);
  }

  if (draw.barLayout.valid) {
    const auto& bar = draw.barLayout;
    pushOverlayText(draw.shapes, static_cast<float>(bar.barX),
      static_cast<float>(bar.barY) - 19.0f * static_cast<float>(scale),
      15.0f * static_cast<float>(scale), input.killCountLabel,
      0.95f, 0.90f, 0.82f, 1.0f, UiShellOverlayAlign::Left,
      static_cast<float>(bar.barW), UiShellOverlayFont::UiSemiBold);
    pushOverlayText(draw.shapes, static_cast<float>(bar.barX),
      static_cast<float>(bar.barY) - 38.0f * static_cast<float>(scale),
      14.0f * static_cast<float>(scale), uiTextUtf8(UiTextId::FullscreenFreeLookHint),
      0.88f, 0.92f, 0.98f, 0.9f, UiShellOverlayAlign::Left,
      static_cast<float>(bar.barW), UiShellOverlayFont::UiSemiBold);
  }

  // 4. Bottom fullscreen D3D playback bar (auto-fades after 2s idle).
  if (draw.barLayout.valid && draw.barAlpha > 0.01f) {
    const float a = draw.barAlpha;
    const UiShellFullscreenBarLayout& bar = draw.barLayout;
    pushOverlayRect(draw.shapes, static_cast<float>(bar.barX), static_cast<float>(bar.barY),
      static_cast<float>(bar.barW), static_cast<float>(bar.barH), 0.12f, 0.10f, 0.09f, 0.91f * a);
    pushOverlayRect(draw.shapes, static_cast<float>(bar.barX), static_cast<float>(bar.barY),
      static_cast<float>(bar.barW), 1.0f, 0.35f, 0.40f, 0.48f, 0.65f * a);

    // Transport buttons.
    const float btnFont = static_cast<float>(std::lround(13.0 * scale));
    int statusLeftX = bar.barX;
    int statusRightX = bar.barX + bar.barW;
    for (const auto& btn : bar.buttons) {
      const bool isExit = btn.kind == UiShellFullscreenHitKind::ExitFullscreen;
      if (isExit) {
        statusRightX = btn.x - 12;
      } else {
        statusLeftX = (std::max)(statusLeftX, btn.x + btn.w + 14);
      }
      const bool isPlayback = btn.kind == UiShellFullscreenHitKind::PlayPause;
      const std::string caption = isPlayback
        ? (input.playing ? "Ⅱ" : "▶")
        : btn.label;
      pushOverlayRect(draw.shapes, static_cast<float>(btn.x), static_cast<float>(btn.y),
        static_cast<float>(btn.w), static_cast<float>(btn.h),
        isPlayback ? 0.81f : 0.22f,
        isPlayback ? 0.42f : 0.18f,
        isPlayback ? 0.20f : 0.15f, 0.93f * a);
      pushOverlayText(draw.shapes, static_cast<float>(btn.x) + static_cast<float>(btn.w) * 0.5f,
        static_cast<float>(btn.y) + (static_cast<float>(btn.h) - btnFont) * 0.5f,
        btnFont, caption, 0.94f, 0.95f, 0.97f, a, UiShellOverlayAlign::Center,
        static_cast<float>(btn.w) - 6.0f, UiShellOverlayFont::UiSemiBold);
    }

    // Playback time / speed status label between left controls and exit button.
    if (statusRightX > statusLeftX + 60) {
      const double curSec = static_cast<double>((std::max)(0, input.playbackTick)) / rate;
      const double totSec = static_cast<double>((std::max)(0, input.totalPlaybackTicks)) / rate;
      char info[96]{};
      std::snprintf(info, sizeof(info), "%s / %s   %.2fx",
        formatTimeMmSs(curSec).c_str(), formatTimeMmSs(totSec).c_str(),
        input.speed);
      const float infoY = bar.buttons.empty()
        ? static_cast<float>(bar.barY + bar.barH + 10)
        : static_cast<float>(bar.buttons.front().y)
          + (static_cast<float>(bar.buttons.front().h) - btnFont) * 0.5f;
      pushOverlayText(draw.shapes, static_cast<float>(statusLeftX), infoY, btnFont,
        info, 0.86f, 0.90f, 0.95f, a, UiShellOverlayAlign::Left,
        static_cast<float>(statusRightX - statusLeftX), UiShellOverlayFont::UiSemiBold);
    }
  }

  return draw;
}

}  // namespace tf2::native
