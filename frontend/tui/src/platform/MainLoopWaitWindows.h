// SPDX-License-Identifier: MIT

#pragma once

#include "tui/platform/MainLoopWait.h"

#include <memory>

namespace ao::tui
{
  /// Waits on the waitable `input` handle, such as console input, borrowed for
  /// the wait's lifetime.
  std::unique_ptr<MainLoopWait> createWindowsMainLoopWait(void* input);
} // namespace ao::tui
