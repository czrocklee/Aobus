// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/cancellation_state.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/experimental/channel_error.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/error_code.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <gsl-lite/gsl-lite.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <future>
#include <memory>
#include <utility>
#include <vector>

namespace ao::rt::test
{
  using namespace ao::async;

  namespace
  {
    constexpr auto kFutureTimeout = std::chrono::seconds{5};

    template<typename T>
    concept HasPublicWorkerPool = requires(T& runtime) { runtime.workerPool(); };

    static_assert(!HasPublicWorkerPool<Runtime>);

    Task<> incrementTaskAsync(std::atomic<std::int32_t>* counter)
    {
      counter->fetch_add(1);
      co_return;
    }

    struct FirstChildFailure final : std::exception
    {};

    struct SecondChildFailure final : std::exception
    {};

    Task<> throwingTaskAsync(AsyncTestState<std::int32_t> started,
                             AsyncBarrier* release,
                             AsyncTestState<bool> aboutToThrow)
    {
      started.increment();
      release->wait();
      aboutToThrow.set(true);
      throw SecondChildFailure{};
      co_return;
    }

    Task<> gatedIncrementTaskAsync(AsyncTestState<std::int32_t> started,
                                   AsyncBarrier* release,
                                   std::atomic<std::int32_t>* counter,
                                   bool const fail)
    {
      started.increment();
      release->wait();
      counter->fetch_add(1);

      if (fail)
      {
        throw FirstChildFailure{};
      }

      co_return;
    }

    Task<> rendezvousTaskAsync(AsyncTestState<std::int32_t> started, AsyncBarrier* release)
    {
      started.increment();
      release->wait();
      co_return;
    }

    constexpr std::int32_t kNestedJoins = 128;

    Task<> nestedJoinsAsync(Runtime* runtime, std::atomic<std::int32_t>* counter, bool* connected)
    {
      auto const state = co_await boost::asio::this_coro::cancellation_state;
      *connected = state.slot().is_connected();

      for (std::int32_t index = 0; index < kNestedJoins; ++index)
      {
        auto children = std::vector<Task<>>{};
        children.push_back(incrementTaskAsync(counter));
        co_await runtime->whenAllAsync(std::move(children));
        co_await runtime->resumeOnWorkerAsync();
      }
    }

    using Channel = boost::asio::experimental::concurrent_channel<void(boost::system::error_code, std::int32_t)>;

    struct ReceiveResult final
    {
      boost::system::error_code error;
      boost::asio::cancellation_type_t cancelled = boost::asio::cancellation_type::none;
    };

    Task<> receiveAsync(Channel* channel, AsyncTestState<bool> started, ReceiveResult* result)
    {
      co_await boost::asio::this_coro::reset_cancellation_state(boost::asio::enable_total_cancellation{});
      auto const state = co_await boost::asio::this_coro::cancellation_state;
      started.set(true);
      auto const [status, _] = co_await channel->async_receive(boost::asio::as_tuple(boost::asio::use_awaitable));
      *result = {.error = status, .cancelled = state.cancelled()};
    }

    Task<bool> joinOnCallerAsync(Runtime* runtime,
                                 std::vector<Task<>> tasks,
                                 boost::asio::io_context::executor_type caller)
    {
      co_await boost::asio::this_coro::reset_cancellation_state(boost::asio::enable_total_cancellation{});
      co_await runtime->whenAllAsync(std::move(tasks));
      co_return caller.running_in_this_thread();
    }

    Task<> awaitAllTaskAsync(Runtime* runtime, std::vector<Task<>> tasks)
    {
      co_await runtime->whenAllAsync(std::move(tasks));
    }
  } // namespace

