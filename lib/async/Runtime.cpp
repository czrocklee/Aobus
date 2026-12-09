// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/async/Runtime.h>

#include <ao/Contract.h>
#include <ao/async/ChunkRunner.h>
#include <ao/async/Executor.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Sleeper.h>
#include <ao/async/Task.h>
#include <ao/compat/MoveOnlyFunction.h>

#include <boost/asio/async_result.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/execution/occupancy.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/query.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
#include <latch>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef __linux__
#include <sched.h>
#endif

// GCC defines __SANITIZE_THREAD__; Clang reports ThreadSanitizer through
// __has_feature.
#ifdef __SANITIZE_THREAD__
#define AO_ASYNC_ANNOTATE_TSAN 1
#elifdef __has_feature
#if __has_feature(thread_sanitizer)
#define AO_ASYNC_ANNOTATE_TSAN 1
#endif
#endif

#ifdef AO_ASYNC_ANNOTATE_TSAN
#include <sanitizer/tsan_interface.h>
#endif

namespace ao::async
{
  namespace
  {
    // CPUs this process may actually run on: sched_getaffinity respects
    // taskset and cpuset (including cpuset cgroup) restrictions that
    // hardware_concurrency ignores. CPU-quota limits (cgroup cpu.max) do not
    // shrink the affinity mask and are not covered.
    std::size_t availableCpuCount() noexcept
    {
#ifdef __linux__
      auto set = cpu_set_t{};
      CPU_ZERO(&set);

      if (::sched_getaffinity(0, sizeof(set), &set) == 0)
      {
        if (auto const count = CPU_COUNT(&set); count > 0)
        {
          return static_cast<std::size_t>(count);
        }
      }
#endif
      return std::max(1U, std::thread::hardware_concurrency());
    }

    // libstdc++ (observed with GCC 16) can finish std::latch::wait() with a
    // counter value loaded inside its uninstrumented out-of-line wait, so
    // ThreadSanitizer misses the count_down() -> wait() synchronization and
    // reports the caller's post-join accesses as races. These annotations
    // restate exactly that edge on the claim state in TSan builds only; they
    // add no ordering between chunks or before the join, so races in chunk
    // code stay visible. Other builds compile them to nothing.
#ifdef AO_ASYNC_ANNOTATE_TSAN
    void annotateChunkCompleted(void* const claimState) noexcept
    {
      __tsan_release(claimState);
    }

    void annotateChunksJoined(void* const claimState) noexcept
    {
      __tsan_acquire(claimState);
    }
#else
    void annotateChunkCompleted(void* /*claimState*/) noexcept
    {
    }

    void annotateChunksJoined(void* /*claimState*/) noexcept
    {
    }
#endif
  } // namespace

  struct Runtime::CallbackState final
  {
    explicit CallbackState(std::size_t const workerCount)
      : workerPool{workerCount}
    {
    }

    std::atomic_bool acceptsCallbacks{true};
    boost::asio::thread_pool workerPool;
  };

  namespace
  {
    template<typename State, typename Handler>
    struct CallbackDispatch final
    {
      void operator()()
      {
        if (statePtr->acceptsCallbacks.load(std::memory_order_acquire))
        {
          std::move(handler)();
        }
        // A rejected hop never resumes the body. Asio may post frame cleanup
        // to the handler executor when the handler is destroyed.
      }

      // Destruction is reversed, so the handler releases its Asio executor
      // before the state releases the worker pool.
      std::shared_ptr<State> statePtr;
      Handler handler;
    };

    [[noreturn]] void translateBoostCancellation(boost::system::system_error const& error)
    {
      if (error.code() == boost::asio::error::operation_aborted)
      {
        throwOperationCancelled();
      }

      throw;
    }

    Task<void> runCancellableAsync(CancellableTask task, std::stop_token const stopToken)
    {
      throwIfStopRequested(stopToken);
      co_await task(stopToken);
    }

