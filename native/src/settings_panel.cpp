#include <atomic>
#include "ui_strings.h"
#include "settings_panel.h"
#include "keybinds.h"
#include "native_ui.h"
#include "ui_theme.h"
#include "ui_d2d.h"

#include <commctrl.h>
#include <d2d1.h>
#include <algorithm>
#include <array>
#include <cwchar>
#include <cstring>

namespace tf2::native {
namespace { std::atomic<double> g_settingsLiveFrameMs{0.0}; }
namespace {

constexpr wchar_t kSettingsDialogClass[] = L"TF2DemoPlayerSettingsDialog";
HWND g_activeSettingsDialog = nullptr;
SettingsPanelContext g_boundContext{};

struct SettingsDialogState;

struct SettingsControlHook {
  HWND control = nullptr;
  WNDPROC original = nullptr;
  SettingsDialogState* state = nullptr;
};

constexpr int kSettingsFocusOrder[] = {
  kSettingsCheckFirstPerson, kSettingsCheckSwitchAnim, kSettingsCheckBulletTracer,
  kSettingsCheckCosmetics, kSettingsCheckHalloweenCosmetics, kSettingsButtonReset,
  kSettingsButtonApply, kSettingsButtonClose
};
constexpr int kSettingsFocusCount =
  static_cast<int>(sizeof(kSettingsFocusOrder) / sizeof(kSettingsFocusOrder[0]));

struct SettingsDialogState {
  SettingsPanelContext* context = nullptr;
  HFONT font = nullptr;
  bool closed = false;
  HWND dialog = nullptr;
  HWND titleLabel = nullptr;
  HWND firstPersonCheck = nullptr;
  HWND switchAnimCheck = nullptr;
  HWND bulletTracerCheck = nullptr;
  HWND cosmeticsCheck = nullptr;
  HWND halloweenCosmeticsCheck = nullptr;
  HWND hintLabel = nullptr;
  HWND resetButton = nullptr;
  HWND applyButton = nullptr;
  HWND closeButton = nullptr;
  SettingsControlHook hooks[kSettingsFocusCount] = {};
  int hookCount = 0;
};

int scaleDip(int dip, float dpiScale) {
  return static_cast<int>(static_cast<float>(dip) * dpiScale + 0.5f);
}

HFONT createDialogFont(UINT dpi) {
  const int height = -MulDiv(9, static_cast<int>(dpi), 72);
  return CreateFontW(height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
    DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

void applyFontToControls(const SettingsDialogState& state, HFONT font) {
  if (!font) return;
  const HWND controls[] = {
    state.titleLabel, state.firstPersonCheck, state.switchAnimCheck,
    state.bulletTracerCheck, state.cosmeticsCheck, state.halloweenCosmeticsCheck, state.hintLabel,
    state.resetButton, state.applyButton, state.closeButton
  };
  for (HWND control : controls) {
    if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
  }
}

void applyLayoutToDialog(HWND dialog, SettingsDialogState& state, float dpiScale) {
  const SettingsPanelLayout plan = planSettingsPanelLayout(dpiScale);
  if (!plan.valid) return;
  const auto move = [](HWND control, const SettingsRect& rect) {
    if (control) MoveWindow(control, rect.x, rect.y, rect.w, rect.h, TRUE);
  };
  move(state.titleLabel, plan.title);
  move(state.firstPersonCheck, plan.firstPersonBundle);
  move(state.switchAnimCheck, plan.switchAnimation);
  move(state.bulletTracerCheck, plan.bulletTracer);
  move(state.cosmeticsCheck, plan.cosmetics);
  move(state.halloweenCosmeticsCheck, plan.halloweenCosmetics);
  move(state.hintLabel, plan.hint);
  move(state.resetButton, plan.resetButton);
  move(state.applyButton, plan.applyButton);
  move(state.closeButton, plan.closeButton);
  InvalidateRect(dialog, nullptr, TRUE);
}

void syncCheckboxesFromState(const SettingsDialogState& state) {
  if (!state.context || !state.context->persistent) return;
  const FeatureSettings& features = state.context->persistent->features;
  const auto setCheck = [](HWND control, bool checked) {
    if (control) {
      SendMessageW(control, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
    }
  };
  setCheck(state.firstPersonCheck, features.firstPersonBundle);
  setCheck(state.switchAnimCheck, features.switchAnimation);
  setCheck(state.bulletTracerCheck, features.bulletTracer);
  setCheck(state.cosmeticsCheck, features.cosmetics);
  setCheck(state.halloweenCosmeticsCheck, features.halloweenCosmetics);
}

bool applyCheckboxToggle(SettingsDialogState& state, int id, bool checked) {
  if (!state.context || !state.context->persistent) return false;
  PersistentSettings& persistent = *state.context->persistent;
  const SettingsRuntimeBindings& bindings = state.context->bindings;
  const char* keyName = nullptr;
  switch (id) {
  case kSettingsCheckFirstPerson:
    persistent.features.firstPersonBundle = checked;
    persistent.firstPersonBundleGiven = true;
    if (bindings.firstPerson) *bindings.firstPerson = checked;
    if (bindings.gestureLayer) *bindings.gestureLayer = checked;
    if (bindings.footOrientation) *bindings.footOrientation = checked;
    keyName = "firstPersonBundle";
    break;
  case kSettingsCheckSwitchAnim:
    persistent.features.switchAnimation = checked;
    persistent.switchAnimationGiven = true;
    if (bindings.switchAnimation) *bindings.switchAnimation = checked;
    keyName = "switchAnimation";
    break;
  case kSettingsCheckBulletTracer:
    persistent.features.bulletTracer = checked;
    persistent.bulletTracerGiven = true;
    if (bindings.bulletTracer) *bindings.bulletTracer = checked;
    keyName = "bulletTracer";
    break;
  case kSettingsCheckCosmetics:
    persistent.features.cosmetics = checked;
    persistent.render.cosmetics = checked;
    persistent.cosmeticsGiven = true;
    if (bindings.cosmetics) *bindings.cosmetics = checked;
    if (bindings.onCosmeticsChanged) bindings.onCosmeticsChanged(checked);
    keyName = "cosmetics";
    break;
  case kSettingsCheckHalloweenCosmetics:
    persistent.features.halloweenCosmetics = checked;
    persistent.render.halloweenCosmetics = checked;
    persistent.halloweenCosmeticsGiven = true;
    if (bindings.halloweenCosmetics) *bindings.halloweenCosmetics = checked;
    keyName = "halloweenCosmetics";
    break;
  default:
    return false;
  }
  const bool saved = saveSettings(persistent);
  if (bindings.onToggled && keyName) {
    bindings.onToggled(keyName, checked, saved);
  }
  return true;
}

constexpr UINT kDmGetDefId = WM_USER + 0;
constexpr UINT kDmSetDefId = WM_USER + 1;
constexpr LRESULT kDcHasDefId = 0x534B;

void moveSettingsFocus(SettingsDialogState& state, int targetId) {
  HWND target = settingsPanelControl(state.dialog, targetId);
  if (target) SetFocus(target);
}

void setCheckboxChecked(HWND control, bool checked) {
  if (control) {
    SendMessageW(control, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
  }
}

void stageCompiledDefaults(SettingsDialogState& state) {
  const FeatureSettings defaults{};
  setCheckboxChecked(state.firstPersonCheck, defaults.firstPersonBundle);
  setCheckboxChecked(state.switchAnimCheck, defaults.switchAnimation);
  setCheckboxChecked(state.bulletTracerCheck, defaults.bulletTracer);
  setCheckboxChecked(state.cosmeticsCheck, defaults.cosmetics);
  setCheckboxChecked(state.halloweenCosmeticsCheck, defaults.halloweenCosmetics);
}

// Returns true when the key was consumed. Tab/arrows move focus; Enter applies
// staged changes; Esc cancels them and closes the dialog.
bool handleSettingsDialogKey(HWND hwnd, SettingsDialogState& state, WPARAM key) {
  if (key == VK_RETURN) {
    applySettingsPanelChanges(hwnd);
    return true;
  }
  if (key == VK_ESCAPE) {
    state.closed = true;
    DestroyWindow(hwnd);
    return true;
  }
  const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
  const HWND focus = GetFocus();
  const int currentId = focus && GetParent(focus) == hwnd
    ? GetDlgCtrlID(focus) : kSettingsFocusOrder[0];
  const int next = settingsPanelNavigate(currentId,
    static_cast<unsigned int>(key), shift);
  if (next != 0) {
    moveSettingsFocus(state, next);
    return true;
  }
  return false;
}

LRESULT CALLBACK settingsControlKeyboardProc(HWND hwnd, UINT message,
    WPARAM wParam, LPARAM lParam) {
  SettingsControlHook* hook = reinterpret_cast<SettingsControlHook*>(
    GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (!hook || !hook->state || !hook->original) {
    return DefWindowProcW(hwnd, message, wParam, lParam);
  }
  if (message == WM_KEYDOWN
      && handleSettingsDialogKey(hook->state->dialog, *hook->state, wParam)) {
    return 0;
  }
  return CallWindowProcW(hook->original, hwnd, message, wParam, lParam);
}

void installControlHook(SettingsDialogState& state, HWND control) {
  if (!control || state.hookCount >= kSettingsFocusCount) return;
  SettingsControlHook& hook = state.hooks[state.hookCount];
  hook.control = control;
  hook.state = &state;
  SetWindowLongPtrW(control, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&hook));
  hook.original = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(control,
    GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(settingsControlKeyboardProc)));
  if (hook.original) ++state.hookCount;
}

void removeControlHooks(SettingsDialogState& state) {
  for (int i = 0; i < state.hookCount; ++i) {
    SettingsControlHook& hook = state.hooks[i];
    if (hook.control && IsWindow(hook.control) && hook.original) {
      SetWindowLongPtrW(hook.control, GWLP_USERDATA, 0);
      SetWindowLongPtrW(hook.control, GWLP_WNDPROC,
        reinterpret_cast<LONG_PTR>(hook.original));
    }
  }
  state.hookCount = 0;
}

LRESULT CALLBACK settingsDialogProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  SettingsDialogState* state = reinterpret_cast<SettingsDialogState*>(
    GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (message) {
  case WM_CREATE: {
    const CREATESTRUCTW* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
    state = create ? static_cast<SettingsDialogState*>(create->lpCreateParams) : nullptr;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
    if (!state) return -1;
    state->dialog = hwnd;
    const UINT dpi = GetDpiForWindow(hwnd);
    const float dpiScale = static_cast<float>(dpi) / 96.0f;
    const SettingsPanelLayout plan = planSettingsPanelLayout(dpiScale);
    if (!plan.valid) return -1;
    const auto make = [&](LPCWSTR className, LPCWSTR text, DWORD style, int id,
        const SettingsRect& rect) {
      return CreateWindowExW(0, className, text, WS_CHILD | WS_VISIBLE | style,
        rect.x, rect.y, rect.w, rect.h, hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        create->hInstance, nullptr);
    };
    state->titleLabel = make(L"STATIC", L"Feature Settings", SS_LEFT,
      kSettingsLabelTitle, plan.title);
    state->firstPersonCheck = make(L"BUTTON", L"First-person weapons && gestures",
      BS_AUTOCHECKBOX | WS_TABSTOP, kSettingsCheckFirstPerson, plan.firstPersonBundle);
    state->switchAnimCheck = make(L"BUTTON", L"Weapon switch animation",
      BS_AUTOCHECKBOX | WS_TABSTOP, kSettingsCheckSwitchAnim, plan.switchAnimation);
    state->bulletTracerCheck = make(L"BUTTON", L"Hitscan bullet tracers",
      BS_AUTOCHECKBOX | WS_TABSTOP, kSettingsCheckBulletTracer, plan.bulletTracer);
    state->cosmeticsCheck = make(L"BUTTON", L"Player cosmetics",
      BS_AUTOCHECKBOX | WS_TABSTOP, kSettingsCheckCosmetics, plan.cosmetics);
    state->halloweenCosmeticsCheck = make(L"BUTTON", L"Halloween cosmetics",
      BS_AUTOCHECKBOX | WS_TABSTOP, kSettingsCheckHalloweenCosmetics, plan.halloweenCosmetics);
    state->hintLabel = make(L"STATIC", L"Changes apply immediately; Reset stages defaults",
      SS_LEFT, kSettingsLabelHint, plan.hint);
    state->resetButton = make(L"BUTTON", L"Reset to defaults",
      BS_PUSHBUTTON | WS_TABSTOP, kSettingsButtonReset, plan.resetButton);
    state->applyButton = make(L"BUTTON", L"Apply",
      BS_DEFPUSHBUTTON | WS_TABSTOP, kSettingsButtonApply, plan.applyButton);
    state->closeButton = make(L"BUTTON", L"Close",
      BS_PUSHBUTTON | WS_TABSTOP, kSettingsButtonClose, plan.closeButton);
    state->font = createDialogFont(dpi);
    applyFontToControls(*state, state->font);
    syncCheckboxesFromState(*state);
    const HWND interactive[] = {
      state->firstPersonCheck, state->switchAnimCheck, state->bulletTracerCheck,
      state->cosmeticsCheck, state->halloweenCosmeticsCheck, state->resetButton, state->applyButton,
      state->closeButton
    };
    for (HWND control : interactive) installControlHook(*state, control);
    return 0;
  }
  case WM_COMMAND: {
    if (!state) break;
    const int id = LOWORD(wParam);
    const int notification = HIWORD(wParam);
    // IsDialogMessageW reports Esc as WM_COMMAND(IDCANCEL) and Enter as
    // WM_COMMAND(default ID) with no BN_CLICKED, so these are not gated on the
    // notification code.
    if (id == kSettingsButtonClose || id == IDCANCEL) {
      state->closed = true;
      DestroyWindow(hwnd);
      return 0;
    }
    if (id == kSettingsButtonReset) {
      resetSettingsPanelDefaults(hwnd);
      return 0;
    }
    if (id == kSettingsButtonApply || id == IDOK) {
      applySettingsPanelChanges(hwnd);
      return 0;
    }
    if (notification == BN_CLICKED) {
      HWND control = settingsPanelControl(hwnd, id);
      if (!control && lParam) control = reinterpret_cast<HWND>(lParam);
      if (control) {
        const bool checked = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
        if (applyCheckboxToggle(*state, id, checked)) return 0;
      }
    }
    break;
  }
  case WM_KEYDOWN:
    if (state && handleSettingsDialogKey(hwnd, *state, wParam)) return 0;
    break;
  case kDmGetDefId:
    // IsDialogMessageW asks the dialog for its default push button; without
    // this a plain window class has none and Enter would not reach Apply.
    return static_cast<LRESULT>(MAKELRESULT(kSettingsButtonApply, kDcHasDefId));
  case kDmSetDefId:
    return DefWindowProcW(hwnd, message, wParam, lParam);
  case WM_DPICHANGED: {
    if (!state) break;
    const UINT newDpi = HIWORD(wParam);
    const float dpiScale = static_cast<float>(newDpi) / 96.0f;
    if (lParam) {
      const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
      SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
        suggested->right - suggested->left, suggested->bottom - suggested->top,
        SWP_NOZORDER | SWP_NOACTIVATE);
    }
    HFONT newFont = createDialogFont(newDpi);
    if (newFont) {
      if (state->font) DeleteObject(state->font);
      state->font = newFont;
      applyFontToControls(*state, state->font);
    }
    applyLayoutToDialog(hwnd, *state, dpiScale);
    return 0;
  }
  case WM_CTLCOLORSTATIC: {
    HDC hdc = reinterpret_cast<HDC>(wParam);
    if (hdc) {
      SetBkColor(hdc, GetSysColor(COLOR_BTNFACE));
      SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
    }
    return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
  }
  case WM_CLOSE:
    if (state) state->closed = true;
    DestroyWindow(hwnd);
    return 0;
  case WM_DESTROY:
    if (state) {
      removeControlHooks(*state);
      state->closed = true;
    }
    if (g_activeSettingsDialog == hwnd) g_activeSettingsDialog = nullptr;
    return 0;
  case WM_NCDESTROY:
    if (state) {
      if (state->font) DeleteObject(state->font);
      delete state;
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    }
    return 0;
  }
  return DefWindowProcW(hwnd, message, wParam, lParam);
}

bool ensureSettingsDialogClassRegistered(HINSTANCE instance) {
  WNDCLASSEXW existing{};
  existing.cbSize = sizeof(existing);
  if (GetClassInfoExW(instance, kSettingsDialogClass, &existing)) return true;
  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.lpfnWndProc = settingsDialogProc;
  windowClass.hInstance = instance;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
  windowClass.lpszClassName = kSettingsDialogClass;
  return RegisterClassExW(&windowClass) != 0;
}

} // namespace

SettingsPanelLayout planSettingsPanelLayout(float dpiScale) {
  const float scale = (std::max)(0.5f, (std::min)(dpiScale, 4.0f));
  SettingsPanelLayout plan{};
  plan.clientWidth = scaleDip(420, scale);
  const int margin = scaleDip(20, scale);
  const int rowWidth = plan.clientWidth - 2 * margin;
  const int titleHeight = scaleDip(22, scale);
  const int checkHeight = scaleDip(26, scale);
  const int gap = scaleDip(10, scale);
  const int hintHeight = scaleDip(20, scale);
  const int buttonWidth = scaleDip(96, scale);
  const int resetWidth = scaleDip(132, scale);
  const int buttonHeight = scaleDip(30, scale);

  int y = margin;
  plan.title = {margin, y, rowWidth, titleHeight};
  y += titleHeight + gap;
  plan.firstPersonBundle = {margin, y, rowWidth, checkHeight};
  y += checkHeight + gap;
  plan.switchAnimation = {margin, y, rowWidth, checkHeight};
  y += checkHeight + gap;
  plan.bulletTracer = {margin, y, rowWidth, checkHeight};
  y += checkHeight + gap;
  plan.cosmetics = {margin, y, rowWidth, checkHeight};
  y += checkHeight + gap;
  plan.halloweenCosmetics = {margin, y, rowWidth, checkHeight};
  y += checkHeight + scaleDip(12, scale);
  plan.hint = {margin, y, rowWidth, hintHeight};
  y += hintHeight + scaleDip(14, scale);
  plan.closeButton = {plan.clientWidth - margin - buttonWidth, y, buttonWidth, buttonHeight};
  plan.applyButton = {plan.closeButton.x - gap - buttonWidth, y, buttonWidth, buttonHeight};
  plan.resetButton = {margin, y, resetWidth, buttonHeight};
  plan.clientHeight = y + buttonHeight + margin;
  plan.valid = plan.clientWidth > 0 && plan.clientHeight > 0 && rowWidth > 0;
  return plan;
}

int settingsPanelNavigate(int currentId, unsigned int virtualKey, bool shift) {
  int index = -1;
  for (int i = 0; i < kSettingsFocusCount; ++i) {
    if (kSettingsFocusOrder[i] == currentId) {
      index = i;
      break;
    }
  }
  if (index < 0) return 0;
  bool previous = false;
  switch (virtualKey) {
  case VK_TAB: previous = shift; break;
  case VK_UP:
  case VK_LEFT: previous = true; break;
  case VK_DOWN:
  case VK_RIGHT: previous = false; break;
  default: return 0;
  }
  const int next = previous
    ? (index + kSettingsFocusCount - 1) % kSettingsFocusCount
    : (index + 1) % kSettingsFocusCount;
  return kSettingsFocusOrder[next];
}

void resetSettingsPanelDefaults(HWND dialog) {
  if (!dialog || !IsWindow(dialog)) return;
  SettingsDialogState* state = reinterpret_cast<SettingsDialogState*>(
    GetWindowLongPtrW(dialog, GWLP_USERDATA));
  if (state) stageCompiledDefaults(*state);
}

int applySettingsPanelChanges(HWND dialog) {
  if (!dialog || !IsWindow(dialog)) return -1;
  SettingsDialogState* state = reinterpret_cast<SettingsDialogState*>(
    GetWindowLongPtrW(dialog, GWLP_USERDATA));
  if (!state || !state->context || !state->context->persistent) return -1;
  struct Staged { int id; HWND control; bool current; };
  const FeatureSettings& features = state->context->persistent->features;
  const Staged staged[] = {
    {kSettingsCheckFirstPerson, state->firstPersonCheck, features.firstPersonBundle},
    {kSettingsCheckSwitchAnim, state->switchAnimCheck, features.switchAnimation},
    {kSettingsCheckBulletTracer, state->bulletTracerCheck, features.bulletTracer},
    {kSettingsCheckCosmetics, state->cosmeticsCheck, features.cosmetics},
    {kSettingsCheckHalloweenCosmetics, state->halloweenCosmeticsCheck, features.halloweenCosmetics}
  };
  int applied = 0;
  for (const Staged& item : staged) {
    if (!item.control) continue;
    const bool value = SendMessageW(item.control, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (value == item.current) continue;
    if (applyCheckboxToggle(*state, item.id, value)) ++applied;
  }
  return applied;
}

HWND createSettingsPanelWindow(HWND owner, HINSTANCE instance,
    SettingsPanelContext& context, bool showWindow) {
  if (!context.persistent) return nullptr;
  HINSTANCE effectiveInstance = instance ? instance : GetModuleHandleW(nullptr);
  if (!ensureSettingsDialogClassRegistered(effectiveInstance)) return nullptr;

  const UINT ownerDpi = owner ? GetDpiForWindow(owner) : 96u;
  const float dpiScale = static_cast<float>(ownerDpi ? ownerDpi : 96u) / 96.0f;
  const SettingsPanelLayout plan = planSettingsPanelLayout(dpiScale);
  if (!plan.valid) return nullptr;

  constexpr DWORD kStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
  constexpr DWORD kExStyle = WS_EX_DLGMODALFRAME;
  RECT windowRect{0, 0, plan.clientWidth, plan.clientHeight};
  if (!AdjustWindowRectExForDpi(&windowRect, kStyle, FALSE, kExStyle, ownerDpi ? ownerDpi : 96u)) {
    AdjustWindowRectEx(&windowRect, kStyle, FALSE, kExStyle);
  }
  const int outerWidth = windowRect.right - windowRect.left;
  const int outerHeight = windowRect.bottom - windowRect.top;

  int posX = CW_USEDEFAULT;
  int posY = CW_USEDEFAULT;
  if (owner) {
    RECT ownerRect{};
    if (GetWindowRect(owner, &ownerRect)) {
      posX = ownerRect.left + ((ownerRect.right - ownerRect.left) - outerWidth) / 2;
      posY = ownerRect.top + ((ownerRect.bottom - ownerRect.top) - outerHeight) / 2;
    }
  }

  SettingsDialogState* state = new SettingsDialogState();
  state->context = &context;
  HWND dialog = CreateWindowExW(
    kExStyle, kSettingsDialogClass, L"Settings - TF2 Demo Player",
    kStyle | (showWindow ? WS_VISIBLE : 0u),
    posX, posY, outerWidth, outerHeight,
    owner, nullptr, effectiveInstance, state);
  if (!dialog) {
    delete state;
    return nullptr;
  }
  g_activeSettingsDialog = dialog;
  if (showWindow) {
    ShowWindow(dialog, SW_SHOW);
    UpdateWindow(dialog);
    // Start keyboard navigation on the first feature checkbox, not on the
    // frame, so Tab/arrows reach every control immediately.
    if (state->firstPersonCheck) SetFocus(state->firstPersonCheck);
  }
  return dialog;
}

bool openSettingsPanel(HWND owner, HINSTANCE instance, SettingsPanelContext& context) {
  if (!context.persistent) return false;
  if (g_activeSettingsDialog && IsWindow(g_activeSettingsDialog)) {
    SetForegroundWindow(g_activeSettingsDialog);
    return true;
  }
  HWND dialog = createSettingsPanelWindow(owner, instance, context, true);
  if (!dialog) return false;

  const bool ownerWasEnabled = owner && IsWindowEnabled(owner) != FALSE;
  if (owner && ownerWasEnabled) EnableWindow(owner, FALSE);

  MSG msg{};
  while (IsWindow(dialog)) {
    const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
    if (got <= 0) {
      if (got == 0) PostQuitMessage(static_cast<int>(msg.wParam));
      break;
    }
    if (IsDialogMessageW(dialog, &msg)) continue;
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  if (owner && ownerWasEnabled && IsWindow(owner)) {
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
  }
  return true;
}

bool closeSettingsPanel(HWND dialog) {
  if (!dialog || !IsWindow(dialog)) return false;
  return DestroyWindow(dialog) != FALSE;
}

void syncSettingsPanelCheckboxes(HWND dialog) {
  if (!dialog || !IsWindow(dialog)) return;
  const SettingsDialogState* state = reinterpret_cast<const SettingsDialogState*>(
    GetWindowLongPtrW(dialog, GWLP_USERDATA));
  if (state) syncCheckboxesFromState(*state);
}

HWND settingsPanelControl(HWND dialog, int controlId) {
  if (!dialog || !IsWindow(dialog)) return nullptr;
  const SettingsDialogState* state = reinterpret_cast<const SettingsDialogState*>(
    GetWindowLongPtrW(dialog, GWLP_USERDATA));
  if (!state) return nullptr;
  switch (controlId) {
  case kSettingsLabelTitle: return state->titleLabel;
  case kSettingsCheckFirstPerson: return state->firstPersonCheck;
  case kSettingsCheckSwitchAnim: return state->switchAnimCheck;
  case kSettingsCheckBulletTracer: return state->bulletTracerCheck;
  case kSettingsCheckCosmetics: return state->cosmeticsCheck;
  case kSettingsCheckHalloweenCosmetics: return state->halloweenCosmeticsCheck;
  case kSettingsLabelHint: return state->hintLabel;
  case kSettingsButtonReset: return state->resetButton;
  case kSettingsButtonApply: return state->applyButton;
  case kSettingsButtonClose: return state->closeButton;
  default: return nullptr;
  }
}

void applyFeatureSettingsToRuntime(const FeatureSettings& features,
    const SettingsRuntimeBindings& bindings) {
  if (bindings.firstPerson) *bindings.firstPerson = features.firstPersonBundle;
  if (bindings.gestureLayer) *bindings.gestureLayer = features.firstPersonBundle;
  if (bindings.footOrientation) *bindings.footOrientation = features.firstPersonBundle;
  if (bindings.switchAnimation) *bindings.switchAnimation = features.switchAnimation;
  if (bindings.bulletTracer) *bindings.bulletTracer = features.bulletTracer;
  if (bindings.cosmetics) *bindings.cosmetics = features.cosmetics;
  if (bindings.halloweenCosmetics) *bindings.halloweenCosmetics = features.halloweenCosmetics;
  if (bindings.onCosmeticsChanged) bindings.onCosmeticsChanged(features.cosmetics);
}

void applyGivenFeatureSettingsToRuntime(const PersistentSettings& persistent,
    const SettingsRuntimeBindings& bindings) {
  if (persistent.firstPersonBundleGiven) {
    if (bindings.firstPerson) *bindings.firstPerson = persistent.features.firstPersonBundle;
    if (bindings.gestureLayer) *bindings.gestureLayer = persistent.features.firstPersonBundle;
    if (bindings.footOrientation) *bindings.footOrientation = persistent.features.firstPersonBundle;
  }
  if (persistent.switchAnimationGiven && bindings.switchAnimation) {
    *bindings.switchAnimation = persistent.features.switchAnimation;
  }
  if (persistent.bulletTracerGiven && bindings.bulletTracer) {
    *bindings.bulletTracer = persistent.features.bulletTracer;
  }
  if (persistent.cosmeticsGiven) {
    if (bindings.cosmetics) *bindings.cosmetics = persistent.features.cosmetics;
    if (bindings.onCosmeticsChanged) bindings.onCosmeticsChanged(persistent.features.cosmetics);
  }
  if (persistent.halloweenCosmeticsGiven && bindings.halloweenCosmetics) {
    *bindings.halloweenCosmetics = persistent.features.halloweenCosmetics;
  }
}

void bindSettingsPanelContext(PersistentSettings* persistent,
    const SettingsRuntimeBindings& bindings) {
  g_boundContext.persistent = persistent;
  g_boundContext.bindings = bindings;
}

SettingsPanelContext* boundSettingsPanelContext() {
  return g_boundContext.persistent ? &g_boundContext : nullptr;
}

namespace {
constexpr int kShortcutActions = 4470;
constexpr int kShortcutChord = 4471;
constexpr int kShortcutApply = 4472;
constexpr int kShortcutStatus = 4473;
constexpr int kFullscreenMinimap = 4474;
constexpr int kWorkspacePage = 4500;
constexpr int kWorkspaceSearch = 4510;
constexpr int kWorkspaceQuality = 4511;
constexpr int kWorkspaceScale = 4512;
constexpr int kWorkspaceVsync = 4513;
constexpr int kWorkspaceKills = 4514;
constexpr int kWorkspaceDamage = 4515;
constexpr int kWorkspaceTrails = 4516;
constexpr int kWorkspaceBullets = 4517;
constexpr int kWorkspaceSightLines = 4590;
constexpr int kWorkspaceRagdolls = 4591;
constexpr int kWorkspaceVolume = 4518;
constexpr int kWorkspaceReset = 4519;
constexpr int kWorkspaceQualityLabel = 4520;
constexpr int kWorkspaceScaleLabel = 4521;
constexpr int kWorkspaceVolumeLabel = 4522;
constexpr int kWorkspaceShortcutLabel = 4523;
constexpr int kWorkspaceChordLabel = 4524;
constexpr int kWorkspacePath = 4525;
constexpr int kWorkspaceDetection = 4526;
constexpr int kWorkspaceLanguageLabel = 4527;
constexpr int kWorkspaceLanguage = 4528;
constexpr int kWorkspaceHeading = 4529;
constexpr int kHitFeedbackVolumeLabel = 4530;
constexpr int kHitFeedbackVolume = 4531;
constexpr int kWorkspaceSection = 4532;
constexpr int kWorkspaceScaleSlider = 4533;
constexpr int kWorkspaceVolumeSlider = 4534;
constexpr int kHitFeedbackVolumeSlider = 4535;
constexpr int kDemoCacheLabel = 4536;
constexpr int kDemoCachePath = 4537;
constexpr int kDemoCacheSave = 4538;
constexpr int kWorkspaceAntiAliasingLabel = 4539;
constexpr int kWorkspaceAntiAliasing = 4540;
constexpr int kWorkspaceTexResLabel = 4541;
constexpr int kWorkspaceTexRes = 4542;
constexpr int kWorkspaceTexDetailLabel = 4543;
constexpr int kWorkspaceTexDetail = 4544;
constexpr int kWorkspaceAnisoLabel = 4545;
constexpr int kWorkspaceAniso = 4546;
constexpr int kWorkspaceCosmetics = 4547;
constexpr int kWorkspaceLivePerf = 4548;
constexpr int kWorkspaceModelLodLabel = 4549;
constexpr int kWorkspaceModelLod = 4550;
constexpr int kWorkspaceSky3d = 4551;
constexpr int kWorkspaceWater = 4552;
constexpr int kWorkspaceWorldLights = 4553;
constexpr int kWorkspaceTrajHigh = 4554;
constexpr int kWorkspaceRapidFire = 4555;
constexpr int kWorkspaceHalloweenCosmetics = 4556;
constexpr int kWorkspaceDamageBatch = 4557;

int aaComboIndex(int aa) {
  if (aa >= 8) return 3;
  if (aa >= 4) return 2;
  if (aa >= 2) return 1;
  return 0;
}
int aaFromComboIndex(LRESULT idx) {
  if (idx == 3) return 8;
  if (idx == 2) return 4;
  if (idx == 1) return 2;
  return 0;
}
int texResComboIndex(int atlasMax) {
  if (atlasMax >= 1024) return 2;
  if (atlasMax >= 512) return 1;
  return 0;
}
int texResFromComboIndex(LRESULT idx) {
  if (idx == 2) return 1024;
  if (idx == 1) return 512;
  return 128;
}
int texDetailComboIndex(int mipBias) {
  if (mipBias <= 0) return 0;
  if (mipBias == 1) return 1;
  if (mipBias == 2) return 2;
  return 3;
}
int texDetailFromComboIndex(LRESULT idx) {
  if (idx <= 0) return 0;
  if (idx == 1) return 1;
  if (idx == 2) return 2;
  return 3;
}
int anisoComboIndex(int level) {
  if (level >= 16) return 4;
  if (level >= 8) return 3;
  if (level >= 4) return 2;
  if (level >= 2) return 1;
  return 0;
}
int anisoFromComboIndex(LRESULT idx) {
  if (idx == 4) return 16;
  if (idx == 3) return 8;
  if (idx == 2) return 4;
  if (idx == 1) return 2;
  return 1;
}
int modelLodComboIndex(int lod) { return lod <= 0 ? 0 : lod == 1 ? 1 : lod == 2 ? 2 : 3; }
int modelLodFromComboIndex(LRESULT idx) { return idx == 0 ? 0 : idx == 1 ? 1 : idx == 2 ? 2 : 4; }
int qualityPresetComboIndex(QualityPreset p) { return p == QualityPreset::Standard ? 1 : p == QualityPreset::LowMemory ? 2 : 0; }
inline COLORREF rgbFromThemeToken(UiPalette token) {
  const std::uint32_t c = uiThemePaletteRgb(uiTheme(), token);
  return RGB((c >> 16) & 0xFFu, (c >> 8) & 0xFFu, c & 0xFFu);
}
inline COLORREF settingsBackground() { return rgbFromThemeToken(UiPalette::Background); }
inline COLORREF settingsSidebar() { return rgbFromThemeToken(UiPalette::Background); }
inline COLORREF settingsPanel() { return rgbFromThemeToken(UiPalette::Panel); }
inline COLORREF settingsHighlight() { return rgbFromThemeToken(UiPalette::Highlight); }
inline COLORREF settingsLine() { return rgbFromThemeToken(UiPalette::Line); }
inline COLORREF settingsText() { return rgbFromThemeToken(UiPalette::Text); }
inline COLORREF settingsMuted() { return rgbFromThemeToken(UiPalette::Muted); }
inline COLORREF settingsAccent() { return rgbFromThemeToken(UiPalette::Accent); }
inline COLORREF settingsAccentText() {
  const COLORREF a = settingsAccent();
  const int luma = (299 * GetRValue(a) + 587 * GetGValue(a) + 114 * GetBValue(a)) / 1000;
  return luma > 165 ? RGB(20, 22, 26) : RGB(250, 250, 252);
}

inline D2D1_COLOR_F d2dColor(COLORREF c, float alpha = 1.0f) {
  return D2D1::ColorF(GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f, alpha);
}

struct SettingsD2DContext {
  ID2D1Factory* factory = nullptr;
  ID2D1DCRenderTarget* target = nullptr;
  bool attempted = false;

  bool ensure() {
    if (target) return true;
    if (attempted) return false;
    attempted = true;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory)) || !factory) return false;
    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_DEFAULT,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
      96.0f, 96.0f, D2D1_RENDER_TARGET_USAGE_GDI_COMPATIBLE, D2D1_FEATURE_LEVEL_DEFAULT);
    if (FAILED(factory->CreateDCRenderTarget(&props, &target)) || !target) {
      factory->Release();
      factory = nullptr;
      return false;
    }
    target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    return true;
  }
  ~SettingsD2DContext() {
    if (target) target->Release();
    if (factory) factory->Release();
  }
};

SettingsD2DContext& settingsD2D() {
  static SettingsD2DContext ctx;
  return ctx;
}

const UiTextId kPageNames[] = {UiTextId::Graphics, UiTextId::Playback, UiTextId::Display, UiTextId::Sound,
  UiTextId::Shortcuts, UiTextId::AnomalyDetection, UiTextId::PathsAndCache};

constexpr std::array kWorkspaceToggles{kWorkspaceVsync, kWorkspaceKills, kWorkspaceDamage,
  kWorkspaceDamageBatch, kWorkspaceTrails, kWorkspaceBullets, kFullscreenMinimap, kWorkspaceCosmetics,
  kWorkspaceSky3d, kWorkspaceWater, kWorkspaceWorldLights, kWorkspaceTrajHigh, kWorkspaceRapidFire,
  kWorkspaceHalloweenCosmetics, kWorkspaceSightLines, kWorkspaceRagdolls};

void paintRoundedRect(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF border) {
  if (r.right <= r.left || r.bottom <= r.top) return;
  auto& d2d = settingsD2D();
  if (d2d.ensure()) {
    RECT bindRc = r;
    if (SUCCEEDED(d2d.target->BindDC(dc, &bindRc))) {
      d2d.target->BeginDraw();
      const float w = static_cast<float>(r.right - r.left);
      const float h = static_cast<float>(r.bottom - r.top);
      const float rad = (std::min)(static_cast<float>(radius) * 0.5f, (std::min)(w, h) * 0.5f);
      const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
        D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f), rad, rad);
      ID2D1SolidColorBrush* fillBr = nullptr;
      ID2D1SolidColorBrush* borderBr = nullptr;
      if (SUCCEEDED(d2d.target->CreateSolidColorBrush(d2dColor(fill), &fillBr)) && fillBr) {
        d2d.target->FillRoundedRectangle(rr, fillBr);
        fillBr->Release();
      }
      if (border != fill && SUCCEEDED(d2d.target->CreateSolidColorBrush(d2dColor(border), &borderBr)) && borderBr) {
        d2d.target->DrawRoundedRectangle(rr, borderBr, 1.0f);
        borderBr->Release();
      }
      d2d.target->EndDraw();
      return;
    }
  }
  HBRUSH br = CreateSolidBrush(fill);
  HPEN pen = CreatePen(PS_SOLID, 1, border);
  HGDIOBJ oldBr = SelectObject(dc, br);
  HGDIOBJ oldPen = SelectObject(dc, pen);
  RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
  SelectObject(dc, oldPen);
  SelectObject(dc, oldBr);
  DeleteObject(pen);
  DeleteObject(br);
}

