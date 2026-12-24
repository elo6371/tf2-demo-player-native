#pragma once

#include <Windows.h>
#include <cstdint>
#include "ui_strings.h"

namespace tf2::native {

enum class UiPalette;

enum class UiTheme : int {
  Original = 0,
  Morning = 1,
  Night = 2,
  Christmas = 3,
  Count = 4
};

UiTheme uiTheme();
void setUiTheme(UiTheme theme);
UiTheme nextUiTheme(UiTheme theme);

const char* uiThemeKey(UiTheme theme);
const wchar_t* uiThemeKeyW(UiTheme theme);
UiTheme parseUiTheme(const wchar_t* name);
const wchar_t* uiThemeName(UiTheme theme, bool english);
const wchar_t* uiThemeName(UiTheme theme, UiLanguage language);
bool uiThemeIsDark(UiTheme theme);

// Pure palette lookup for a given theme + UiPalette token (0xRRGGBB).
std::uint32_t uiThemePaletteRgb(UiTheme theme, UiPalette token);

// Applies matching Win32 DWM titlebar dark/light mode and optional festive border accent.
void applyWindowThemeChrome(HWND window, UiTheme theme);

}  // namespace tf2::native