    Task<void> waitForTimerAsync(std::chrono::milliseconds const delay, std::stop_token const stopToken)
    {
      throwIfStopRequested(stopToken);

      auto const executor = co_await boost::asio::this_coro::executor;
      auto const timerPtr = std::make_shared<boost::asio::steady_timer>(executor, delay);
      auto const cancelTimer = std::stop_callback{
        stopToken,
        [executor, timerPtr] { boost::asio::dispatch(executor, [timerPtr] { std::ignore = timerPtr->cancel(); }); }};

      // A stop request can arrive between the first checkpoint and callback
      // registration. In that case cancel() precedes async_wait(), so do not
      // start a wait that would otherwise run until its original expiry.
      throwIfStopRequested(stopToken);

      try
      {
        co_await timerPtr->async_wait(boost::asio::use_awaitable);
      }
      catch (boost::system::system_error const& error)
      {
        translateBoostCancellation(error);
      }

      throwIfStopRequested(stopToken);
    }
  } // namespace

  void Runtime::finishFireAndForget(std::exception_ptr exceptionPtr, std::string_view const context) noexcept
  {
    if (!exceptionPtr || isOperationCancelled(exceptionPtr))
    {
      return;
    }

    AO_FATAL_EXCEPTION(std::move(exceptionPtr), context);
  }

  Runtime::Runtime(Executor& callbackExecutor, Sleeper* sleeper)
    : Runtime{callbackExecutor, std::max(1U, std::thread::hardware_concurrency()), sleeper}
  {
  }

  Runtime::Runtime(Executor& callbackExecutor, std::size_t workerCount, Sleeper* sleeper)
    : _callbackExecutor{callbackExecutor}
    , _callbackStatePtr{std::make_shared<CallbackState>(workerCount)}
    , _availableCpus{availableCpuCount()}
    , _sleeper{sleeper}
  {
  }

  Runtime::~Runtime()
  {
    requestStop();
    join();
  }

  Executor& Runtime::callbackExecutor() noexcept
  {
    return _callbackExecutor;
  }

  ChunkRunner Runtime::chunkRunner() noexcept
  {
    // The caller runs chunks beside the pool's workers; more chunks than
    // threads only add per-chunk setup and merge work.
    return ChunkRunner{this, std::min(workerCount() + 1, _availableCpus)};
  }

  ChunkRunner Runtime::chunkRunnerWithThreadBudget(std::size_t const threadBudget) noexcept
  {
    return ChunkRunner{this, std::min(workerCount() + 1, std::max<std::size_t>(1, threadBudget))};
  }

  ChunkPlan ChunkRunner::planChunks(std::size_t const itemCount,
                                    std::size_t const minChunkItems,
                                    std::size_t const maxChunks) const noexcept
  {
    if (_runtime == nullptr)
    {
      return ChunkPlan{.count = 1, .size = itemCount};
    }

    return planChunkSplit(itemCount, minChunkItems, _threadBudget, maxChunks);
  }

  void ChunkRunner::runChunks(std::vector<compat::MoveOnlyFunction<void()>> chunks) const
  {
    if (chunks.empty())
    {
      return;
    }

    // A single chunk gains nothing from the pool's fork-join state (shared
    // claim state, exception slots, latch), and a stopped or joined pool would
    // only queue helpers it never runs, each holding that state until the pool
    // is destroyed. Both run inline exactly as the serial runner would; the
    // worker-exclusion contract still applies.
    if (_runtime == nullptr || chunks.size() == 1 || !_runtime->isPoolOpen())
    {
      if (_runtime != nullptr)
      {
        AO_EXPECTS(
          !_runtime->workerPool().get_executor().running_in_this_thread(),
          "runChunks must not be called from a worker of this pool: the caller participates in running chunks");
      }

      auto firstException = std::exception_ptr{};

      for (auto& chunk : chunks)
      {
        try
        {
          chunk();
        }
        catch (...)
        {
          if (!firstException)
          {
            firstException = std::current_exception();
          }
        }
      }

      chunks.clear();

      if (firstException)
      {
        std::rethrow_exception(firstException);
      }

      return;
    }

    _runtime->runChunksOnPool(std::move(chunks));
  }

