// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/async/Runtime.h>
#include <ao/async/Task.h>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancellation_state.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <exception>
#include <utility>
#include <vector>

namespace ao::async
{
  namespace
  {
    Task<> deferTaskStartAsync(boost::asio::thread_pool* workerPool, Task<> task)
    {
      // A parallel_group initiates deferred operations sequentially. Queue
      // each child so its user code cannot block initiation inline.
      co_await boost::asio::post(*workerPool, boost::asio::use_awaitable);
      co_await std::move(task);
    }

    // Keeping the strand concrete avoids any_io_executor's shared target.
    // GCC TSan cannot model the acquire fence on that target's last release.
    using JoinStrand = boost::asio::strand<boost::asio::thread_pool::executor_type>;

    // GCC's -Wmaybe-uninitialized reports a false positive for the anonymous
    // tuple that use_awaitable materializes inside this coroutine's frame; the
    // diagnostic is attributed to the whole coroutine body, so the suppression
    // must cover the function.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
    boost::asio::awaitable<void, JoinStrand> whenAllImplAsync(boost::asio::thread_pool* workerPool,
                                                              std::vector<Task<>> tasks)
    {
      // co_spawn defaults to terminal cancellation only. Relay all cancellation
      // types the caller admits; each child retains its own cancellation policy.
      co_await boost::asio::this_coro::reset_cancellation_state(boost::asio::enable_total_cancellation{});

      using SpawnOperation = decltype(boost::asio::co_spawn(
        *workerPool, deferTaskStartAsync(workerPool, std::move(tasks.front())), boost::asio::deferred));
      auto operations = std::vector<SpawnOperation>{};
      operations.reserve(tasks.size());

      for (auto& task : tasks)
      {
        operations.push_back(
          boost::asio::co_spawn(*workerPool, deferTaskStartAsync(workerPool, std::move(task)), boost::asio::deferred));
      }

      auto [completionOrder, exceptions] =
        co_await boost::asio::experimental::make_parallel_group(std::move(operations))
          .async_wait(boost::asio::experimental::wait_for_all{}, boost::asio::use_awaitable_t<JoinStrand>{});

      for (auto const& exceptionPtr : exceptions)
      {
        if (exceptionPtr)
        {
          std::rethrow_exception(exceptionPtr);
        }
      }
    }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
  } // namespace

  Task<> Runtime::whenAllAsync(std::vector<Task<>> tasks)
  {
    if (tasks.empty())
    {
      co_return;
    }

    // Asio installs the group cancellation handler after launching the children.
    // Serialize group initiation with the completion handler that clears the
    // slot before resuming the coordinator.
    auto& pool = workerPool();
    co_await boost::asio::co_spawn(
      boost::asio::make_strand(pool), whenAllImplAsync(&pool, std::move(tasks)), boost::asio::use_awaitable);
  }
} // namespace ao::async
