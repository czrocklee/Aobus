// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "test/runtime/AsyncTestSupport.h"
#include "test/runtime/ExecutorTestSupport.h"
#include <ao/async/ChunkRunner.h>
#include <ao/async/LoopExecutor.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/async/TaskFuture.h>
#include <ao/compat/MoveOnlyFunction.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <gsl-lite/gsl-lite.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <future>
#include <limits>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace ao::rt::test
{
  using namespace ao::async;

  namespace
  {
    struct RuntimeHopThreads final
    {
      std::thread::id spawned;
      std::thread::id firstCallback;
      std::thread::id worker;
      std::thread::id finalCallback;
    };

    Task<RuntimeHopThreads> pingPongTaskAsync(Runtime* runtime)
    {
      auto threads = RuntimeHopThreads{};
      threads.spawned = std::this_thread::get_id();
      co_await runtime->resumeOnCallbackExecutorAsync();
      threads.firstCallback = std::this_thread::get_id();

      // Start this hop on the callback owner, not already in the worker pool.
      co_await runtime->resumeOnWorkerAsync();
      threads.worker = std::this_thread::get_id();
      co_await runtime->resumeOnCallbackExecutorAsync();
      threads.finalCallback = std::this_thread::get_id();
      co_return threads;
    }

    Task<void> callbackAfterRuntimeShutdownAsync(Runtime* runtime,
                                                 AsyncTestState<bool> resumed,
                                                 [[maybe_unused]] std::shared_ptr<void> lifetimePtr)
    {
      co_await runtime->resumeOnCallbackExecutorAsync();
      resumed.set(true);
    }

    Task<std::int32_t> callbackResultAsync(Runtime* runtime, AsyncTestState<bool> ranOnOwner)
    {
      co_await runtime->resumeOnCallbackExecutorAsync();
      ranOnOwner.set(runtime->callbackExecutor().isCurrent());
      co_return 42;
    }

    Task<void> failingTaskAsync(Runtime* runtime)
    {
      co_await runtime->resumeOnWorkerAsync();
      throw std::runtime_error{"Test failure"};
    }

    class NonDefaultTaskResult final
    {
    public:
      explicit NonDefaultTaskResult(std::int32_t value)
        : _value{value}
      {
      }

      NonDefaultTaskResult(NonDefaultTaskResult const&) = delete;
      NonDefaultTaskResult& operator=(NonDefaultTaskResult const&) = delete;
      NonDefaultTaskResult(NonDefaultTaskResult&&) noexcept = default;
      NonDefaultTaskResult& operator=(NonDefaultTaskResult&&) = delete;
      ~NonDefaultTaskResult() = default;

      std::int32_t value() const noexcept { return _value; }

    private:
      std::int32_t _value;
    };

    class ThrowingDefaultTaskResult final
    {
    public:
      ThrowingDefaultTaskResult() { throw std::runtime_error{"Transport attempted default construction"}; }

      explicit ThrowingDefaultTaskResult(std::int32_t value) noexcept
        : _value{value}
      {
      }

      std::int32_t value() const noexcept { return _value; }

    private:
      std::int32_t _value = 0;
    };

    constexpr auto kFutureTimeout = std::chrono::seconds{5};

    template<typename T>
    Task<T> markSpawnStartedAsync(AsyncTestState<bool> started)
    {
      started.set(true);

      if constexpr (std::is_void_v<T>)
      {
        co_return;
      }
      else
      {
        co_return T{42};
      }
    }

    Task<NonDefaultTaskResult> suspendedResultAsync(Runtime* runtime,
                                                    AsyncTestState<bool> resumed,
                                                    std::shared_ptr<void> lifetimePtr)
    {
      co_await callbackAfterRuntimeShutdownAsync(runtime, resumed, std::move(lifetimePtr));
      co_return NonDefaultTaskResult{42};
    }

    Task<void> holdWorkerAsync(AsyncTestState<bool> started, AsyncTestState<bool> release, AsyncTestState<bool> exited)
    {
      started.set(true);
      // An additional guard in case requestStop incorrectly waits for this worker.
      std::ignore = release.tryWaitUntil(true, std::chrono::seconds{30});
      exited.set(true);
      co_return;
    }

    struct SpawnTestFailure final : std::exception
    {};

    Task<void> failImmediatelyAsync()
    {
      throw SpawnTestFailure{};
      co_return;
    }

    Task<void> reachWorkerFenceAsync(Runtime* runtime, AsyncTestState<bool> reached)
    {
      co_await runtime->resumeOnWorkerAsync();
      reached.set(true);
    }

    Task<NonDefaultTaskResult> nonDefaultResultTaskAsync(Runtime* runtime)
    {
      co_await runtime->resumeOnWorkerAsync();
      co_return NonDefaultTaskResult{42};
    }

    [[noreturn]] NonDefaultTaskResult throwNonDefaultResultFailure()
    {
      throw std::runtime_error{"Non-default result failure"};
    }

    Task<NonDefaultTaskResult> failingNonDefaultResultTaskAsync(Runtime* runtime)
    {
      co_await runtime->resumeOnWorkerAsync();
      co_return throwNonDefaultResultFailure();
    }

    Task<ThrowingDefaultTaskResult> throwingDefaultResultTaskAsync(Runtime* runtime, bool fail)
    {
      co_await runtime->resumeOnWorkerAsync();

      if (fail)
      {
        throw std::runtime_error{"Original task failure"};
      }

      co_return ThrowingDefaultTaskResult{84};
    }

    Task<void> sleepAndRecordAsync(Runtime* runtime,
                                   std::chrono::milliseconds const delay,
                                   AsyncTestState<std::uint32_t> callbackCount,
                                   AsyncTestState<bool> ranOnWorker,
                                   std::stop_token const stopToken)
    {
      auto const initialWorker = std::this_thread::get_id();
      co_await runtime->sleepForAsync(delay, stopToken);
      // Both callers use one worker; not being the callback owner alone is insufficient.
      ranOnWorker.set(std::this_thread::get_id() == initialWorker && !runtime->callbackExecutor().isCurrent());
      callbackCount.increment();
    }

    class TaskExitRecorder final
    {
    public:
      explicit TaskExitRecorder(AsyncTestState<std::uint32_t> exitCount)
        : _exitCount{std::move(exitCount)}
      {
      }

      ~TaskExitRecorder() { _exitCount.increment(); }

      TaskExitRecorder(TaskExitRecorder const&) = delete;
      TaskExitRecorder& operator=(TaskExitRecorder const&) = delete;
      TaskExitRecorder(TaskExitRecorder&&) = delete;
      TaskExitRecorder& operator=(TaskExitRecorder&&) = delete;

    private:
      AsyncTestState<std::uint32_t> _exitCount;
    };

    Task<void> recordSleepExitAsync(Runtime* runtime,
                                    AsyncTestState<bool> resumed,
                                    AsyncTestState<std::uint32_t> exitCount,
                                    std::stop_token stopToken = {})
    {
      auto const exitRecorder = TaskExitRecorder{exitCount};
      co_await runtime->sleepForAsync(std::chrono::hours{1}, stopToken);
      resumed.set(true);
    }

    Task<void> timedCancellationRaceAsync(Runtime* runtime,
                                          AsyncTestState<std::uint32_t> startedCount,
                                          AsyncTestState<std::uint32_t> exitCount,
                                          std::stop_token const stopToken)
    {
      auto const exitRecorder = TaskExitRecorder{exitCount};
      startedCount.increment();
      co_await runtime->sleepForAsync(std::chrono::milliseconds{1}, stopToken);
    }

    template<typename MakeResult>
    concept MapsChunks = requires(ChunkRunner const& runner, MakeResult const& makeResult) {
      runner.mapChunks(std::size_t{1}, makeResult);
    };

    struct MakeValues final
    {
      std::vector<int> operator()(std::size_t /*chunk*/) const { return {}; }
    };

    struct MakeConstValues final
    {
      // NOLINTNEXTLINE(readability-const-return-type): mapChunks must reject this shape.
      std::vector<int> const operator()(std::size_t /*chunk*/) const { return {}; }
    };

    struct BorrowValues final
    {
      std::vector<int> values;

      std::vector<int> const& operator()(std::size_t /*chunk*/) const { return values; }
    };

    // A const result could only be copied into the returned vector, and a
    // borrowed one cannot be stored, so mapChunks accepts neither.
    static_assert(MapsChunks<MakeValues>);
    static_assert(!MapsChunks<MakeConstValues>);
    static_assert(!MapsChunks<BorrowValues>);
  } // namespace

  TEST_CASE("AsyncRuntime - ready task eagerly owns and returns its value")
  {
    auto executor = InlineExecutor{};
    auto runtime = Runtime{executor, 1};
    auto valuePtr = std::make_unique<std::int32_t>(42);
    auto future = runtime.spawn(makeReadyTaskAsync(std::move(valuePtr)));
    CHECK_FALSE(valuePtr);
    CHECK(*future.get() == 42);
  }

  TEST_CASE("AsyncRuntime - runChunks handles empty and single-chunk inputs", "[concurrency]")
  {
    auto executor = InlineExecutor{};
    auto runtime = Runtime{executor, 2};
    auto const runner = runtime.chunkRunner();

    runner.runChunks({});

    bool ranOnCaller = false;
    auto const callerThread = std::this_thread::get_id();
    auto single = std::vector<compat::MoveOnlyFunction<void()>>{};
    single.emplace_back([&ranOnCaller, callerThread] { ranOnCaller = std::this_thread::get_id() == callerThread; });

    runner.runChunks(std::move(single));
    CHECK(ranOnCaller);
  }

  TEST_CASE("AsyncRuntime - runChunks orders a helper chunk's accesses before the caller's join", "[concurrency]")
  {
    // Chunk 0 holds its claimant until another thread has started chunk 1, so
    // two threads always share the work and the caller often joins while the
    // helper is still finishing chunk 1. Both chunks read their own heap
    // capture and write their own result, so whichever chunk the helper claims
    // performs a cross-thread write that the caller reads after the join; the
    // chunk-0 gate keeps the helper from being starved out of the round. The
    // varying tail delay sweeps the helper's completion across the caller's
    // join.
    auto executor = InlineExecutor{};
    auto runtime = Runtime{executor, 1};
    auto const runner = runtime.chunkRunner();
    constexpr std::int32_t kRounds = 1'000;
    constexpr std::int32_t kDelaySteps = 8;
    constexpr auto kHangTimeout = std::chrono::seconds{30};

    for (std::int32_t round = 0; round < kRounds; ++round)
    {
      auto chunkOneStarted = std::atomic<bool>{false};
      auto timedOut = std::atomic<bool>{false};
      std::int32_t result0 = 0;
      std::int32_t result1 = 0;
      auto payload0 = std::vector<std::int32_t>(16, round);
      auto payload1 = std::vector<std::int32_t>(16, round + 1);
      auto chunks = std::vector<compat::MoveOnlyFunction<void()>>{};
      chunks.emplace_back(
        [&chunkOneStarted, &timedOut, &result0, payload = std::move(payload0), kHangTimeout]
        {
          auto const deadline = std::chrono::steady_clock::now() + kHangTimeout;

          while (!chunkOneStarted.load(std::memory_order_acquire))
          {
            if (std::chrono::steady_clock::now() >= deadline)
            {
              timedOut.store(true, std::memory_order_relaxed);
              break;
            }

            std::this_thread::yield();
          }

          result0 = payload.front() + payload.back();
        });
      chunks.emplace_back(
        [&chunkOneStarted, &result1, payload = std::move(payload1), delay = round % kDelaySteps]
        {
          chunkOneStarted.store(true, std::memory_order_release);

          for (std::int32_t step = 0; step < delay; ++step)
          {
            std::this_thread::yield();
          }

          result1 = payload.front() + payload.back();
        });

      runner.runChunks(std::move(chunks));
      REQUIRE_FALSE(timedOut.load(std::memory_order_relaxed));
      REQUIRE(result0 == round * 2);
      REQUIRE(result1 == (round + 1) * 2);
    }
  }

  TEST_CASE("AsyncRuntime - default serial ChunkRunner runs chunks in order and preserves first exception")
  {
    auto const runner = ChunkRunner{};
    CHECK_FALSE(runner.isParallel());
    CHECK(runner.planChunks(10'000, 1).count == 1);
    CHECK(runner.planChunks(10'000, 1).size == 10'000);

    auto order = std::vector<std::int32_t>{};
    auto chunks = std::vector<compat::MoveOnlyFunction<void()>>{};

    for (std::int32_t index = 0; index < 4; ++index)
    {
      chunks.emplace_back(
        [&order, index]
        {
          order.push_back(index);

          if (index == 1)
          {
            throw std::runtime_error{"serial chunk 1 failed"};
          }

          if (index == 3)
          {
            throw std::runtime_error{"serial chunk 3 failed"};
          }
        });
    }

    bool threw = false;

    try
    {
      runner.runChunks(std::move(chunks));
    }
    catch (std::runtime_error const& error)
    {
      threw = true;
      CHECK(std::string_view{error.what()} == "serial chunk 1 failed");
    }

    CHECK(threw);
    CHECK(order == std::vector<std::int32_t>{0, 1, 2, 3});
  }

  TEST_CASE("AsyncRuntime - runChunks rethrows the lowest chunk index exception after all chunks finish",
            "[concurrency]")
  {
    struct UnwindSignal final
    {
      std::atomic<bool>& flag;

      explicit UnwindSignal(std::atomic<bool>& flagRef) noexcept
        : flag{flagRef}
      {
      }
      UnwindSignal(UnwindSignal const&) = delete;
      UnwindSignal& operator=(UnwindSignal const&) = delete;
      UnwindSignal(UnwindSignal&&) = delete;
      UnwindSignal& operator=(UnwindSignal&&) = delete;
      ~UnwindSignal() { flag.store(true, std::memory_order_release); }
    };

    auto executor = InlineExecutor{};
    auto runtime = Runtime{executor, 4};
    auto counter = std::atomic<std::int32_t>{0};
    auto chunkThreeUnwound = std::atomic<bool>{false};
    auto timedOut = std::atomic<bool>{false};
    auto chunks = std::vector<compat::MoveOnlyFunction<void()>>{};
    constexpr auto kHangTimeout = std::chrono::seconds{30};

    // Chunk 1 waits until chunk 3 is already unwinding from its throw, so
    // chunk order — not completion order — must decide the rethrown exception,
    // and every other chunk must still run before runChunks returns.
    for (std::int32_t index = 0; index < 4; ++index)
    {
      chunks.emplace_back(
        [&counter, &chunkThreeUnwound, &timedOut, index, kHangTimeout]
        {
          counter.fetch_add(1, std::memory_order_relaxed);

          if (index == 3)
          {
            auto const signal = UnwindSignal{chunkThreeUnwound};
            throw std::runtime_error{"chunk 3 failed"};
          }

          if (index == 1)
          {
            auto const deadline = std::chrono::steady_clock::now() + kHangTimeout;

            while (!chunkThreeUnwound.load(std::memory_order_acquire))
            {
              if (std::chrono::steady_clock::now() >= deadline)
              {
                timedOut.store(true, std::memory_order_relaxed);
                break;
              }

              std::this_thread::yield();
            }

            throw std::runtime_error{"chunk 1 failed"};
          }
        });
    }

    bool threw = false;

    try
    {
      runtime.chunkRunner().runChunks(std::move(chunks));
    }
    catch (std::runtime_error const& error)
    {
      threw = true;
      CHECK(std::string_view{error.what()} == "chunk 1 failed");
    }

    CHECK_FALSE(timedOut.load(std::memory_order_relaxed));
    CHECK(threw);
    CHECK(counter.load() == 4);
  }

  TEST_CASE("AsyncRuntime - runChunks after requestStop still runs every chunk on the caller", "[concurrency]")
  {
    auto executor = InlineExecutor{};
    auto runtime = Runtime{executor, 2};
    runtime.requestStop();
    runtime.join();

    // The pool is stopped and would never run a posted helper, so the caller
    // must run every chunk inline instead of hanging on the latch.
    auto counter = std::atomic<std::int32_t>{0};
    auto chunks = std::vector<compat::MoveOnlyFunction<void()>>{};

    for (std::int32_t index = 0; index < 8; ++index)
    {
      chunks.emplace_back([&counter] { counter.fetch_add(1, std::memory_order_relaxed); });
    }

    runtime.chunkRunner().runChunks(std::move(chunks));
    CHECK(counter.load() == 8);
  }

  TEST_CASE("AsyncRuntime - runChunks destroys every chunk on the caller before returning", "[concurrency]")
  {
    // Moved-from probes are disarmed, so only the final chunk object counts.
    struct DestructionProbe final
    {
      std::atomic<std::int32_t>* destroyed = nullptr;
      std::atomic<bool>* destroyedOffCaller = nullptr;
      std::thread::id caller{};

      DestructionProbe(std::atomic<std::int32_t>& destroyedRef, std::atomic<bool>& offCallerRef)
        : destroyed{&destroyedRef}, destroyedOffCaller{&offCallerRef}, caller{std::this_thread::get_id()}
      {
      }

      DestructionProbe(DestructionProbe&& other) noexcept
        : destroyed{std::exchange(other.destroyed, nullptr)}
        , destroyedOffCaller{std::exchange(other.destroyedOffCaller, nullptr)}
        , caller{other.caller}
      {
      }

      DestructionProbe(DestructionProbe const&) = delete;
      DestructionProbe& operator=(DestructionProbe const&) = delete;
      DestructionProbe& operator=(DestructionProbe&&) = delete;

      ~DestructionProbe()
      {
        if (destroyed == nullptr)
        {
          return;
        }

        if (std::this_thread::get_id() != caller)
        {
          destroyedOffCaller->store(true);
        }

        destroyed->fetch_add(1);
      }
    };

    auto executor = InlineExecutor{};
    auto runtime = Runtime{executor, 4};
    auto destroyed = std::atomic<std::int32_t>{0};
    auto destroyedOffCaller = std::atomic<bool>{false};
    auto ran = std::atomic<std::int32_t>{0};
    auto chunks = std::vector<compat::MoveOnlyFunction<void()>>{};

    for (std::int32_t index = 0; index < 16; ++index)
    {
      chunks.emplace_back([probe = DestructionProbe{destroyed, destroyedOffCaller}, &ran]
                          { ran.fetch_add(1, std::memory_order_relaxed); });
    }

    runtime.chunkRunner().runChunks(std::move(chunks));
    CHECK(ran.load() == 16);
    CHECK(destroyed.load() == 16);
    CHECK_FALSE(destroyedOffCaller.load());
  }

  TEST_CASE("AsyncRuntime - mapChunks returns each chunk's result in chunk order", "[concurrency]")
  {
    auto executor = InlineExecutor{};
    auto runtime = Runtime{executor, 3};
    constexpr std::size_t kChunkCount = 16;
    auto const squares = [](std::size_t const chunk) { return std::vector<std::size_t>{chunk, chunk * chunk}; };
    // std::vector<bool> packs elements into shared words; concurrent chunks
    // must still store their bool results without touching each other's.
    auto const isEven = [](std::size_t const chunk) { return chunk % 2 == 0; };

    for (auto const& runner : {ChunkRunner{}, runtime.chunkRunner()})
    {
      CHECK(runner.mapChunks(0, squares).empty());
      auto const results = runner.mapChunks(kChunkCount, squares);
      auto const parities = runner.mapChunks(kChunkCount, isEven);
      REQUIRE(results.size() == kChunkCount);
      REQUIRE(parities.size() == kChunkCount);

      for (std::size_t chunk = 0; chunk < kChunkCount; ++chunk)
      {
        CHECK(results[chunk] == squares(chunk));
        CHECK(parities[chunk] == isEven(chunk));
      }
    }
  }

  TEST_CASE("AsyncRuntime - mapChunks rethrows a failed chunk instead of returning results", "[concurrency]")
  {
    auto executor = InlineExecutor{};
    auto runtime = Runtime{executor, 3};
    auto const failSecond = [](std::size_t const chunk)
    {
      if (chunk == 1)
      {
        throw std::runtime_error{"chunk 1 failed"};
      }

      return chunk;
    };

    for (auto const& runner : {ChunkRunner{}, runtime.chunkRunner()})
    {
      CHECK_THROWS_WITH(runner.mapChunks(4, failSecond), "chunk 1 failed");
    }
  }

  TEST_CASE("AsyncRuntime - planChunks bounds chunks by size and by the threads that run them")
  {
    auto executor = InlineExecutor{};
    auto runtime = Runtime{executor, 3};
    auto const runner = runtime.chunkRunnerWithThreadBudget(4);
    CHECK(runner.isParallel());

    SECTION("work shorter than two chunks stays whole")
    {
      CHECK(runner.planChunks(0, 100).count == 1);
      CHECK(runner.planChunks(0, 100).size == 0);
      CHECK(runner.planChunks(199, 100).count == 1);
      CHECK(runner.planChunks(199, 100).size == 199);
    }

    SECTION("every chunk except the last honors the minimum and no plan exceeds the pool plus the caller")
    {
      for (std::size_t const items : {std::size_t{200}, std::size_t{350}, std::size_t{1'000}, std::size_t{100'000}})
      {
        auto const plan = runner.planChunks(items, 100);
        CHECK(plan.count >= 2);
        CHECK(plan.count <= 4);
        // Only the last chunk may fall below the minimum; every other chunk
        // holds exactly size items.
        CHECK(plan.size >= 100);
        CHECK(plan.count * 100 <= items);
        CHECK(plan.size * plan.count >= items);
        CHECK(plan.size * (plan.count - 1) < items);
      }
    }

    SECTION("thread budgets clamp into the pool plus the caller")
    {
      auto const zeroBudget = runtime.chunkRunnerWithThreadBudget(0);
      CHECK(zeroBudget.planChunks(10'000, 1).count == 1);

      auto const hugeBudget = runtime.chunkRunnerWithThreadBudget(1'000'000);
      CHECK(hugeBudget.planChunks(10'000, 1).count == 4);
    }

    SECTION("the runner applies its thread budget to the split")
    {
      auto const plan = runner.planChunks(5, 1);
      CHECK(plan.count == 3);
      CHECK(plan.size == 2);
    }
  }

  TEST_CASE("AsyncRuntime - planChunkSplit never leaves trailing empty or out-of-bounds chunks")
  {
    constexpr auto kUnbounded = std::numeric_limits<std::size_t>::max();

    // High thread budgets with small remainders must never round the chunk size
    // up so far that trailing chunks start at or past itemCount: e.g. (5, 1) on
    // 4 threads, (130, 4) on 32 threads, and (24'577, 128) on 192 threads.
    struct Case final
    {
      std::size_t items;
      std::size_t minChunk;
      std::size_t threads;
    };

    for (auto const [items, minChunk, threads] : {Case{.items = 5, .minChunk = 1, .threads = 4},
                                                  Case{.items = 130, .minChunk = 4, .threads = 32},
                                                  Case{.items = 24'577, .minChunk = 128, .threads = 192},
                                                  Case{.items = 16'641, .minChunk = 128, .threads = 130}})
    {
      auto const plan = planChunkSplit(items, minChunk, threads, kUnbounded);
      CHECK(plan.count >= 2);
      CHECK(plan.count <= threads);
      CHECK(plan.size * plan.count >= items);
      CHECK(plan.size * (plan.count - 1) < items);
    }

    auto const plan5 = planChunkSplit(5, 1, 4, kUnbounded);
    CHECK(plan5.count == 3);
    CHECK(plan5.size == 2);

    auto const planMax = planChunkSplit(kUnbounded, 2048, 4, 4);
    CHECK(planMax.count == 4);
    CHECK(planMax.size >= kUnbounded / 4);
    CHECK(planMax.size <= (kUnbounded / 4) + 1);

    // A call site capped at 8 chunks saturates the cap once its items exceed
    // 8 * minChunkItems; pin the split arithmetic just past that boundary.
    auto const saturated = planChunkSplit(16'385, 2048, 16, 8);
    CHECK(saturated.count == 8);
    CHECK(saturated.size == 2049);

    CHECK(planChunkSplit(0, 128, 4, kUnbounded).count == 1);
    CHECK(planChunkSplit(0, 128, 4, kUnbounded).size == 0);
  }

  TEST_CASE("AsyncRuntime - spawn switches to worker and returns through callback executor", "[concurrency]")
  {
    auto executor = LoopExecutor{};
    auto runtime = Runtime{executor, 1};
    auto const ownerThread = std::this_thread::get_id();

    auto const threads = runLoopTask(runtime, executor, pingPongTaskAsync(&runtime));

    CHECK(threads.spawned != ownerThread);
    CHECK(threads.firstCallback == ownerThread);
    CHECK(threads.worker != ownerThread);
    CHECK(threads.finalCallback == ownerThread);

    runtime.requestStop();
    runtime.join();
  }

  TEST_CASE("AsyncRuntime - teardown discards queued callback and destroys its suspended frame", "[concurrency]")
  {
    auto executor = QueuedExecutor{};
    auto const resumed = AsyncTestState<bool>::create(false);
    auto lifetimePtr = std::make_shared<std::uint8_t>(0);
    auto const weakLifetimePtr = std::weak_ptr<void>{lifetimePtr};
    auto const completedPtr = std::make_shared<std::atomic_bool>(false);

    {
      auto runtimePtr = std::make_unique<Runtime>(executor, 1);
      runtimePtr->spawnLogged(
        flagCompletionAsync(completedPtr, callbackAfterRuntimeShutdownAsync(runtimePtr.get(), resumed, lifetimePtr)));
      lifetimePtr.reset();
      executor.checkQueued();
      CHECK_FALSE(weakLifetimePtr.expired());
      CHECK_FALSE(completedPtr->load());
    }

    CHECK_FALSE(weakLifetimePtr.expired());
    CHECK_FALSE(completedPtr->load());
    executor.drain();
    CHECK_FALSE(resumed.load());
    CHECK(completedPtr->load());
    CHECK(weakLifetimePtr.expired());
  }

  TEST_CASE("AsyncRuntime - terminal stop closes queued callback admission before destruction", "[concurrency]")
  {
    auto executor = QueuedExecutor{};
    auto const resumed = AsyncTestState<bool>::create(false);
    auto lifetimePtr = std::make_shared<std::uint8_t>(0);
    auto const weakLifetimePtr = std::weak_ptr<void>{lifetimePtr};
    auto runtimePtr = std::make_unique<Runtime>(executor, 1);

    runtimePtr->spawnLogged(callbackAfterRuntimeShutdownAsync(runtimePtr.get(), resumed, lifetimePtr));
    lifetimePtr.reset();
    executor.checkQueued();

    runtimePtr->requestStop();
    runtimePtr->join();
    executor.drain();

    CHECK_FALSE(resumed.load());
    runtimePtr.reset();
    CHECK(weakLifetimePtr.expired());
  }

  TEST_CASE("AsyncRuntime - pool destruction unwinds a timer-suspended frame after stop and join", "[concurrency]")
  {
    auto executor = QueuedExecutor{};
    auto const resumed = AsyncTestState<bool>::create(false);
    auto const exitCount = AsyncTestState<std::uint32_t>::create(0);
    auto const reached = AsyncTestState<bool>::create(false);

    {
      auto runtime = Runtime{executor, 1};
      runtime.spawnLogged(recordSleepExitAsync(&runtime, resumed, exitCount));
      // A later turn on the sole worker fences registration of the default timer.
      runtime.spawnLogged(reachWorkerFenceAsync(&runtime, reached));
      REQUIRE(reached.tryWaitUntil(true));
      CHECK_FALSE(resumed.load());
      CHECK(exitCount.load() == 0);

      runtime.requestStop();
      runtime.join();
      CHECK_FALSE(resumed.load());
      CHECK(exitCount.load() == 0);
    }

    // Unlike a callback-executor hop, this frame needs no external drain.
    CHECK_FALSE(resumed.load());
    CHECK(exitCount.load() == 1);
  }

  TEST_CASE("AsyncRuntime - explicit stop cancels unresolved spawn futures before teardown", "[concurrency]")
  {
    // On failure, release the worker and destroy both the Runtime and queued
    // callbacks before the asynchronous readers are joined.
    auto suspendedResult = std::future<std::exception_ptr>{};
    auto runningResult = std::future<std::exception_ptr>{};
    auto queuedResult = std::future<std::exception_ptr>{};
    auto executor = QueuedExecutor{};
    auto const resumed = AsyncTestState<bool>::create(false);
    auto const queuedStarted = AsyncTestState<bool>::create(false);
    auto const workerStarted = AsyncTestState<bool>::create(false);
    auto releaseWorker = AsyncTestState<bool>::create(false);
    auto const workerExited = AsyncTestState<bool>::create(false);
    auto lifetimePtr = std::make_shared<std::uint8_t>(0);
    auto const weakLifetimePtr = std::weak_ptr<void>{lifetimePtr};
    auto runtime = Runtime{executor, 1};
    auto const cleanup = gsl_lite::finally([&releaseWorker] { releaseWorker.set(true); });

    auto suspended = runtime.spawn(suspendedResultAsync(&runtime, resumed, std::move(lifetimePtr)));
    executor.checkQueued();
    auto running = runtime.spawn(holdWorkerAsync(workerStarted, releaseWorker, workerExited));
    REQUIRE(workerStarted.tryWaitUntil(true));
    auto queued = runtime.spawn(markSpawnStartedAsync<void>(queuedStarted));

    runtime.requestStop();
    suspendedResult = readFutureException(std::move(suspended));
    runningResult = readFutureException(std::move(running));
    queuedResult = readFutureException(std::move(queued));

    REQUIRE(suspendedResult.wait_for(kFutureTimeout) == std::future_status::ready);
    REQUIRE(runningResult.wait_for(kFutureTimeout) == std::future_status::ready);
    REQUIRE(queuedResult.wait_for(kFutureTimeout) == std::future_status::ready);
    CHECK(isOperationCancelled(suspendedResult.get()));
    CHECK(isOperationCancelled(runningResult.get()));
    CHECK(isOperationCancelled(queuedResult.get()));
    CHECK_FALSE(weakLifetimePtr.expired());
    CHECK_FALSE(workerExited.load());
    CHECK_FALSE(resumed.load());
    CHECK_FALSE(queuedStarted.load());

    releaseWorker.set(true);
    runtime.join();
    executor.drain();
    CHECK(workerExited.load());
    CHECK_FALSE(resumed.load());
    CHECK_FALSE(queuedStarted.load());
  }

  TEST_CASE("AsyncRuntime - callback completion readies spawn value while worker is blocked", "[concurrency]")
  {
    // Release the worker and destroy the producer before joining a blocked reader.
    auto result = std::future<std::int32_t>{};
    auto executor = QueuedExecutor{};
    auto const ranOnOwner = AsyncTestState<bool>::create(false);
    auto const workerStarted = AsyncTestState<bool>::create(false);
    auto releaseWorker = AsyncTestState<bool>::create(false);
    auto const workerExited = AsyncTestState<bool>::create(false);
    auto runtime = Runtime{executor, 1};
    auto const cleanup = gsl_lite::finally([&releaseWorker] { releaseWorker.set(true); });

    auto value = runtime.spawn(callbackResultAsync(&runtime, ranOnOwner));
    REQUIRE(executor.tryWaitUntilQueued());
    runtime.spawnLogged(holdWorkerAsync(workerStarted, releaseWorker, workerExited));
    REQUIRE(workerStarted.tryWaitUntil(true));

    executor.drain();
    CHECK(ranOnOwner.load());
    result = std::async(std::launch::async, [value = std::move(value)] mutable { return value.get(); });
    REQUIRE(result.wait_for(kFutureTimeout) == std::future_status::ready);
    CHECK(result.get() == 42);
    CHECK_FALSE(workerExited.load());

    releaseWorker.set(true);
    runtime.join();
    CHECK(workerExited.load());
  }

  TEST_CASE("AsyncRuntime - explicit stop preserves a settled spawn value and error", "[concurrency]")
  {
    auto valueResult = std::future<NonDefaultTaskResult>{};
    auto errorResult = std::future<std::exception_ptr>{};
    auto executor = QueuedExecutor{};
    auto const reached = AsyncTestState<bool>::create(false);
    auto runtime = Runtime{executor, 1};

    auto value = runtime.spawn(makeReadyTaskAsync(NonDefaultTaskResult{42}));
    auto error = runtime.spawn(failImmediatelyAsync());
    // The preceding tasks do not suspend. Give their completion handlers a
    // worker turn before stopping, but leave both results unread.
    runtime.spawnLogged(reachWorkerFenceAsync(&runtime, reached));
    REQUIRE(reached.tryWaitUntil(true));

    runtime.requestStop();
    valueResult = std::async(std::launch::async, [value = std::move(value)] mutable { return value.get(); });
    errorResult = readFutureException(std::move(error));

    REQUIRE(valueResult.wait_for(kFutureTimeout) == std::future_status::ready);
    CHECK(valueResult.get().value() == 42);
    REQUIRE(errorResult.wait_for(kFutureTimeout) == std::future_status::ready);
    auto const failure = errorResult.get();
    REQUIRE(failure);
    CHECK_THROWS_AS(std::rethrow_exception(failure), SpawnTestFailure);
  }

  TEST_CASE("AsyncRuntime - spawn rejects submissions after terminal shutdown", "[concurrency]")
  {
    auto voidResult = std::future<std::exception_ptr>{};
    auto valueResult = std::future<std::exception_ptr>{};
    auto executor = QueuedExecutor{};
    auto const voidStarted = AsyncTestState<bool>::create(false);
    auto const valueStarted = AsyncTestState<bool>::create(false);
    auto runtime = Runtime{executor, 1};

    SECTION("After an explicit stop")
    {
      runtime.requestStop();
    }

    SECTION("After a successful natural join")
    {
      auto const started = AsyncTestState<bool>::create(false);
      runtime.spawnLogged(markSpawnStartedAsync<void>(started));
      runtime.join();
      REQUIRE(started.load());
    }

    voidResult = readFutureException(runtime.spawn(markSpawnStartedAsync<void>(voidStarted)));
    valueResult = readFutureException(runtime.spawn(markSpawnStartedAsync<NonDefaultTaskResult>(valueStarted)));

    REQUIRE(voidResult.wait_for(kFutureTimeout) == std::future_status::ready);
    REQUIRE(valueResult.wait_for(kFutureTimeout) == std::future_status::ready);
    CHECK(isOperationCancelled(voidResult.get()));
    CHECK(isOperationCancelled(valueResult.get()));
    runtime.join();
    CHECK_FALSE(voidStarted.load());
    CHECK_FALSE(valueStarted.load());
  }

  TEST_CASE("AsyncRuntime - future task failure remains caller-owned")
  {
    auto executor = InlineExecutor{};
    auto runtime = Runtime{executor, 1};

    auto future = runtime.spawn(failingTaskAsync(&runtime));
    REQUIRE_THROWS_AS(future.get(), std::runtime_error);

    runtime.requestStop();
    runtime.join();
  }

  TEST_CASE("AsyncRuntime - spawn transports non-default-constructible and non-assignable results")
  {
    STATIC_REQUIRE_FALSE(std::is_default_constructible_v<NonDefaultTaskResult>);
    STATIC_REQUIRE_FALSE(std::is_move_assignable_v<NonDefaultTaskResult>);

    auto executor = InlineExecutor{};
    auto runtime = Runtime{executor, 1};

    CHECK(runtime.spawn(nonDefaultResultTaskAsync(&runtime)).get().value() == 42);
    CHECK_THROWS_AS(runtime.spawn(failingNonDefaultResultTaskAsync(&runtime)).get(), std::runtime_error);
    CHECK(runtime.spawn(throwingDefaultResultTaskAsync(&runtime, false)).get().value() == 84);

    auto originalFailureFuture = runtime.spawn(throwingDefaultResultTaskAsync(&runtime, true));
    auto const originalFailure = captureTaskFutureException(originalFailureFuture);
    REQUIRE(originalFailure);

    try
    {
      std::rethrow_exception(originalFailure);
    }
    catch (std::runtime_error const& error)
    {
      CHECK(std::string_view{error.what()} == "Original task failure");
    }

    runtime.requestStop();
    runtime.join();
  }

  TEST_CASE("AsyncRuntime - sleep resumes its coroutine on the worker executor", "[concurrency]")
  {
    auto executor = QueuedExecutor{};
    auto runtime = Runtime{executor, 1};
    auto const callbackCount = AsyncTestState<std::uint32_t>::create(0);
    auto const ranOnWorker = AsyncTestState<bool>::create(false);

    auto const task = runtime.spawnCancellable(
      [&runtime, callbackCount, ranOnWorker](std::stop_token const stopToken)
      { return sleepAndRecordAsync(&runtime, std::chrono::milliseconds{1}, callbackCount, ranOnWorker, stopToken); });

    REQUIRE(callbackCount.tryWaitUntil(1));
    CHECK(ranOnWorker.load());
    CHECK(executor.queuedCount() == 0);
  }

  TEST_CASE("AsyncRuntime - injected expiry and cancellation settle the sleep exactly once", "[concurrency]")
  {
    auto result = std::future<std::exception_ptr>{};
    auto executor = ManualExecutor{};
    auto sleeper = ControlledSleeper{};
    auto runtime = Runtime{executor, 1, &sleeper};
    auto const callbackCount = AsyncTestState<std::uint32_t>::create(0);
    auto const ranOnWorker = AsyncTestState<bool>::create(false);
    auto stopSource = std::stop_source{};

    auto task = runtime.spawn(
      sleepAndRecordAsync(&runtime, std::chrono::seconds{30}, callbackCount, ranOnWorker, stopSource.get_token()));
    REQUIRE(sleeper.tryWaitForCallCount(1));
    result = readFutureException(std::move(task));
    bool expectExpiry = false;

    SECTION("Expiry settles before the stop request")
    {
      REQUIRE(sleeper.tryFire(0));
      expectExpiry = true;
    }

    SECTION("Stop claims the pending sleep")
    {
      auto const cancellingThread = std::this_thread::get_id();
      REQUIRE(stopSource.request_stop());
      REQUIRE(sleeper.tryWaitForCancellation(0));
      auto const cancelledCall = sleeper.call(0);
      CHECK(cancelledCall.startedOn != cancellingThread);
      CHECK(cancelledCall.cancelledOn == cancellingThread);
      CHECK_FALSE(sleeper.tryFire(0));
    }

    SECTION("The sleeper fires but stop precedes the Runtime continuation")
    {
      auto const held = AsyncTestState<bool>::create(false);
      auto release = AsyncTestState<bool>::create(false);
      auto const exited = AsyncTestState<bool>::create(false);
      auto const cleanup = gsl_lite::finally([&release] { release.set(true); });
      runtime.spawnLogged(holdWorkerAsync(held, release, exited));
      REQUIRE(held.tryWaitUntil(true));
      REQUIRE(sleeper.tryFire(0));
      REQUIRE(stopSource.request_stop());
      CHECK_FALSE(sleeper.call(0).cancelled);
      REQUIRE_FALSE(exited.load());
    }

    REQUIRE(result.wait_for(kFutureTimeout) == std::future_status::ready);

    if (expectExpiry)
    {
      REQUIRE(stopSource.request_stop());
      CHECK_FALSE(result.get());
      CHECK(callbackCount.load() == 1);
      CHECK(ranOnWorker.load());
    }
    else
    {
      auto const cancellation = result.get();
      REQUIRE(cancellation);
      CHECK_THROWS_AS(std::rethrow_exception(cancellation), OperationCancelled);
      CHECK(callbackCount.load() == 0);
    }
  }

  TEST_CASE("AsyncRuntime - resetting a handle cancels its suspended sleep before teardown", "[concurrency]")
  {
    auto executor = ManualExecutor{};
    auto sleeper = ControlledSleeper{};
    auto runtime = Runtime{executor, 1, &sleeper};
    auto const resumed = AsyncTestState<bool>::create(false);
    auto const exitCount = AsyncTestState<std::uint32_t>::create(0);
    auto handle = runtime.spawnCancellable([&runtime, resumed, exitCount](std::stop_token token)
                                           { return recordSleepExitAsync(&runtime, resumed, exitCount, token); });
    REQUIRE(sleeper.tryWaitForCallCount(1));
    handle.reset();
    REQUIRE(sleeper.tryWaitForCancellation(0));
    REQUIRE(exitCount.tryWaitUntil(1));
    CHECK_FALSE(resumed.load());
  }

  TEST_CASE("AsyncRuntime - stopping an armed timer settles the task without continuing", "[concurrency]")
  {
    auto result = std::future<std::exception_ptr>{};
    auto executor = ManualExecutor{};
    auto const callbackCount = AsyncTestState<std::uint32_t>::create(0);
    auto const ranOnWorker = AsyncTestState<bool>::create(false);
    auto const reached = AsyncTestState<bool>::create(false);
    auto stopSource = std::stop_source{};
    auto runtime = Runtime{executor, 1};

    auto task = runtime.spawn(
      sleepAndRecordAsync(&runtime, std::chrono::hours{1}, callbackCount, ranOnWorker, stopSource.get_token()));
    // The later worker turn runs after the timer's asynchronous wait is registered.
    runtime.spawnLogged(reachWorkerFenceAsync(&runtime, reached));
    REQUIRE(reached.tryWaitUntil(true));
    REQUIRE(stopSource.request_stop());

    result = readFutureException(std::move(task));
    REQUIRE(result.wait_for(kFutureTimeout) == std::future_status::ready);
    auto const cancellation = result.get();
    REQUIRE(cancellation);
    CHECK_THROWS_AS(std::rethrow_exception(cancellation), OperationCancelled);
    CHECK(callbackCount.load() == 0);
  }

  TEST_CASE("AsyncRuntime - timer expiry races safely with cancellation", "[concurrency]")
  {
    constexpr std::uint32_t kIterationCount = 64;
    auto executor = ManualExecutor{};
    auto runtime = Runtime{executor, 4};
    auto const startedCount = AsyncTestState<std::uint32_t>::create(0);
    auto const exitCount = AsyncTestState<std::uint32_t>::create(0);

    for (std::uint32_t iteration = 0; iteration < kIterationCount; ++iteration)
    {
      auto task =
        runtime.spawnCancellable([&runtime, startedCount, exitCount](std::stop_token const stopToken)
                                 { return timedCancellationRaceAsync(&runtime, startedCount, exitCount, stopToken); });
      REQUIRE(startedCount.tryWaitUntil(iteration + 1));

      auto cancellingThread = std::jthread{[task = std::move(task)] mutable
                                           {
                                             std::this_thread::sleep_for(std::chrono::milliseconds{1});
                                             task.reset();
                                           }};
      cancellingThread.join();
      REQUIRE(exitCount.tryWaitUntil(iteration + 1));
    }

    runtime.requestStop();
    runtime.join();
    CHECK(exitCount.load() == kIterationCount);
  }
} // namespace ao::rt::test