  void Runtime::runChunksOnPool(std::vector<compat::MoveOnlyFunction<void()>> chunks)
  {
    AO_EXPECTS(!chunks.empty(), "runChunksOnPool requires at least one chunk");
    AO_EXPECTS(chunks.size() <= static_cast<std::size_t>(std::latch::max()), "Chunk count exceeds std::latch::max()");
    AO_EXPECTS(!workerPool().get_executor().running_in_this_thread(),
               "runChunks must not be called from a worker of this pool: the caller participates in running chunks");

    // Chunks are claimed through a shared atomic index by the posted helpers
    // and by the calling thread itself, so the call always makes progress even
    // if the pool stops after ChunkRunner checked it (posted helpers then never
    // run and the caller runs every chunk inline), and a queued caller never
    // waits behind pool backlog. The claim state lives in a shared_ptr: a
    // helper that starts only after the latch reached zero claims an index
    // past count and touches nothing else, so it never reaches the caller's
    // stack or the chunk objects, which the caller destroys before returning.
    struct Shared final
    {
      explicit Shared(std::vector<compat::MoveOnlyFunction<void()>>&& initialChunks)
        : count{initialChunks.size()}, chunks{std::move(initialChunks)}, remaining{static_cast<std::ptrdiff_t>(count)}
      {
        exceptions.resize(count);
      }

      std::size_t const count;
      std::atomic<std::size_t> next{0};
      std::vector<compat::MoveOnlyFunction<void()>> chunks;
      std::vector<std::exception_ptr> exceptions;
      std::latch remaining;
    };

    auto const sharedPtr = std::make_shared<Shared>(std::move(chunks));

    auto runNext = [sharedPtr]
    {
      auto& shared = *sharedPtr;

      for (auto index = shared.next.fetch_add(1, std::memory_order_relaxed); index < shared.count;
           index = shared.next.fetch_add(1, std::memory_order_relaxed))
      {
        try
        {
          shared.chunks[index]();
        }
        catch (...)
        {
          shared.exceptions[index] = std::current_exception();
        }

        annotateChunkCompleted(&shared);
        shared.remaining.count_down();
      }
    };

    // The caller claims chunks too, so one chunk needs no helper at all.
    auto const helperCount = std::min(sharedPtr->count - 1, workerCount());

    for (std::size_t helper = 0; helper < helperCount; ++helper)
    {
      try
      {
        boost::asio::post(workerPool(), runNext);
      }
      catch (...)
      {
        // Stop posting more helpers if allocation fails so already-posted
        // helpers are still joined on remaining.wait(); the caller's runNext()
        // below claims every remaining chunk inline.
        AO_AUDITED_CATCH(SafeCleanup);
        break;
      }
    }

    runNext();
    sharedPtr->remaining.wait();
    annotateChunksJoined(sharedPtr.get());
    // Every claimed chunk has finished; late helpers only observe next >= count.
    // Release the chunk storage with the chunks, so a helper still queued
    // behind busy workers keeps only the fixed-size claim state alive.
    sharedPtr->chunks = std::vector<compat::MoveOnlyFunction<void()>>{};
    // Move exceptions onto the calling thread before rethrowing so secondary
    // exception_ptrs are destroyed here even if a late helper still holds sharedPtr.
    auto const exceptions = std::move(sharedPtr->exceptions);

    for (auto const& exception : exceptions)
    {
      if (exception)
      {
        std::rethrow_exception(exception);
      }
    }
  }

  std::size_t Runtime::workerCount() const noexcept
  {
    return boost::asio::query(_callbackStatePtr->workerPool.get_executor(), boost::asio::execution::occupancy);
  }

  void Runtime::requestStop() noexcept
  {
    // Closing callback admission is part of the terminal stop boundary, not
    // deferred until member destruction. Composite owners call requestStop()
    // while their callback targets are still alive.
    _callbackStatePtr->acceptsCallbacks.store(false, std::memory_order_release);
    closeTaskFutures();
    _callbackStatePtr->workerPool.stop();
  }

  void Runtime::join()
  {
    _callbackStatePtr->workerPool.join();
    // A join without an explicit stop lets admitted work finish normally.
    closeTaskFutures();
  }

  boost::asio::thread_pool& Runtime::workerPool() noexcept
  {
    return _callbackStatePtr->workerPool;
  }

