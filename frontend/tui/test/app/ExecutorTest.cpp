// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/app/Executor.h"

#include "tui/platform/MainLoopWait.h"
#include <ao/utility/ThreadName.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/component.hpp>
#include <ftxui/component/loop.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <tuple>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("Executor - dispatch runs immediately on the owner thread")
  {
    auto screen = ftxui::ScreenInteractive::FixedSize(20, 5);
    bool ran = false;
    bool ranOnOwner = false;
    auto const waitPtr = createMainLoopWait();
    auto executor = Executor{screen, *waitPtr};

    executor.dispatch(
      [&]
      {
        ran = true;
        ranOnOwner = executor.isCurrent();
      });
    executor.dispatch({});

    CHECK(ran);
    CHECK(ranOnOwner);
  }

  TEST_CASE("Executor - defer queues work onto the FTXUI loop")
  {
    auto screen = ftxui::ScreenInteractive::FixedSize(20, 5);
    auto const waitPtr = createMainLoopWait();
    auto executor = Executor{screen, *waitPtr};
    bool ran = false;
    auto const rendererPtr = ftxui::Renderer([] { return ftxui::text(""); });
    [[maybe_unused]] auto loop = ftxui::Loop{&screen, rendererPtr};

    executor.defer(
      [&]
      {
        ran = true;
        screen.ExitLoopClosure()();
      });
    loop.RunOnce();

    CHECK(ran);
  }

  TEST_CASE("Executor - dispatch before the FTXUI loop starts can be drained", "[concurrency]")
  {
    auto screen = ftxui::ScreenInteractive::FixedSize(20, 5);
    auto ran = std::atomic_bool{false};
    bool ranOnOwner = false;
    auto const waitPtr = createMainLoopWait();
    auto executor = Executor{screen, *waitPtr};

    auto worker = std::jthread{[&]
                               {
                                 executor.dispatch(
                                   [&]
                                   {
                                     ranOnOwner = executor.isCurrent();
                                     ran = true;
                                     screen.ExitLoopClosure()();
                                   });
                               }};

    worker.join();
    CHECK_FALSE(ran.load());

    auto const rendererPtr = ftxui::Renderer([] { return ftxui::text(""); });
    auto const loop = ftxui::Loop{&screen, rendererPtr};
    executor.drainPendingTasks();

    CHECK(ran.load());
    CHECK(ranOnOwner);
  }

  TEST_CASE("Executor - dispatch from a worker ends the owner's turn wait", "[concurrency]")
  {
    auto screen = ftxui::ScreenInteractive::FixedSize(20, 5);
    auto const waitPtr = createMainLoopWait();
    auto executor = Executor{screen, *waitPtr};
    auto const start = MainLoopWait::Clock::now();

    auto const worker = std::jthread{[&]
                                     {
                                       setCurrentThreadName("ao-test-worker");
                                       executor.dispatch([] {});
                                     }};
    std::ignore = waitPtr->waitUntil({}, start + std::chrono::seconds{10});

    CHECK(MainLoopWait::Clock::now() - start < std::chrono::seconds{5});
  }

  TEST_CASE("Executor - callbacks queued while terminal hooks are reinstalled run after input dispatch",
            "[concurrency]")
  {
    auto completed = std::vector<std::int32_t>{};
    auto ranOnOwner = std::vector<bool>{};
    auto ranDuringInput = std::vector<bool>{};
    bool handlingInput = false;
    auto screen = ftxui::ScreenInteractive::FixedSize(20, 5);
    auto const waitPtr = createMainLoopWait();
    auto executor = Executor{screen, *waitPtr};
    auto const rendererPtr = ftxui::Renderer([] { return ftxui::text(""); });
    auto loop = ftxui::Loop{&screen, rendererPtr};
    auto enqueueFromWorker = [&](std::int32_t const value)
    {
      auto worker = std::jthread{[&, value]
                                 {
                                   executor.dispatch(
                                     [&, value]
                                     {
                                       ranOnOwner.push_back(executor.isCurrent());
                                       ranDuringInput.push_back(handlingInput);
                                       completed.push_back(value);
                                     });
                                 }};
      worker.join();
    };

    screen.Post(
      [&]
      {
        handlingInput = true;
        screen.WithRestoredIO(
          [&]
          {
            screen.TrackMouse(false);
            enqueueFromWorker(1);
          })();
        // The queue is already nonempty, so only the wake posted without hooks can drain this callback.
        enqueueFromWorker(2);
        handlingInput = false;
      });
    loop.RunOnce();

    CHECK(completed == std::vector<std::int32_t>{1, 2});
    CHECK(ranOnOwner == std::vector<bool>{true, true});
    CHECK(ranDuringInput == std::vector<bool>{false, false});

    // The drained queue must leave the next dispatch able to wake the loop.
    enqueueFromWorker(3);
    loop.RunOnce();
    CHECK(completed == std::vector<std::int32_t>{1, 2, 3});
    CHECK(ranOnOwner == std::vector<bool>{true, true, true});
    CHECK(ranDuringInput == std::vector<bool>{false, false, false});
  }
} // namespace ao::tui::test
