// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/platform/MainLoopWait.h"

#include <chrono>

namespace ao::tui::test
{
  // Long enough that reaching it means the wake was lost.
  inline constexpr auto kUnreachedTimeout = std::chrono::seconds{10};
  inline constexpr auto kPromptLatency = std::chrono::seconds{5};
  inline constexpr auto kShortTimeout = std::chrono::milliseconds{40};
  // Absorbs timer and clock granularity around a deadline return.
  inline constexpr auto kEarlyReturnThreshold = std::chrono::milliseconds{2};

  /// Waits until `timeout` from now, checks that the wait ends as a turn, and
  /// returns how long it took.
  MainLoopWait::Clock::duration waitElapsed(MainLoopWait& mainLoopWait,
                                            MainLoopWait::Clock::time_point earliestTime,
                                            MainLoopWait::Clock::duration timeout);
} // namespace ao::tui::test
