// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"

#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <semaphore>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    void checkRejection(std::exception_ptr const& failure, std::string_view const expectedMessage)
    {
      REQUIRE(failure);

      try
      {
        std::rethrow_exception(failure);
      }
      catch (std::runtime_error const& exception)
      {
        CHECK(std::string_view{exception.what()} == expectedMessage);
      }
      catch (...)
      {
        FAIL("Executor rejected work with an unexpected exception type");
      }
    }
  } // namespace

  TEST_CASE("InlineExecutor - owner work executes inline")
  {
    auto executor = InlineExecutor{};
    auto order = std::vector<int>{};

    CHECK(executor.isCurrent());

    executor.dispatch([&] { order.push_back(1); });
    executor.defer([&] { order.push_back(2); });
    executor.dispatch({});
    executor.defer({});

    CHECK(order == std::vector<int>{1, 2});
  }

  TEST_CASE("InlineExecutor - foreign work is rejected", "[concurrency]")
  {
    auto executor = InlineExecutor{};
    bool taskRan = false;
    bool workerWasCurrent = true;
    auto dispatchFailure = std::exception_ptr{};
    auto deferFailure = std::exception_ptr{};

    auto worker = std::jthread{[&]
                               {
                                 workerWasCurrent = executor.isCurrent();

                                 try
                                 {
                                   executor.dispatch([&] { taskRan = true; });
                                 }
                                 catch (...)
                                 {
                                   dispatchFailure = std::current_exception();
                                 }

                                 try
                                 {
                                   executor.defer([&] { taskRan = true; });
                                 }
                                 catch (...)
                                 {
                                   deferFailure = std::current_exception();
                                 }

                                 executor.dispatch({});
                                 executor.defer({});
                               }};
    worker.join();

    CHECK_FALSE(workerWasCurrent);
    CHECK_FALSE(taskRan);
    checkRejection(dispatchFailure, "InlineExecutor can only execute work on its owner thread");
    checkRejection(deferFailure, "InlineExecutor can only execute work on its owner thread");
  }

  TEST_CASE("ManualExecutor - foreign producers queue work for the owner", "[concurrency]")
  {
    auto executor = ManualExecutor{};
    auto const ownerThread = std::this_thread::get_id();
    auto callbackThread = std::thread::id{};
    bool workerWasCurrent = true;
    auto drainFailure = std::exception_ptr{};

    auto worker = std::jthread{[&]
                               {
                                 workerWasCurrent = executor.isCurrent();
                                 executor.dispatch([&] { callbackThread = std::this_thread::get_id(); });

                                 try
                                 {
                                   std::ignore = executor.tryRunOne();
                                 }
                                 catch (...)
                                 {
                                   drainFailure = std::current_exception();
                                 }
                               }};
    worker.join();

    CHECK_FALSE(workerWasCurrent);
    CHECK(callbackThread == std::thread::id{});
    CHECK(executor.queuedCount() == 1);
    checkRejection(drainFailure, "ManualExecutor can only be drained on its owner thread");

    REQUIRE(executor.tryRunOne());
    CHECK(callbackThread == ownerThread);
    CHECK_FALSE(executor.tryRunOne());
  }

  TEMPLATE_TEST_CASE("Test executor - an expired deadline leaves newly queued work for the next turn",
                     "",
                     ManualExecutor,
                     QueuedExecutor)
  {
    std::int32_t completed = 0;
    auto executor = TestType{};
    executor.defer(
      [&]
      {
        ++completed;
        executor.defer([&] { ++completed; });
      });

    bool const drained = executor.tryDrainUntil([&] { return completed == 2; }, std::chrono::milliseconds{0});
    CHECK_FALSE(drained);
    CHECK(completed == 1);
    CHECK(executor.queuedCount() == 1);
  }

  TEST_CASE("ManualExecutor - draining observes worker-only completion before its deadline", "[concurrency]")
  {
    auto executor = ManualExecutor{};
    auto completed = std::atomic_bool{false};
    auto drainStarted = std::binary_semaphore{0};
    auto const worker = std::jthread{[&]
                                     {
                                       drainStarted.acquire();
                                       completed.store(true);
                                     }};
    bool releasedWorker = false;
    auto const timeout = std::chrono::seconds{10};
    auto const start = std::chrono::steady_clock::now();

    // The worker completes only after the first check has failed and queues
    // nothing, as a Runtime task finishing on a worker does; only a recheck
    // before the deadline can observe it.
    auto const drained = executor.tryDrainUntil(
      [&]
      {
        if (!std::exchange(releasedWorker, true))
        {
          drainStarted.release();
          return false;
        }

        return completed.load();
      },
      timeout);

    CHECK(drained);
    // A drain that waits out the guard and then checks once more also succeeds,
    // so require completion well before the guard.
    CHECK(std::chrono::steady_clock::now() - start < timeout / 2);
    CHECK(executor.queuedCount() == 0);
  }
} // namespace ao::rt::test
