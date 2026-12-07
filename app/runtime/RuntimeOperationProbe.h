// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <cstddef>
#include <cstdint>

namespace ao::rt
{
  class IndexedTrackSequence;
  class SmartListEvaluator;
  class TrackListProjection;
  class TrackSourceCache;

  namespace detail
  {
    struct IndexedTrackSequenceOperationCounts final
    {
      std::size_t indexRebuilds = 0;
      std::size_t incrementalScriptApplications = 0;
    };

    struct SmartListEvaluatorOperationCounts final
    {
      std::size_t upstreamIndexRebuilds = 0;
      std::size_t membershipIndexRebuilds = 0;
      // Full membership rebuilds whose upstream scan ran as runChunks chunks.
      std::size_t partitionedMembershipScans = 0;
    };

    struct TrackListProjectionOperationCounts final
    {
      std::uint64_t fullProjectionRebuilds = 0;
      std::uint64_t incrementalProjectionUpdates = 0;
      std::uint64_t arenaRebases = 0;
      std::uint64_t rowIndexRebuilds = 0;
      // Full rebuilds whose load/sort-key phase ran as runChunks chunks.
      std::uint64_t parallelProjectionRebuilds = 0;
      // Sorted chunk runs that full rebuilds and re-sorts merged into one order.
      std::uint64_t mergedSortRuns = 0;
      // Resets issued because an incremental batch hit a snapshot mismatch:
      // missing or structurally invalid store rows, including the internally
      // divergent no-missing-rows class the reset silently heals.
      std::uint64_t snapshotMismatchResets = 0;

      bool operator==(TrackListProjectionOperationCounts const&) const = default;
    };

    struct TrackSourceCacheOperationCounts final
    {
      std::size_t expiredAdHocSourcesPruned = 0;
      // The cache's smart-list evaluator's partitioned membership scans.
      std::size_t partitionedMembershipScans = 0;
    };

    struct TrackListProjectionStorageSizes final
    {
      std::size_t sortKeys = 0;
      std::size_t orderEntry = 0;
      // Each row of a grouped projection keeps a heading beside its order entry.
      std::size_t entryHeading = 0;
      std::size_t dictionaryCacheEntry = 0;
    };

    /** Source-private deterministic instrumentation for tests and performance reports. */
    class RuntimeOperationProbe final
    {
    public:
      static IndexedTrackSequenceOperationCounts counts(IndexedTrackSequence const& sequence) noexcept;
      static SmartListEvaluatorOperationCounts counts(SmartListEvaluator const& evaluator) noexcept;
      static TrackListProjectionOperationCounts counts(TrackListProjection const& projection) noexcept;
      static TrackListProjectionStorageSizes projectionStorageSizes() noexcept;
      static TrackSourceCacheOperationCounts counts(TrackSourceCache const& cache) noexcept;
    };
  } // namespace detail
} // namespace ao::rt
