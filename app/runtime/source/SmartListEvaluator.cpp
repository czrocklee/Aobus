// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "runtime/source/SmartListEvaluator.h"

#include "runtime/RuntimeOperationProbe.h"
#include "runtime/source/SmartListSource.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/async/ChunkRunner.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackStore.h>
#include <ao/query/ExecutionPlan.h>
#include <ao/query/Field.h>
#include <ao/query/FieldIds.h>
#include <ao/query/PlanEvaluator.h>
#include <ao/rt/ScopedTimer.h>
#include <ao/rt/TrackEditScript.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/rt/source/TrackSourceDelta.h>

#include <boost/unordered/unordered_flat_map.hpp>
#include <boost/unordered/unordered_flat_set.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <span>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt
{
  namespace
  {
    library::TrackStore::Reader::LoadMode loadModeForAccessProfile(query::AccessProfile const profile)
    {
      using LoadMode = library::TrackStore::Reader::LoadMode;

      switch (profile)
      {
        case query::AccessProfile::NoTrackData:
        case query::AccessProfile::HotOnly: return LoadMode::Hot;
        case query::AccessProfile::ColdOnly: return LoadMode::Cold;
        case query::AccessProfile::HotAndCold: return LoadMode::Both;
      }

      AO_FATAL("Unknown query access profile");
    }

    struct ProfiledPlanBinding final
    {
      ProfiledPlanBinding(std::size_t const index,
                          query::ExecutionPlan const& plan,
                          library::DictionaryReadContext& dictionary)
        : listIndex{index}, profile{query::accessProfile(plan)}, binding{plan, dictionary}
      {
      }

      std::size_t listIndex;
      query::AccessProfile profile;
      query::PlanBinding binding;
    };

    query::AccessProfile unionAccessProfile(std::span<ProfiledPlanBinding const> bindings)
    {
      auto profile = query::AccessProfile::NoTrackData;

      for (auto const& entry : bindings)
      {
        profile = query::combineAccessProfiles(profile, entry.profile);
      }

      return profile;
    }

    std::vector<TrackId> snapshotSource(TrackSource const& source)
    {
      auto result = std::vector<TrackId>{};
      result.reserve(source.size());

      for (std::size_t index = 0; index < source.size(); ++index)
      {
        result.push_back(source.trackIdAt(index));
      }

      return result;
    }

    struct RegularBatchTrackChanges final
    {
      std::vector<TrackId> updatedTrackIds;
      std::vector<TrackId> touchedTrackIds;
      std::vector<TrackId> preferredMovedIds;
    };

    RegularBatchTrackChanges summarizeTrackChanges(delta::RegularTrackEditScript const& script)
    {
      auto result = RegularBatchTrackChanges{};
      auto removedTrackIds = boost::unordered_flat_set<TrackId, std::hash<TrackId>>{};

      for (auto const& edit : script.edits)
      {
        if (auto const* insertion = std::get_if<delta::InsertRange>(&edit); insertion != nullptr)
        {
          result.touchedTrackIds.append_range(insertion->trackIds);

          // A regular script orders every removal before its insertions.
          for (auto const trackId : insertion->trackIds)
          {
            if (removedTrackIds.contains(trackId))
            {
              result.preferredMovedIds.push_back(trackId);
            }
          }
        }
        else if (auto const* removal = std::get_if<delta::RemoveRange>(&edit); removal != nullptr)
        {
          removedTrackIds.insert(removal->trackIds.begin(), removal->trackIds.end());
        }
        else if (auto const* update = std::get_if<delta::UpdateRange>(&edit); update != nullptr)
        {
          result.updatedTrackIds.append_range(update->trackIds);
          result.touchedTrackIds.append_range(update->trackIds);
        }
      }

      std::ranges::sort(result.touchedTrackIds);
      result.touchedTrackIds.erase(std::ranges::unique(result.touchedTrackIds).begin(), result.touchedTrackIds.end());

      return result;
    }

    bool isUpdateOnlyBatch(delta::RegularTrackEditScript const& script)
    {
      return std::ranges::all_of(script.edits,
                                 [](delta::RegularTrackEdit const& edit)
                                 { return std::holds_alternative<delta::UpdateRange>(edit); });
    }

    // Upstream tracks per chunk when a full membership rebuild is partitioned
    // onto the scan runner; scans shorter than two chunks stay serial.
    constexpr std::size_t kParallelScanMinChunkTracks = 128;
    constexpr std::size_t kParallelScanMaxChunks = 8;
  } // namespace

  SmartListEvaluator::SmartListEvaluator(library::MusicLibrary const& ml, async::ChunkRunner const scanChunks)
    : _ml{ml}, _scanChunks{scanChunks}
  {
  }

  SmartListEvaluator::~SmartListEvaluator()
  {
    _alive = false;

    for (auto& [source, bucketPtr] : _buckets)
    {
      std::ignore = source;
      bucketPtr->subscription.reset();

      for (auto* const list : bucketPtr->lists)
      {
        list->_evaluator = nullptr;
      }
    }
  }

  SmartListEvaluator::PublicationScope::PublicationScope(SmartListEvaluator& evaluator)
    : _evaluator{evaluator}
  {
    ++_evaluator._publicationDepth;
  }

  SmartListEvaluator::PublicationScope::~PublicationScope()
  {
    --_evaluator._publicationDepth;

    if (_evaluator._publicationDepth == 0 && _evaluator._hasRetiredBuckets)
    {
      _evaluator.eraseRetiredBuckets();
    }
  }

  void SmartListEvaluator::eraseRetiredBuckets()
  {
    // The outermost publication has unwound; no handler can still reference a
    // bucket, so fully retired buckets can finally be freed.
    for (auto it = _buckets.begin(); it != _buckets.end();)
    {
      it = it->second->lists.empty() ? _buckets.erase(it) : std::next(it);
    }

    _hasRetiredBuckets = false;
  }

  void SmartListEvaluator::registerList(SmartListSource& list)
  {
    auto const& source = list.source();
    auto [it, inserted] = _buckets.try_emplace(&source);

    if (inserted)
    {
      it->second = std::make_unique<SourceBucket>();
    }

    auto& bucket = *it->second;

    // A bucket whose last list retired during a publication stays mapped (its
    // erasure is deferred) but is semantically dead: its subscription was
    // reset and its mirror may be stale. A list registering now — e.g. a
    // nested ad-hoc acquire from inside a delivery — rebuilds the bucket from
    // the upstream's current state instead of reusing the retired mirror.
    if (inserted || bucket.lists.empty())
    {
      bucket.source = &source;
      bucket.invalidated = source.state() != TrackSourceState::Live;
      bucket.upstreamTracks.clear();

      if (!bucket.invalidated)
      {
        bucket.upstreamTracks.assign(snapshotSource(source));
      }

      bucket.lists.push_back(&list);

      if (!bucket.invalidated)
      {
        bucket.subscription = source.subscribe([this, source = &source](TrackSourceDelta const& batch)
                                               { handleSourceBatch(*source, batch); });
      }
    }
    else
    {
      bucket.lists.push_back(&list);
    }

    if (bucket.invalidated)
    {
      list.invalidateFromEvaluator();
    }
  }

  void SmartListEvaluator::unregisterList(SmartListSource& list)
  {
    auto const* const source = &list.source();
    auto const it = _buckets.find(source);

    if (it == _buckets.end())
    {
      return;
    }

    std::erase(it->second->lists, &list);

    if (it->second->lists.empty())
    {
      it->second->subscription.reset();

      // A publication may still hold a reference to this bucket, so defer
      // its erasure to the outermost publication guard.
      if (_publicationDepth == 0)
      {
        _buckets.erase(it);
      }
      else
      {
        _hasRetiredBuckets = true;
      }
    }
  }

  void SmartListEvaluator::rebuild(SmartListSource& list)
  {
    auto const it = _buckets.find(&list.source());

    if (it == _buckets.end() || it->second->invalidated)
    {
      return;
    }

    if (!list._optPending)
    {
      list.setExpression(list._current.expression);
    }

    auto const publication = PublicationScope{*this};
    evaluatePendingLists(*it->second);
  }

  void SmartListEvaluator::handleSourceBatch(TrackSource const& source, TrackSourceDelta const& batch)
  {
    auto const it = _buckets.find(&source);

    // A fully retired bucket can remain mapped until the outermost publication
    // unwinds; it has no lists to publish to, and its source pointer is no
    // longer pinned by any lease.
    if (it == _buckets.end() || it->second->invalidated || it->second->lists.empty())
    {
      return;
    }

    auto const publication = PublicationScope{*this};

    if (std::holds_alternative<SourceInvalidated>(batch))
    {
      handleSourceInvalidated(*it->second);
      return;
    }

    if (std::holds_alternative<SourceReset>(batch))
    {
      handleSourceReset(*it->second);
      return;
    }

    handleRegularBatch(*it->second, std::get<delta::RegularTrackEditScript>(batch));
  }

  void SmartListEvaluator::handleSourceReset(SourceBucket& bucket)
  {
    bucket.upstreamTracks.assign(snapshotSource(*bucket.source));
    ++_upstreamIndexRebuildCount;

    // A subscriber may retire any list (or every list, emptying the bucket)
    // while the resets are published; iterate a stable copy.
    auto lists = bucket.lists;
    rebuildLists(bucket, lists);
  }

  bool SmartListEvaluator::isEvaluatable(SmartListSource const& list)
  {
    return list.state() == TrackSourceState::Live && !list._optPending && !list._current.optError &&
           list._current.planPtr != nullptr;
  }

  SmartListEvaluator::TrackMatches SmartListEvaluator::evaluateTouchedTracks(
    std::span<SmartListSource* const> const lists,
    std::span<TrackId const> const touchedTrackIds) const
  {
    auto matchesByTrackId = TrackMatches{};
    matchesByTrackId.reserve(touchedTrackIds.size());

    if (touchedTrackIds.empty() || std::ranges::none_of(lists, [](auto const* list) { return isEvaluatable(*list); }))
    {
      for (auto const trackId : touchedTrackIds)
      {
        matchesByTrackId.emplace(trackId, std::vector<bool>(lists.size(), false));
      }

      return matchesByTrackId;
    }

    auto const transaction = _ml.readTransaction();
    auto const reader = _ml.tracks().reader(transaction);
    auto dictionaryCache = library::DictionaryReadCache{_ml.dictionary()};
    auto dictionaryContext = library::DictionaryReadContext{dictionaryCache};
    auto bindings = std::vector<ProfiledPlanBinding>{};
    bindings.reserve(lists.size());

    for (std::size_t index = 0; index < lists.size(); ++index)
    {
      if (auto* const list = lists[index]; isEvaluatable(*list))
      {
        bindings.emplace_back(index, *list->_current.planPtr, dictionaryContext);
      }
    }

    auto const storeMode = loadModeForAccessProfile(unionAccessProfile(bindings));

    for (auto const trackId : touchedTrackIds)
    {
      auto matches = std::vector<bool>(lists.size(), false);

      if (auto const optView = reader.get(trackId, storeMode); optView)
      {
        for (auto const& entry : bindings)
        {
          if (query::hasRequiredTrackData(entry.profile, *optView))
          {
            matches[entry.listIndex] = lists[entry.listIndex]->_planEvaluator.matches(entry.binding, *optView);
          }
        }
      }

      matchesByTrackId.emplace(trackId, std::move(matches));
    }

    return matchesByTrackId;
  }

  delta::RegularTrackEditScript SmartListEvaluator::buildUpdateScript(SmartListSource const& list,
                                                                      std::size_t const listIndex,
                                                                      std::span<TrackId const> const updatedTrackIds,
                                                                      TrackMatches const& matchesByTrackId,
                                                                      IndexedTrackSequence const& upstreamTracks) const
  {
    struct IndexedTrack final
    {
      std::size_t index = 0;
      TrackId trackId = kInvalidTrackId;
    };

    auto removals = std::vector<IndexedTrack>{};
    auto insertions = std::vector<IndexedTrack>{};
    auto retainedUpdates = std::vector<IndexedTrack>{};
    removals.reserve(updatedTrackIds.size());
    insertions.reserve(updatedTrackIds.size());
    retainedUpdates.reserve(updatedTrackIds.size());

    for (auto const trackId : updatedTrackIds)
    {
      auto const matchesIt = matchesByTrackId.find(trackId);
      AO_INVARIANT(matchesIt != matchesByTrackId.end() && listIndex < matchesIt->second.size());
      auto const matches = matchesIt->second[listIndex];

      if (auto const optMemberIndex = list._members.indexOf(trackId); optMemberIndex && !matches)
      {
        removals.push_back(IndexedTrack{.index = *optMemberIndex, .trackId = trackId});
      }
      else if (!optMemberIndex && matches)
      {
        auto const optUpstreamIndex = upstreamTracks.indexOf(trackId);
        AO_INVARIANT(optUpstreamIndex);
        insertions.push_back(IndexedTrack{.index = *optUpstreamIndex, .trackId = trackId});
      }
      else if (optMemberIndex && matches)
      {
        retainedUpdates.push_back(IndexedTrack{.index = *optMemberIndex, .trackId = trackId});
      }
    }

    auto removalIndices = std::vector<std::size_t>{};
    removalIndices.reserve(removals.size());

    for (auto const& removal : removals)
    {
      removalIndices.push_back(removal.index);
    }

    std::ranges::sort(removalIndices);
    std::ranges::sort(removals, std::greater{}, &IndexedTrack::index);
    std::ranges::sort(insertions, {}, &IndexedTrack::index);

    auto const countBefore = [](auto const& sorted, std::size_t const value)
    { return static_cast<std::size_t>(std::ranges::lower_bound(sorted, value) - sorted.begin()); };
    auto const upstreamIndexOf = [&upstreamTracks](TrackId const trackId)
    {
      auto const optIndex = upstreamTracks.indexOf(trackId);
      AO_INVARIANT(optIndex);
      return *optIndex;
    };

    auto coalescer = delta::Coalescer{};

    for (auto const& removal : removals)
    {
      coalescer.appendRemove(removal.index, std::span{&removal.trackId, std::size_t{1}});
    }

    auto const oldMembers = list._members.ids();

    for (std::size_t insertionIndex = 0; insertionIndex < insertions.size(); ++insertionIndex)
    {
      auto const& insertion = insertions[insertionIndex];
      auto const oldPosition = static_cast<std::size_t>(
        std::ranges::lower_bound(oldMembers, insertion.index, {}, upstreamIndexOf) - oldMembers.begin());
      auto const position = oldPosition - countBefore(removalIndices, oldPosition) + insertionIndex;
      coalescer.appendInsert(position, std::span{&insertion.trackId, std::size_t{1}});
    }

    for (auto& update : retainedUpdates)
    {
      auto const upstreamIndex = upstreamIndexOf(update.trackId);
      auto const insertedBefore = static_cast<std::size_t>(
        std::ranges::lower_bound(insertions, upstreamIndex, {}, &IndexedTrack::index) - insertions.begin());
      update.index = update.index - countBefore(removalIndices, update.index) + insertedBefore;
    }

    std::ranges::sort(retainedUpdates, {}, &IndexedTrack::index);

    for (auto const& update : retainedUpdates)
    {
      coalescer.appendUpdate(update.index, std::span{&update.trackId, std::size_t{1}});
    }

    return coalescer.take();
  }

  void SmartListEvaluator::handleUpdateBatch(SourceBucket& bucket, delta::RegularTrackEditScript const& script)
  {
    AO_INVARIANT(delta::isValid(script, bucket.upstreamTracks.size()));
    AO_INVARIANT(bucket.source->size() == bucket.upstreamTracks.size());

    auto updatedTrackIds = std::vector<TrackId>{};

    for (auto const& edit : script.edits)
    {
      auto const& update = std::get<delta::UpdateRange>(edit);
      updatedTrackIds.append_range(update.trackIds);
      auto const mirrored = bucket.upstreamTracks.ids().subspan(update.start, update.trackIds.size());
      AO_INVARIANT(std::ranges::equal(mirrored, update.trackIds));

      for (std::size_t offset = 0; offset < update.trackIds.size(); ++offset)
      {
        AO_INVARIANT(bucket.source->trackIdAt(update.start + offset) == update.trackIds[offset]);
      }
    }

    bucket.upstreamTracks.applyScript(script);
    auto const matchesByTrackId = evaluateTouchedTracks(bucket.lists, updatedTrackIds);

    struct IncrementalWork final
    {
      SmartListSource* list = nullptr;
      delta::RegularTrackEditScript script{};
      std::size_t previousSize = 0;
      std::uint64_t installToken = 0;
    };

    auto works = std::vector<IncrementalWork>{};
    works.reserve(bucket.lists.size());

    for (std::size_t listIndex = 0; listIndex < bucket.lists.size(); ++listIndex)
    {
      auto* const list = bucket.lists[listIndex];

      if (!isEvaluatable(*list))
      {
        continue;
      }

      auto derivedScript =
        buildUpdateScript(*list, listIndex, updatedTrackIds, matchesByTrackId, bucket.upstreamTracks);

      if (!derivedScript.edits.empty())
      {
        works.push_back(
          IncrementalWork{.list = list, .script = std::move(derivedScript), .previousSize = list->_members.size()});
      }
    }

    for (auto& work : works)
    {
      work.list->_members.applyScript(work.script);
      work.installToken = markInstalled(*work.list);
    }

    for (auto& work : works)
    {
      // A subscriber of an earlier list may have retired (or re-installed)
      // this one; a retired list receives no further publication.
      if (!isPublicationCurrent(bucket, work.list, work.installToken))
      {
        continue;
      }

      work.list->publishInstalledDelta(std::move(work.script), work.previousSize);
    }
  }

  std::vector<SmartListEvaluator::DerivedWork> SmartListEvaluator::buildDerivedWorks(
    SourceBucket const& bucket,
    IndexedTrackSequence const& upstreamTracks,
    TrackMatches const& matchesByTrackId,
    std::span<TrackId const> const updatedTrackIds,
    std::span<TrackId const> const preferredMovedIds)
  {
    auto works = std::vector<DerivedWork>{};
    works.reserve(bucket.lists.size());

    for (std::size_t listIndex = 0; listIndex < bucket.lists.size(); ++listIndex)
    {
      auto* const list = bucket.lists[listIndex];

      if (!isEvaluatable(*list))
      {
        continue;
      }

      auto const& oldMembers = list->_members;
      auto work = DerivedWork{.list = list, .previousSize = oldMembers.size()};

      for (auto const trackId : upstreamTracks.ids())
      {
        auto const touched = matchesByTrackId.find(trackId);
        auto const include =
          touched == matchesByTrackId.end() ? oldMembers.contains(trackId) : touched->second[listIndex];

        if (include)
        {
          work.members.push_back(trackId);
        }
      }

      work.script = delta::diff(oldMembers.ids(), work.members, updatedTrackIds, preferredMovedIds);
      AO_INVARIANT((
        [&work, &oldMembers]
        {
          auto const applied = delta::apply(oldMembers.vector(), work.script);
          return applied && *applied == work.members;
        }()));
      // A no-op must not supersede a still-pending publication for this list.
      if (!work.script.edits.empty())
      {
        works.push_back(std::move(work));
      }
    }

    return works;
  }

  void SmartListEvaluator::commitDerivedWorks(SourceBucket& bucket,
                                              IndexedTrackSequence upstreamTracks,
                                              std::vector<DerivedWork>& works)
  {
    bucket.upstreamTracks = std::move(upstreamTracks);

    for (auto& work : works)
    {
      work.list->_members.assign(std::move(work.members));
      work.installToken = markInstalled(*work.list);
      ++_membershipIndexRebuildCount;
    }

    for (auto& work : works)
    {
      // A subscriber of an earlier list may have retired (or re-installed)
      // this one; a retired list receives no further publication.
      if (!isPublicationCurrent(bucket, work.list, work.installToken))
      {
        continue;
      }

      work.list->publishInstalledDelta(std::move(work.script), work.previousSize);
    }
  }

  void SmartListEvaluator::handleRegularBatch(SourceBucket& bucket, delta::RegularTrackEditScript const& script)
  {
    auto const timer = rt::ScopedTimer{"SmartListEvaluator::handleRegularBatch"};

    if (isUpdateOnlyBatch(script))
    {
      handleUpdateBatch(bucket, script);
      return;
    }

    auto upstreamTracks = bucket.upstreamTracks;
    upstreamTracks.applyScript(script);
    ++_upstreamIndexRebuildCount;
    AO_INVARIANT(upstreamTracks.vector() == snapshotSource(*bucket.source));

    auto const changes = summarizeTrackChanges(script);
    auto const matchesByTrackId = evaluateTouchedTracks(bucket.lists, changes.touchedTrackIds);
    auto works =
      buildDerivedWorks(bucket, upstreamTracks, matchesByTrackId, changes.updatedTrackIds, changes.preferredMovedIds);
    commitDerivedWorks(bucket, std::move(upstreamTracks), works);
  }

  void SmartListEvaluator::handleSourceInvalidated(SourceBucket& bucket)
  {
    bucket.invalidated = true;
    bucket.subscription.reset();
    bucket.upstreamTracks.clear();

    auto pending = std::vector<std::pair<SmartListSource*, std::uint64_t>>{};
    pending.reserve(bucket.lists.size());

    for (auto* const list : bucket.lists)
    {
      // SmartListSource discards only its membership; no callbacks run until
      // every sibling has installed its terminal state.
      if (list->tryPrepareInvalidation())
      {
        list->_installToken = ++_nextInstallToken;
        pending.emplace_back(list, list->_installToken);
      }
    }

    for (auto const& [list, token] : pending)
    {
      if (isPublicationCurrent(bucket, list, token))
      {
        list->publishInvalidation();
      }
    }
  }

  void SmartListEvaluator::evaluatePendingLists(SourceBucket& bucket)
  {
    auto pendingLists = std::vector<SmartListSource*>{};

    for (auto* const list : bucket.lists)
    {
      if (list->_optPending && list->state() == TrackSourceState::Live)
      {
        list->applyPendingState();
        pendingLists.push_back(list);
      }
    }

    rebuildLists(bucket, pendingLists);
  }

  bool SmartListEvaluator::isInstalledForScan(SmartListSource const* const list)
  {
    return list->state() == TrackSourceState::Live && !list->_current.optError && list->_current.planPtr != nullptr;
  }

  void SmartListEvaluator::runScanChunk(std::span<TrackId const> const chunkIds,
                                        std::span<SmartListSource* const> const lists,
                                        std::span<std::vector<TrackId>> const outMembers) const
  {
    // Every chunk gets its own read transaction, store reader, dictionary
    // cache, bindings and evaluator, so concurrently running chunks never share
    // mutable evaluation state.
    auto const transaction = _ml.readTransaction();
    auto const reader = _ml.tracks().reader(transaction);
    auto dictionaryCache = library::DictionaryReadCache{_ml.dictionary()};
    auto dictionaryContext = library::DictionaryReadContext{dictionaryCache};
    auto bindings = std::vector<ProfiledPlanBinding>{};
    bindings.reserve(lists.size());

    for (std::size_t index = 0; index < lists.size(); ++index)
    {
      if (auto* const list = lists[index]; isInstalledForScan(list))
      {
        bindings.emplace_back(index, *list->_current.planPtr, dictionaryContext);
      }
    }

    auto const storeMode = loadModeForAccessProfile(unionAccessProfile(bindings));
    auto evaluator = query::PlanEvaluator{};
    reader.visitTracks(
      chunkIds,
      storeMode,
      [&](TrackId trackId, library::TrackView const& view)
      {
        for (auto const& entry : bindings)
        {
          if (query::hasRequiredTrackData(entry.profile, view) && evaluator.matches(entry.binding, view))
          {
            outMembers[entry.listIndex].push_back(trackId);
          }
        }
      });
  }

  void SmartListEvaluator::scanUpstreamTracks(std::span<TrackId const> const upstreamIds,
                                              std::span<SmartListSource* const> const lists,
                                              std::vector<std::vector<TrackId>>& nextMembers)
  {
    if (std::ranges::none_of(lists, isInstalledForScan))
    {
      return;
    }

    auto const plan = _scanChunks.planChunks(upstreamIds.size(), kParallelScanMinChunkTracks, kParallelScanMaxChunks);

    if (plan.count <= 1)
    {
      runScanChunk(upstreamIds, lists, nextMembers);
      return;
    }

    ++_partitionedMembershipScanCount;
    scanUpstreamParallel(plan.count, plan.size, upstreamIds, lists, nextMembers);
  }

  void SmartListEvaluator::scanUpstreamParallel(std::size_t const chunkCount,
                                                std::size_t const chunkSize,
                                                std::span<TrackId const> const upstreamIds,
                                                std::span<SmartListSource* const> const lists,
                                                std::vector<std::vector<TrackId>>& nextMembers) const
  {
    // Partition the upstream sequence into contiguous chunks; concatenating the
    // per-chunk members in chunk order preserves upstream order.
    auto chunkMembers = std::vector<std::vector<std::vector<TrackId>>>{};
    chunkMembers.resize(chunkCount);

    for (auto& perList : chunkMembers)
    {
      perList.resize(lists.size());
    }

    auto chunks = std::vector<compat::MoveOnlyFunction<void()>>{};
    chunks.reserve(chunkCount);

    for (std::size_t chunk = 0; chunk < chunkCount; ++chunk)
    {
      auto const begin = chunk * chunkSize;
      auto const end = std::min(begin + chunkSize, upstreamIds.size());
      auto const chunkIds = upstreamIds.subspan(begin, end - begin);
      chunks.emplace_back([this, chunkIds, &lists, &chunkMembers, chunk]
                          { runScanChunk(chunkIds, lists, chunkMembers[chunk]); });
    }

    // runChunks blocks this (callback-executor) thread until every chunk has
    // finished and rethrows the first chunk exception, if any.
    _scanChunks.runChunks(std::move(chunks));

    for (std::size_t listIndex = 0; listIndex < lists.size(); ++listIndex)
    {
      for (auto const& perList : chunkMembers)
      {
        nextMembers[listIndex].append_range(perList[listIndex]);
      }
    }
  }

  void SmartListEvaluator::rebuildLists(SourceBucket& bucket, std::span<SmartListSource*> const lists)
  {
    if (lists.empty())
    {
      return;
    }

    auto const timer = rt::ScopedTimer{"SmartListEvaluator::rebuildLists"};
    auto nextMembers = std::vector<std::vector<TrackId>>(lists.size());
    scanUpstreamTracks(bucket.upstreamTracks.ids(), lists, nextMembers);

    auto previousSizes = std::vector<std::size_t>{};
    auto installTokens = std::vector<std::uint64_t>{};
    previousSizes.reserve(lists.size());
    installTokens.reserve(lists.size());

    for (std::size_t index = 0; index < lists.size(); ++index)
    {
      previousSizes.push_back(lists[index]->_members.size());
      lists[index]->_members.assign(std::move(nextMembers[index]));
      installTokens.push_back(markInstalled(*lists[index]));
      ++_membershipIndexRebuildCount;
    }

    for (std::size_t index = 0; index < lists.size(); ++index)
    {
      // A subscriber of an earlier list may have retired (or re-installed)
      // this one; a retired list receives no further publication.
      if (!isPublicationCurrent(bucket, lists[index], installTokens[index]))
      {
        continue;
      }

      lists[index]->publishInstalledDelta(SourceReset{}, previousSizes[index]);
    }
  }

  std::uint64_t SmartListEvaluator::markInstalled(SmartListSource& list)
  {
    list.markSnapshotInstalled();
    list._installToken = ++_nextInstallToken;
    return list._installToken;
  }

  bool SmartListEvaluator::isPublicationCurrent(SourceBucket const& bucket,
                                                SmartListSource const* const list,
                                                std::uint64_t const installToken) noexcept
  {
    return std::ranges::contains(bucket.lists, list) && list->_installToken == installToken;
  }

  namespace detail
  {
    SmartListEvaluatorOperationCounts RuntimeOperationProbe::counts(SmartListEvaluator const& evaluator) noexcept
    {
      return {.upstreamIndexRebuilds = evaluator._upstreamIndexRebuildCount,
              .membershipIndexRebuilds = evaluator._membershipIndexRebuildCount,
              .partitionedMembershipScans = evaluator._partitionedMembershipScanCount};
    }
  } // namespace detail
} // namespace ao::rt