  TEST_CASE("whenAll - completes after all tasks ran", "[concurrency]")
  {
    auto executor = InlineExecutor{};
    auto counter = std::atomic<std::int32_t>{0};
    auto runtime = Runtime{executor, 4};

    auto tasks = std::vector<Task<>>{};

    for (std::int32_t index = 0; index < 8; ++index)
    {
      tasks.push_back(incrementTaskAsync(&counter));
    }

    runtime.spawn(awaitAllTaskAsync(&runtime, std::move(tasks))).get();

    CHECK(counter.load() == 8);
  }

  // TSan can detect a race between slot installation and clearing even when every join succeeds.
  TEST_CASE("whenAll - a connected worker can suspend again after fast nested singleton joins", "[concurrency]")
  {
    auto const deadline = ScopedTestDeadline{};
    auto executor = InlineExecutor{};
    auto counter = std::atomic<std::int32_t>{0};
    bool connected = false;
    auto runtime = Runtime{executor, 2};
    auto tasks = std::vector<Task<>>{};
    tasks.push_back(nestedJoinsAsync(&runtime, &counter, &connected));

    runtime.spawn(runtime.whenAllAsync(std::move(tasks))).get();

    CHECK(connected);
    CHECK(counter.load() == kNestedJoins);
  }

  TEST_CASE("whenAll - parent cancellation reaches a suspended child", "[concurrency]")
  {
    auto const deadline = ScopedTestDeadline{};
    auto executor = InlineExecutor{};
    auto context = boost::asio::io_context{};
    auto signal = boost::asio::cancellation_signal{};
    auto const type = GENERATE(boost::asio::cancellation_type::terminal,
                               boost::asio::cancellation_type::partial,
                               boost::asio::cancellation_type::total);
    CAPTURE(type);

    auto channel = Channel{context};
    auto const started = AsyncTestState<bool>::create(false);
    auto result = ReceiveResult{};
    auto marker = std::atomic<std::int32_t>{0};
    bool completed = false;
    bool resumedOnCaller = false;
    auto runtime = Runtime{executor, 1};
    auto const cleanup = gsl_lite::finally(
      [&]
      {
        channel.close();

        if (!context.stopped())
        {
          context.run();
        }
      });
    auto tasks = std::vector<Task<>>{};
    tasks.push_back(receiveAsync(&channel, started, &result));
    boost::asio::co_spawn(
      context,
      joinOnCallerAsync(&runtime, std::move(tasks), context.get_executor()),
      boost::asio::bind_cancellation_slot(signal.slot(),
                                          [&completed, &resumedOnCaller](std::exception_ptr failure, bool onCaller)
                                          {
                                            completed = !failure;
                                            resumedOnCaller = onCaller;
                                          }));
    context.poll();
    REQUIRE(started.tryWaitUntil(true));
    // The sole worker can run the marker only after the receive has suspended.
    runtime.spawn(incrementTaskAsync(&marker)).get();

    signal.emit(type);
    context.run_for(kFutureTimeout);

    REQUIRE(completed);
    CHECK(resumedOnCaller);
    CHECK(result.error == boost::asio::experimental::error::channel_cancelled);
    CHECK(result.cancelled == type);
  }

  TEST_CASE("whenAll - accepts an empty task list")
  {
    auto executor = InlineExecutor{};
    auto runtime = Runtime{executor, 1};

    runtime.spawn(awaitAllTaskAsync(&runtime, {})).get();
  }

