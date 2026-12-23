// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/platform/MainLoopWait.h"

#include <memory>

namespace ao::tui
{
  /// Wraps `waitPtr` so that every wait ends by servicing the main run loop
  /// once without blocking, which runs work queued for the main thread, such
  /// as MediaPlayer remote-command callbacks. The result keeps the MainLoopWait
  /// thread contract and must be created and used on the main thread.
  std::unique_ptr<MainLoopWait> createMainRunLoopWait(std::unique_ptr<MainLoopWait> waitPtr);
} // namespace ao::tui
