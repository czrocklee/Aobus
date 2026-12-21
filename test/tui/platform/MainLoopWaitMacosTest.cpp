// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/platform/MainLoopWaitMacos.h"

#include "tui/platform/MainLoopWait.h"

#include <catch2/catch_test_macros.hpp>
#include <dispatch/dispatch.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <tuple>

namespace ao::tui::test
{
  TEST_CASE("Main run-loop wait - waits deliver queued main-queue work")
  {
    using DeliveredPtr = std::shared_ptr<bool>;
    auto const waitPtr = createMainRunLoopWait(createMainLoopWait());
    // The callback shares the flag, so a delivery after a failed check
    // still writes live memory.
    auto const deliveredPtr = std::make_shared<bool>(false);
    auto contextPtr = std::make_unique<DeliveredPtr>(deliveredPtr);

    ::dispatch_async_f(::dispatch_get_main_queue(),
                       contextPtr.release(),
                       [](void* const context)
                       {
                         auto const ownedPtr = std::unique_ptr<DeliveredPtr>{static_cast<DeliveredPtr*>(context)};
                         **ownedPtr = true;
                       });

    // One zero-second run-loop pass need not service the main queue, so wait
    // a bounded number of times.
    for (std::int32_t attempt = 0; attempt < 100 && !*deliveredPtr; ++attempt)
    {
      std::ignore = waitPtr->waitUntil({}, MainLoopWait::Clock::now() + std::chrono::milliseconds{10});
    }

    CHECK(*deliveredPtr);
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
