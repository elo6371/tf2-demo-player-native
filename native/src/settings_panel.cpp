#include "ui_strings.h"
#include "settings_panel.h"
#include "keybinds.h"
#include "native_ui.h"

#include <commctrl.h>
#include <algorithm>
#include <array>
#include <cwchar>
#include <cstring>

namespace tf2::native {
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
  kSettingsCheckCosmetics, kSettingsButtonReset, kSettingsButtonApply,
  kSettingsButtonClose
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
    state.bulletTracerCheck, state.cosmeticsCheck, state.hintLabel,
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
    persistent.cosmeticsGiven = true;
    if (bindings.cosmetics) *bindings.cosmetics = checked;
    if (bindings.onCosmeticsChanged) bindings.onCosmeticsChanged(checked);
    keyName = "cosmetics";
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
      state->cosmeticsCheck, state->resetButton, state->applyButton,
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
    {kSettingsCheckCosmetics, state->cosmeticsCheck, features.cosmetics}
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
constexpr COLORREF kSettingsBackground = RGB(43, 39, 37);
constexpr COLORREF kSettingsPanel = RGB(54, 48, 44);
constexpr COLORREF kSettingsHighlight = RGB(70, 62, 56);
constexpr COLORREF kSettingsLine = RGB(90, 80, 72);
constexpr COLORREF kSettingsText = RGB(235, 226, 202);
constexpr COLORREF kSettingsMuted = RGB(143, 133, 118);
constexpr COLORREF kSettingsAccent = RGB(207, 106, 50);
const UiTextId kPageNames[] = {UiTextId::Graphics, UiTextId::Playback, UiTextId::Display, UiTextId::Sound,
  UiTextId::Shortcuts, UiTextId::AnomalyDetection, UiTextId::PathsAndCache};

constexpr std::array kWorkspaceToggles{kWorkspaceVsync, kWorkspaceKills, kWorkspaceDamage,
  kWorkspaceTrails, kWorkspaceBullets, kFullscreenMinimap};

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
    const int ids[][8] = {
      {kWorkspaceQualityLabel, kWorkspaceQuality, kWorkspaceScaleLabel, kWorkspaceScale, kWorkspaceVsync, kWorkspaceReset, kWorkspaceScaleSlider},
      {kWorkspaceKills},
      {kWorkspaceDamage, kWorkspaceTrails, kWorkspaceBullets, kFullscreenMinimap, kWorkspaceLanguageLabel, kWorkspaceLanguage},
      {kWorkspaceVolumeLabel, kWorkspaceVolume, kHitFeedbackVolumeLabel, kHitFeedbackVolume, kWorkspaceVolumeSlider, kHitFeedbackVolumeSlider},
      {kWorkspaceShortcutLabel, kShortcutActions, kWorkspaceChordLabel, kShortcutChord, kShortcutApply},
      {kWorkspaceDetection},
      {kWorkspacePath, kDemoCacheLabel, kDemoCachePath, kDemoCacheSave},
    };
    for (int i = 0; i < static_cast<int>(std::size(ids)); ++i) {
      for (const int id : ids[i]) {
        if (id != 0) ShowWindow(GetDlgItem(dialog, id), page == i ? SW_SHOW : SW_HIDE);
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
      SendMessageW(control, TBM_SETRANGE, TRUE, MAKELONG(minimum, 100));
      SendMessageW(control, TBM_SETPOS, TRUE, value);
    };
    for (int i = 0; i < static_cast<int>(std::size(kPageNames)); ++i) {
      child(0, L"BUTTON", uiText(kPageNames[i]), WS_TABSTOP | BS_OWNERDRAW,
        kWorkspacePage + i, 0, 52 + i * 38, 150, 38);
    }
    const HWND search = child(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL,
      kWorkspaceSearch, 535, 9, 230, 28);
    SendMessageW(search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(uiText(UiTextId::SearchSettings)));
    child(0, L"STATIC", uiText(UiTextId::ToolSettings), 0, kWorkspaceHeading, 16, 13, 150, 24);
    child(0, L"STATIC", uiText(kPageNames[editor->page]), 0,
      kWorkspaceSection, 169, 61, 630, 22);
    child(0, L"BUTTON", L"×", WS_TABSTOP | BS_OWNERDRAW, IDCANCEL, 777, 8, 34, 30);
    child(0, L"STATIC", uiText(UiTextId::Quality), 0, kWorkspaceQualityLabel, 170, 103, 280, 26);
    child(0, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, kWorkspaceQuality, 584, 98, 216, 116);
    SendDlgItemMessageW(dialog, kWorkspaceQuality, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(uiText(UiTextId::DefaultQuality)));
    SendDlgItemMessageW(dialog, kWorkspaceQuality, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(uiText(UiTextId::LowQuality)));
    const auto* context = boundSettingsPanelContext();
    const auto render = editor->renderer ? editor->renderer->settings()
      : context ? context->persistent->render : RenderSettings{};
    SendDlgItemMessageW(dialog, kWorkspaceQuality, CB_SETCURSEL, render.preset == QualityPreset::LowMemory, 0);
    const auto scale = static_cast<int>(render.renderScale * 100.0f + 0.5f);
    child(0, L"STATIC", uiText(UiTextId::RenderScale), 0, kWorkspaceScaleLabel, 170, 145, 300, 26);
    slider(kWorkspaceScaleSlider, 137, 50, scale);
    child(0, L"EDIT", std::to_wstring(scale).c_str(), WS_BORDER | WS_TABSTOP | ES_NUMBER,
      kWorkspaceScale, 691, 140, 49, 25);
    child(0, L"BUTTON", uiText(UiTextId::Save), WS_TABSTOP | BS_OWNERDRAW, kWorkspaceReset, 748, 140, 52, 25);
    toggle(kWorkspaceVsync, UiTextId::Vsync, 177, render.vsync);
    toggle(kWorkspaceKills, UiTextId::FilteredTimeline, 94, render.workspaceFollowOnlyKills);
    toggle(kWorkspaceDamage, UiTextId::DamageNumbers, 94, render.showDamageNumbers);
    toggle(kWorkspaceTrails, UiTextId::ProjectileTrails, 134, render.projectileTrajectory);
    toggle(kWorkspaceBullets, UiTextId::BulletTrails, 174, render.bulletTracer);
    const int volume = editor->ui ? static_cast<int>(editor->ui->volume() * 100.0f + 0.5f) : 100;
    child(0, L"STATIC", uiText(UiTextId::VolumeSetting), 0, kWorkspaceVolumeLabel, 170, 103, 325, 25);
    slider(kWorkspaceVolumeSlider, 95, 0, volume);
    child(0, L"EDIT", std::to_wstring(volume).c_str(),
      WS_BORDER | WS_TABSTOP | ES_NUMBER, kWorkspaceVolume, 691, 98, 109, 25);
    child(0, L"STATIC", uiText(UiTextId::HitFeedbackVolume), 0, kHitFeedbackVolumeLabel, 170, 145, 325, 25);
    slider(kHitFeedbackVolumeSlider, 137, 0, static_cast<int>(hitFeedbackVolumePreference()));
    child(WS_EX_CLIENTEDGE, L"EDIT", std::to_wstring(hitFeedbackVolumePreference()).c_str(),
      WS_TABSTOP | ES_NUMBER, kHitFeedbackVolume, 691, 140, 109, 25);
    child(0, L"STATIC", uiText(UiTextId::DetectionHelp),
      0, kWorkspaceDetection, 170, 101, 620, 52);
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
    child(0, L"STATIC", uiText(UiTextId::LanguageLabel), 0, kWorkspaceLanguageLabel, 170, 264, 360, 28);
    child(0, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, kWorkspaceLanguage, 584, 258, 216, 116);
    SendDlgItemMessageW(dialog, kWorkspaceLanguage, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(uiText(UiTextId::LanguageChinese)));
    SendDlgItemMessageW(dialog, kWorkspaceLanguage, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"English"));
    SendDlgItemMessageW(dialog, kWorkspaceLanguage, CB_SETCURSEL, uiEnglish() ? 1 : 0, 0);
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
    paintSettingsRect(dc, client, kSettingsBackground);
    paintSettingsRect(dc, RECT{0, 0, client.right, px(44)}, kSettingsPanel);
    paintSettingsRect(dc, RECT{0, px(45), px(150), px(520)}, kSettingsPanel);
    paintSettingsRect(dc, RECT{0, px(520), client.right, client.bottom}, kSettingsPanel);
    paintSettingsRect(dc, RECT{0, px(44), client.right, px(45)}, kSettingsLine);
    paintSettingsRect(dc, RECT{px(150), px(44), px(151), px(520)}, kSettingsLine);
    paintSettingsRect(dc, RECT{0, px(520), client.right, px(521)}, kSettingsLine);
    paintSettingsRect(dc, RECT{px(169), px(86), px(801), px(87)}, kSettingsLine);
    if (editor->page == 0 || editor->page == 3) {
      paintSettingsRect(dc, RECT{px(169), px(134), px(801), px(135)}, kSettingsLine);
      paintSettingsRect(dc, RECT{px(169), px(176), px(801), px(177)}, kSettingsLine);
    }
    EndPaint(dialog, &paint);
    return 0;
  }
  case WM_CTLCOLORSTATIC:
  case WM_CTLCOLORBTN:
  case WM_CTLCOLOREDIT:
  case WM_CTLCOLORLISTBOX: {
    const auto dc = reinterpret_cast<HDC>(wp);
    static const HBRUSH background = CreateSolidBrush(kSettingsBackground);
    static const HBRUSH panel = CreateSolidBrush(kSettingsPanel);
    const int id = GetDlgCtrlID(reinterpret_cast<HWND>(lp));
    const bool panelText = id == kWorkspaceHeading || id == kShortcutStatus;
    SetTextColor(dc, id == kWorkspaceSection || id == kWorkspaceShortcutLabel ||
      id == kWorkspaceChordLabel ? kSettingsMuted : kSettingsText);
    SetBkColor(dc, panelText ? kSettingsPanel : kSettingsBackground);
    if (message == WM_CTLCOLORSTATIC || message == WM_CTLCOLORBTN) SetBkMode(dc, TRANSPARENT);
    return reinterpret_cast<LRESULT>(panelText ? panel : background);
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
    paintSettingsRect(draw->hdc, bounds, kSettingsBackground);
    const LONG mid = (bounds.top + bounds.bottom) / 2;
    const LONG position = (thumb.left + thumb.right) / 2;
    paintSettingsRect(draw->hdc, RECT{px(6), mid - px(2), bounds.right - px(6), mid + px(2)}, kSettingsLine);
    paintSettingsRect(draw->hdc, RECT{px(6), mid - px(2), position, mid + px(2)}, kSettingsAccent);
    paintSettingsRect(draw->hdc, RECT{position - px(5), mid - px(7), position + px(5), mid + px(7)}, kSettingsText);
    if (GetFocus() == hdr->hwndFrom) DrawFocusRect(draw->hdc, &bounds);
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
      paintSettingsRect(item.hDC, row, selected ? kSettingsHighlight : kSettingsBackground);
      paintSettingsRect(item.hDC, RECT{row.left, row.bottom - px(1), row.right, row.bottom}, kSettingsLine);
      RECT key{row.right - px(151), row.top + px(3), row.right - px(8), row.bottom - px(3)};
      paintSettingsRect(item.hDC, key, selected ? kSettingsAccent : kSettingsLine);
      InflateRect(&key, -px(1), -px(1));
      paintSettingsRect(item.hDC, key, kSettingsPanel);
      row.left += px(8);
      row.right = key.left - px(8);
      SetBkMode(item.hDC, TRANSPARENT);
      SetTextColor(item.hDC, kSettingsText);
      DrawTextW(item.hDC, action.label.c_str(), -1, &row,
        DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
      SetTextColor(item.hDC, chord.empty() ? kSettingsMuted : kSettingsText);
      DrawTextW(item.hDC, chord.empty() ? L"—" : chord.c_str(), -1, &key,
        DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
      if (item.itemState & ODS_FOCUS) DrawFocusRect(item.hDC, &item.rcItem);
      return TRUE;
    }
    if (item.CtlType != ODT_BUTTON) break;
    const int id = static_cast<int>(item.CtlID);
    const auto toggleIndex = workspaceToggleIndex(id);
    const bool toggle = toggleIndex < kWorkspaceToggles.size();
    const bool pageButton = item.CtlID >= kWorkspacePage && item.CtlID < kWorkspacePage + std::size(kPageNames);
    const bool active = pageButton && static_cast<int>(item.CtlID) == kWorkspacePage + editor->page;
    paintSettingsRect(item.hDC, item.rcItem, (item.itemState & ODS_SELECTED) ? kSettingsHighlight
      : active || toggle ? kSettingsBackground : kSettingsPanel);
    if (active) {
      RECT accent = item.rcItem;
      accent.right = accent.left + px(3);
      paintSettingsRect(item.hDC, accent, kSettingsAccent);
    }
    if (toggle) {
      const auto& bounds = item.rcItem;
      const bool checked = editor->toggleValues[toggleIndex];
      paintSettingsRect(item.hDC, RECT{bounds.left, bounds.bottom - px(1), bounds.right, bounds.bottom}, kSettingsLine);
      RECT track{bounds.right - px(42), bounds.top + px(9), bounds.right, bounds.top + px(31)};
      paintSettingsRect(item.hDC, track, checked ? kSettingsAccent : kSettingsLine);
      if (!checked) {
        InflateRect(&track, -px(1), -px(1));
        paintSettingsRect(item.hDC, track, kSettingsPanel);
        InflateRect(&track, px(1), px(1));
      }
      const LONG left = track.left + px(checked ? 24 : 4);
      paintSettingsRect(item.hDC, RECT{left, track.top + px(4), left + px(14), track.bottom - px(4)},
        checked ? kSettingsText : kSettingsMuted);
    }
    RECT textRect = item.rcItem;
    textRect.left += pageButton ? px(16) : 0;
    if (toggle) textRect.right -= px(54);
    wchar_t caption[96]{};
    GetWindowTextW(item.hwndItem, caption, static_cast<int>(std::size(caption)));
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, pageButton && !active ? kSettingsMuted : kSettingsText);
    DrawTextW(item.hDC, caption, -1, &textRect, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS
      | DT_NOPREFIX | (pageButton || toggle ? DT_LEFT : DT_CENTER));
    if (item.itemState & ODS_FOCUS) DrawFocusRect(item.hDC, &item.rcItem);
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
      const bool english = SendDlgItemMessageW(dialog, kWorkspaceLanguage, CB_GETCURSEL, 0, 0) == 1;
      if (english == uiEnglish()) return 0;
      if (!saveUiEnglish(english)) {
        SendDlgItemMessageW(dialog, kWorkspaceLanguage, CB_SETCURSEL, uiEnglish() ? 1 : 0, 0);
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
        {kShortcutApply, UiTextId::Save}, {kWorkspaceLanguageLabel, UiTextId::LanguageLabel},
        {kDemoCacheLabel, UiTextId::DemoCacheFolder}, {kDemoCacheSave, UiTextId::Save},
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
        (id == kWorkspaceQuality && HIWORD(wp) == CBN_SELCHANGE)
        || (id == kWorkspaceReset && HIWORD(wp) == BN_CLICKED)
        || ((id == kWorkspaceVsync || id == kWorkspaceKills || id == kWorkspaceDamage
          || id == kWorkspaceTrails || id == kWorkspaceBullets) && HIWORD(wp) == BN_CLICKED)) {
      if (auto* context = boundSettingsPanelContext()) {
        auto updated = *context->persistent;
        auto render = editor->renderer ? editor->renderer->settings() : updated.render;
        const auto toggleIndex = workspaceToggleIndex(id);
        const bool checked = toggleIndex < kWorkspaceToggles.size() && !editor->toggleValues[toggleIndex];
        if (id == kWorkspaceQuality) {
          const bool low = SendDlgItemMessageW(dialog, id, CB_GETCURSEL, 0, 0) == 1;
          render.preset = low ? QualityPreset::LowMemory : QualityPreset::Performance;
          render.renderScale = low ? 0.75f : 1.0f;
          render.textureAtlasMax = low ? 128 : 512;
          render.textureMipBias = low ? 3 : 2;
          updated.textureMipBiasGiven = true;
          updated.textureAtlasMaxGiven = true;
          SetDlgItemInt(dialog, kWorkspaceScale, low ? 75 : 100, FALSE);
        }
        if (id == kWorkspaceReset) {
          BOOL valid = FALSE;
          const UINT scale = GetDlgItemInt(dialog, kWorkspaceScale, &valid, FALSE);
          if (valid) render.renderScale = std::clamp(scale, 50u, 100u) / 100.0f;
          SetDlgItemInt(dialog, kWorkspaceScale, static_cast<UINT>(render.renderScale * 100.0f + 0.5f), FALSE);
        }
        if (id == kWorkspaceVsync) render.vsync = checked;
        if (id == kWorkspaceKills) render.workspaceFollowOnlyKills = checked;
        if (id == kWorkspaceDamage) render.showDamageNumbers = checked;
        if (id == kWorkspaceTrails) render.projectileTrajectory = checked;
        if (id == kWorkspaceBullets) {
          render.bulletTracer = checked;
          updated.features.bulletTracer = checked;
          updated.bulletTracerGiven = true;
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
          SetDlgItemTextW(dialog, kShortcutStatus, uiText(UiTextId::SettingsSaved));
        } else {
          SetDlgItemTextW(dialog, kShortcutStatus, uiText(UiTextId::SettingsSaveFailed));
        }
      const auto savedScale = static_cast<UINT>(context->persistent->render.renderScale * 100.0f + 0.5f);
      if (id == kWorkspaceQuality || id == kWorkspaceReset) {
        SetDlgItemInt(dialog, kWorkspaceScale, savedScale, FALSE);
        SendDlgItemMessageW(dialog, kWorkspaceScaleSlider, TBM_SETPOS, TRUE, savedScale);
        SendDlgItemMessageW(dialog, kWorkspaceQuality, CB_SETCURSEL,
          context->persistent->render.preset == QualityPreset::LowMemory, 0);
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
unsigned hitFeedbackVolume() { return hitFeedbackVolumePreference(); }

bool openShortcutSettings(HWND owner, KeyBindTable& display, KeyBindTable& camera,
                          Renderer* renderer, NativeUiController* ui) {
  ShortcutEditor editor;
  editor.renderer = renderer;
  editor.ui = ui;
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
  RECT bounds{0, 0, MulDiv(820, dpi, 96), MulDiv(560, dpi, 96)};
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

} // namespace tf2::native