  TEST_CASE("whenAll - waits for every child and rethrows the first exception in task order", "[concurrency]")
  {
    auto const deadline = ScopedTestDeadline{};
    auto executor = InlineExecutor{};
    auto counter = std::atomic<std::int32_t>{0};
    auto markerCount = std::atomic<std::int32_t>{0};
    auto const started = AsyncTestState<std::int32_t>::create(0);
    auto const aboutToThrow = AsyncTestState<bool>::create(false);
    auto finishRelease = AsyncBarrier{};
    auto throwRelease = AsyncBarrier{};
    auto const completedPtr = std::make_shared<std::atomic_bool>(false);
    auto markerResult = std::future<std::exception_ptr>{};
    auto result = std::future<std::exception_ptr>{};
    auto runtime = Runtime{executor, 2};
    auto const cleanup = gsl_lite::finally(
      [&]
      {
        finishRelease.release();
        throwRelease.release();
      });

    bool firstChildFails = false;

    SECTION("The last child to finish succeeds")
    {
      firstChildFails = false;
    }

    SECTION("The last child to finish fails first in task order")
    {
      firstChildFails = true;
    }

    auto tasks = std::vector<Task<>>{};
    tasks.push_back(gatedIncrementTaskAsync(started, &finishRelease, &counter, firstChildFails));
    tasks.push_back(throwingTaskAsync(started, &throwRelease, aboutToThrow));
    auto future = runtime.spawn(flagCompletionAsync(completedPtr, awaitAllTaskAsync(&runtime, std::move(tasks))));

    REQUIRE(started.tryWaitUntil(2));
    throwRelease.release();
    REQUIRE(aboutToThrow.tryWaitUntil(true));

    // One worker remains blocked. This marker can finish on the other worker only
    // after Asio's dispatched child-completion stack has processed the exception.
    markerResult = readFutureException(runtime.spawn(incrementTaskAsync(&markerCount)));
    REQUIRE(markerResult.wait_for(kFutureTimeout) == std::future_status::ready);
    REQUIRE_FALSE(markerResult.get());
    CHECK(markerCount.load() == 1);
    CHECK_FALSE(completedPtr->load());
    CHECK(counter.load() == 0);

    finishRelease.release();
    result = readFutureException(std::move(future));
    REQUIRE(result.wait_for(kFutureTimeout) == std::future_status::ready);
    auto const failure = result.get();
    REQUIRE(failure);

    if (firstChildFails)
    {
      CHECK_THROWS_AS(std::rethrow_exception(failure), FirstChildFailure);
    }
    else
    {
      CHECK_THROWS_AS(std::rethrow_exception(failure), SecondChildFailure);
    }

    CHECK(completedPtr->load());
    CHECK(counter.load() == 1);
  }

  TEST_CASE("whenAll - tasks run concurrently on the worker pool", "[concurrency]")
  {
    auto const deadline = ScopedTestDeadline{};
    auto executor = InlineExecutor{};
    auto const started = AsyncTestState<std::int32_t>::create(0);
    auto release = AsyncBarrier{};
    auto result = std::future<std::exception_ptr>{};
    auto runtime = Runtime{executor, 2};
    // Release blocked workers before Runtime joins, including assertion unwinding.
    auto const cleanup = gsl_lite::finally([&release] { release.release(); });

    auto tasks = std::vector<Task<>>{};
    tasks.push_back(rendezvousTaskAsync(started, &release));
    tasks.push_back(rendezvousTaskAsync(started, &release));

    auto future = runtime.spawn(awaitAllTaskAsync(&runtime, std::move(tasks)));
    REQUIRE(started.tryWaitUntil(2));
    release.release();
    result = readFutureException(std::move(future));
    REQUIRE(result.wait_for(kFutureTimeout) == std::future_status::ready);
    CHECK_FALSE(result.get());
  }

  TEST_CASE("whenAll - awaiting coroutine holds no pool thread", "[concurrency]")
  {
    // With a single-thread pool the coordinator must release its thread while
    // suspended in whenAllAsync; a blocking wait would deadlock here instead of
    // letting the tasks run sequentially. Even joining that worker would hang.
    auto const deadline = ScopedTestDeadline{};
    auto executor = InlineExecutor{};
    auto counter = std::atomic<std::int32_t>{0};
    auto runtime = Runtime{executor, 1};

    auto tasks = std::vector<Task<>>{};
    tasks.push_back(incrementTaskAsync(&counter));
    tasks.push_back(incrementTaskAsync(&counter));

    runtime.spawn(awaitAllTaskAsync(&runtime, std::move(tasks))).get();

    CHECK(counter.load() == 2);
  }
} // namespace ao::rt::test
