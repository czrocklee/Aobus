// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "runtime/source/IndexedTrackSequence.h"
#include <ao/CoreIds.h>
#include <ao/async/ChunkRunner.h>
#include <ao/async/Subscription.h>
#include <ao/rt/TrackEditScript.h>
#include <ao/rt/source/TrackSourceDelta.h>

#include <boost/unordered/unordered_flat_map.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::rt
{
  namespace detail
  {
    class RuntimeOperationProbe;
  }

  class SmartListSource;
  class TrackSource;

  /**
   * Batches expression evaluation for every SmartListSource sharing an
   * upstream TrackSource.
   *
   * This evaluator is a source-pipeline implementation detail; callers acquire
   * the resulting TrackSource through TrackSourceCache.
   *
   * Publication lifetime: source delivery is synchronous, and a subscriber
   * may release any lease during delivery — including a sibling list's or
   * the publishing list's own. The evaluator tolerates that: every pending
   * publication is checked against the list's bucket and its install token
   * before publishing, so a list retired (or re-installed by nested evaluator
   * work) before its turn receives no stale batch, while the remaining lists
   * still receive exactly their batch. Erasing a fully retired bucket is
   * deferred until the outermost publication unwinds, so a publication never
   * references a freed bucket. Evaluator destruction from inside a delivery
   * remains unsupported.
   */
  class SmartListEvaluator final
  {
  public:
    /**
     * @param scanChunks Chunk runner whose worker pool runs partitioned full
     *        membership rebuilds over large upstream sources; any parallel
     *        runner borrows an async runtime that must outlive this evaluator.
     *        A default runner keeps every rebuild serial on the calling thread.
     */
    explicit SmartListEvaluator(library::MusicLibrary const& ml, async::ChunkRunner scanChunks = {});
    ~SmartListEvaluator();

    SmartListEvaluator(SmartListEvaluator const&) = delete;
    SmartListEvaluator& operator=(SmartListEvaluator const&) = delete;
    SmartListEvaluator(SmartListEvaluator&&) = delete;
    SmartListEvaluator& operator=(SmartListEvaluator&&) = delete;

    bool isAlive() const noexcept { return _alive; }
    void registerList(SmartListSource& list);
    void unregisterList(SmartListSource& list);
    void rebuild(SmartListSource& list);

  private:
    struct SourceBucket final
    {
      TrackSource const* source = nullptr;
      IndexedTrackSequence upstreamTracks{};
      std::vector<SmartListSource*> lists{};
      async::Subscription subscription{};
      bool invalidated = false;
    };

    struct DerivedWork final
    {
      SmartListSource* list = nullptr;
      std::size_t previousSize = 0;
      std::vector<TrackId> members{};
      delta::RegularTrackEditScript script{};
      std::uint64_t installToken = 0;
    };

    /** Defers retired-bucket erasure until the outermost publication unwinds. */
    class [[nodiscard]] PublicationScope final
    {
    public:
      explicit PublicationScope(SmartListEvaluator& evaluator);
      ~PublicationScope();

      PublicationScope(PublicationScope const&) = delete;
      PublicationScope& operator=(PublicationScope const&) = delete;
      PublicationScope(PublicationScope&&) = delete;
      PublicationScope& operator=(PublicationScope&&) = delete;

    private:
      SmartListEvaluator& _evaluator;
    };

    using TrackMatches = boost::unordered_flat_map<TrackId, std::vector<bool>, std::hash<TrackId>>;

    void handleSourceBatch(TrackSource const& source, TrackSourceDelta const& batch);
    void handleSourceReset(SourceBucket& bucket);
    void handleRegularBatch(SourceBucket& bucket, delta::RegularTrackEditScript const& script);
    void handleUpdateBatch(SourceBucket& bucket, delta::RegularTrackEditScript const& script);
    void handleSourceInvalidated(SourceBucket& bucket);

    TrackMatches evaluateTouchedTracks(std::span<SmartListSource* const> lists,
                                       std::span<TrackId const> touchedTrackIds) const;
    delta::RegularTrackEditScript buildUpdateScript(SmartListSource const& list,
                                                    std::size_t listIndex,
                                                    std::span<TrackId const> updatedTrackIds,
                                                    TrackMatches const& matchesByTrackId,
                                                    IndexedTrackSequence const& upstreamTracks) const;
    static std::vector<DerivedWork> buildDerivedWorks(SourceBucket const& bucket,
                                                      IndexedTrackSequence const& upstreamTracks,
                                                      TrackMatches const& matchesByTrackId,
                                                      std::span<TrackId const> updatedTrackIds,
                                                      std::span<TrackId const> preferredMovedIds);
    void commitDerivedWorks(SourceBucket& bucket, IndexedTrackSequence upstreamTracks, std::vector<DerivedWork>& works);

    void evaluatePendingLists(SourceBucket& bucket);
    void rebuildLists(SourceBucket& bucket, std::span<SmartListSource*> lists);
    // Fills nextMembers[listIndex] with the matching upstream ids in upstream
    // order. Large scans are partitioned onto _scanChunks; each chunk uses its
    // own read transaction, store reader, dictionary cache, bindings and
    // evaluator, so chunks never share mutable evaluation state. Falls back to
    // the serial scan when the runner is serial or the scan is too small.
    void scanUpstreamTracks(std::span<TrackId const> upstreamIds,
                            std::span<SmartListSource* const> lists,
                            std::vector<std::vector<TrackId>>& nextMembers);
    void runScanChunk(std::span<TrackId const> chunkIds,
                      std::span<SmartListSource* const> lists,
                      std::span<std::vector<TrackId>> outMembers) const;
    void scanUpstreamParallel(std::size_t chunkCount,
                              std::size_t chunkSize,
                              std::span<TrackId const> upstreamIds,
                              std::span<SmartListSource* const> lists,
                              std::vector<std::vector<TrackId>>& nextMembers) const;

    static bool isEvaluatable(SmartListSource const& list);
    static bool isInstalledForScan(SmartListSource const* list);
    std::uint64_t markInstalled(SmartListSource& list);
    // Check bucket membership before dereferencing a possibly retired list.
    // Unlike a list's delivery generation, the evaluator-wide install token
    // also distinguishes a new list allocated at the same address.
    static bool isPublicationCurrent(SourceBucket const& bucket,
                                     SmartListSource const* list,
                                     std::uint64_t installToken) noexcept;

    void eraseRetiredBuckets();

    library::MusicLibrary const& _ml;
    // Runner for partitioned membership scans; serial by default.
    async::ChunkRunner _scanChunks{};
    boost::unordered_flat_map<TrackSource const*, std::unique_ptr<SourceBucket>> _buckets;
    bool _alive = true;
    std::uint64_t _nextInstallToken = 0;
    std::size_t _publicationDepth = 0;
    bool _hasRetiredBuckets = false;
    std::size_t _upstreamIndexRebuildCount = 0;
    std::size_t _membershipIndexRebuildCount = 0;
    std::size_t _partitionedMembershipScanCount = 0;

    friend class SmartListSource;
    friend class detail::RuntimeOperationProbe;
  };
} // namespace ao::rt