void paintToggleSwitch(HDC dc, const RECT& track, bool checked) {
  if (track.right <= track.left || track.bottom <= track.top) return;
  const COLORREF trackFill = checked ? settingsAccent() : settingsBackground();
  const COLORREF trackBorder = checked ? settingsAccent() : settingsLine();
  const COLORREF knobColor = checked ? settingsAccentText() : settingsMuted();
  auto& d2d = settingsD2D();
  if (d2d.ensure()) {
    RECT bindRc = track;
    if (SUCCEEDED(d2d.target->BindDC(dc, &bindRc))) {
      d2d.target->BeginDraw();
      const float w = static_cast<float>(track.right - track.left);
      const float h = static_cast<float>(track.bottom - track.top);
      const float pillR = h * 0.5f;
      const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
        D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f), pillR, pillR);
      ID2D1SolidColorBrush* fillBr = nullptr;
      ID2D1SolidColorBrush* borderBr = nullptr;
      ID2D1SolidColorBrush* knobBr = nullptr;
      if (SUCCEEDED(d2d.target->CreateSolidColorBrush(d2dColor(trackFill), &fillBr)) && fillBr) {
        d2d.target->FillRoundedRectangle(rr, fillBr);
        fillBr->Release();
      }
      if (!checked && SUCCEEDED(d2d.target->CreateSolidColorBrush(d2dColor(trackBorder), &borderBr)) && borderBr) {
        d2d.target->DrawRoundedRectangle(rr, borderBr, 1.0f);
        borderBr->Release();
      }
      if (SUCCEEDED(d2d.target->CreateSolidColorBrush(d2dColor(knobColor), &knobBr)) && knobBr) {
        const float pad = (std::max)(2.5f, h * 0.15f);
        const float knobR = (h * 0.5f) - pad;
        const float cx = checked ? (w - pad - knobR) : (pad + knobR);
        d2d.target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, h * 0.5f), knobR, knobR), knobBr);
        knobBr->Release();
      }
      d2d.target->EndDraw();
      return;
    }
  }
  paintRoundedRect(dc, track, track.bottom - track.top, trackFill, trackBorder);
  const LONG pad = 3;
  const LONG diam = (track.bottom - track.top) - pad * 2;
  const LONG kx = checked ? (track.right - pad - diam) : (track.left + pad);
  paintRoundedRect(dc, RECT{kx, track.top + pad, kx + diam, track.bottom - pad}, diam, knobColor, knobColor);
}

