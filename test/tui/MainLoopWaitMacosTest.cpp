// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "app/tui/MainLoopWaitMacos.h"

#include "tui/MainLoopWait.h"

#include <catch2/catch_test_macros.hpp>
#include <dispatch/dispatch.h>

#include <chrono>
#include <tuple>

namespace ao::tui::test
{
  TEST_CASE("Main run-loop wait - each wait delivers queued main-queue work")
  {
    auto const waitPtr = createMainRunLoopWait(createMainLoopWait());
    bool delivered = false;

    ::dispatch_async_f(
      ::dispatch_get_main_queue(), &delivered, [](void* context) { *static_cast<bool*>(context) = true; });
    std::ignore = waitPtr->waitUntil({}, MainLoopWait::Clock::now());

    CHECK(delivered);
  }

  TEST_CASE("Main run-loop wait - wake reaches the inner wait")
  {
    auto const waitPtr = createMainRunLoopWait(createMainLoopWait());
    auto const start = MainLoopWait::Clock::now();

    waitPtr->wake();
    std::ignore = waitPtr->waitUntil({}, start + std::chrono::seconds{10});

    CHECK(MainLoopWait::Clock::now() - start < std::chrono::seconds{5});
  }
} // namespace ao::tui::test