  bool Runtime::isPoolOpen() const noexcept
  {
    // requestStop() closes task futures before stopping the pool, and join()
    // closes them once the pool has drained, so this covers both endings.
    return !_futureStopSource.stop_requested();
  }

  void Runtime::closeTaskFutures() noexcept
  {
    // request_stop alone permits a second caller to return while the first
    // is still notifying pending futures. All callers need the same boundary.
    std::call_once(_closeTaskFuturesOnce, [this] { std::ignore = _futureStopSource.request_stop(); });
  }

  Task<void> Runtime::resumeOnCallbackExecutorAsync(std::stop_token const stopToken)
  {
    throwIfStopRequested(stopToken);

    try
    {
      co_await boost::asio::async_initiate<decltype(boost::asio::use_awaitable), void()>(
        [this](auto handler)
        {
          using Dispatch = CallbackDispatch<CallbackState, std::decay_t<decltype(handler)>>;
          // Asio initiates the hop after suspension, outside the awaiting coroutine's catch.
          try
          {
            callbackExecutor().dispatch(Dispatch{_callbackStatePtr, std::move(handler)});
          }
          catch (...)
          {
            AO_FATAL_EXCEPTION(std::current_exception(), "Runtime callback hop dispatch");
          }
        },
        boost::asio::use_awaitable);
    }
    catch (boost::system::system_error const& e)
    {
      translateBoostCancellation(e);
    }

    throwIfStopRequested(stopToken);
  }

  Task<void> Runtime::resumeOnWorkerAsync(std::stop_token const stopToken)
  {
    throwIfStopRequested(stopToken);

    try
    {
      co_await boost::asio::post(workerPool(), boost::asio::use_awaitable);
    }
    catch (boost::system::system_error const& e)
    {
      translateBoostCancellation(e);
    }

    throwIfStopRequested(stopToken);
  }

  Task<void> Runtime::sleepForAsync(std::chrono::milliseconds const delay, std::stop_token const stopToken)
  {
    AO_EXPECTS(delay > std::chrono::milliseconds::zero());
    throwIfStopRequested(stopToken);

    if (_sleeper != nullptr)
    {
      co_await _sleeper->sleepForAsync(delay, stopToken);
    }
    else
    {
      auto const executor = co_await boost::asio::this_coro::executor;
      auto const timerExecutor = boost::asio::make_strand(executor);
      co_await boost::asio::co_spawn(timerExecutor, waitForTimerAsync(delay, stopToken), boost::asio::use_awaitable);
    }

    throwIfStopRequested(stopToken);
  }

  void Runtime::spawnLogged(Task<void> task, std::string_view const fatalContext)
  {
    boost::asio::co_spawn(workerPool(),
                          std::move(task),
                          [fatalContext = std::string{fatalContext}](std::exception_ptr exceptionPtr)
                          { finishFireAndForget(std::move(exceptionPtr), fatalContext); });
  }

  void Runtime::startCancellable(CancellableTask task,
                                 std::stop_token stopToken,
                                 std::function<void(std::exception_ptr)> completion)
  {
    boost::asio::co_spawn(
      workerPool(), runCancellableAsync(std::move(task), std::move(stopToken)), std::move(completion));
  }

  TaskHandle Runtime::spawnCancellable(CancellableTask task, std::string_view const fatalContext)
  {
    auto stopToken = std::stop_token{};
    return spawnCancellable(std::move(task), stopToken, fatalContext);
  }

  TaskHandle Runtime::spawnCancellable(CancellableTask task,
                                       std::stop_token& stopToken,
                                       std::string_view const fatalContext)
  {
    auto stopSource = std::stop_source{};
    stopToken = stopSource.get_token();
    // Arm cancellation before submission so unwinding also stops any work already started.
    auto handle = TaskHandle{[stopSource = std::move(stopSource)] mutable { std::ignore = stopSource.request_stop(); }};
    startCancellable(std::move(task),
                     stopToken,
                     [fatalContext = std::string{fatalContext}](std::exception_ptr exceptionPtr)
                     { finishFireAndForget(std::move(exceptionPtr), fatalContext); });
    return handle;
  }
} // namespace ao::async
