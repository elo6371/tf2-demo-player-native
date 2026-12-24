#include "ui_theme.h"
#include "ui_d2d.h"

#include <atomic>
#include <cwchar>

namespace tf2::native {
namespace {

std::atomic<int> g_uiTheme{static_cast<int>(UiTheme::Original)};

using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);

DwmSetWindowAttributeFn resolveDwmSetWindowAttribute() {
  static DwmSetWindowAttributeFn fn = []() -> DwmSetWindowAttributeFn {
    HMODULE mod = GetModuleHandleW(L"dwmapi.dll");
    if (!mod) mod = LoadLibraryW(L"dwmapi.dll");
    if (!mod) return nullptr;
    return reinterpret_cast<DwmSetWindowAttributeFn>(
        GetProcAddress(mod, "DwmSetWindowAttribute"));
  }();
  return fn;
}

}  // namespace

UiTheme uiTheme() {
  const int v = g_uiTheme.load(std::memory_order_relaxed);
  if (v < 0 || v >= static_cast<int>(UiTheme::Count)) return UiTheme::Original;
  return static_cast<UiTheme>(v);
}

void setUiTheme(UiTheme theme) {
  const int v = static_cast<int>(theme);
  const int clamped = (v >= 0 && v < static_cast<int>(UiTheme::Count)) ? v : 0;
  g_uiTheme.store(clamped, std::memory_order_relaxed);
}

UiTheme nextUiTheme(UiTheme theme) {
  const int next = (static_cast<int>(theme) + 1) % static_cast<int>(UiTheme::Count);
  return static_cast<UiTheme>(next);
}

const char* uiThemeKey(UiTheme theme) {
  switch (theme) {
    case UiTheme::Morning: return "morning";
    case UiTheme::Night: return "night";
    case UiTheme::Christmas: return "christmas";
    case UiTheme::Original:
    default: return "original";
  }
}

const wchar_t* uiThemeKeyW(UiTheme theme) {
  switch (theme) {
    case UiTheme::Morning: return L"morning";
    case UiTheme::Night: return L"night";
    case UiTheme::Christmas: return L"christmas";
    case UiTheme::Original:
    default: return L"original";
  }
}

UiTheme parseUiTheme(const wchar_t* name) {
  if (!name || !name[0]) return UiTheme::Original;
  if (_wcsicmp(name, L"morning") == 0 || _wcsicmp(name, L"day") == 0) return UiTheme::Morning;
  if (_wcsicmp(name, L"night") == 0 || _wcsicmp(name, L"midnight") == 0) return UiTheme::Night;
  if (_wcsicmp(name, L"christmas") == 0 || _wcsicmp(name, L"xmas") == 0) return UiTheme::Christmas;
  return UiTheme::Original;
}

const wchar_t* uiThemeName(UiTheme theme, UiLanguage language) {
  if (language == UiLanguage::Korean) {
    switch (theme) {
      case UiTheme::Morning: return L"모닝";
      case UiTheme::Night: return L"나이트";
      case UiTheme::Christmas: return L"크리스마스";
      case UiTheme::Original:
      default: return L"원본";
    }
  }
  const bool english = (language == UiLanguage::English);
  switch (theme) {
    case UiTheme::Morning:
      return english ? L"Morning" : L"早上";
    case UiTheme::Night:
      return english ? L"Night" : L"晚上";
    case UiTheme::Christmas:
      return english ? L"Xmas" : L"圣诞节";
    case UiTheme::Original:
    default:
      return english ? L"Original" : L"原版";
  }
}

const wchar_t* uiThemeName(UiTheme theme, bool english) {
  return uiThemeName(theme, english ? UiLanguage::English : UiLanguage::Chinese);
}

bool uiThemeIsDark(UiTheme theme) {
  return theme != UiTheme::Morning;
}