std::size_t workspaceToggleIndex(int id) {
  return static_cast<std::size_t>(std::find(kWorkspaceToggles.begin(),
    kWorkspaceToggles.end(), id) - kWorkspaceToggles.begin());
}

void paintSettingsRect(HDC dc, const RECT& region, COLORREF color) {
  const HBRUSH brush = CreateSolidBrush(color);
  FillRect(dc, &region, brush);
  DeleteObject(brush);
}

unsigned& hitFeedbackVolumePreference() {
  static unsigned percent = (std::min)(100u, GetPrivateProfileIntW(
    L"audio", L"hitFeedbackVolume", 100, settingsPath().c_str()));
  return percent;
}

bool& fullscreenMinimapPreference() {
  static bool enabled = GetPrivateProfileIntW(L"display", L"fullscreenMinimap", 0,
    settingsPath().c_str()) != 0;
  return enabled;
}

struct ShortcutAction {
  KeyBindTable* table;
  std::string id;
  std::wstring label;
};

struct ShortcutEditor {
  std::vector<ShortcutAction> actions;
  Renderer* renderer = nullptr;
  NativeUiController* ui = nullptr;
  bool* stackDamageNumbers = nullptr;
  int page = 0;
  HFONT font = nullptr;
  std::array<bool, kWorkspaceToggles.size()> toggleValues{};
};

LRESULT CALLBACK shortcutListProc(HWND list, UINT message, WPARAM wp, LPARAM lp,
                                  UINT_PTR id, DWORD_PTR) {
  if (message == WM_NCDESTROY) RemoveWindowSubclass(list, shortcutListProc, id);
  if (message == WM_LBUTTONUP) {
    const LRESULT hit = SendMessageW(list, LB_ITEMFROMPOINT, 0, lp);
    const int item = LOWORD(hit);
    RECT row{};
    const LONG x = static_cast<short>(LOWORD(lp));
    const UINT dpi = GetDpiForWindow(list);
    if (!HIWORD(hit) && SendMessageW(list, LB_GETITEMRECT, item,
          reinterpret_cast<LPARAM>(&row)) != LB_ERR
        && x >= row.right - MulDiv(151, dpi, 96) && x < row.right - MulDiv(8, dpi, 96)) {
      const LRESULT result = DefSubclassProc(list, message, wp, lp);
      SendMessageW(list, LB_SETCURSEL, item, 0);
      const HWND dialog = GetParent(list);
      SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(kShortcutActions, LBN_DBLCLK),
        reinterpret_cast<LPARAM>(list));
      return result;
    }
  }
  return DefSubclassProc(list, message, wp, lp);
}

std::wstring shortcutLabel(const std::string& action) {
  if (action == "hud.broadcast") return uiText(UiTextId::BroadcastHud);
  if (action == "playback.slower") return uiText(UiTextId::SlowPlayback);
  if (action == "playback.resetSpeed") return uiText(UiTextId::ResetPlaybackSpeed);
  if (action == "playback.faster") return uiText(UiTextId::FasterPlayback);
  if (action == "hud.outline") return uiText(UiTextId::Outline);
  if (action == "hud.overview") return uiText(UiTextId::ToolMinimap);
  if (action == "hud.toggle") return uiText(UiTextId::MenuViewHudToggle);
  if (action == "hud.preview") return uiText(UiTextId::MenuViewHudPreview);
  if (action == "hud.reset") return uiText(UiTextId::MenuViewHudReset);
  if (action == "ui.matchStats") return uiText(UiTextId::MatchStats);
  return std::wstring(action.begin(), action.end());
}

