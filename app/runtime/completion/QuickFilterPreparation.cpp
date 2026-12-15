// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "QuickFilterPreparation.h"

#include "QuickFilterIndex.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/async/Signal.h>
#include <ao/async/Subscription.h>
#include <ao/async/Task.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/ReadTransaction.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackView.h>
#include <ao/query/Field.h>
#include <ao/query/FieldIds.h>
#include <ao/rt/Log.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/CompletionStatus.h>
#include <ao/rt/completion/QuickFilterMatcher.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/utility/TransparentStringHash.h>

#include <boost/unordered/unordered_flat_map.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::rt
{
  namespace
  {
    constexpr std::size_t kAliasBatchSize = 256;
    using Values = std::vector<VocabularyEntry>;
    using ValueCounts = boost::unordered_flat_map<std::string_view, std::uint32_t, utility::TransparentStringHash>;

    std::vector<query::Field> quickDictionaryFields()
    {
      auto fields = std::vector<query::Field>{};

      for (auto const field : kQuickFilterFields)
      {
        if (field != TrackField::Title)
        {
          auto const optField = trackFieldQueryField(field);
          AO_INVARIANT(optField && query::isDictionaryField(*optField));
          fields.push_back(*optField);
        }
      }

      return fields;
    }

    void pruneAliases(QuickFilterAliases::Cache& cache, ValueCounts const& counts, std::stop_token cancelled)
    {
      for (auto it = cache.begin(); it != cache.end();)
      {
        if (cancelled.stop_requested())
        {
          return;
        }

        if (auto const current = it++; !counts.contains(current->first))
        {
          cache.erase(current);
        }
      }

      if (cache.size() < cache.bucket_count() / 4)
      {
        cache.rehash(0);
      }
    }

    Values collectQuickValues(library::MusicLibrary const& library,
                              library::ReadTransaction const& transaction,
                              QuickFilterAliases::Cache& cache,
                              std::stop_token cancelled)
    {
      auto const fields = quickDictionaryFields();
      auto const reader = library.tracks().reader(transaction);
      auto counts = ValueCounts{};
      counts.reserve(reader.entryCount());
      auto votes = boost::unordered_flat_map<std::uint32_t, std::uint32_t>{};
      auto const vote = [&](DictionaryId id)
      {
        if (id != kInvalidDictionaryId)
        {
          ++votes[id.raw()];
        }
      };

      for (auto const& [_, view] : reader)
      {
        if (cancelled.stop_requested())
        {
          return {};
        }

        if (!view.isHotValid() || !view.isColdValid())
        {
          continue;
        }

        if (auto const title = view.metadata().title(); !title.empty())
        {
          ++counts[title];
        }

        // Quick fields are scalar and admitted tags are unique. The same ID in two fields casts two votes.
        for (auto const field : fields)
        {
          vote(query::dictionaryFieldId(view, field));
        }

        for (auto const id : view.tags())
        {
          vote(id);
        }
      }

      auto const& dictionary = library.dictionary();
      counts.reserve(counts.size() + votes.size());

      for (auto const& [id, frequency] : votes)
      {
        if (cancelled.stop_requested())
        {
          return {};
        }

        if (auto const text = dictionary.getOrDefault(DictionaryId{id}); !text.empty())
        {
          counts[text] += frequency;
        }
      }

      pruneAliases(cache, counts, cancelled);

      if (cancelled.stop_requested())
      {
        return {};
      }

      // Inline title bytes are borrowed from the read transaction, not the append-only dictionary.
      auto values = Values{};
      values.reserve(counts.size());

      for (auto const& [text, frequency] : counts)
      {
        if (cancelled.stop_requested())
        {
          return {};
        }

        values.push_back({.value = std::string{text}, .frequency = frequency});
      }

      return values;
    }
  } // namespace

  struct QuickFilterPreparation::Snapshot final
  {
    // Alias derivation may outlive the owner's literal snapshot. Only immutable input crosses that boundary.
    std::shared_ptr<Values const> valuesPtr;
    QuickFilterIndex index;

    Snapshot(Values values, std::stop_token cancelled)
      : valuesPtr{std::make_shared<Values const>(std::move(values))}, index{*valuesPtr, cancelled}
    {
    }
  };

  struct QuickFilterPreparation::Worker final
  {
    std::unique_ptr<CompletionAliasPolicy> policyPtr;
    std::unique_ptr<Snapshot> snapshotPtr;
    QuickFilterAliases aliases;
    std::size_t firstAlias = 0;
    std::uint64_t revision = 0;

    void build(library::MusicLibrary const& library, std::uint64_t expectedRevision, std::stop_token cancelled)
    {
      snapshotPtr.reset();
      decltype(aliases.keys){}.swap(aliases.keys);
      aliases.optError.reset();

      if (cancelled.stop_requested())
      {
        return;
      }

      auto values = Values{};
      {
        auto const transaction = library.readTransaction();
        revision = library.libraryRevision(transaction);
        AO_INVARIANT(revision >= expectedRevision);

        if (revision > expectedRevision)
        {
          return;
        }

        values = collectQuickValues(library, transaction, aliases.cache, cancelled);
      }

      firstAlias = values.size();

      if (policyPtr)
      {
        for (std::size_t index = 0; index < values.size(); ++index)
        {
          if (cancelled.stop_requested())
          {
            return;
          }

          if (policyPtr->canHaveAliases(values[index].value))
          {
            firstAlias = index;
            break;
          }
        }
      }

      if (!cancelled.stop_requested())
      {
        snapshotPtr = std::make_unique<Snapshot>(std::move(values), cancelled);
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

            if (!cancelled.stop_requested())
            {
              APP_LOG_WARN("Quick Filter alias preparation failed: {}", res.error().message);
            }

            co_return;
          }
        }

        aliases.append(it->second, index);
        ++processed;

        if (processed % kAliasBatchSize == 0 && index + 1 < valuesPtr->size())
        {
          co_await runtime->resumeOnWorkerAsync(stopToken);
        }
      }

      if (!cancelled.stop_requested())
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

      if (!cancelled.stop_requested() && workerPtr->snapshotPtr &&
          workerPtr->firstAlias < workerPtr->snapshotPtr->valuesPtr->size())
      {
        auto valuesPtr = workerPtr->snapshotPtr->valuesPtr;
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

  void QuickFilterPreparation::handleChange(std::uint64_t revision, bool tracksChanged)
  {
    if (_phase == Phase::Stopped)
    {
      return;
    }

    _observedRevision = revision;
    bool const queried = std::exchange(_queriedDuringDelivery, false);

    if (tracksChanged)
    {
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
    if (_task || _phase != Phase::Requested || _observedRevision < _workerPtr->revision)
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

    if (_observedRevision != _changes.appliedRevision())
    {
      _phase = Phase::Requested;
      return;
    }

    if (_cancellation.stop_requested() || (_phase == Phase::Requested && !_workerPtr->snapshotPtr))
    {
      startIfNeeded();
      return;
    }

    if (_workerPtr->snapshotPtr)
    {
      _snapshotPtr = std::move(_workerPtr->snapshotPtr);
    }

    AO_INVARIANT(_snapshotPtr);
    _phase = Phase::Ready;
    _ready.emit();
  }
} // namespace ao::rt
