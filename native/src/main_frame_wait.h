#pragma once

#include <Windows.h>

namespace tf2::native::main_internal {

class FrameWaiter {
public:
  explicit FrameWaiter(bool highResolution);
  ~FrameWaiter();
  FrameWaiter(const FrameWaiter&) = delete;
  FrameWaiter& operator=(const FrameWaiter&) = delete;

  // Wait for either the frame deadline or another window message.
  // Returns the requested wait in rounded milliseconds for the metrics file.
  DWORD wait(double remainingMs, LARGE_INTEGER sampledAt, LARGE_INTEGER frequency);
  DWORD waitPrecisely(double remainingMs, LARGE_INTEGER sampledAt, LARGE_INTEGER frequency);

private:
  HANDLE timer_ = nullptr;
};

}  // namespace tf2::native::main_internal
