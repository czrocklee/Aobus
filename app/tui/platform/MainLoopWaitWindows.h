// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/platform/MainLoopWait.h"

#include <memory>

namespace ao::tui
{
  /// Waits on the waitable `input` handle, such as console input, borrowed for
  /// the wait's lifetime.
  std::unique_ptr<MainLoopWait> createWindowsMainLoopWait(void* input);
} // namespace ao::tui
