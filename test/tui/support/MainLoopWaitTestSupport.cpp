// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "test/tui/support/MainLoopWaitTestSupport.h"

#include "tui/platform/MainLoopWait.h"

#include <catch2/catch_test_macros.hpp>

namespace ao::tui::test
{
  MainLoopWait::Clock::duration waitElapsed(MainLoopWait& mainLoopWait,
                                            MainLoopWait::Clock::time_point const earliestTime,
                                            MainLoopWait::Clock::duration const timeout)
  {
    auto const start = MainLoopWait::Clock::now();
    CHECK(mainLoopWait.waitUntil(earliestTime, start + timeout) == MainLoopWait::Outcome::Turn);
    return MainLoopWait::Clock::now() - start;
  }
} // namespace ao::tui::test