std::uint32_t uiThemePaletteRgb(UiTheme theme, UiPalette token) {
  switch (theme) {
    case UiTheme::Morning:
      switch (token) {
        case UiPalette::Background: return 0xF4F1EAu;
        case UiPalette::Panel: return 0xFFFFFFu;
        case UiPalette::Highlight: return 0xE6EEF4u;
        case UiPalette::Text: return 0x1E252Bu;
        case UiPalette::Red: return 0xC63B3Bu;
        case UiPalette::Blu: return 0x2E6D99u;
        case UiPalette::Accent: return 0xD96B27u;
        case UiPalette::Bad: return 0xD93025u;
        case UiPalette::Muted: return 0x5B6770u;
        case UiPalette::Line: return 0xCFD6DCu;
        case UiPalette::StatsPaper: return 0xFFFFFFu;
        case UiPalette::StatsStripe: return 0xF2F5F8u;
        case UiPalette::StatsInk: return 0x1E252Bu;
        case UiPalette::StatsRule: return 0xD5DCE2u;
        case UiPalette::StatsBlu: return 0x2E6D99u;
        case UiPalette::StatsRed: return 0xB84239u;
        case UiPalette::StatsWhite: return 0xFFFFFFu;
        default: return 0x000000u;
      }
    case UiTheme::Night:
      switch (token) {
        case UiPalette::Background: return 0x0F131Cu;
        case UiPalette::Panel: return 0x171D2Bu;
        case UiPalette::Highlight: return 0x232D42u;
        case UiPalette::Text: return 0xE3EAF6u;
        case UiPalette::Red: return 0xD44C54u;
        case UiPalette::Blu: return 0x4C8AC4u;
        case UiPalette::Accent: return 0x5B9BFFu;
        case UiPalette::Bad: return 0xFF5C6Cu;
        case UiPalette::Muted: return 0x8A99B5u;
        case UiPalette::Line: return 0x2C3852u;
        case UiPalette::StatsPaper: return 0x141A26u;
        case UiPalette::StatsStripe: return 0x1C2436u;
        case UiPalette::StatsInk: return 0xE3EAF6u;
        case UiPalette::StatsRule: return 0x2C3852u;
        case UiPalette::StatsBlu: return 0x4C8AC4u;
        case UiPalette::StatsRed: return 0xC44C56u;
        case UiPalette::StatsWhite: return 0xFFFFFFu;
        default: return 0x000000u;
      }
    case UiTheme::Christmas:
      switch (token) {
        case UiPalette::Background: return 0x12221Au;
        case UiPalette::Panel: return 0x193025u;
        case UiPalette::Highlight: return 0x264838u;
        case UiPalette::Text: return 0xF7F1E1u;
        case UiPalette::Red: return 0xD63638u;
        case UiPalette::Blu: return 0x4C88A8u;
        case UiPalette::Accent: return 0xD9383Au;
        case UiPalette::Bad: return 0xFF5A4Eu;
        case UiPalette::Muted: return 0xA3BFA8u;
        case UiPalette::Line: return 0xC9A24Du;
        case UiPalette::StatsPaper: return 0x162A20u;
        case UiPalette::StatsStripe: return 0x1F3A2Cu;
        case UiPalette::StatsInk: return 0xF7F1E1u;
        case UiPalette::StatsRule: return 0x3A614Du;
        case UiPalette::StatsBlu: return 0x4C88A8u;
        case UiPalette::StatsRed: return 0xC74345u;
        case UiPalette::StatsWhite: return 0xFFFFFFu;
        default: return 0x000000u;
      }
    case UiTheme::Original:
    default:
      switch (token) {
        case UiPalette::Background: return 0x2B2725u;
        case UiPalette::Panel: return 0x36302Cu;
        case UiPalette::Highlight: return 0x463E38u;
        case UiPalette::Text: return 0xEBE2CAu;
        case UiPalette::Red: return 0xBD3B3Bu;
        case UiPalette::Blu: return 0x5B7A8Cu;
        case UiPalette::Accent: return 0xCF6A32u;
        case UiPalette::Bad: return 0xFF4B3Eu;
        case UiPalette::Muted: return 0x8F8576u;
        case UiPalette::Line: return 0x5A5048u;
        case UiPalette::StatsPaper: return 0x36302Cu;
        case UiPalette::StatsStripe: return 0x463E38u;
        case UiPalette::StatsInk: return 0xEBE2CAu;
        case UiPalette::StatsRule: return 0x5A5048u;
        case UiPalette::StatsBlu: return 0x537987u;
        case UiPalette::StatsRed: return 0xA05749u;
        case UiPalette::StatsWhite: return 0xFFFFFFu;
        default: return 0x000000u;
      }
  }
}

void applyWindowThemeChrome(HWND window, UiTheme theme) {
  if (!window || !IsWindow(window)) return;
  auto fn = resolveDwmSetWindowAttribute();
  if (!fn) return;
  const BOOL dark = uiThemeIsDark(theme) ? TRUE : FALSE;
  // DWMWA_USE_IMMERSIVE_DARK_MODE (20 on Win10 20H1+/Win11, 19 on older Win10)
  if (FAILED(fn(window, 20u, &dark, sizeof(dark)))) {
    fn(window, 19u, &dark, sizeof(dark));
  }
  // Win11 DWMWA_BORDER_COLOR (34) & DWMWA_CAPTION_COLOR (35): COLORREF is 0x00BBGGRR
  const COLORREF kDefaultColor = 0xFFFFFFFFu;
  COLORREF borderColor = kDefaultColor;
  COLORREF captionColor = kDefaultColor;
  if (theme == UiTheme::Christmas) {
    borderColor = RGB(0xC9, 0xA2, 0x4D);   // Festive gold border
    captionColor = RGB(0x12, 0x22, 0x1A);  // Deep evergreen titlebar
  } else if (theme == UiTheme::Night) {
    borderColor = RGB(0x2C, 0x38, 0x52);
    captionColor = RGB(0x0F, 0x13, 0x1C);
  } else if (theme == UiTheme::Morning) {
    borderColor = RGB(0xCF, 0xD6, 0xDC);
    captionColor = RGB(0xF4, 0xF1, 0xEA);
  }
  fn(window, 34u, &borderColor, sizeof(borderColor));
  fn(window, 35u, &captionColor, sizeof(captionColor));
}

}  // namespace tf2::native
