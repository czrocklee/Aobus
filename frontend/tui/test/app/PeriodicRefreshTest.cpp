// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/app/PeriodicRefresh.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <future>
#include <optional>
#include <utility>

namespace ao::tui::test
{
  TEST_CASE("PeriodicRefresh - destruction interrupts the wait without posting another tick", "[concurrency]")
  {
    constexpr auto kTickInterval = std::chrono::seconds{20};
    constexpr auto kCompletionBudget = std::chrono::seconds{5};
    using Clock = PeriodicRefresh::Clock;

    auto const expectedPosts = GENERATE(std::size_t{0}, std::size_t{1});
    auto posted = std::atomic<std::size_t>{0};
    auto enteringWait = std::promise<void>{};
    auto const waitReached = enteringWait.get_future();
    auto optRefresh = std::optional<PeriodicRefresh>{};
    optRefresh.emplace(
      kTickInterval,
      [&posted] { ++posted; },
      [&enteringWait, kTickInterval, advanceFirstTick = expectedPosts != 0, signaled = false] mutable
      {
        auto const now = Clock::now();

        if (std::exchange(advanceFirstTick, false))
        {
          return now - kTickInterval;
        }

        if (!signaled)
        {
          enteringWait.set_value();
          signaled = true;
        }

        return now;
      });

    REQUIRE(waitReached.wait_for(kCompletionBudget) == std::future_status::ready);
    auto const start = Clock::now();
    optRefresh.reset();

    CHECK(Clock::now() - start < kCompletionBudget);
    CHECK(posted.load() == expectedPosts);
  }
} // namespace ao::tui::test