LRESULT CALLBACK shortcutEditorProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
  if (message == WM_NCCREATE) {
    const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lp);
    SetWindowLongPtrW(dialog, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
  }
  auto* editor = reinterpret_cast<ShortcutEditor*>(GetWindowLongPtrW(dialog, GWLP_USERDATA));
  if (!editor) return DefWindowProcW(dialog, message, wp, lp);
  const auto px = [dpi = GetDpiForWindow(dialog)](int dip) { return MulDiv(dip, dpi, 96); };
  const auto showPage = [&]() {
    const int page = editor->page;
    SetDlgItemTextW(dialog, kWorkspaceSection, uiText(kPageNames[page]));
    for (int i = 0; i < static_cast<int>(std::size(kPageNames)); ++i) {
      InvalidateRect(GetDlgItem(dialog, kWorkspacePage + i), nullptr, TRUE);
    }
    const int ids[][24] = {
      {kWorkspaceQualityLabel, kWorkspaceQuality, kWorkspaceScaleLabel, kWorkspaceScale, kWorkspaceVsync, kWorkspaceReset, kWorkspaceScaleSlider,
        kWorkspaceAntiAliasingLabel, kWorkspaceAntiAliasing, kWorkspaceTexResLabel, kWorkspaceTexRes,
        kWorkspaceTexDetailLabel, kWorkspaceTexDetail, kWorkspaceAnisoLabel, kWorkspaceAniso,
        kWorkspaceModelLodLabel, kWorkspaceModelLod, kWorkspaceSky3d, kWorkspaceWater, kWorkspaceWorldLights, kWorkspaceTrajHigh, kWorkspaceLivePerf},
      {kWorkspaceKills},
      {kWorkspaceDamage, kWorkspaceDamageBatch, kWorkspaceTrails, kWorkspaceBullets, kFullscreenMinimap, kWorkspaceCosmetics, kWorkspaceHalloweenCosmetics, kWorkspaceSightLines, kWorkspaceRagdolls, kWorkspaceLanguageLabel, kWorkspaceLanguage},
      {kWorkspaceVolumeLabel, kWorkspaceVolume, kHitFeedbackVolumeLabel, kHitFeedbackVolume, kWorkspaceVolumeSlider, kHitFeedbackVolumeSlider},
      {kWorkspaceShortcutLabel, kShortcutActions, kWorkspaceChordLabel, kShortcutChord, kShortcutApply},
      {kWorkspaceDetection, kWorkspaceRapidFire},
      {kWorkspacePath, kDemoCacheLabel, kDemoCachePath, kDemoCacheSave},
    };
    for (int i = 0; i < static_cast<int>(std::size(ids)); ++i) {
      for (const int id : ids[i]) {
        if (id != 0) ShowWindow(GetDlgItem(dialog, id), page == i ? SW_SHOW : SW_HIDE);
      }
    }
    if (const HWND statusCtrl = GetDlgItem(dialog, kShortcutStatus)) {
      if (page == 4) {
        SetWindowTextW(statusCtrl, uiText(UiTextId::CaptureShortcut));
        ShowWindow(statusCtrl, SW_SHOW);
      } else {
        SetWindowTextW(statusCtrl, L"");
        ShowWindow(statusCtrl, SW_HIDE);
      }
    }
    InvalidateRect(dialog, nullptr, FALSE);
  };
  const auto populateShortcuts = [&](LRESULT selected) {
    const HWND list = GetDlgItem(dialog, kShortcutActions);
    const LRESULT top = SendMessageW(list, LB_GETTOPINDEX, 0, 0);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    for (const auto& action : editor->actions) {
      SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(action.label.c_str()));
    }
    SendMessageW(list, LB_SETCURSEL, selected, 0);
    SendMessageW(list, LB_SETTOPINDEX, top, 0);
  };
  const auto refresh = [&]() {
    const LRESULT index = SendDlgItemMessageW(dialog, kShortcutActions, LB_GETCURSEL, 0, 0);
    if (index < 0 || static_cast<std::size_t>(index) >= editor->actions.size()) return;
    const auto& action = editor->actions[static_cast<std::size_t>(index)];
    const auto chord = formatChord(action.table->actionKey(action.id));
    SetDlgItemTextW(dialog, kShortcutChord, std::wstring(chord.begin(), chord.end()).c_str());
    SetDlgItemTextW(dialog, kShortcutStatus, uiText(UiTextId::CaptureShortcut));
  };
  switch (message) {
  case WM_CREATE: {
    editor->font = CreateFontW(-px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
      DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    const auto child = [&](DWORD ex, const wchar_t* type, const wchar_t* label, DWORD style,
                           int id, int x, int y, int w, int h) {
      const HWND control = CreateWindowExW(ex, type, label, WS_CHILD | WS_VISIBLE | style,
        px(x), px(y), px(w), px(h), dialog, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        GetModuleHandleW(nullptr), nullptr);
      if (control) SendMessageW(control, WM_SETFONT,
        reinterpret_cast<WPARAM>(editor->font
          ? editor->font : reinterpret_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT))), TRUE);
      return control;
    };
    const auto toggle = [&](int id, UiTextId label, int y, bool checked) {
      editor->toggleValues[workspaceToggleIndex(id)] = checked;
      child(0, L"BUTTON", uiText(label), WS_TABSTOP | BS_OWNERDRAW, id, 169, y, 632, 40);
    };
    INITCOMMONCONTROLSEX common{sizeof(common), ICC_BAR_CLASSES};
    InitCommonControlsEx(&common);
    const auto slider = [&](int id, int y, int minimum, int value) {
      const HWND control = child(0, TRACKBAR_CLASSW, L"", WS_TABSTOP | TBS_NOTICKS,
        id, 516, y, 165, 29);
      SendMessageW(control, TBM_SETRANGE, TRUE, MAKELONG(minimum, id == kWorkspaceScaleSlider ? 125 : 100));
      SendMessageW(control, TBM_SETPOS, TRUE, value);
    };
    for (int i = 0; i < static_cast<int>(std::size(kPageNames)); ++i) {
      child(0, L"BUTTON", uiText(kPageNames[i]), WS_TABSTOP | BS_OWNERDRAW,
        kWorkspacePage + i, 0, 52 + i * 38, 150, 38);
    }
    const HWND search = child(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL,
      kWorkspaceSearch, 565, 9, 246, 28);
    SendMessageW(search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(uiText(UiTextId::SearchSettings)));
    child(0, L"STATIC", uiText(UiTextId::ToolSettings), 0, kWorkspaceHeading, 16, 13, 150, 24);
    child(0, L"STATIC", uiText(kPageNames[editor->page]), 0,
      kWorkspaceSection, 169, 61, 630, 22);
    child(0, L"STATIC", uiText(UiTextId::Quality), 0, kWorkspaceQualityLabel, 170, 103, 280, 26);
    child(0, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, kWorkspaceQuality, 584, 98, 216, 116);
    SendDlgItemMessageW(dialog, kWorkspaceQuality, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(uiText(UiTextId::DefaultQuality)));
    SendDlgItemMessageW(dialog, kWorkspaceQuality, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(uiPick(L"标准画质 (高细节)", L"Standard (High Quality)", L"표준 화질 (고품질)")));
    SendDlgItemMessageW(dialog, kWorkspaceQuality, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(uiText(UiTextId::LowQuality)));
    const auto* context = boundSettingsPanelContext();
    const auto render = editor->renderer ? editor->renderer->settings()
      : context ? context->persistent->render : RenderSettings{};
    SendDlgItemMessageW(dialog, kWorkspaceQuality, CB_SETCURSEL, qualityPresetComboIndex(render.preset), 0);
    const auto scale = static_cast<int>(render.renderScale * 100.0f + 0.5f);
    child(0, L"STATIC", uiText(UiTextId::RenderScale), 0, kWorkspaceScaleLabel, 170, 145, 300, 26);
    slider(kWorkspaceScaleSlider, 137, 50, scale);
    child(0, L"EDIT", std::to_wstring(scale).c_str(), WS_BORDER | WS_TABSTOP | ES_NUMBER,
      kWorkspaceScale, 691, 140, 49, 25);
    child(0, L"BUTTON", uiText(UiTextId::Save), WS_TABSTOP | BS_OWNERDRAW, kWorkspaceReset, 748, 140, 52, 25);
    toggle(kWorkspaceVsync, UiTextId::Vsync, 177, render.vsync);
    child(0, L"STATIC", uiText(UiTextId::AntiAliasingLabel), 0, kWorkspaceAntiAliasingLabel, 170, 236, 360, 26);
    child(0, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, kWorkspaceAntiAliasing, 584, 231, 216, 150);
    SendDlgItemMessageW(dialog, kWorkspaceAntiAliasing, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(uiText(UiTextId::OptionOff)));
    SendDlgItemMessageW(dialog, kWorkspaceAntiAliasing, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"2x MSAA"));
    SendDlgItemMessageW(dialog, kWorkspaceAntiAliasing, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"4x MSAA"));
    SendDlgItemMessageW(dialog, kWorkspaceAntiAliasing, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"8x MSAA"));
      {
        const double liveMs = g_settingsLiveFrameMs.load(std::memory_order_relaxed);
        wchar_t perfBuf[128]{};
        if (liveMs > 0.01) {
          std::swprintf(perfBuf, 128, L"实时性能: %.0f FPS (%.2f ms/frame)", 1000.0 / liveMs, liveMs);
        } else {
          std::swprintf(perfBuf, 128, L"实时性能: 播放 Demo 后显示 FPS / 帧耗时");
        }
        child(0, L"STATIC", perfBuf, 0, kWorkspaceLivePerf, 170, 402, 520, 24);
      }
    SendDlgItemMessageW(dialog, kWorkspaceAntiAliasing, CB_SETCURSEL, aaComboIndex(render.antiAliasingQuality), 0);
    child(0, L"STATIC", uiText(UiTextId::TextureResolutionLabel), 0, kWorkspaceTexResLabel, 170, 278, 390, 26);
    child(0, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, kWorkspaceTexRes, 584, 273, 216, 130);
    for (const auto label : {UiTextId::TexResLow, UiTextId::TexResMedium, UiTextId::TexResHigh})
      SendDlgItemMessageW(dialog, kWorkspaceTexRes, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(uiText(label)));
    SendDlgItemMessageW(dialog, kWorkspaceTexRes, CB_SETCURSEL, texResComboIndex(render.textureAtlasMax), 0);
    child(0, L"STATIC", uiText(UiTextId::TextureDetailLabel), 0, kWorkspaceTexDetailLabel, 170, 320, 360, 26);
    child(0, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, kWorkspaceTexDetail, 584, 315, 216, 150);
    for (const auto label : {UiTextId::TexDetailUltra, UiTextId::TexDetailHigh, UiTextId::TexDetailStandard, UiTextId::TexDetailLow})
      SendDlgItemMessageW(dialog, kWorkspaceTexDetail, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(uiText(label)));
    SendDlgItemMessageW(dialog, kWorkspaceTexDetail, CB_SETCURSEL, texDetailComboIndex(render.textureMipBias), 0);
    child(0, L"STATIC", uiText(UiTextId::AnisotropicLabel), 0, kWorkspaceAnisoLabel, 170, 362, 360, 26);
    child(0, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, kWorkspaceAniso, 584, 357, 216, 160);
    SendDlgItemMessageW(dialog, kWorkspaceAniso, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(uiText(UiTextId::OptionOff)));
    for (const auto* label : {L"2x", L"4x", L"8x", L"16x"})
      SendDlgItemMessageW(dialog, kWorkspaceAniso, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
    SendDlgItemMessageW(dialog, kWorkspaceAniso, CB_SETCURSEL, anisoComboIndex(render.anisotropicLevel), 0);
    const bool povLodLocked = isSettingsPanelPovLodLocked();
    child(0, L"STATIC",
      povLodLocked
        ? uiPick(L"模型细节等级 (LOD · POV强制关闭)", L"Model Detail (LOD - Disabled in POV)", L"모델 세부 수준 (LOD · POV 강제 해제)")
        : uiPick(L"模型细节等级 (LOD)", L"Model Detail (LOD)", L"모델 세부 수준 (LOD)"),
      0, kWorkspaceModelLodLabel, 170, 402, 390, 24);
    child(0, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, kWorkspaceModelLod, 584, 398, 216, 150);
    for (const auto* label : {uiPick(L"极高 (LOD 0)", L"Ultra (LOD 0)", L"매우 높음 (LOD 0)"), uiPick(L"高 (LOD 1)", L"High (LOD 1)", L"높음 (LOD 1)"), uiPick(L"标准 (LOD 2)", L"Standard (LOD 2)", L"표준 (LOD 2)"), uiPick(L"流畅 (LOD 4)", L"Performance (LOD 4)", L"성능 (LOD 4)")})
      SendDlgItemMessageW(dialog, kWorkspaceModelLod, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
    SendDlgItemMessageW(dialog, kWorkspaceModelLod, CB_SETCURSEL,
      povLodLocked ? 0 : modelLodComboIndex(render.modelLod), 0);
    if (povLodLocked) {
      EnableWindow(GetDlgItem(dialog, kWorkspaceModelLod), FALSE);
      EnableWindow(GetDlgItem(dialog, kWorkspaceModelLodLabel), FALSE);
    }
    const auto toggleHalf = [&](int id, const wchar_t* text, int x, int y, int w, bool checked) {
      editor->toggleValues[workspaceToggleIndex(id)] = checked;
      child(0, L"BUTTON", text, WS_TABSTOP | BS_OWNERDRAW, id, x, y, w, 36);
    };
    toggleHalf(kWorkspaceSky3d, uiPick(L"3D 天空盒", L"3D Skybox", L"3D 스카이박스"), 169, 442, 306, render.worldSky3d);
    toggleHalf(kWorkspaceWater, uiPick(L"水面渲染", L"Water Surface", L"수면 렌더링"), 495, 442, 306, render.waterSurface);
    toggleHalf(kWorkspaceWorldLights, uiPick(L"地图实体光源", L"Map World Lights", L"맵 엔티티 광원"), 169, 484, 306, render.worldLights);
    toggleHalf(kWorkspaceTrajHigh, uiPick(L"高精度弹道曲线", L"High-Density Trajectories", L"고정밀 탄도 곡선"), 495, 484, 306, render.trajectoryQuality == RenderSettings::TrajectoryQuality::High);
    toggle(kWorkspaceKills, UiTextId::FilteredTimeline, 94, render.workspaceFollowOnlyKills);
    toggleHalf(kWorkspaceDamage, uiText(UiTextId::DamageNumbers), 169, 94, 306, render.showDamageNumbers);
    toggleHalf(kWorkspaceDamageBatch, uiPick(L"伤害数字叠加（累加）", L"Accumulate Damage", L"피해량 숫자 누적"), 495, 94, 306,
      editor->stackDamageNumbers ? !(*editor->stackDamageNumbers) : false);
    toggle(kWorkspaceTrails, UiTextId::ProjectileTrails, 134, render.projectileTrajectory);
    toggle(kWorkspaceBullets, UiTextId::BulletTrails, 174, render.bulletTracer);
    const int volume = editor->ui ? static_cast<int>(editor->ui->volume() * 100.0f + 0.5f) : 100;
    child(0, L"STATIC", uiText(UiTextId::VolumeSetting), 0, kWorkspaceVolumeLabel, 170, 103, 325, 25);
    slider(kWorkspaceVolumeSlider, 95, 0, volume);
    child(WS_EX_CLIENTEDGE, L"EDIT", std::to_wstring(volume).c_str(),
      WS_TABSTOP | ES_NUMBER | ES_RIGHT, kWorkspaceVolume, 691, 98, 109, 25);
    child(0, L"STATIC", uiText(UiTextId::HitFeedbackVolume), 0, kHitFeedbackVolumeLabel, 170, 145, 325, 25);
    slider(kHitFeedbackVolumeSlider, 137, 0, static_cast<int>(hitFeedbackVolumePreference()));
    child(WS_EX_CLIENTEDGE, L"EDIT", std::to_wstring(hitFeedbackVolumePreference()).c_str(),
      WS_TABSTOP | ES_NUMBER | ES_RIGHT, kHitFeedbackVolume, 691, 140, 109, 25);
    child(0, L"STATIC",
      uiPick(L"已启用 14 项 TF2 鉴挂检测引擎：pSilent 静默自瞄、Aimbot 暴力锁头、Triggerbot 自动扳机、Bhop 连跳、Wallhack 透视预瞄、Crit-Hack 暴击操纵、FakeLag 假卡回溯、Anti-Backstab 反背刺、Spinbot 陀螺反自瞄、异常俯仰角、急速开火。\n自动标注已知外挂家族特征：LMAOBOX / Amalgam / Cathook / Rijin.", L"Active TF2 Anti-Cheat Engines (14 detectors): pSilent, AimLock, Triggerbot, Bhop/Warp, Wallhack Pre-Aim, Crit-Hack (bucket model), FakeLag/Backtrack, Anti-Backstab (180 snap-back), Spinbot/Anti-Aim, OOB Pitch, RapidFire.\nKnown cheat families tagged: LMAOBOX / Amalgam / Cathook / Rijin.", L"활성화된 14종 TF2 안티치트 탐지 엔진: pSilent, AimLock, Triggerbot, Bhop/Warp, 월핵 프리-에임, 크리티컬 핵(버킷 모델), FakeLag/백트랙, 안티-백스탭, 스핀봇/안티-에임, 피치 범위 초과, 연사(RapidFire).\n알려진 치트 계열 자동 태깅: LMAOBOX / Amalgam / Cathook / Rijin."),
      0, kWorkspaceDetection, 170, 101, 630, 74);
    toggleHalf(kWorkspaceRapidFire, uiPick(L"启用急速开火 / Doubletap 检测", L"Enable RapidFire / Doubletap Detection", L"연사 / 더블탭(RapidFire) 탐지 활성화"), 169, 186, 632,
      context ? context->persistent->detection.rapidFireEnabled : false);
    const auto path = context ? context->persistent->tfRoot.wstring() : std::wstring{};
    child(0, L"STATIC", (uiText(UiTextId::TfFolderHeading) + path + uiText(UiTextId::SettingsFileHeading) + settingsPath().wstring()).c_str(),
      0, kWorkspacePath, 170, 101, 620, 130);
    if constexpr (kDemoDiskCacheEnabled) {
      child(0, L"STATIC", uiText(UiTextId::DemoCacheFolder), 0, kDemoCacheLabel, 170, 240, 620, 24);
      child(0, L"EDIT", demoCacheDirectory().c_str(), WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL,
        kDemoCachePath, 170, 273, 530, 28);
      child(0, L"BUTTON", uiText(UiTextId::Save), WS_TABSTOP, kDemoCacheSave, 710, 273, 80, 28);
    }
    child(0, L"STATIC", uiText(UiTextId::Action), 0, kWorkspaceShortcutLabel, 170, 96, 250, 22);
    const HWND shortcuts = child(0, L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT,
      kShortcutActions, 170, 120, 630, 337);
    if (shortcuts) SetWindowSubclass(shortcuts, shortcutListProc, 1, 0);
    SendDlgItemMessageW(dialog, kShortcutActions, LB_SETITEMHEIGHT, 0, px(29));
    child(0, L"STATIC", uiText(UiTextId::Shortcuts), 0, kWorkspaceChordLabel, 651, 96, 125, 22);
    child(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL,
      kShortcutChord, 455, 467, 225, 28);
    child(0, L"STATIC", L"", 0, kShortcutStatus, 16, 529, 650, 26);
    toggle(kFullscreenMinimap, UiTextId::FullscreenMinimap, 214, fullscreenMinimapPreference());
    toggle(kWorkspaceCosmetics, UiTextId::PlayerCosmetics, 254, render.cosmetics);
    toggle(kWorkspaceHalloweenCosmetics, UiTextId::HalloweenCosmetics, 294, render.halloweenCosmetics);
    toggleHalf(kWorkspaceSightLines, uiPick(L"玩家视线方向线", L"Player Sight Lines", L"플레이어 시선 방향선"), 169, 334, 306, render.playerSightLines);
    toggleHalf(kWorkspaceRagdolls, uiPick(L"死亡布娃娃物理", L"Death Ragdolls", L"사망 래그돌 물리"), 495, 334, 306, render.ragdolls);
    child(0, L"STATIC", uiText(UiTextId::LanguageLabel), 0, kWorkspaceLanguageLabel, 170, 384, 360, 28);
    child(0, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, kWorkspaceLanguage, 584, 378, 216, 116);
    SendDlgItemMessageW(dialog, kWorkspaceLanguage, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(uiText(UiTextId::LanguageChinese)));
    SendDlgItemMessageW(dialog, kWorkspaceLanguage, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"English"));
    SendDlgItemMessageW(dialog, kWorkspaceLanguage, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"한국어"));
    SendDlgItemMessageW(dialog, kWorkspaceLanguage, CB_SETCURSEL, static_cast<WPARAM>(uiLanguage()), 0);
    child(0, L"BUTTON", uiText(UiTextId::Save), WS_TABSTOP | BS_OWNERDRAW, kShortcutApply, 700, 467, 100, 28);
    populateShortcuts(0);
    SendDlgItemMessageW(dialog, kShortcutChord, EM_SETLIMITTEXT, 40, 0);
    refresh();
    showPage();
    return 0;
  }
  case WM_PAINT: {
    PAINTSTRUCT paint{};
    const HDC dc = BeginPaint(dialog, &paint);
    RECT client{};
    GetClientRect(dialog, &client);
    const LONG footerTop = client.bottom - px(40);
    paintSettingsRect(dc, client, settingsBackground());
    paintSettingsRect(dc, RECT{0, 0, client.right, px(46)}, settingsSidebar());
    paintSettingsRect(dc, RECT{0, px(46), px(152), footerTop}, settingsSidebar());
    paintSettingsRect(dc, RECT{0, footerTop, client.right, client.bottom}, settingsSidebar());
    paintSettingsRect(dc, RECT{0, px(46), client.right, px(47)}, settingsLine());
    paintSettingsRect(dc, RECT{px(152), px(46), px(153), footerTop}, settingsLine());
    paintSettingsRect(dc, RECT{0, footerTop, client.right, footerTop + px(1)}, settingsLine());
    paintRoundedRect(dc, RECT{px(162), px(54), client.right - px(12), footerTop - px(10)}, px(14), settingsPanel(), settingsLine());
    paintSettingsRect(dc, RECT{px(172), px(86), client.right - px(22), px(87)}, settingsLine());
    paintSettingsRect(dc, RECT{px(172), px(85), px(224), px(87)}, settingsAccent());
    EndPaint(dialog, &paint);
    return 0;
  }
  case WM_CTLCOLORSTATIC:
  case WM_CTLCOLORBTN:
  case WM_CTLCOLOREDIT:
  case WM_CTLCOLORLISTBOX: {
    const auto dc = reinterpret_cast<HDC>(wp);
    static UiTheme cachedTheme = static_cast<UiTheme>(-1);
    static HBRUSH background = nullptr;
    static HBRUSH panel = nullptr;
    static HBRUSH sidebar = nullptr;
    const UiTheme curTheme = uiTheme();
    if (cachedTheme != curTheme || !background) {
      if (background) DeleteObject(background);
      if (panel) DeleteObject(panel);
      if (sidebar) DeleteObject(sidebar);
      background = CreateSolidBrush(settingsBackground());
      panel = CreateSolidBrush(settingsPanel());
      sidebar = CreateSolidBrush(settingsSidebar());
      cachedTheme = curTheme;
    }
    const int id = GetDlgCtrlID(reinterpret_cast<HWND>(lp));
    const bool sidebarText = id == kWorkspaceHeading || id == kShortcutStatus;
    const bool editBox = (message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX);
    SetTextColor(dc, id == kWorkspaceShortcutLabel || id == kWorkspaceChordLabel ? settingsMuted()
      : id == kWorkspaceSection ? settingsAccent() : settingsText());
    SetBkColor(dc, sidebarText ? settingsSidebar() : editBox ? settingsBackground() : settingsPanel());
    if (message == WM_CTLCOLORSTATIC || message == WM_CTLCOLORBTN) SetBkMode(dc, TRANSPARENT);
    return reinterpret_cast<LRESULT>(sidebarText ? sidebar : editBox ? background : panel);
  }
  case WM_NOTIFY: {
    const auto* hdr = reinterpret_cast<const NMHDR*>(lp);
    const auto id = hdr->idFrom;
    if (hdr->code != NM_CUSTOMDRAW || (id != kWorkspaceScaleSlider
        && id != kWorkspaceVolumeSlider && id != kHitFeedbackVolumeSlider)) break;
    const auto* draw = reinterpret_cast<const NMCUSTOMDRAW*>(lp);
    if (draw->dwDrawStage != CDDS_PREPAINT) break;
    RECT bounds{}, thumb{};
    GetClientRect(hdr->hwndFrom, &bounds);
    SendMessageW(hdr->hwndFrom, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumb));
    paintSettingsRect(draw->hdc, bounds, settingsPanel());
    const LONG mid = (bounds.top + bounds.bottom) / 2;
    const LONG trackL = px(8);
    const LONG trackR = bounds.right - px(8);
    const LONG position = std::clamp((thumb.left + thumb.right) / 2, trackL, trackR);
    paintRoundedRect(draw->hdc, RECT{trackL, mid - px(3), trackR, mid + px(3)}, px(6), settingsLine(), settingsLine());
    if (position > trackL + px(2)) {
      paintRoundedRect(draw->hdc, RECT{trackL, mid - px(3), position, mid + px(3)}, px(6), settingsAccent(), settingsAccent());
    }
    paintRoundedRect(draw->hdc, RECT{position - px(7), mid - px(7), position + px(7), mid + px(7)}, px(14), settingsText(), settingsAccent());
    return CDRF_SKIPDEFAULT;
  }
  case WM_HSCROLL: {
    if (!lp) break;
    const auto slider = reinterpret_cast<HWND>(lp);
    const int sliderId = GetDlgCtrlID(slider);
    const int editId = sliderId == kWorkspaceScaleSlider ? kWorkspaceScale
      : sliderId == kWorkspaceVolumeSlider ? kWorkspaceVolume
      : sliderId == kHitFeedbackVolumeSlider ? kHitFeedbackVolume : 0;
    if (!editId) break;
    const UINT value = static_cast<UINT>(SendMessageW(slider, TBM_GETPOS, 0, 0));
    SetDlgItemInt(dialog, editId, value, FALSE);
    if (LOWORD(wp) == TB_ENDTRACK || LOWORD(wp) == TB_THUMBPOSITION) {
      const WPARAM command = editId == kWorkspaceScale
        ? MAKEWPARAM(kWorkspaceReset, BN_CLICKED) : MAKEWPARAM(editId, EN_KILLFOCUS);
      SendMessageW(dialog, WM_COMMAND, command, 0);
    }
    return 0;
  }
  case WM_DRAWITEM: {
    const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
    if (item.CtlID == kShortcutActions && item.itemID < editor->actions.size()) {
      const auto& action = editor->actions[item.itemID];
      const auto formatted = formatChord(action.table->actionKey(action.id));
      const std::wstring chord(formatted.begin(), formatted.end());
      const bool selected = (item.itemState & ODS_SELECTED) != 0;
      RECT row = item.rcItem;
      paintSettingsRect(item.hDC, row, selected ? settingsHighlight() : settingsBackground());
      paintSettingsRect(item.hDC, RECT{row.left, row.bottom - px(1), row.right, row.bottom}, settingsLine());
      RECT key{row.right - px(151), row.top + px(3), row.right - px(8), row.bottom - px(3)};
      paintRoundedRect(item.hDC, key, px(8), settingsPanel(), selected ? settingsAccent() : settingsLine());
      row.left += px(8);
      row.right = key.left - px(8);
      SetBkMode(item.hDC, TRANSPARENT);
      SetTextColor(item.hDC, settingsText());
      DrawTextW(item.hDC, action.label.c_str(), -1, &row,
        DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
      SetTextColor(item.hDC, chord.empty() ? settingsMuted() : settingsText());
      DrawTextW(item.hDC, chord.empty() ? L"—" : chord.c_str(), -1, &key,
        DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
      return TRUE;
    }
    if (item.CtlType != ODT_BUTTON) break;
    const int id = static_cast<int>(item.CtlID);
    const auto toggleIndex = workspaceToggleIndex(id);
    const bool toggle = toggleIndex < kWorkspaceToggles.size();
    const bool pageButton = item.CtlID >= kWorkspacePage && item.CtlID < kWorkspacePage + std::size(kPageNames);
    const bool active = pageButton && static_cast<int>(item.CtlID) == kWorkspacePage + editor->page;
    const COLORREF bg = (item.itemState & ODS_SELECTED) ? settingsHighlight()
      : active ? settingsPanel()
      : pageButton ? settingsSidebar()
      : toggle ? settingsPanel()
      : settingsHighlight();
    if (!pageButton && !toggle) {
      paintSettingsRect(item.hDC, item.rcItem, settingsPanel());
      paintRoundedRect(item.hDC, item.rcItem, px(10), (item.itemState & ODS_SELECTED) ? settingsAccent() : settingsHighlight(), settingsLine());
    } else {
      paintSettingsRect(item.hDC, item.rcItem, bg);
    }
    if (active) {
      RECT accent = item.rcItem;
      accent.left += px(4);
      accent.right = accent.left + px(3);
      accent.top += px(7);
      accent.bottom -= px(7);
      paintRoundedRect(item.hDC, accent, px(4), settingsAccent(), settingsAccent());
    }
    if (toggle) {
      const auto& bounds = item.rcItem;
      const bool checked = editor->toggleValues[toggleIndex];
      paintSettingsRect(item.hDC, RECT{bounds.left + px(4), bounds.bottom - px(1), bounds.right - px(4), bounds.bottom}, settingsLine());
      const LONG midY = (bounds.top + bounds.bottom) / 2;
      RECT track{bounds.right - px(46), midY - px(11), bounds.right - px(4), midY + px(11)};
      paintToggleSwitch(item.hDC, track, checked);
    }
    wchar_t text[128]{};
    GetWindowTextW(item.hwndItem, text, static_cast<int>(std::size(text)));
    RECT label = item.rcItem;
    if (pageButton) label.left += px(18);
    if (toggle) { label.left += px(4); label.right -= px(56); }
    SetBkMode(item.hDC, TRANSPARENT);
    const bool btnSelected = !pageButton && !toggle && (item.itemState & ODS_SELECTED);
    SetTextColor(item.hDC, active ? settingsAccent() : pageButton ? settingsMuted() : btnSelected ? settingsAccentText() : settingsText());
    DrawTextW(item.hDC, text, -1, &label, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS
      | (pageButton || toggle ? DT_LEFT : DT_CENTER));
    return TRUE;
  }
  case WM_COMMAND:
    if (LOWORD(wp) == kDemoCacheSave && HIWORD(wp) == BN_CLICKED) {
      if constexpr (!kDemoDiskCacheEnabled) return 0;
      const HWND edit = GetDlgItem(dialog, kDemoCachePath);
      const int length = GetWindowTextLengthW(edit);
      std::wstring path(static_cast<std::size_t>(length) + 1, L'\0');
      GetWindowTextW(edit, path.data(), length + 1);
      path.resize(static_cast<std::size_t>(length));
      const bool saved = setDemoCacheDirectory(path);
      if (saved) SetWindowTextW(edit, demoCacheDirectory().c_str());
      SetDlgItemTextW(dialog, kShortcutStatus,
        uiText(saved ? UiTextId::SettingsSaved : UiTextId::SettingsSaveFailed));
      return 0;
    }
    if (LOWORD(wp) == kWorkspaceLanguage && HIWORD(wp) == CBN_SELCHANGE) {
      const int sel = static_cast<int>(SendDlgItemMessageW(dialog, kWorkspaceLanguage, CB_GETCURSEL, 0, 0));
      if (sel < 0 || sel >= static_cast<int>(UiLanguage::Count)) return 0;
      const UiLanguage nextLang = static_cast<UiLanguage>(sel);
      if (nextLang == uiLanguage()) return 0;
      if (!saveUiLanguage(nextLang)) {
        SendDlgItemMessageW(dialog, kWorkspaceLanguage, CB_SETCURSEL, static_cast<WPARAM>(uiLanguage()), 0);
        SetDlgItemTextW(dialog, kShortcutStatus, uiText(UiTextId::LanguageSaveFailed));
        return 0;
      }
      const std::pair<int, UiTextId> captions[] = {
        {kWorkspaceHeading, UiTextId::ToolSettings}, {kWorkspaceQualityLabel, UiTextId::Quality},
        {kWorkspaceScaleLabel, UiTextId::RenderScale}, {kWorkspaceReset, UiTextId::Save},
        {kWorkspaceVsync, UiTextId::Vsync}, {kWorkspaceKills, UiTextId::FilteredTimeline},
        {kWorkspaceDamage, UiTextId::DamageNumbers}, {kWorkspaceTrails, UiTextId::ProjectileTrails},
        {kWorkspaceBullets, UiTextId::BulletTrails}, {kWorkspaceVolumeLabel, UiTextId::VolumeSetting},
        {kHitFeedbackVolumeLabel, UiTextId::HitFeedbackVolume},
        {kWorkspaceDetection, UiTextId::DetectionHelp}, {kWorkspaceShortcutLabel, UiTextId::Action},
        {kWorkspaceChordLabel, UiTextId::Shortcuts}, {kFullscreenMinimap, UiTextId::FullscreenMinimap},
        {kWorkspaceCosmetics, UiTextId::PlayerCosmetics},
        {kWorkspaceHalloweenCosmetics, UiTextId::HalloweenCosmetics},
        {kShortcutApply, UiTextId::Save}, {kWorkspaceLanguageLabel, UiTextId::LanguageLabel},
        {kDemoCacheLabel, UiTextId::DemoCacheFolder}, {kDemoCacheSave, UiTextId::Save},
        {kWorkspaceAntiAliasingLabel, UiTextId::AntiAliasingLabel},
        {kWorkspaceTexResLabel, UiTextId::TextureResolutionLabel},
        {kWorkspaceTexDetailLabel, UiTextId::TextureDetailLabel},
        {kWorkspaceAnisoLabel, UiTextId::AnisotropicLabel},
      };
      for (const auto& [id, label] : captions) SetDlgItemTextW(dialog, id, uiText(label));
      for (int i = 0; i < static_cast<int>(std::size(kPageNames)); ++i)
        SetDlgItemTextW(dialog, kWorkspacePage + i, uiText(kPageNames[i]));
      SetWindowTextW(dialog, uiText(UiTextId::ToolSettings));
      SendDlgItemMessageW(dialog, kWorkspaceSearch, EM_SETCUEBANNER, TRUE,
        reinterpret_cast<LPARAM>(uiText(UiTextId::SearchSettings)));
      const auto* context = boundSettingsPanelContext();
      const auto path = context ? context->persistent->tfRoot.wstring() : std::wstring{};
      SetDlgItemTextW(dialog, kWorkspacePath, (uiText(UiTextId::TfFolderHeading) + path
        + uiText(UiTextId::SettingsFileHeading) + settingsPath().wstring()).c_str());
      const LRESULT quality = SendDlgItemMessageW(dialog, kWorkspaceQuality, CB_GETCURSEL, 0, 0);
      SendDlgItemMessageW(dialog, kWorkspaceQuality, CB_RESETCONTENT, 0, 0);
      for (const auto label : {UiTextId::DefaultQuality, UiTextId::LowQuality})
        SendDlgItemMessageW(dialog, kWorkspaceQuality, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(uiText(label)));
      SendDlgItemMessageW(dialog, kWorkspaceQuality, CB_SETCURSEL, quality, 0);
      const auto repopulateCombo = [&](int ctlId, std::initializer_list<const wchar_t*> items) {
        const LRESULT sel = SendDlgItemMessageW(dialog, ctlId, CB_GETCURSEL, 0, 0);
        SendDlgItemMessageW(dialog, ctlId, CB_RESETCONTENT, 0, 0);
        for (const auto* s : items) SendDlgItemMessageW(dialog, ctlId, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s));
        SendDlgItemMessageW(dialog, ctlId, CB_SETCURSEL, sel, 0);
      };
      repopulateCombo(kWorkspaceAntiAliasing, {uiText(UiTextId::OptionOff), L"2x MSAA", L"4x MSAA", L"8x MSAA"});
      repopulateCombo(kWorkspaceTexRes, {uiText(UiTextId::TexResLow), uiText(UiTextId::TexResMedium), uiText(UiTextId::TexResHigh)});
      repopulateCombo(kWorkspaceTexDetail, {uiText(UiTextId::TexDetailUltra), uiText(UiTextId::TexDetailHigh), uiText(UiTextId::TexDetailStandard), uiText(UiTextId::TexDetailLow)});
      repopulateCombo(kWorkspaceAniso, {uiText(UiTextId::OptionOff), L"2x", L"4x", L"8x", L"16x"});
      const LRESULT action = SendDlgItemMessageW(dialog, kShortcutActions, LB_GETCURSEL, 0, 0);
      for (auto& item : editor->actions) {
        item.label = shortcutLabel(item.id);
      }
      populateShortcuts(action);
      showPage();
      SetDlgItemTextW(dialog, kShortcutStatus, L"");
      RedrawWindow(dialog, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
      RedrawWindow(GetWindow(dialog, GW_OWNER), nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
      return 0;
    }
    if (LOWORD(wp) >= kWorkspacePage && LOWORD(wp) < kWorkspacePage + std::size(kPageNames)) {
      editor->page = LOWORD(wp) - kWorkspacePage;
      showPage();
      return 0;
    }
    if (LOWORD(wp) == kWorkspaceSearch && HIWORD(wp) == EN_CHANGE) {
      wchar_t query[80]{};
      GetDlgItemTextW(dialog, kWorkspaceSearch, query, static_cast<int>(std::size(query)));
      if (query[0] == 0) return 0;
      const wchar_t* terms[] = {uiText(UiTextId::GraphicsSearch), uiText(UiTextId::PlaybackSearch),
        uiText(UiTextId::DisplaySearch), uiText(UiTextId::SoundSearch), uiText(UiTextId::ShortcutsSearch),
        uiText(UiTextId::DetectionSearch), uiText(UiTextId::PathsSearch)};
      for (int i = 0; i < static_cast<int>(std::size(terms)); ++i) {
        if (std::wcsstr(terms[i], query)) { editor->page = i; showPage(); break; }
      }
      return 0;
    }
    if (LOWORD(wp) == kHitFeedbackVolume && HIWORD(wp) == EN_KILLFOCUS) {
      BOOL valid = FALSE;
      const UINT percent = (std::min)(GetDlgItemInt(dialog, kHitFeedbackVolume, &valid, FALSE), 100u);
      if (valid && WritePrivateProfileStringW(L"audio", L"hitFeedbackVolume",
          std::to_wstring(percent).c_str(), settingsPath().c_str())) {
        hitFeedbackVolumePreference() = percent;
      }
      SetDlgItemInt(dialog, kHitFeedbackVolume, hitFeedbackVolumePreference(), FALSE);
      SendDlgItemMessageW(dialog, kHitFeedbackVolumeSlider, TBM_SETPOS, TRUE, hitFeedbackVolumePreference());
      return 0;
    }
    if (LOWORD(wp) == kWorkspaceVolume && HIWORD(wp) == EN_KILLFOCUS && editor->ui) {
      BOOL valid = FALSE;
      const UINT volume = GetDlgItemInt(dialog, kWorkspaceVolume, &valid, FALSE);
      if (valid) editor->ui->setVolume((std::min)(volume, 100u) / 100.0f);
      SetDlgItemInt(dialog, kWorkspaceVolume,
        static_cast<UINT>(editor->ui->volume() * 100.0f + 0.5f), FALSE);
      SendDlgItemMessageW(dialog, kWorkspaceVolumeSlider, TBM_SETPOS, TRUE,
        static_cast<int>(editor->ui->volume() * 100.0f + 0.5f));
      return 0;
    }
    if (const int id = LOWORD(wp);
        ((id == kWorkspaceQuality || id == kWorkspaceAntiAliasing || id == kWorkspaceTexRes
          || id == kWorkspaceTexDetail || id == kWorkspaceAniso || id == kWorkspaceModelLod) && HIWORD(wp) == CBN_SELCHANGE)
        || (id == kWorkspaceReset && HIWORD(wp) == BN_CLICKED)
        || ((id == kWorkspaceVsync || id == kWorkspaceKills || id == kWorkspaceDamage
          || id == kWorkspaceTrails || id == kWorkspaceBullets || id == kWorkspaceCosmetics
        || id == kWorkspaceHalloweenCosmetics
          || id == kWorkspaceSky3d || id == kWorkspaceWater || id == kWorkspaceWorldLights
          || id == kWorkspaceTrajHigh || id == kWorkspaceRapidFire
          || id == kWorkspaceSightLines || id == kWorkspaceRagdolls) && HIWORD(wp) == BN_CLICKED)) {
      if (auto* context = boundSettingsPanelContext()) {
        auto updated = *context->persistent;
        auto render = editor->renderer ? editor->renderer->settings() : updated.render;
        const auto toggleIndex = workspaceToggleIndex(id);
        const bool checked = toggleIndex < kWorkspaceToggles.size() && !editor->toggleValues[toggleIndex];
        if (id == kWorkspaceQuality) {
          const LRESULT sel = SendDlgItemMessageW(dialog, id, CB_GETCURSEL, 0, 0);
          if (sel == 1) {
            render.preset = QualityPreset::Standard;
            render.renderScale = 1.0f;
            render.textureAtlasMax = 1024;
            render.textureMipBias = 0;
            render.anisotropicLevel = 8;
            render.modelLod = 0;
          } else if (sel == 2) {
            render.preset = QualityPreset::LowMemory;
            render.renderScale = 0.75f;
            render.textureAtlasMax = 128;
            render.textureMipBias = 3;
            render.anisotropicLevel = 1;
            render.modelLod = 4;
          } else {
            render.preset = QualityPreset::Performance;
            render.renderScale = 1.0f;
            render.textureAtlasMax = 512;
            render.textureMipBias = 2;
            render.anisotropicLevel = 4;
            render.modelLod = 2;
          }
          updated.textureMipBiasGiven = true;
          updated.textureAtlasMaxGiven = true;
          updated.anisotropicLevelGiven = true;
          updated.modelLodGiven = true;
          SetDlgItemInt(dialog, kWorkspaceScale, static_cast<UINT>(render.renderScale * 100.0f + 0.5f), FALSE);
        }
        if (id == kWorkspaceReset) {
          BOOL valid = FALSE;
          const UINT scale = GetDlgItemInt(dialog, kWorkspaceScale, &valid, FALSE);
          if (valid) render.renderScale = std::clamp(scale, 50u, 125u) / 100.0f;
          SetDlgItemInt(dialog, kWorkspaceScale, static_cast<UINT>(render.renderScale * 100.0f + 0.5f), FALSE);
        }
        if (id == kWorkspaceModelLod && !isSettingsPanelPovLodLocked()) {
          render.modelLod = modelLodFromComboIndex(SendDlgItemMessageW(dialog, id, CB_GETCURSEL, 0, 0));
          updated.modelLodGiven = true;
        }
        if (id == kWorkspaceSky3d) { render.worldSky3d = checked; updated.worldSky3dGiven = true; }
        if (id == kWorkspaceWater) { render.waterSurface = checked; updated.waterSurfaceGiven = true; }
        if (id == kWorkspaceWorldLights) { render.worldLights = checked; updated.worldLightsGiven = true; }
        if (id == kWorkspaceTrajHigh) { render.trajectoryQuality = checked ? RenderSettings::TrajectoryQuality::High : RenderSettings::TrajectoryQuality::Low; }
        if (id == kWorkspaceRapidFire) { updated.detection.rapidFireEnabled = checked; updated.rapidFireEnabledGiven = true; }
        if (id == kWorkspaceAntiAliasing) {
          render.antiAliasingQuality = aaFromComboIndex(SendDlgItemMessageW(dialog, id, CB_GETCURSEL, 0, 0));
          updated.antiAliasingQualityGiven = true;
        }
        if (id == kWorkspaceTexRes) {
          render.textureAtlasMax = texResFromComboIndex(SendDlgItemMessageW(dialog, id, CB_GETCURSEL, 0, 0));
          updated.textureAtlasMaxGiven = true;
        }
        if (id == kWorkspaceTexDetail) {
          render.textureMipBias = texDetailFromComboIndex(SendDlgItemMessageW(dialog, id, CB_GETCURSEL, 0, 0));
          updated.textureMipBiasGiven = true;
        }
        if (id == kWorkspaceAniso) {
          render.anisotropicLevel = anisoFromComboIndex(SendDlgItemMessageW(dialog, id, CB_GETCURSEL, 0, 0));
          updated.anisotropicLevelGiven = true;
        }
        if (id == kWorkspaceVsync) render.vsync = checked;
        if (id == kWorkspaceKills) render.workspaceFollowOnlyKills = checked;
        if (id == kWorkspaceDamage) render.showDamageNumbers = checked;
        if (id == kWorkspaceDamageBatch && editor->stackDamageNumbers) *editor->stackDamageNumbers = !checked;
        if (id == kWorkspaceTrails) render.projectileTrajectory = checked;
        if (id == kWorkspaceBullets) {
          render.bulletTracer = checked;
          updated.features.bulletTracer = checked;
          updated.bulletTracerGiven = true;
        }
        if (id == kWorkspaceCosmetics) {
          render.cosmetics = checked;
          updated.features.cosmetics = checked;
          updated.cosmeticsGiven = true;
        }
        if (id == kWorkspaceHalloweenCosmetics) {
          render.halloweenCosmetics = checked;
          updated.features.halloweenCosmetics = checked;
          updated.halloweenCosmeticsGiven = true;
        }
        if (id == kWorkspaceSightLines) {
          render.playerSightLines = checked;
          updated.playerSightLinesGiven = true;
        }
        if (id == kWorkspaceRagdolls) {
          render.ragdolls = checked;
          updated.ragdollsGiven = true;
        }
        updated.render = render;
        if (saveSettings(updated)) {
          *context->persistent = std::move(updated);
          if (editor->renderer) editor->renderer->setSettings(render);
        if (toggleIndex < kWorkspaceToggles.size()) {
          editor->toggleValues[toggleIndex] = checked;
          InvalidateRect(GetDlgItem(dialog, id), nullptr, FALSE);
        }
          if (id == kWorkspaceBullets && context->bindings.bulletTracer) *context->bindings.bulletTracer = checked;
          if (id == kWorkspaceCosmetics) {
            if (context->bindings.cosmetics) *context->bindings.cosmetics = checked;
            if (context->bindings.onCosmeticsChanged) context->bindings.onCosmeticsChanged(checked);
          }
          if (id == kWorkspaceHalloweenCosmetics && context->bindings.halloweenCosmetics) {
            *context->bindings.halloweenCosmetics = checked;
          }
          SetDlgItemTextW(dialog, kShortcutStatus, uiText(UiTextId::SettingsSaved));
        } else {
          SetDlgItemTextW(dialog, kShortcutStatus, uiText(UiTextId::SettingsSaveFailed));
        }
      const auto savedScale = static_cast<UINT>(context->persistent->render.renderScale * 100.0f + 0.5f);
      if (id == kWorkspaceQuality || id == kWorkspaceReset) {
        SetDlgItemInt(dialog, kWorkspaceScale, savedScale, FALSE);
        SendDlgItemMessageW(dialog, kWorkspaceScaleSlider, TBM_SETPOS, TRUE, savedScale);
        SendDlgItemMessageW(dialog, kWorkspaceQuality, CB_SETCURSEL,
          qualityPresetComboIndex(context->persistent->render.preset), 0);
        SendDlgItemMessageW(dialog, kWorkspaceModelLod, CB_SETCURSEL,
          isSettingsPanelPovLodLocked() ? 0 : modelLodComboIndex(context->persistent->render.modelLod), 0);
        SendDlgItemMessageW(dialog, kWorkspaceAntiAliasing, CB_SETCURSEL,
          aaComboIndex(context->persistent->render.antiAliasingQuality), 0);
        SendDlgItemMessageW(dialog, kWorkspaceTexRes, CB_SETCURSEL,
          texResComboIndex(context->persistent->render.textureAtlasMax), 0);
        SendDlgItemMessageW(dialog, kWorkspaceTexDetail, CB_SETCURSEL,
          texDetailComboIndex(context->persistent->render.textureMipBias), 0);
        SendDlgItemMessageW(dialog, kWorkspaceAniso, CB_SETCURSEL,
          anisoComboIndex(context->persistent->render.anisotropicLevel), 0);
      }
      }
      return 0;
    }
    if (LOWORD(wp) == IDCANCEL) { DestroyWindow(dialog); return 0; }
    if (LOWORD(wp) == kFullscreenMinimap && HIWORD(wp) == BN_CLICKED) {
      const auto toggleIndex = workspaceToggleIndex(kFullscreenMinimap);
      const bool enabled = !editor->toggleValues[toggleIndex];
      const auto path = settingsPath();
      if (WritePrivateProfileStringW(L"display", L"fullscreenMinimap", enabled ? L"1" : L"0",
          path.c_str())) {
        fullscreenMinimapPreference() = enabled;
        editor->toggleValues[toggleIndex] = enabled;
        InvalidateRect(GetDlgItem(dialog, kFullscreenMinimap), nullptr, FALSE);
      } else {
        SetDlgItemTextW(dialog, kShortcutStatus, uiText(UiTextId::MinimapSaveFailed));
      }
      return 0;
    }
    if (LOWORD(wp) == kShortcutActions && (HIWORD(wp) == LBN_SELCHANGE || HIWORD(wp) == LBN_DBLCLK)) {
      refresh();
      if (HIWORD(wp) == LBN_DBLCLK) SetFocus(GetDlgItem(dialog, kShortcutChord));
      return 0;
    }
    if (LOWORD(wp) == kShortcutApply) {
      const LRESULT index = SendDlgItemMessageW(dialog, kShortcutActions, LB_GETCURSEL, 0, 0);
      if (index < 0 || static_cast<std::size_t>(index) >= editor->actions.size()) return 0;
      const auto& action = editor->actions[static_cast<std::size_t>(index)];
      wchar_t input[41]{};
      GetDlgItemTextW(dialog, kShortcutChord, input, 41);
      std::string value;
      bool ascii = true;
      for (const wchar_t c : std::wstring(input)) {
        if (c > 127) ascii = false;
        value.push_back(static_cast<char>(c));
      }
      const auto chord = parseChord(value);
      if (!ascii || (!value.empty() && !chord.bound())) {
        SetDlgItemTextW(dialog, kShortcutStatus, uiText(UiTextId::ShortcutUnknown));
        return 0;
      }
      const bool unchanged = action.table->actionKey(action.id) == chord;
      if (chord.bound() && !unchanged) {
        const bool hardReserved = chord.vk == VK_ESCAPE || chord.vk == VK_F11
          || chord.vk == VK_F12 || (chord.alt && chord.vk == VK_RETURN)
          || (chord.ctrl && !chord.alt && !chord.shift
            && (chord.vk == VK_OEM_COMMA || chord.vk == 'O'));
        if (hardReserved) {
          SetDlgItemTextW(dialog, kShortcutStatus, uiText(UiTextId::ShortcutReserved));
          return 0;
        }
        for (const auto& other : editor->actions) {
          if (&other != &action && other.table->actionKey(other.id) == chord) {
            SetDlgItemTextW(dialog, kShortcutStatus, (uiText(UiTextId::ShortcutUsedBy) + other.label).c_str());
            return 0;
          }
        }
      }
      auto updated = *action.table;
      if (!unchanged && !updated.set(action.id, chord)) {
        SetDlgItemTextW(dialog, kShortcutStatus, uiText(UiTextId::ShortcutOccupied));
        return 0;
      }
      if (!updated.saveToSettings(settingsPath())) {
        SetDlgItemTextW(dialog, kShortcutStatus, uiText(UiTextId::ShortcutSaveFailed));
        return 0;
      }
      *action.table = std::move(updated);
      populateShortcuts(index);
      refresh();
      SetDlgItemTextW(dialog, kShortcutStatus, uiText(UiTextId::ShortcutSaved));
      return 0;
    }
    break;
  case WM_DESTROY:
    if (editor->font) DeleteObject(editor->font);
    editor->font = nullptr;
    return 0;
  case WM_CLOSE:
    DestroyWindow(dialog);
    return 0;
  default:
    break;
  }
  return DefWindowProcW(dialog, message, wp, lp);
}
} // namespace

