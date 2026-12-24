#pragma once

#include "settings_store.h"

#include <Windows.h>

#include <functional>

namespace tf2::native {

// SET-1 (2026-12-02): Win32 modal/owned settings dialog for feature toggles.
// Control IDs sit in 4401..4409 (toolbar uses 4101..4131, logs panel uses
// 4301..4306) so there is zero overlap with main window controls.
inline constexpr int kUiSettingsOpen = 4141;
inline constexpr int kSettingsCheckFirstPerson = 4401;
inline constexpr int kSettingsCheckSwitchAnim = 4402;
inline constexpr int kSettingsCheckBulletTracer = 4403;
inline constexpr int kSettingsCheckCosmetics = 4404;
inline constexpr int kSettingsButtonClose = 4405;
inline constexpr int kSettingsLabelTitle = 4406;
inline constexpr int kSettingsLabelHint = 4407;
inline constexpr int kSettingsButtonReset = 4408;
inline constexpr int kSettingsButtonApply = 4409;
inline constexpr int kSettingsCheckHalloweenCosmetics = 4410;

struct SettingsRect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
};

struct SettingsPanelLayout {
  int clientWidth = 0;
  int clientHeight = 0;
  SettingsRect title;
  SettingsRect firstPersonBundle;
  SettingsRect switchAnimation;
  SettingsRect bulletTracer;
  SettingsRect cosmetics;
  SettingsRect halloweenCosmetics;
  SettingsRect hint;
  SettingsRect resetButton;
  SettingsRect applyButton;
  SettingsRect closeButton;
  bool valid = false;
};

// Pure DPI-aware layout planner for the owned settings dialog. Every rectangle
// is contained inside [0, clientWidth) x [0, clientHeight) with zero overlap.
SettingsPanelLayout planSettingsPanelLayout(float dpiScale);

// Runtime targets updated immediately (hot-applied) whenever a checkbox toggles.
struct SettingsRuntimeBindings {
  // First-person bundle toggles all three flags together as one group.
  bool* firstPerson = nullptr;
  bool* gestureLayer = nullptr;
  bool* footOrientation = nullptr;
  // Individual feature switches (null when not yet wired by caller).
  bool* switchAnimation = nullptr;
  bool* bulletTracer = nullptr;
  bool* cosmetics = nullptr;
  bool* halloweenCosmetics = nullptr;
  // Optional hook for CosmeticsMode or extra runtime sync on cosmetics toggle.
  std::function<void(bool)> onCosmeticsChanged;
  // Optional notification invoked after each checkbox toggle + saveSettings().
  std::function<void(const char* key, bool value, bool saved)> onToggled;
};

struct SettingsPanelContext {
  PersistentSettings* persistent = nullptr;
  SettingsRuntimeBindings bindings;
};

// Creates the owned Win32 settings dialog window and its 4 BS_AUTOCHECKBOX
// controls, initialized from `context.persistent->features`. When `showWindow`
// is false, the window is created hidden without entering a modal loop (used by
// headless verification / unit probes).
HWND createSettingsPanelWindow(HWND owner, HINSTANCE instance,
    SettingsPanelContext& context, bool showWindow);

// Opens the modal/owned settings dialog and pumps messages until closed.
// Re-enables and focuses `owner` on exit. If already open, focuses it.
bool openSettingsPanel(HWND owner, HINSTANCE instance, SettingsPanelContext& context);

// Closes an open settings dialog created by createSettingsPanelWindow.
bool closeSettingsPanel(HWND dialog);

// Pushes current `PersistentSettings::features` to the dialog's checkboxes.
void syncSettingsPanelCheckboxes(HWND dialog);

// Keyboard/tab model: returns the control ID focus moves to for Tab (with
// `shift`), Up/Left (previous) or Down/Right (next), wrapping in both
// directions. Returns 0 for keys that are not traversal keys, so callers can
// leave Space/Enter/Esc to the control and dialog handlers.
int settingsPanelNavigate(int currentId, unsigned int virtualKey, bool shift);

// Stages the compiled FeatureSettings defaults in the dialog's checkboxes.
// Nothing is written to settings.ini or hot-applied until the user presses
// Apply/Enter; Close/Esc discards the staged state.
void resetSettingsPanelDefaults(HWND dialog);

// Writes and hot-applies every checkbox whose staged state differs from
// `context.persistent->features`, through the same applyCheckboxToggle ->
// saveSettings path a click uses. Returns the number of settings applied, or
// -1 when the dialog/context is invalid.
int applySettingsPanelChanges(HWND dialog);

// Returns the child control HWND for one of `kSettings*` IDs, or nullptr.
HWND settingsPanelControl(HWND dialog, int controlId);

// Applies `features` to `bindings` (used at startup after loadSettings() and on
// hot-apply toggles).
void applyFeatureSettingsToRuntime(const FeatureSettings& features,
    const SettingsRuntimeBindings& bindings);

// Applies only keys marked *Given (i.e. explicitly present in settings.ini)
// so legacy settings.ini files never override compiled/CLI defaults.
void applyGivenFeatureSettingsToRuntime(const PersistentSettings& persistent,
    const SettingsRuntimeBindings& bindings);

// Registers/clears the process-wide SettingsPanelContext used by windowProc
// command/hotkey hooks when `persistent` is a wWinMain local.
void bindSettingsPanelContext(PersistentSettings* persistent,
    const SettingsRuntimeBindings& bindings);
SettingsPanelContext* boundSettingsPanelContext();

class KeyBindTable;
class NativeUiController;
bool openShortcutSettings(HWND owner, KeyBindTable& display, KeyBindTable& camera,
                          Renderer* renderer, NativeUiController* ui,
                          bool* stackDamageNumbers = nullptr);
bool fullscreenMinimapEnabled();
unsigned hitFeedbackVolume();
void setSettingsLiveFrameMs(double ms);
void setSettingsPanelPovLodLocked(bool locked);
bool isSettingsPanelPovLodLocked();
bool openWorkspaceDisplayPanel(HWND owner, Renderer* renderer, int& deathViewMode, bool& stackDamageNumbers);

// True on non-repeat Ctrl+, (VK_OEM_COMMA with Ctrl and without Alt/Shift).
bool isSettingsPanelOpenHotkey(WPARAM wParam, LPARAM lParam);

namespace main_internal {

// Thin main-window UI hooks implemented in src/main_ui.cpp so main.cpp only
// needs one call site in WM_COMMAND and one in WM_KEYDOWN.
bool openSettingsPanel(HWND owner, HINSTANCE instance);

bool openSettingsPanel(HWND owner, HINSTANCE instance,
    tf2::native::PersistentSettings& persistent,
    const tf2::native::SettingsRuntimeBindings& bindings = {});

bool handleSettingsPanelCommand(HWND owner, HINSTANCE instance, int commandId);

bool handleSettingsPanelCommand(HWND owner, HINSTANCE instance, int commandId,
    tf2::native::PersistentSettings& persistent,
    const tf2::native::SettingsRuntimeBindings& bindings = {});

bool handleSettingsPanelKeyDown(HWND owner, HINSTANCE instance, WPARAM wParam,
    LPARAM lParam);

bool handleSettingsPanelKeyDown(HWND owner, HINSTANCE instance, WPARAM wParam,
    LPARAM lParam, tf2::native::PersistentSettings& persistent,
    const tf2::native::SettingsRuntimeBindings& bindings = {});

} // namespace main_internal

} // namespace tf2::native
