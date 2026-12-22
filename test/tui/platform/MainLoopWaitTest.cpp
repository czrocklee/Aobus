// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/platform/MainLoopWait.h"

#include "tui/test/support/MainLoopWaitTestSupport.h"
#include <ao/utility/ThreadName.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <thread>
#include <tuple>

namespace ao::tui::test
{
  using std::chrono::milliseconds;

  TEST_CASE("MainLoopWait - a wake before the wait ends it at once")
  {
    auto const waitPtr = createMainLoopWait();

    waitPtr->wake();

    CHECK(waitElapsed(*waitPtr, {}, kUnreachedTimeout) < kPromptLatency);
  }

  TEST_CASE("MainLoopWait - a wake from another thread ends a wait in progress", "[concurrency]")
  {
    auto const waitPtr = createMainLoopWait();
    auto const waker = std::jthread{[&]
                                    {
                                      setCurrentThreadName("ao-test-waker");
                                      std::this_thread::sleep_for(milliseconds{20});
                                      waitPtr->wake();
                                    }};

    CHECK(waitElapsed(*waitPtr, {}, kUnreachedTimeout) < kPromptLatency);
  }

  TEST_CASE("MainLoopWait - a returned wait consumes every earlier wake")
  {
    auto const waitPtr = createMainLoopWait();

    waitPtr->wake();
    waitPtr->wake();

    CHECK(waitElapsed(*waitPtr, {}, kUnreachedTimeout) < kPromptLatency);
    CHECK(waitElapsed(*waitPtr, {}, kShortTimeout) >= kShortTimeout - kEarlyReturnThreshold);
  }

  TEST_CASE("MainLoopWait - an unwoken wait returns at its deadline")
  {
    auto const waitPtr = createMainLoopWait();

    auto const elapsed = waitElapsed(*waitPtr, {}, kShortTimeout);

    CHECK(elapsed >= kShortTimeout - kEarlyReturnThreshold);
    CHECK(elapsed < kPromptLatency);
  }

  TEST_CASE("MainLoopWait - a past deadline returns at once")
  {
    auto const waitPtr = createMainLoopWait();

    CHECK(waitElapsed(*waitPtr, {}, -kShortTimeout) < kPromptLatency);
  }

  TEST_CASE("MainLoopWait - earliestTime holds a woken wait back")
  {
    auto const waitPtr = createMainLoopWait();
    waitPtr->wake();

    auto const start = MainLoopWait::Clock::now();
    CHECK(waitPtr->waitUntil(start + kShortTimeout, start + kUnreachedTimeout) == MainLoopWait::Outcome::Turn);
    auto const elapsed = MainLoopWait::Clock::now() - start;

    CHECK(elapsed >= kShortTimeout - kEarlyReturnThreshold);
    CHECK(elapsed < kPromptLatency);
  }

  TEST_CASE("MainLoopWait - an expired earlier deadline does not end a later wait")
  {
    auto const waitPtr = createMainLoopWait();
    waitPtr->wake();
    std::ignore = waitElapsed(*waitPtr, {}, milliseconds{10});

    std::this_thread::sleep_for(milliseconds{30});

    CHECK(waitElapsed(*waitPtr, {}, kShortTimeout) >= kShortTimeout - kEarlyReturnThreshold);
  }
} // namespace ao::tui::test
