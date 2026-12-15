// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/completion/CompletionService.h>

#include "QuickFilterPreparation.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Executor.h>
#include <ao/async/Runtime.h>
#include <ao/async/Subscription.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/library/Credits.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackView.h>
#include <ao/query/Field.h>
#include <ao/query/FieldIds.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/completion/VocabularyRanking.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/ordering/TextOrderingPolicy.h>
#include <ao/utility/TransparentStringHash.h>

#include <boost/unordered/unordered_flat_map.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ao::rt
{
  namespace
  {
    using ValueFrequencies = boost::unordered_flat_map<std::string_view, std::uint32_t, utility::TransparentStringHash>;

    void countValue(ValueFrequencies& counts, std::string_view value, std::uint32_t frequency = 1)
    {
      if (!value.empty())
      {
        counts[value] += frequency;
      }
    }

    struct TrackCount final
    {
      std::uint32_t frequency = 0;
      TrackId lastTrackId = kInvalidTrackId;
    };

    struct DictionaryCounts final
    {
      static constexpr std::uint32_t kPageSize = 256;
      static constexpr std::size_t kMaxPages = 256;

      struct Page final
      {
        std::uint32_t baseId = 0;
        std::array<TrackCount, kPageSize> counts;
      };

      std::vector<std::unique_ptr<Page>> pages;
      boost::unordered_flat_map<std::uint32_t, TrackCount> overflow;
      std::size_t distinct = 0;

      // CompletionVocabularyBaseline varies retired IDs independently of the live tracks.
      // Size the directory by tracks so dictionary history cannot inflate the page budget.
      DictionaryCounts(std::size_t tracks, std::size_t previousSize)
        : pages{std::min(kMaxPages, std::bit_ceil((tracks / kPageSize) + 1))}
      {
        if (auto const capacity = pages.size() * kPageSize; previousSize > capacity)
        {
          overflow.reserve(previousSize - capacity);
        }
      }

      std::size_t pageIndex(DictionaryId id) const noexcept { return (id.raw() / kPageSize) & (pages.size() - 1); }

      void add(DictionaryId id, TrackId trackId)
      {
        if (id == kInvalidDictionaryId)
        {
          return;
        }

        // The first range to claim a slot keeps it throughout the scan. Colliding ranges
        // use the full ID in the overflow map, so a vote can never move between counters.
        auto const offset = id.raw() % kPageSize;
        auto const baseId = id.raw() - offset;
        auto& pagePtr = pages[pageIndex(id)];

        if (!pagePtr)
        {
          pagePtr = std::make_unique<Page>();
          pagePtr->baseId = baseId;
        }

        auto& count = pagePtr->baseId == baseId ? pagePtr->counts[offset] : overflow[id.raw()];

        // A single pass visits each track once. Repeated credits cast one vote per vocabulary.
        if (count.lastTrackId != trackId)
        {
          count.lastTrackId = trackId;

          if (++count.frequency == 1)
          {
            ++distinct;
          }
        }
      }

      template<typename Visit>
      void forEach(Visit visit) const
      {
        for (auto const& pagePtr : pages)
        {
          if (!pagePtr)
          {
            continue;
          }

          for (std::uint32_t index = 0; index < kPageSize; ++index)
          {
            if (auto const frequency = pagePtr->counts[index].frequency; frequency != 0)
            {
              std::invoke(visit, DictionaryId{pagePtr->baseId + index}, frequency);
            }
          }
        }

        for (auto const& [rawId, count] : overflow)
        {
          std::invoke(visit, DictionaryId{rawId}, count.frequency);
        }
      }
    };

    bool hasTrackChanges(LibraryChangeSet const& changeSet)
    {
      return changeSet.libraryReset || !changeSet.tracksInserted.empty() || !changeSet.tracksDeleted.empty() ||
             !changeSet.tracksMutated.empty();
    }

    void validateAggregateFields(std::span<TrackField const> fields)
    {
      for (std::size_t index = 0; index < fields.size(); ++index)
      {
        auto const field = fields[index];
        auto const optQueryField = trackFieldQueryField(field);
        auto const precedingFields = fields.first(index);
        AO_INVARIANT(optQueryField && (field == TrackField::Title || query::isDictionaryField(*optQueryField) ||
                                       query::isCreditField(*optQueryField)));
        AO_INVARIANT(std::ranges::find(precedingFields, field) == precedingFields.end());
      }
    }
  } // namespace

  CompletionService::CompletionService(library::MusicLibrary const& library,
                                       LibraryChanges const& changes,
                                       TextOrderingPolicy const* textOrderingPolicy,
                                       CompletionAliasPolicy const* completionAliasPolicy,
                                       async::Runtime* preparationRuntime)
    : _library{library}
    , _changes{changes}
    , _preparationRuntime{preparationRuntime}
    , _textOrderingPolicy{textOrderingPolicy}
    , _completionAliasPolicy{completionAliasPolicy}
    , _ownerThread{std::this_thread::get_id()}
    , _libraryChangeSubscription{
        changes.onChanged(
          [this](LibraryChangeSet const& changeSet)
          {
            requireOwnerThread();

            bool const tracksChanged = hasTrackChanges(changeSet);
            _snapshotDirty = _snapshotDirty || tracksChanged;

            if (_quickPreparationPtr)
            {
              _quickPreparationPtr->handleChange(changeSet.libraryRevision, tracksChanged);
            }
          }),
      }
  {
    for (auto const& definition : trackFieldDefinitions())
    {
      AO_INVARIANT(!definition.valueCompletion || supportsTrackFieldValueCompletion(definition.field));
    }
  }

  CompletionService::~CompletionService()
  {
    stopQuickPreparation();
  }

  void CompletionService::enableQuickPreparation(std::unique_ptr<CompletionAliasPolicy> workerPolicyPtr)
  {
    requireOwnerThread();
    AO_EXPECTS(!_quickPreparationPtr && _preparationRuntime != nullptr);
    AO_EXPECTS(_preparationRuntime->callbackExecutor().isCurrent());
    AO_EXPECTS((workerPolicyPtr != nullptr) == (_completionAliasPolicy != nullptr));
    _quickPreparationPtr =
      std::make_shared<QuickFilterPreparation>(_library, _changes, *_preparationRuntime, std::move(workerPolicyPtr));
  }

  async::Subscription CompletionService::onQuickReady(compat::MoveOnlyFunction<void()> observer)
  {
    requireOwnerThread();
    return _quickPreparationPtr ? _quickPreparationPtr->onReady(std::move(observer)) : async::Subscription{};
  }

  async::Subscription CompletionService::onQuickInvalidated(compat::MoveOnlyFunction<void()> observer)
  {
    requireOwnerThread();
    AO_EXPECTS(observer);
    return _changes.onChanged(
      [observer = std::move(observer)](LibraryChangeSet const& changeSet) mutable
      {
        if (hasTrackChanges(changeSet))
        {
          observer();
        }
      });
  }

  void CompletionService::stopQuickPreparation() noexcept
  {
    if (_quickPreparationPtr)
    {
      requireOwnerThread();
      _quickPreparationPtr->stop();
    }

    _preparationRuntime = nullptr;
  }

  void CompletionService::requireOwnerThread() const
  {
    AO_EXPECTS(std::this_thread::get_id() == _ownerThread,
               "CompletionService accessed off its owning thread; vocabulary caches are not synchronized");
  }

  std::span<VocabularyEntry const> CompletionService::tags()
  {
    return vocabularyEntries(Vocabulary::Tags);
  }

  std::span<VocabularyEntry const> CompletionService::customKeys()
  {
    return vocabularyEntries(Vocabulary::CustomKeys);
  }

  std::span<VocabularyEntry const> CompletionService::valuesFor(TrackField field)
  {
    requireOwnerThread();

    if (!supportsTrackFieldValueCompletion(field))
    {
      return {};
    }

    if (auto const optVocabulary = categoryVocabulary(field); optVocabulary)
    {
      return vocabularyEntries(*optVocabulary);
    }

    ensureSnapshot();

    auto& values = trackFieldArrayAt(_values, field);

    if (auto& ready = trackFieldArrayAt(_valuesReady, field); !ready)
    {
      values = sortedDictionaryVocabulary(trackFieldArrayAt(_valueFrequencies, field));
      ready = true;
    }

    return values;
  }

  std::span<VocabularyEntry const> CompletionService::creditNames()
  {
    return vocabularyEntries(Vocabulary::CreditNames);
  }

  std::span<VocabularyEntry const> CompletionService::creditNames(library::CreditKind kind)
  {
    return vocabularyEntries(creditVocabulary(kind));
  }

  std::span<VocabularyEntry const> CompletionService::creditRoles()
  {
    return vocabularyEntries(Vocabulary::CreditRoles);
  }

  CompletionService::Vocabulary CompletionService::creditVocabulary(library::CreditKind kind)
  {
    AO_EXPECTS(library::isValidCreditKind(kind), "Invalid credit completion kind");
    return static_cast<Vocabulary>(static_cast<std::size_t>(Vocabulary::FirstKindNames) +
                                   static_cast<std::size_t>(kind));
  }

  std::optional<CompletionService::Vocabulary> CompletionService::categoryVocabulary(TrackField field)
  {
    if (auto const optKind = creditKindForTrackField(field); optKind)
    {
      return creditVocabulary(*optKind);
    }

    return std::nullopt;
  }

  CompletionService::VocabularyCache& CompletionService::vocabularyCache(Vocabulary vocabulary)
  {
    return _vocabularies[static_cast<std::size_t>(vocabulary)];
  }

  std::span<VocabularyEntry const> CompletionService::vocabularyEntries(Vocabulary vocabulary)
  {
    requireOwnerThread();
    ensureSnapshot();
    auto& cache = vocabularyCache(vocabulary);

    if (!cache.ready)
    {
      cache.entries = sortedDictionaryVocabulary(cache.frequencies);
      cache.ready = true;
    }

    return cache.entries;
  }

  std::span<CompletionService::DictionaryFrequency const> CompletionService::fieldFrequencies(TrackField field)
  {
    if (auto const optVocabulary = categoryVocabulary(field); optVocabulary)
    {
      return vocabularyCache(*optVocabulary).frequencies;
    }

    return trackFieldArrayAt(_valueFrequencies, field);
  }

  std::span<VocabularyEntry const> CompletionService::aggregateValues(TrackValueVocabularySpec spec)
  {
    requireOwnerThread();

    if (!std::ranges::equal(spec.fields, _aggregateFields) || spec.includeTags != _aggregateIncludesTags)
    {
      validateAggregateFields(spec.fields);
      _aggregateFields.assign(spec.fields.begin(), spec.fields.end());
      _aggregateIncludesTags = spec.includeTags;
      _aggregateValuesReady = false;
    }

    if (_aggregateFields.empty() && !_aggregateIncludesTags)
    {
      _aggregateValues.clear();
      _aggregateValuesReady = true;
      return _aggregateValues;
    }

    ensureSnapshot();

    if (!_aggregateValuesReady)
    {
      materializeAggregateValues();
    }

    return _aggregateValues;
  }

  void CompletionService::ensureSnapshot()
  {
    if (_snapshotDirty)
    {
      rebuildSnapshot();
      _snapshotDirty = false;
    }
  }

  void CompletionService::rebuildSnapshot()
  {
    struct FieldSource final
    {
      TrackField field;
      query::Field queryField;
      DictionaryCounts counts;
    };

    auto const transaction = _library.readTransaction();
    auto const reader = _library.tracks().reader(transaction);
    // Inline titles borrow the read transaction until copied into the snapshot.
    auto titleCounts = ValueFrequencies{};
    // The validated store guarantees matching hot/cold counts; reserve for the first build too.
    auto const tracks = reader.entryCount();
    titleCounts.reserve(tracks);
    auto vocabularyCounts = std::vector<DictionaryCounts>{};
    vocabularyCounts.reserve(kVocabularyCount);

    for (auto const& cache : _vocabularies)
    {
      vocabularyCounts.emplace_back(tracks, cache.frequencies.size());
    }

    auto const countsFor = [&](Vocabulary vocabulary) -> DictionaryCounts&
    { return vocabularyCounts[static_cast<std::size_t>(vocabulary)]; };
    auto fieldSources = std::vector<FieldSource>{};

    for (auto const& definition : trackFieldDefinitions())
    {
      if (definition.optQueryField && query::isDictionaryField(*definition.optQueryField))
      {
        fieldSources.push_back(FieldSource{
          .field = definition.field,
          .queryField = *definition.optQueryField,
          .counts = DictionaryCounts{tracks, trackFieldArrayAt(_valueFrequencies, definition.field).size()},
        });
      }
    }

    for (auto const& [trackId, view] : reader)
    {
      if (!view.isHotValid() || !view.isColdValid())
      {
        continue;
      }

      countValue(titleCounts, view.metadata().title());

      for (auto& source : fieldSources)
      {
        source.counts.add(query::dictionaryFieldId(view, source.queryField), trackId);
      }

      for (auto const tagId : view.tags())
      {
        countsFor(Vocabulary::Tags).add(tagId, trackId);
      }

      for (auto const dictionaryId : view.customMetadata() | std::views::keys)
      {
        countsFor(Vocabulary::CustomKeys).add(dictionaryId, trackId);
      }

      for (auto const& credit : view.performance().credits())
      {
        auto const kind = static_cast<library::CreditKind>(credit.kind);
        countsFor(Vocabulary::CreditNames).add(credit.nameId, trackId);
        countsFor(Vocabulary::CreditRoles).add(credit.roleId, trackId);
        countsFor(creditVocabulary(kind)).add(credit.nameId, trackId);
      }
    }

    auto const compress = [](DictionaryCounts const& counts)
    {
      auto frequencies = std::vector<DictionaryFrequency>{};
      frequencies.reserve(counts.distinct);

      counts.forEach([&](DictionaryId id, std::uint32_t frequency)
                     { frequencies.push_back(DictionaryFrequency{.id = id, .frequency = frequency}); });

      return frequencies;
    };

    auto titleFrequencies = std::vector<VocabularyEntry>{};
    titleFrequencies.reserve(titleCounts.size());

    for (auto const& [value, frequency] : titleCounts)
    {
      titleFrequencies.push_back(VocabularyEntry{.value = std::string{value}, .frequency = frequency});
    }

    auto valueFrequencies = std::array<std::vector<DictionaryFrequency>, kTrackFieldCount>{};

    for (auto const& source : fieldSources)
    {
      trackFieldArrayAt(valueFrequencies, source.field) = compress(source.counts);
    }

    // Retire every span borrower before evicting aliases.
    for (auto& cache : _vocabularies)
    {
      cache.entries.clear();
    }

    _aggregateValues.clear();

    for (auto& values : _values)
    {
      values.clear();
    }

    _titleFrequencies = std::move(titleFrequencies);

    for (std::size_t index = 0; index < vocabularyCounts.size(); ++index)
    {
      _vocabularies[index].frequencies = compress(vocabularyCounts[index]);
      _vocabularies[index].ready = false;
    }

    _valueFrequencies = std::move(valueFrequencies);

    _aggregateValuesReady = false;
    _valuesReady.fill(false);

    std::size_t unmatched = 0;

    for (auto& [text, record] : _aliases)
    {
      record.live = titleCounts.contains(text);

      if (!record.live)
      {
        ++unmatched;
      }
    }

    if (unmatched != 0)
    {
      pruneAliases(unmatched);
    }
  }

  void CompletionService::pruneAliases(std::size_t unmatchedByTitle)
  {
    // Forward lookups read the published prefix without waiting for a writer preparing the reverse index.
    auto remaining = unmatchedByTitle;
    auto const& dictionary = _library.dictionary();
    auto const markLive = [&](std::span<DictionaryFrequency const> frequencies)
    {
      for (auto const& entry : frequencies)
      {
        if (remaining == 0)
        {
          break;
        }

        if (auto const it = _aliases.find(dictionary.getOrDefault(entry.id)); it != _aliases.end() && !it->second.live)
        {
          it->second.live = true;
          --remaining;
        }
      }
    };

    // CreditNames already covers every per-kind name.
    for (auto const& cache : std::span{_vocabularies}.first(static_cast<std::size_t>(Vocabulary::FirstKindNames)))
    {
      markLive(cache.frequencies);
    }

    for (auto const& frequencies : _valueFrequencies)
    {
      markLive(frequencies);
    }

    if (remaining == 0)
    {
      return;
    }

    std::erase_if(_aliases, [](auto const& record) { return !record.second.live; });

    if (_aliases.size() < _aliases.bucket_count() / 4)
    {
      _aliases.rehash(0);
    }
  }

  std::vector<VocabularyEntry> CompletionService::sortedDictionaryVocabulary(
    std::span<DictionaryFrequency const> frequencies)
  {
    auto const& dictionary = _library.dictionary();
    auto entries = std::vector<VocabularyEntry>{};
    entries.reserve(frequencies.size());

    for (auto const& entry : frequencies)
    {
      if (auto const value = dictionary.getOrDefault(entry.id); !value.empty())
      {
        entries.push_back(VocabularyEntry{
          .value = std::string{value},
          .frequency = entry.frequency,
          .aliases = aliasesFor(value),
        });
      }
    }

    sortVocabularyByFrequency(entries,
                              _textOrderingPolicy,
                              &VocabularyEntry::value,
                              &VocabularyEntry::frequency,
                              [](Result<> const& keyRes)
                              {
                                AO_INVARIANT(keyRes.has_value(),
                                             "Admitted completion text failed locale sort-key derivation: {}",
                                             keyRes.error().message);
                              });
    return entries;
  }

  std::span<std::string const> CompletionService::aliasesFor(std::string_view const text)
  {
    if (_completionAliasPolicy == nullptr || !_completionAliasPolicy->canHaveAliases(text))
    {
      return {};
    }

    if (auto const it = _aliases.find(text); it != _aliases.end())
    {
      return it->second.aliases;
    }

    auto record = AliasRecord{};
    auto const res = _completionAliasPolicy->makeAliasesInto(record.aliases, text);
    AO_INVARIANT(res.has_value(), "Admitted completion text failed alias derivation: {}", res.error().message);
    return _aliases.emplace(std::string{text}, std::move(record)).first->second.aliases;
  }

  void CompletionService::materializeAggregateValues()
  {
    auto const& tagFrequencies = vocabularyCache(Vocabulary::Tags).frequencies;
    std::size_t entryCount = _aggregateIncludesTags ? tagFrequencies.size() : 0;

    auto titles = std::span<VocabularyEntry const>{};

    for (auto const field : _aggregateFields)
    {
      if (field == TrackField::Title)
      {
        titles = _titleFrequencies;
      }
      else
      {
        entryCount += fieldFrequencies(field).size();
      }
    }

    auto counts = ValueFrequencies{};
    counts.reserve(entryCount);

    auto const& dictionary = _library.dictionary();

    for (auto const field : _aggregateFields)
    {
      if (field == TrackField::Title)
      {
        continue;
      }

      for (auto const& entry : fieldFrequencies(field))
      {
        countValue(counts, dictionary.getOrDefault(entry.id), entry.frequency);
      }
    }

    if (_aggregateIncludesTags)
    {
      for (auto const& entry : tagFrequencies)
      {
        countValue(counts, dictionary.getOrDefault(entry.id), entry.frequency);
      }
    }

    auto values = std::vector<VocabularyEntry>{};
    values.reserve(counts.size() + titles.size());

    for (auto const& title : titles)
    {
      auto frequency = title.frequency;

      if (auto const it = counts.find(title.value); it != counts.end())
      {
        frequency += it->second;
        counts.erase(it);
      }

      values.push_back(
        VocabularyEntry{.value = title.value, .frequency = frequency, .aliases = aliasesFor(title.value)});
    }

    for (auto const& [value, frequency] : counts)
    {
      values.push_back(VocabularyEntry{
        .value = std::string{value},
        .frequency = frequency,
        .aliases = aliasesFor(value),
      });
    }

    _aggregateValues = std::move(values);
    _aggregateValuesReady = true;
  }

  void CompletionService::setTextOrderingPolicy(std::shared_ptr<TextOrderingPolicy const> policyPtr)
  {
    requireOwnerThread();
    _updatedTextOrderingPolicyPtr = std::move(policyPtr);
    _textOrderingPolicy = _updatedTextOrderingPolicyPtr.get();

    // Preserve frequencies and aliases; only materialized ordering is stale.
    for (auto& cache : _vocabularies)
    {
      cache.ready = false;
    }

    _valuesReady.fill(false);
  }
} // namespace ao::rt