bool fullscreenMinimapEnabled() { return fullscreenMinimapPreference(); }
void setSettingsLiveFrameMs(double ms) { g_settingsLiveFrameMs.store(ms, std::memory_order_relaxed); }
std::atomic<bool> g_settingsPovLodLocked{false};
void setSettingsPanelPovLodLocked(bool locked) { g_settingsPovLodLocked.store(locked, std::memory_order_relaxed); }
bool isSettingsPanelPovLodLocked() { return g_settingsPovLodLocked.load(std::memory_order_relaxed); }
unsigned hitFeedbackVolume() { return hitFeedbackVolumePreference(); }

bool openShortcutSettings(HWND owner, KeyBindTable& display, KeyBindTable& camera,
                          Renderer* renderer, NativeUiController* ui,
                          bool* stackDamageNumbers) {
  ShortcutEditor editor;
  editor.renderer = renderer;
  editor.ui = ui;
  editor.stackDamageNumbers = stackDamageNumbers;
  for (const auto& action : display.actions()) {
    if (!camera.registered(action)) editor.actions.push_back({&display, action, shortcutLabel(action)});
  }
  for (const auto& action : camera.actions()) {
    editor.actions.push_back({&camera, action, shortcutLabel(action)});
  }
  const HINSTANCE instance = GetModuleHandleW(nullptr);
  constexpr wchar_t className[] = L"TF2DemoShortcutSettings";
  WNDCLASSW type{};
  type.lpfnWndProc = shortcutEditorProc;
  type.hInstance = instance;
  type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
  type.lpszClassName = className;
  if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
  const UINT dpi = owner ? GetDpiForWindow(owner) : 96u;
  constexpr DWORD style = WS_CAPTION | WS_SYSMENU;
  RECT bounds{0, 0, MulDiv(826, dpi, 96), MulDiv(610, dpi, 96)};
  AdjustWindowRectExForDpi(&bounds, style, FALSE, WS_EX_DLGMODALFRAME, dpi);
  RECT parent{};
  GetWindowRect(owner, &parent);
  const int width = bounds.right - bounds.left;
  const int height = bounds.bottom - bounds.top;
  const HWND dialog = CreateWindowExW(WS_EX_DLGMODALFRAME, className, uiText(UiTextId::ToolSettings), style,
    parent.left + (parent.right - parent.left - width) / 2,
    parent.top + (parent.bottom - parent.top - height) / 2, width, height,
    owner, nullptr, instance, &editor);
  if (!dialog) return false;
  applyWindowThemeChrome(dialog, uiTheme());
  const bool ownerEnabled = owner && IsWindowEnabled(owner);
  if (ownerEnabled) EnableWindow(owner, FALSE);
  ShowWindow(dialog, SW_SHOW);
  SetFocus(GetDlgItem(dialog, kWorkspacePage));
  MSG msg{};
  while (IsWindow(dialog)) {
    const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
    if (got <= 0) {
      DestroyWindow(dialog);
      if (got == 0) PostQuitMessage(static_cast<int>(msg.wParam));
      break;
    }
    if (msg.hwnd == dialog || IsChild(dialog, msg.hwnd)) {
      if (msg.hwnd == GetDlgItem(dialog, kShortcutChord)
          && (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN)) {
        const auto vk = static_cast<unsigned>(msg.wParam);
        if (vk == VK_ESCAPE) {
          SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(kShortcutActions, LBN_SELCHANGE), 0);
          SetFocus(GetDlgItem(dialog, kShortcutActions));
          continue;
        }
        if (vk == VK_BACK) {
          SetDlgItemTextW(dialog, kShortcutChord, L"");
          SendMessageW(dialog, WM_COMMAND, kShortcutApply, 0);
          continue;
        }
        if (vk != VK_SHIFT && vk != VK_CONTROL && vk != VK_MENU && vk != VK_TAB
            && vk != VK_RETURN) {
          const KeyChord chord{vk, (GetKeyState(VK_CONTROL) & 0x8000) != 0,
            (GetKeyState(VK_MENU) & 0x8000) != 0, (GetKeyState(VK_SHIFT) & 0x8000) != 0};
          const auto value = formatChord(chord);
          if (!value.empty() && parseChord(value) == chord) {
            SetDlgItemTextW(dialog, kShortcutChord, std::wstring(value.begin(), value.end()).c_str());
            SendMessageW(dialog, WM_COMMAND, kShortcutApply, 0);
          }
          continue;
        }
      }
      if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
        DestroyWindow(dialog);
        continue;
      }
      if (IsDialogMessageW(dialog, &msg)) continue;
    }
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (ownerEnabled && IsWindow(owner)) {
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
  }
  return true;
}

