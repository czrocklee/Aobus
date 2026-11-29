// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/async/Runtime.h>

#include <ao/Contract.h>
#include <ao/async/Executor.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Sleeper.h>
#include <ao/async/Task.h>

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
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>

namespace ao::async
{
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

      auto executor = co_await boost::asio::this_coro::executor;
      auto timerPtr = std::make_shared<boost::asio::steady_timer>(executor, delay);
      auto cancelTimer = std::stop_callback{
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
      auto executor = co_await boost::asio::this_coro::executor;
      auto timerExecutor = boost::asio::make_strand(executor);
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
