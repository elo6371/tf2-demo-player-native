#include "main_frame_wait.h"

#include <algorithm>
#include <cmath>

namespace tf2::native::main_internal {

FrameWaiter::FrameWaiter(bool highResolution) {
  if (highResolution) {
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
      TIMER_MODIFY_STATE | SYNCHRONIZE);
  }
}

FrameWaiter::~FrameWaiter() {
  if (timer_) CloseHandle(timer_);
}

DWORD FrameWaiter::wait(double remainingMs, LARGE_INTEGER sampledAt, LARGE_INTEGER frequency) {
  if (timer_) {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    remainingMs -= 1000.0 * static_cast<double>(now.QuadPart - sampledAt.QuadPart)
      / static_cast<double>(frequency.QuadPart);
    if (remainingMs <= 0.0) return 0;
  }
  const double delayMs = std::clamp(remainingMs, 1.0, 16.0);
  const auto roundedMs = static_cast<DWORD>(std::ceil(delayMs));
  if (timer_) {
    LARGE_INTEGER due{};
    due.QuadPart = -static_cast<LONGLONG>(std::ceil(delayMs * 10000.0));
    if (SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)
        && MsgWaitForMultipleObjectsEx(1, &timer_, INFINITE, QS_ALLINPUT,
             MWMO_INPUTAVAILABLE) != WAIT_FAILED) return roundedMs;
  }
  MsgWaitForMultipleObjectsEx(0, nullptr, roundedMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
  return roundedMs;
}

DWORD FrameWaiter::waitPrecisely(double remainingMs, LARGE_INTEGER sampledAt,
    LARGE_INTEGER frequency) {
  constexpr double spinTailMs = 1.5;
  const double ticksPerMs = static_cast<double>(frequency.QuadPart) / 1000.0;
  const auto deadline = sampledAt.QuadPart + static_cast<LONGLONG>(std::ceil(remainingMs * ticksPerMs));
  LARGE_INTEGER now{};
  QueryPerformanceCounter(&now);
  if (now.QuadPart >= deadline) return 0;
  const double availableMs = static_cast<double>(deadline - now.QuadPart) / ticksPerMs;
  const double sleepMs = availableMs - spinTailMs;
  if (sleepMs > 0.0) {
    LARGE_INTEGER due{};
    due.QuadPart = -(std::max)(1LL, static_cast<LONGLONG>(sleepMs * 10000.0));
    DWORD wake = WAIT_FAILED;
    if (timer_ && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
      wake = MsgWaitForMultipleObjectsEx(1, &timer_, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
      if (wake == WAIT_OBJECT_0 + 1) return static_cast<DWORD>(std::ceil(availableMs));
    }
    if (wake == WAIT_FAILED) {
      wake = MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(sleepMs),
        QS_ALLINPUT, MWMO_INPUTAVAILABLE);
      if (wake == WAIT_OBJECT_0) return static_cast<DWORD>(std::ceil(availableMs));
    }
  }
  do {
    if (MsgWaitForMultipleObjectsEx(0, nullptr, 0, QS_ALLINPUT, MWMO_INPUTAVAILABLE)
        == WAIT_OBJECT_0) break;
    YieldProcessor();
    QueryPerformanceCounter(&now);
  } while (now.QuadPart < deadline);
  return static_cast<DWORD>(std::ceil(availableMs));
}

}  // namespace tf2::native::main_internal
