// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/Contract.h>
#include <ao/compat/MoveOnlyFunction.h>

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

namespace ao::async
{
  class Runtime;

  namespace detail
  {
    // A result mapChunks() can move into its returned vector: const would turn
    // the move into a copy, and a reference or void cannot be stored.
    template<typename T>
    concept ChunkResult = std::same_as<T, std::remove_cvref_t<T>> && std::move_constructible<T>;
  }

  struct ChunkPlan final
  {
    std::size_t count = 1;
    std::size_t size = 0;
  };

  /**
   * Splits @p itemCount items into contiguous chunks, using at most
   * @p threadBudget and at most @p maxChunks chunks. Every chunk except the
   * last holds at least @p minChunkItems items; only the last may be shorter,
   * down to a single item: (count - 1) * size < itemCount <= count * size.
   * That bound is an inequality over integers: the product is never computed
   * and would wrap std::size_t near its maximum. No items yield one empty
   * chunk. ChunkRunner::planChunks applies this with its runner's thread
   * budget.
   */
  constexpr ChunkPlan planChunkSplit(std::size_t const itemCount,
                                     std::size_t const minChunkItems,
                                     std::size_t const threadBudget,
                                     std::size_t const maxChunks) noexcept
  {
    if (itemCount == 0)
    {
      return ChunkPlan{.count = 1, .size = 0};
    }

    auto const bySize = minChunkItems == 0 ? itemCount : itemCount / minChunkItems;
    auto const maxCount = std::max<std::size_t>(1, std::min({threadBudget, bySize, maxChunks}));
    // Size the chunks from the largest allowed count, then count only the
    // chunks that size actually fills, so no trailing chunk starts at or past
    // itemCount; the subtraction keeps the rounding free of overflow.
    auto const size = ((itemCount - 1) / maxCount) + 1;
    return ChunkPlan{.count = ((itemCount - 1) / size) + 1, .size = size};
  }

  /**
   * Narrow capability for partitioning and running contiguous work chunks.
   *
   * Default-constructed instances run serially on the calling thread (`isParallel() == false`).
   * Instances returned by `Runtime::chunkRunner()` / `Runtime::chunkRunnerWithThreadBudget()`
   * borrow the originating `Runtime` and must not outlive it.
   */
  class ChunkRunner final
  {
  public:
    constexpr ChunkRunner() noexcept = default;

    bool isParallel() const noexcept { return _runtime != nullptr; }

    /**
     * Splits @p itemCount items into contiguous runChunks() chunks: at most
     * @p maxChunks chunks and at most one per thread in this runner's budget.
     * Every chunk except the last holds at least @p minChunkItems items; the
     * last may hold as few as one. count == 1 means the work runs as one
     * chunk.
     */
    ChunkPlan planChunks(std::size_t itemCount,
                         std::size_t minChunkItems,
                         std::size_t maxChunks = std::numeric_limits<std::size_t>::max()) const noexcept;

    /**
     * Runs every @p chunk, blocking the calling thread until all chunks have
     * completed, then rethrows the first chunk exception in chunk order after
     * all chunks finish.
     *
     * When `isParallel()` is true, chunks are claimed through a shared atomic
     * index by posted pool helpers and by the calling thread itself, so the call
     * makes progress even if the pool is stopped or joined (the caller then runs
     * all chunks inline without posting helpers) and never queues behind
     * unrelated pool backlog. The calling thread must not be a worker of the
     * runtime's pool (asserted). Concurrency is never guaranteed: any or all
     * chunks may run serially on the calling thread in index order, so each
     * chunk must complete on its own, never waiting on another chunk, on the
     * calling thread, or on its executor. Every chunk object is destroyed on the
     * calling thread before this returns.
     *
     * The thread budget bounds chunk counts produced by planChunks(); a
     * hand-built chunk list may engage every pool worker.
     */
    void runChunks(std::vector<compat::MoveOnlyFunction<void()>> chunks) const;

    /**
     * Calls @p makeResult with every chunk index in [0, @p count) through
     * runChunks() and returns the results in chunk order.
     *
     * Each chunk builds its result in its own frame and writes memory the
     * caller allocated only once, when it returns, by moving the result into a
     * slot of its own. The general-purpose allocator may still place one
     * chunk's heap storage beside another's: a heap array that a chunk writes
     * item by item, such as one vector per output list, belongs in
     * utility::CacheLineIsolatedAllocator, and state a chunk fills in place for
     * the caller, such as a shard, belongs in utility::CacheLineIsolated. Calls
     * to @p makeResult may run concurrently.
     */
    template<typename MakeResult>
      requires detail::ChunkResult<std::invoke_result_t<MakeResult const&, std::size_t>>
    std::vector<std::invoke_result_t<MakeResult const&, std::size_t>> mapChunks(std::size_t count,
                                                                                MakeResult const& makeResult) const
    {
      using Result = std::invoke_result_t<MakeResult const&, std::size_t>;
      // Each optional is an object of its own, even for bool results, which a
      // std::vector<Result> would pack into words that several chunks share.
      auto slots = std::vector<std::optional<Result>>(count);
      auto chunks = std::vector<compat::MoveOnlyFunction<void()>>{};
      chunks.reserve(count);

      for (std::size_t chunk = 0; chunk < count; ++chunk)
      {
        chunks.emplace_back([&makeResult, &slots, chunk] { slots[chunk].emplace(makeResult(chunk)); });
      }

      runChunks(std::move(chunks));
      auto results = std::vector<Result>{};
      results.reserve(count);

      for (auto& slot : slots)
      {
        // runChunks() returns only after every chunk has stored its result.
        AO_INVARIANT(slot);
        results.push_back(*std::move(slot));
      }

      return results;
    }

  private:
    constexpr ChunkRunner(Runtime* runtime, std::size_t threadBudget) noexcept
      : _runtime{runtime}, _threadBudget{threadBudget}
    {
    }

    Runtime* _runtime = nullptr;
    std::size_t _threadBudget = 1;

    friend class Runtime;
  };
} // namespace ao::async
