// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "runtime/completion/QuickFilterPreparation.h"

#include "runtime/completion/QuickFilterIndex.h"
#include "runtime/completion/QuickFilterRows.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/async/Signal.h>
#include <ao/async/Subscription.h>
#include <ao/async/Task.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/ReadTransaction.h>
#include <ao/rt/Log.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/CompletionStatus.h>
#include <ao/rt/completion/QuickFilterMatcher.h>
#include <ao/rt/library/LibraryChanges.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::rt
{
  namespace
  {
    constexpr std::size_t kAliasBatchSize = 256;
    constexpr std::size_t kMaxRepairIds = 256;
    using Values = std::vector<VocabularyEntry>;
  } // namespace

  struct QuickFilterPreparation::Snapshot final
  {
    std::shared_ptr<Values> valuesPtr;
    QuickFilterIndex index;

    Snapshot(Values values, std::stop_token cancelled)
      : valuesPtr{std::make_shared<Values>(std::move(values))}, index{*valuesPtr, cancelled}
    {
    }
  };

  struct QuickFilterPreparation::Worker final
  {
    std::unique_ptr<CompletionAliasPolicy> policyPtr;
    std::unique_ptr<Snapshot> snapshotPtr;
    QuickFilterAliases aliases;
    QuickFilterRows rows;
    std::optional<std::vector<TrackId>> optRepairIds;
    std::optional<std::uint64_t> optAheadRevision;
    std::size_t firstAlias = 0;

    bool tryRepair(library::MusicLibrary const& library,
                   library::ReadTransaction const& transaction,
                   std::stop_token cancelled)
    {
      AO_INVARIANT(snapshotPtr && snapshotPtr->valuesPtr.use_count() == 1 && optRepairIds);
      auto& ids = *optRepairIds;
      std::ranges::sort(ids);
      ids.erase(std::ranges::unique(ids).begin(), ids.end());
      auto& values = *snapshotPtr->valuesPtr;
      firstAlias = values.size();
      return rows.tryRepair(library, transaction, ids, values, snapshotPtr->index, aliases.cache, cancelled);
    }

    void discardSnapshot()
    {
      optRepairIds.reset();
      snapshotPtr.reset();
      rows = {};
      decltype(aliases.keys){}.swap(aliases.keys);
      aliases.optError.reset();
    }

    void build(library::MusicLibrary const& library, std::uint64_t expectedRevision, std::stop_token cancelled)
    {
      optAheadRevision.reset();

      if (!optRepairIds)
      {
        discardSnapshot();
      }

      if (cancelled.stop_requested())
      {
        return;
      }

      auto values = Values{};
      {
        auto const transaction = library.readTransaction();
        auto const revision = library.libraryRevision(transaction);
        AO_INVARIANT(revision >= expectedRevision);

        if (revision > expectedRevision)
        {
          // No repair has started. The retained snapshot is an input, not a publishable result.
          optAheadRevision = revision;
          return;
        }

        if (optRepairIds && !tryRepair(library, transaction, cancelled))
        {
          discardSnapshot();
        }

        if (!snapshotPtr && !cancelled.stop_requested())
        {
          values = rows.collect(library, transaction, aliases.cache, cancelled);
        }
      }

      if (cancelled.stop_requested())
      {
        return;
      }

      if (!snapshotPtr)
      {
        firstAlias = 0;
        snapshotPtr = std::make_unique<Snapshot>(std::move(values), cancelled);
      }

      auto const& entries = *snapshotPtr->valuesPtr;

      if (!policyPtr)
      {
        firstAlias = entries.size();
        return;
      }

      while (firstAlias < entries.size() && !cancelled.stop_requested() &&
             !policyPtr->canHaveAliases(entries[firstAlias].value))
      {
        ++firstAlias;
      }
    }

    async::Task<> deriveAliasesAsync(std::shared_ptr<Values const> valuesPtr,
                                     async::Runtime* runtime,
                                     std::stop_token stopToken,
                                     std::stop_token cancelled)
    {
      std::size_t processed = 0;

      for (std::size_t index = firstAlias; index < valuesPtr->size(); ++index)
      {
        if (cancelled.stop_requested())
        {
          co_return;
        }

        auto const& text = (*valuesPtr)[index].value;

        if (index != firstAlias && !policyPtr->canHaveAliases(text))
        {
          continue;
        }

        auto const [it, fresh] = aliases.cache.try_emplace(text);

        if (fresh)
        {
          if (auto const res = policyPtr->makeAliasesInto(it->second, text); !res)
          {
            if (res.error().code == Error::Code::ResourceExhausted)
            {
              aliases = {};
            }
            else
            {
              aliases.cache.erase(it);
              decltype(aliases.keys){}.swap(aliases.keys);
            }

            aliases.optError = res.error().code;
            rows = {};

            if (!cancelled.stop_requested())
            {
              APP_LOG_WARN("Quick Filter alias preparation failed: {}", res.error().message);
            }

            co_return;
          }
        }

        if (!optRepairIds)
        {
          aliases.append(it->second, index);
        }

        ++processed;

        if (processed % kAliasBatchSize == 0 && index + 1 < valuesPtr->size())
        {
          co_await runtime->resumeOnWorkerAsync(stopToken);
        }
      }

      if (!optRepairIds && !cancelled.stop_requested())
      {
        aliases.sort();
      }
    }

    static async::Task<> runAsync(std::unique_ptr<Worker> workerPtr,
                                  std::weak_ptr<QuickFilterPreparation> weakPtr,
                                  library::MusicLibrary const* library,
                                  async::Runtime* runtime,
                                  std::uint64_t revision,
                                  std::stop_token cancelled,
                                  std::stop_token stopToken)
    {
      workerPtr->build(*library, revision, cancelled);

      if (!cancelled.stop_requested() && !workerPtr->optAheadRevision &&
          workerPtr->firstAlias < workerPtr->snapshotPtr->valuesPtr->size())
      {
        // Derivation can outlive the owner's literal snapshot. Only immutable values cross that boundary.
        auto valuesPtr = std::shared_ptr<Values const>{workerPtr->snapshotPtr->valuesPtr};
        co_await runtime->resumeOnCallbackExecutorAsync(stopToken);

        if (auto const ownerPtr = weakPtr.lock(); ownerPtr && !cancelled.stop_requested())
        {
          if (ownerPtr->_observedRevision == ownerPtr->_changes.appliedRevision())
          {
            ownerPtr->_snapshotPtr = std::move(workerPtr->snapshotPtr);
            ownerPtr->_phase = Phase::Literal;
            ownerPtr->_ready.emit();
          }
          else
          {
            std::ignore = ownerPtr->_cancellation.request_stop();
          }
        }

        co_await runtime->resumeOnWorkerAsync(stopToken);
        co_await workerPtr->deriveAliasesAsync(std::move(valuesPtr), runtime, stopToken, cancelled);
      }

      co_await runtime->resumeOnCallbackExecutorAsync(stopToken);

      if (auto const ownerPtr = weakPtr.lock(); ownerPtr)
      {
        ownerPtr->finish(std::move(workerPtr));
      }
    }
  };

  QuickFilterPreparation::QuickFilterPreparation(library::MusicLibrary const& library,
                                                 LibraryChanges const& changes,
                                                 async::Runtime& runtime,
                                                 std::unique_ptr<CompletionAliasPolicy> workerPolicyPtr)
    : _library{library}
    , _changes{changes}
    , _runtime{runtime}
    , _workerPtr{std::make_unique<Worker>()}
    , _observedRevision{changes.appliedRevision()}
  {
    _workerPtr->policyPtr = std::move(workerPolicyPtr);
  }

  QuickFilterPreparation::~QuickFilterPreparation()
  {
    stop();
  }

  QuickFilterMatches QuickFilterPreparation::query(std::string_view prefix, std::size_t limit)
  {
    if (_phase == Phase::Stopped || limit == 0)
    {
      return {};
    }

    // An earlier observer can query between revision advancement and our phase-two notification.
    if (_observedRevision != _changes.appliedRevision())
    {
      _queriedDuringDelivery = true;
      return {.items = {}, .status = CompletionStatus::pending()};
    }

    if (_phase == Phase::Idle || _phase == Phase::Requested)
    {
      _phase = Phase::Requested;
      startIfNeeded();
      return {.items = {}, .status = CompletionStatus::pending()};
    }

    return _snapshotPtr->index.matches(
      *_snapshotPtr->valuesPtr, prefix, limit, _phase == Phase::Ready ? &_workerPtr->aliases : nullptr);
  }

  void QuickFilterPreparation::handleChange(LibraryChangeSet const& changeSet)
  {
    if (_phase == Phase::Stopped)
    {
      return;
    }

    bool const rebuild = changeSet.libraryRevision != _observedRevision + 1 || changeSet.libraryReset ||
                         !changeSet.tracksInserted.empty() || !changeSet.tracksDeleted.empty();
    _observedRevision = changeSet.libraryRevision;
    bool const queried = std::exchange(_queriedDuringDelivery, false);

    if (rebuild || !changeSet.tracksMutated.empty())
    {
      if (_workerPtr && _workerPtr->optRepairIds)
      {
        if (auto& ids = *_workerPtr->optRepairIds;
            rebuild || _workerPtr->optAheadRevision || changeSet.tracksMutated.size() > kMaxRepairIds - ids.size())
        {
          _workerPtr->optRepairIds.reset();
        }
        else
        {
          ids.append_range(changeSet.tracksMutated);
        }
      }

      std::ignore = _cancellation.request_stop();
      _phase = _task || queried || _phase == Phase::Requested ? Phase::Requested : Phase::Idle;
    }
    else if (queried && _phase == Phase::Idle)
    {
      _phase = Phase::Requested;
    }
    else if (queried && _phase != Phase::Requested)
    {
      _ready.post(_runtime.callbackExecutor());
    }

    startIfNeeded();
  }

  void QuickFilterPreparation::stop() noexcept
  {
    _phase = Phase::Stopped;
    std::ignore = _cancellation.request_stop();
    _task.reset();
    _ready.disconnectAll();
  }

  async::Subscription QuickFilterPreparation::onReady(async::Signal<>::Handler observer)
  {
    return _phase == Phase::Stopped ? async::Subscription{} : _ready.connect(std::move(observer));
  }

  void QuickFilterPreparation::startIfNeeded()
  {
    if (_task || _phase != Phase::Requested || _observedRevision < _workerPtr->optAheadRevision.value_or(0))
    {
      return;
    }

    _cancellation = std::stop_source{};

    if (_snapshotPtr)
    {
      _workerPtr->snapshotPtr = std::move(_snapshotPtr);
    }

    // Only terminal shutdown cancels the runtime handle. Superseded jobs must hand back the exclusive
    // policy and its cache before another build starts, even when their results are discarded.
    _task = _runtime.spawnCancellable(
      [weakPtr = weak_from_this(),
       workerPtr = std::move(_workerPtr),
       cancelled = _cancellation.get_token(),
       revision = _observedRevision,
       runtime = &_runtime,
       library = &_library](std::stop_token stopToken) mutable
      { return Worker::runAsync(std::move(workerPtr), weakPtr, library, runtime, revision, cancelled, stopToken); });
  }

  void QuickFilterPreparation::finish(std::unique_ptr<Worker> workerPtr)
  {
    _task.reset();
    _workerPtr = std::move(workerPtr);
    bool const superseded = _cancellation.stop_requested();

    // Track changes during a job cannot append their IDs until the worker returns. Only a read ahead
    // with no such change can retry the original repair, even if List publication already caught up.
    if (superseded || !_workerPtr->optAheadRevision)
    {
      _workerPtr->optRepairIds.reset();
    }

    if (_observedRevision != _changes.appliedRevision())
    {
      _phase = Phase::Requested;
      return;
    }

    if (superseded || _workerPtr->optAheadRevision)
    {
      startIfNeeded();
      return;
    }

    if (_workerPtr->snapshotPtr)
    {
      _snapshotPtr = std::move(_workerPtr->snapshotPtr);
    }

    AO_INVARIANT(_snapshotPtr);

    if (!_workerPtr->rows.empty())
    {
      _workerPtr->optRepairIds.emplace();
    }

    _phase = Phase::Ready;
    _ready.emit();
  }
} // namespace ao::rt