bool isSettingsPanelOpenHotkey(WPARAM wParam, LPARAM lParam) {
  if ((lParam & (1u << 30)) != 0u) return false;
  if (wParam != VK_OEM_COMMA) return false;
  const bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
  const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
  const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
  return control && !alt && !shift;
}


namespace {

constexpr int kDispDeathKiller = 4601;
constexpr int kDispDeathTeammate = 4602;
constexpr int kDispDeathStay = 4603;
constexpr int kDispKillsOnly = 4604;
constexpr int kDispDamageNum = 4605;
constexpr int kDispStackDamage = 4606;
constexpr int kDispProjTrails = 4607;
constexpr int kDispBulletTrails = 4608;
constexpr int kDispCosmetics = 4609;
constexpr int kDispSky3d = 4610;
constexpr int kDispClose = 4611;
constexpr int kDispHalloweenCosmetics = 4612;
constexpr int kDispSightLines = 4613;
constexpr int kDispRagdolls = 4614;

struct DisplayPanelState {
  Renderer* renderer = nullptr;
  int* deathViewMode = nullptr;
  bool* stackDamage = nullptr;
  HFONT font = nullptr;
  HFONT titleFont = nullptr;
  bool killsOnly = false;
  bool damageNum = false;
  bool projTrails = false;
  bool bulletTrails = false;
  bool sightLines = false;
  bool cosmetics = true;
  bool halloweenCosmetics = true;
  bool sky3d = true;
  bool ragdolls = true;
};

LRESULT CALLBACK displayPanelProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_NCCREATE) {
    const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
  }
  auto* st = reinterpret_cast<DisplayPanelState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (!st) return DefWindowProcW(hwnd, msg, wp, lp);
  const auto px = [dpi = GetDpiForWindow(hwnd)](int dip) { return MulDiv(dip, dpi, 96); };

  switch (msg) {
  case WM_CREATE: {
    st->font = CreateFontW(-px(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
      DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    st->titleFont = CreateFontW(-px(14), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
      DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    const auto btn = [&](int id, const wchar_t* label, int x, int y, int w, int h) {
      HWND c = CreateWindowExW(0, L"BUTTON", label, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        px(x), px(y), px(w), px(h), hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        GetModuleHandleW(nullptr), nullptr);
      SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
    };
    btn(kDispClose, L"×", 380, 8, 28, 26);
    btn(kDispDeathKiller, uiPick(L"观察击杀者", L"Killer", L"처치자 관전"), 18, 78, 122, 30);
    btn(kDispDeathTeammate, uiPick(L"观察队友", L"Teammate", L"팀원 관전"), 149, 78, 122, 30);
    btn(kDispDeathStay, uiPick(L"停在原地", L"Stay", L"제자리 유지"), 280, 78, 122, 30);

    btn(kDispKillsOnly, uiText(UiTextId::TimelineKillsDeaths), 18, 154, 384, 34);
    btn(kDispDamageNum, uiText(UiTextId::DamageNumbers), 18, 190, 384, 34);
    btn(kDispStackDamage, uiPick(L"伤害数字叠加（累加合并）", L"Accumulate Damage Numbers", L"피해량 숫자 누적 합산"), 18, 226, 384, 34);
    btn(kDispProjTrails, uiText(UiTextId::ProjectileTrails), 18, 262, 384, 34);
    btn(kDispBulletTrails, uiText(UiTextId::BulletTrails), 18, 298, 384, 34);
    btn(kDispSightLines, uiPick(L"玩家视线方向线", L"Player Sight Lines", L"플레이어 시선 방향선"), 18, 334, 384, 34);

    btn(kDispCosmetics, uiPick(L"玩家饰品模型", L"Player Cosmetics", L"플레이어 장식 모델"), 18, 410, 384, 34);
    btn(kDispHalloweenCosmetics, uiText(UiTextId::HalloweenCosmetics), 18, 446, 384, 34);
    btn(kDispSky3d, uiPick(L"3D 天空盒", L"3D Skybox", L"3D 스카이박스"), 18, 482, 384, 34);
    btn(kDispRagdolls, uiPick(L"死亡布娃娃物理", L"Death Ragdolls", L"사망 래그돌 물리"), 18, 518, 384, 34);
    return 0;
  }
  case WM_ACTIVATE:
    if (LOWORD(wp) == WA_INACTIVE) {
      DestroyWindow(hwnd);
      return 0;
    }
    break;
  case WM_KEYDOWN:
    if (wp == VK_ESCAPE) {
      DestroyWindow(hwnd);
      return 0;
    }
    break;
  case WM_PAINT: {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc{};
    GetClientRect(hwnd, &rc);
    paintSettingsRect(dc, rc, settingsBackground());
    paintRoundedRect(dc, rc, px(14), settingsBackground(), settingsLine());
    // Header bar
    paintSettingsRect(dc, RECT{px(1), px(1), rc.right - px(1), px(42)}, settingsSidebar());
    paintSettingsRect(dc, RECT{px(1), px(42), rc.right - px(1), px(43)}, settingsLine());
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ oldFont = SelectObject(dc, st->titleFont);
    SetTextColor(dc, settingsText());
    RECT titleRc{px(16), px(10), px(366), px(34)};
    DrawTextW(dc, uiPick(L"显示与叠加控制", L"Display & Overlays", L"표시 및 오버레이 제어"), -1, &titleRc, DT_SINGLELINE | DT_VCENTER | DT_LEFT);

    // 3 grouped cards
    paintRoundedRect(dc, RECT{px(10), px(50), rc.right - px(10), px(118)}, px(14), settingsPanel(), settingsLine());
    paintRoundedRect(dc, RECT{px(10), px(126), rc.right - px(10), px(376)}, px(14), settingsPanel(), settingsLine());
    paintRoundedRect(dc, RECT{px(10), px(384), rc.right - px(10), px(560)}, px(14), settingsPanel(), settingsLine());

    SelectObject(dc, st->font);
    SetTextColor(dc, settingsAccent());
    RECT s1{px(18), px(54), px(396), px(74)};
    RECT s2{px(18), px(130), px(396), px(150)};
    RECT s3{px(18), px(388), px(396), px(408)};
    DrawTextW(dc, uiPick(L"死亡后视角策略", L"DEATH CAMERA", L"사망 후 카메라 설정"), -1, &s1, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    DrawTextW(dc, uiPick(L"战斗与特效叠加", L"COMBAT & FX OVERLAYS", L"전투 및 효과 오버레이"), -1, &s2, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    DrawTextW(dc, uiPick(L"模型与场景快捷开关", L"MODELS & SCENE", L"모델 및 장면 빠른 설정"), -1, &s3, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    SelectObject(dc, oldFont);
    EndPaint(hwnd, &ps);
    return 0;
  }
  case WM_DRAWITEM: {
    const auto& it = *reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
    const int id = static_cast<int>(it.CtlID);
    const RECT r = it.rcItem;
    wchar_t cap[96]{};
    GetWindowTextW(it.hwndItem, cap, static_cast<int>(std::size(cap)));
    SetBkMode(it.hDC, TRANSPARENT);
    if (id == kDispClose) {
      paintSettingsRect(it.hDC, r, settingsSidebar());
      const bool sel = (it.itemState & ODS_SELECTED) != 0;
      paintRoundedRect(it.hDC, r, px(10), sel ? settingsAccent() : settingsHighlight(), settingsLine());
      SetTextColor(it.hDC, sel ? settingsAccentText() : settingsText());
      DrawTextW(it.hDC, cap, -1, const_cast<RECT*>(&r), DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
      return TRUE;
    }
    if (id >= kDispDeathKiller && id <= kDispDeathStay) {
      paintSettingsRect(it.hDC, r, settingsPanel());
      const int mode = id - kDispDeathKiller + 1;
      const bool active = st->deathViewMode && *st->deathViewMode == mode;
      paintRoundedRect(it.hDC, r, px(10), active ? settingsAccent() : ((it.itemState & ODS_SELECTED) ? settingsHighlight() : settingsBackground()),
        active ? settingsAccent() : settingsLine());
      SetTextColor(it.hDC, active ? settingsAccentText() : settingsMuted());
      DrawTextW(it.hDC, cap, -1, const_cast<RECT*>(&r), DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
      return TRUE;
    }
    bool checked = false;
    if (id == kDispKillsOnly) checked = st->killsOnly;
    else if (id == kDispDamageNum) checked = st->damageNum;
    else if (id == kDispStackDamage) checked = !(st->stackDamage && *st->stackDamage);
    else if (id == kDispProjTrails) checked = st->projTrails;
    else if (id == kDispBulletTrails) checked = st->bulletTrails;
    else if (id == kDispSightLines) checked = st->sightLines;
    else if (id == kDispCosmetics) checked = st->cosmetics;
    else if (id == kDispHalloweenCosmetics) checked = st->halloweenCosmetics;
    else if (id == kDispSky3d) checked = st->sky3d;
    else if (id == kDispRagdolls) checked = st->ragdolls;

    paintSettingsRect(it.hDC, r, (it.itemState & ODS_SELECTED) ? settingsHighlight() : settingsPanel());
    if (id != kDispSightLines && id != kDispRagdolls) {
      paintSettingsRect(it.hDC, RECT{r.left + px(2), r.bottom - px(1), r.right - px(2), r.bottom}, settingsLine());
    }
    const LONG midY = (r.top + r.bottom) / 2;
    RECT track{r.right - px(44), midY - px(11), r.right - px(2), midY + px(11)};
    paintToggleSwitch(it.hDC, track, checked);
    RECT tr = r;
    tr.left += px(4);
    tr.right = track.left - px(8);
    SetTextColor(it.hDC, settingsText());
    DrawTextW(it.hDC, cap, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS);
    return TRUE;
  }
  case WM_COMMAND: {
    const int id = LOWORD(wp);
    if (HIWORD(wp) != BN_CLICKED) break;
    if (id == kDispClose) { DestroyWindow(hwnd); return 0; }
    if (id >= kDispDeathKiller && id <= kDispDeathStay) {
      if (st->deathViewMode) *st->deathViewMode = id - kDispDeathKiller + 1;
      for (int bid = kDispDeathKiller; bid <= kDispDeathStay; ++bid) {
        InvalidateRect(GetDlgItem(hwnd, bid), nullptr, FALSE);
      }
      return 0;
    }
    if (id == kDispStackDamage) {
      if (st->stackDamage) *st->stackDamage = !*st->stackDamage;
      InvalidateRect(GetDlgItem(hwnd, id), nullptr, FALSE);
      return 0;
    }
    auto* context = boundSettingsPanelContext();
    if (!st->renderer || !context || !context->persistent) return 0;
    auto updated = *context->persistent;
    auto render = st->renderer->settings();
    if (id == kDispKillsOnly) { st->killsOnly = !st->killsOnly; render.workspaceFollowOnlyKills = st->killsOnly; }
    else if (id == kDispDamageNum) { st->damageNum = !st->damageNum; render.showDamageNumbers = st->damageNum; }
    else if (id == kDispProjTrails) { st->projTrails = !st->projTrails; render.projectileTrajectory = st->projTrails; }
    else if (id == kDispBulletTrails) {
      st->bulletTrails = !st->bulletTrails;
      render.bulletTracer = st->bulletTrails;
      updated.features.bulletTracer = st->bulletTrails;
      updated.bulletTracerGiven = true;
      if (context->bindings.bulletTracer) *context->bindings.bulletTracer = st->bulletTrails;
    } else if (id == kDispCosmetics) {
      st->cosmetics = !st->cosmetics;
      render.cosmetics = st->cosmetics;
      updated.features.cosmetics = st->cosmetics;
      updated.cosmeticsGiven = true;
      if (context->bindings.cosmetics) *context->bindings.cosmetics = st->cosmetics;
      if (context->bindings.onCosmeticsChanged) context->bindings.onCosmeticsChanged(st->cosmetics);
    } else if (id == kDispHalloweenCosmetics) {
      st->halloweenCosmetics = !st->halloweenCosmetics;
      render.halloweenCosmetics = st->halloweenCosmetics;
      updated.features.halloweenCosmetics = st->halloweenCosmetics;
      updated.halloweenCosmeticsGiven = true;
      if (context->bindings.halloweenCosmetics) *context->bindings.halloweenCosmetics = st->halloweenCosmetics;
    } else if (id == kDispSightLines) {
      st->sightLines = !st->sightLines;
      render.playerSightLines = st->sightLines;
    } else if (id == kDispSky3d) {
      st->sky3d = !st->sky3d;
      render.worldSky3d = st->sky3d;
      updated.worldSky3dGiven = true;
    } else if (id == kDispRagdolls) {
      st->ragdolls = !st->ragdolls;
      render.ragdolls = st->ragdolls;
    }
    updated.render = render;
    if (saveSettings(updated)) *context->persistent = std::move(updated);
    st->renderer->setSettings(render);
    InvalidateRect(GetDlgItem(hwnd, id), nullptr, FALSE);
    return 0;
  }
  case WM_NCDESTROY:
    if (st->font) DeleteObject(st->font);
    if (st->titleFont) DeleteObject(st->titleFont);
    break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

bool openWorkspaceDisplayPanel(HWND owner, Renderer* renderer, int& deathViewMode, bool& stackDamageNumbers) {
  DisplayPanelState state{};
  state.renderer = renderer;
  state.deathViewMode = &deathViewMode;
  state.stackDamage = &stackDamageNumbers;
  const auto render = renderer ? renderer->settings() : RenderSettings{};
  state.killsOnly = render.workspaceFollowOnlyKills;
  state.damageNum = render.showDamageNumbers;
  state.projTrails = render.projectileTrajectory;
  state.bulletTrails = render.bulletTracer;
  state.sightLines = render.playerSightLines;
  state.cosmetics = render.cosmetics;
  state.halloweenCosmetics = render.halloweenCosmetics;
  state.sky3d = render.worldSky3d;
  state.ragdolls = render.ragdolls;

  const HINSTANCE inst = GetModuleHandleW(nullptr);
  constexpr wchar_t cls[] = L"TF2DemoDisplayFloatingPanel";
  WNDCLASSW wc{};
  wc.lpfnWndProc = displayPanelProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
  wc.lpszClassName = cls;
  if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

  const UINT dpi = owner ? GetDpiForWindow(owner) : 96u;
  const int w = MulDiv(420, dpi, 96);
  const int h = MulDiv(572, dpi, 96);
  POINT pt{};
  GetCursorPos(&pt);
  HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{sizeof(mi)};
  GetMonitorInfoW(mon, &mi);
  int x = pt.x - w / 2;
  int y = pt.y + MulDiv(10, dpi, 96);
  if (x + w > mi.rcWork.right - 8) x = mi.rcWork.right - w - 8;
  if (x < mi.rcWork.left + 8) x = mi.rcWork.left + 8;
  if (y + h > mi.rcWork.bottom - 8) y = pt.y - h - MulDiv(10, dpi, 96);
  if (y < mi.rcWork.top + 8) y = mi.rcWork.top + 8;

  HWND popup = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, cls, L"",
    WS_POPUP | WS_VISIBLE, x, y, w, h, owner, nullptr, inst, &state);
  if (!popup) return false;
  applyWindowThemeChrome(popup, uiTheme());
  if (const HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
    using DwmSetAttrFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    if (const auto fn = reinterpret_cast<DwmSetAttrFn>(GetProcAddress(dwm, "DwmSetWindowAttribute"))) {
      const DWORD cornerPref = 2u; // DWMWCP_ROUND
      fn(popup, 33u /* DWMWA_WINDOW_CORNER_PREFERENCE */, &cornerPref, sizeof(cornerPref));
    }
    FreeLibrary(dwm);
  }
  SetForegroundWindow(popup);
  MSG msg{};
  while (IsWindow(popup)) {
    const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
    if (got <= 0) {
      if (IsWindow(popup)) DestroyWindow(popup);
      if (got == 0) PostQuitMessage(static_cast<int>(msg.wParam));
      break;
    }
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return true;
}

} // namespace tf2::native
