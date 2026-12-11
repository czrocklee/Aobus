// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/completion/CompletionService.h>

#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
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
#include <boost/unordered/unordered_flat_set.hpp>

#include <algorithm>
#include <array>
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
#include <utility>
#include <vector>

namespace ao::rt
{
  namespace
  {
    using OwnedValueFrequencies =
      boost::unordered_flat_map<std::string, std::uint32_t, utility::TransparentStringHash, std::equal_to<>>;

    void countValue(OwnedValueFrequencies& counts, std::string_view value)
    {
      if (value.empty())
      {
        return;
      }

      if (auto const iter = counts.find(value); iter != counts.end())
      {
        ++iter->second;
      }
      else
      {
        counts.emplace(std::string{value}, 1U);
      }
    }

    using DictionaryCounts = boost::unordered_flat_map<std::uint32_t, std::uint32_t>;

    void countDictionaryId(DictionaryCounts& frequencies, DictionaryId id)
    {
      if (id != kInvalidDictionaryId)
      {
        ++frequencies[id.raw()];
      }
    }

    struct CreditDictionaryIds final
    {
      boost::unordered_flat_set<std::uint32_t> names;
      boost::unordered_flat_set<std::uint32_t> roles;
      boost::unordered_flat_set<std::uint32_t> categoryNames;
    };

    template<typename CountsForKind>
    void countTrackCredits(library::PerformanceView const& performance,
                           DictionaryCounts& nameCounts,
                           DictionaryCounts& roleCounts,
                           CreditDictionaryIds& ids,
                           CountsForKind countsForKind)
    {
      ids.names.clear();
      ids.roles.clear();

      for (std::size_t kindIndex = 0; kindIndex < library::kCreditKindCount; ++kindIndex)
      {
        auto const kind = static_cast<library::CreditKind>(kindIndex);
        ids.categoryNames.clear();

        for (auto const& entry : performance.credits(kind))
        {
          ids.names.insert(entry.nameId.raw());
          ids.roles.insert(entry.roleId.raw());
          ids.categoryNames.insert(entry.nameId.raw());
        }

        for (auto const rawId : ids.categoryNames)
        {
          countDictionaryId(std::invoke(countsForKind, kind), DictionaryId{rawId});
        }
      }

      for (auto const rawId : ids.names)
      {
        countDictionaryId(nameCounts, DictionaryId{rawId});
      }

      for (auto const rawId : ids.roles)
      {
        countDictionaryId(roleCounts, DictionaryId{rawId});
      }
    }

    template<typename Frequencies, typename GetAliases>
    std::vector<VocabularyEntry> sortedDictionaryVocabulary(Frequencies const& frequencies,
                                                            library::DictionaryStore const& dictionary,
                                                            TextOrderingPolicy const* textOrderingPolicy,
                                                            GetAliases getAliases)
    {
      auto entries = std::vector<VocabularyEntry>{};
      entries.reserve(frequencies.size());

      for (auto const& entry : frequencies)
      {
        if (auto const value = dictionary.getOrDefault(entry.id); !value.empty())
        {
          entries.push_back(VocabularyEntry{
            .value = std::string{value},
            .frequency = entry.frequency,
            .aliases = std::invoke(getAliases, entry.aliasIndex, value),
          });
        }
      }

      sortVocabularyByFrequency(entries,
                                textOrderingPolicy,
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
                                       CompletionAliasPolicy const* completionAliasPolicy)
    : _library{library}
    , _textOrderingPolicy{textOrderingPolicy}
    , _completionAliasPolicy{completionAliasPolicy}
    , _ownerThread{std::this_thread::get_id()}
    , _libraryChangeSubscription{
        changes.onChanged(
          [this](LibraryChangeSet const& changeSet)
          {
            if (changeSet.libraryReset || !changeSet.tracksInserted.empty() || !changeSet.tracksDeleted.empty() ||
                !changeSet.tracksMutated.empty())
            {
              invalidate();
            }
          }),
      }
  {
    for (auto const& definition : trackFieldDefinitions())
    {
      AO_INVARIANT(!definition.valueCompletion || supportsTrackFieldValueCompletion(definition.field));
    }
  }

  CompletionService::~CompletionService() = default;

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

    if (!trackFieldArrayAt(_valuesReady, field))
    {
      materializeValues(field);
    }

    return trackFieldArrayAt(_values, field);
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
      cache.entries = sortedDictionaryVocabulary(cache.frequencies,
                                                 _library.dictionary(),
                                                 _textOrderingPolicy,
                                                 [this](std::size_t aliasIndex, std::string_view text)
                                                 { return aliasesForDictionary(aliasIndex, text); });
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
      ++_aggregateGeneration;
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

  void CompletionService::invalidate()
  {
    requireOwnerThread();
    _snapshotDirty = true;
  }

  void CompletionService::ensureSnapshot()
  {
    if (_snapshotDirty)
    {
      rebuildSnapshot();
    }
  }

  void CompletionService::rebuildSnapshot()
  {
    struct FieldSource final
    {
      TrackField field;
      query::Field queryField;
    };

    auto const transaction = _library.readTransaction();
    auto const reader = _library.tracks().reader(transaction);
    auto titleCounts = OwnedValueFrequencies{};
    // The validated store guarantees matching hot/cold counts; reserve for the first build too.
    titleCounts.reserve(reader.entryCount());
    auto vocabularyCounts = std::array<DictionaryCounts, kVocabularyCount>{};

    for (std::size_t index = 0; index < vocabularyCounts.size(); ++index)
    {
      vocabularyCounts[index].reserve(_vocabularies[index].frequencies.size());
    }

    auto const countsFor = [&](Vocabulary vocabulary) -> DictionaryCounts&
    { return vocabularyCounts[static_cast<std::size_t>(vocabulary)]; };
    auto creditIds = CreditDictionaryIds{};
    auto valueCounts = std::array<DictionaryCounts, kTrackFieldCount>{};
    auto fieldSources = std::vector<FieldSource>{};

    for (auto const& definition : trackFieldDefinitions())
    {
      if (definition.optQueryField && query::isDictionaryField(*definition.optQueryField))
      {
        fieldSources.push_back(FieldSource{.field = definition.field, .queryField = *definition.optQueryField});
        trackFieldArrayAt(valueCounts, definition.field)
          .reserve(trackFieldArrayAt(_valueFrequencies, definition.field).size());
      }
    }

    for (auto const& [_, view] : reader)
    {
      if (!view.isHotValid() || !view.isColdValid())
      {
        continue;
      }

      countValue(titleCounts, view.metadata().title());

      for (auto const source : fieldSources)
      {
        countDictionaryId(
          trackFieldArrayAt(valueCounts, source.field), query::dictionaryFieldId(view, source.queryField));
      }

      for (auto const tagId : view.tags())
      {
        countDictionaryId(countsFor(Vocabulary::Tags), tagId);
      }

      for (auto const dictionaryId : view.customMetadata() | std::views::keys)
      {
        countDictionaryId(countsFor(Vocabulary::CustomKeys), dictionaryId);
      }

      countTrackCredits(view.performance(),
                        countsFor(Vocabulary::CreditNames),
                        countsFor(Vocabulary::CreditRoles),
                        creditIds,
                        [&](library::CreditKind kind) -> DictionaryCounts&
                        { return countsFor(creditVocabulary(kind)); });
    }

    auto const compress = [](DictionaryCounts const& counts)
    {
      auto frequencies = std::vector<DictionaryFrequency>{};
      frequencies.reserve(counts.size());

      for (auto const& [rawId, frequency] : counts)
      {
        frequencies.push_back(DictionaryFrequency{.id = DictionaryId{rawId}, .frequency = frequency});
      }

      return frequencies;
    };

    auto titleFrequencies = std::vector<VocabularyEntry>{};
    titleFrequencies.reserve(titleCounts.size());

    for (auto const& [value, frequency] : titleCounts)
    {
      titleFrequencies.push_back(VocabularyEntry{.value = value, .frequency = frequency});
    }

    auto valueFrequencies = std::array<std::vector<DictionaryFrequency>, kTrackFieldCount>{};

    for (auto const source : fieldSources)
    {
      trackFieldArrayAt(valueFrequencies, source.field) = compress(trackFieldArrayAt(valueCounts, source.field));
    }

    // Retire every span borrower before replacing the snapshot-owned alias records.
    for (auto& cache : _vocabularies)
    {
      cache.entries.clear();
    }

    _aggregateValues.clear();
    ++_aggregateGeneration;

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

    if (_completionAliasPolicy == nullptr)
    {
      _dictionaryAliases.clear();
      _titleAliases.clear();
      _snapshotDirty = false;
      return;
    }

    auto const collectAliases = [&](std::span<DictionaryFrequency> const frequencies)
    {
      for (auto& entry : frequencies)
      {
        // The alias index is the dictionary id raw value itself: resolved records
        // persist in _dictionaryAliases across rebuilds keyed by that id.
        entry.aliasIndex = entry.id.raw();
      }
    };

    for (auto& cache : _vocabularies)
    {
      collectAliases(cache.frequencies);
    }

    for (auto const source : fieldSources)
    {
      collectAliases(trackFieldArrayAt(_valueFrequencies, source.field));
    }

    auto liveFields = std::vector<TrackField>{};
    liveFields.reserve(fieldSources.size());

    for (auto const source : fieldSources)
    {
      liveFields.push_back(source.field);
    }

    evictStaleAliasRecords(liveFields);
    _snapshotDirty = false;
  }

  void CompletionService::evictStaleAliasRecords(std::span<TrackField const> const fields)
  {
    // Evict records whose id or title text left the library, but only once the
    // caches outgrow the live content by 2x: rebuilding the live sets costs more
    // than the stale records they remove on an ordinary rebuild.
    std::size_t liveIdCount = 0;

    for (auto const& cache : _vocabularies)
    {
      liveIdCount += cache.frequencies.size();
    }

    for (auto const field : fields)
    {
      liveIdCount += trackFieldArrayAt(_valueFrequencies, field).size();
    }

    if (_dictionaryAliases.size() > 2 * liveIdCount)
    {
      auto liveDictionaryIds = boost::unordered_flat_set<std::uint32_t>{};
      liveDictionaryIds.reserve(liveIdCount);
      auto const collectLiveIds = [&](std::span<DictionaryFrequency const> const frequencies)
      {
        for (auto const& entry : frequencies)
        {
          liveDictionaryIds.insert(entry.id.raw());
        }
      };

      for (auto const& cache : _vocabularies)
      {
        collectLiveIds(cache.frequencies);
      }

      for (auto const field : fields)
      {
        collectLiveIds(trackFieldArrayAt(_valueFrequencies, field));
      }

      erase_if(_dictionaryAliases, [&](auto const& pair) { return !liveDictionaryIds.contains(pair.first); });
    }

    if (_titleAliases.size() > 2 * _titleFrequencies.size())
    {
      // Views borrow the live title strings, so eviction allocates nothing per rebuild.
      auto liveTitles = boost::unordered_flat_set<std::string_view, utility::TransparentStringHash, std::equal_to<>>{};
      liveTitles.reserve(_titleFrequencies.size());

      for (auto const& entry : _titleFrequencies)
      {
        liveTitles.insert(entry.value);
      }

      erase_if(_titleAliases, [&](auto const& pair) { return !liveTitles.contains(pair.first); });
    }
  }

  void CompletionService::materializeValues(TrackField field)
  {
    trackFieldArrayAt(_values, field) =
      sortedDictionaryVocabulary(trackFieldArrayAt(_valueFrequencies, field),
                                 _library.dictionary(),
                                 _textOrderingPolicy,
                                 [this](std::size_t const aliasIndex, std::string_view const text)
                                 { return aliasesForDictionary(aliasIndex, text); });
    trackFieldArrayAt(_valuesReady, field) = true;
  }

  std::span<std::string const> CompletionService::aliasesForDictionary(std::size_t const dictionaryIdRaw,
                                                                       std::string_view const text)
  {
    if (_completionAliasPolicy == nullptr)
    {
      return {};
    }

    return _dictionaryAliases[static_cast<std::uint32_t>(dictionaryIdRaw)].resolve(*_completionAliasPolicy, text);
  }

  std::span<std::string const> CompletionService::aliasesForTitle(std::string_view const text)
  {
    if (_completionAliasPolicy == nullptr)
    {
      return {};
    }

    // Heterogeneous find first: a cached title must not allocate a key per lookup.
    if (auto const it = _titleAliases.find(text); it != _titleAliases.end())
    {
      return it->second.resolve(*_completionAliasPolicy, text);
    }

    return _titleAliases.try_emplace(std::string{text}).first->second.resolve(*_completionAliasPolicy, text);
  }

  std::span<std::string const> CompletionService::aliasesFor(AliasHandle const handle, std::string_view const text)
  {
    switch (handle.source)
    {
      case AliasSource::Dictionary: return aliasesForDictionary(handle.index, text);
      case AliasSource::Title: return aliasesForTitle(text);
    }

    AO_FATAL("Unhandled completion alias source");
  }

  std::span<std::string const> CompletionService::AliasRecord::resolve(CompletionAliasPolicy const& policy,
                                                                       std::string_view const text)
  {
    if (!_resolved || _resolvedText != text)
    {
      auto const res = policy.makeAliasesInto(_values, text);
      AO_INVARIANT(res.has_value(), "Admitted completion text failed alias derivation: {}", res.error().message);
      _resolvedText.assign(text);
      _resolved = true;
    }

    return _values;
  }

  void CompletionService::materializeAggregateValues()
  {
    struct AggregateValue final
    {
      std::uint32_t frequency = 0;
      AliasHandle aliasHandle;
    };

    using OwnedAggregateValues =
      boost::unordered_flat_map<std::string, AggregateValue, utility::TransparentStringHash, std::equal_to<>>;

    auto const& tagFrequencies = vocabularyCache(Vocabulary::Tags).frequencies;
    std::size_t entryCount = _aggregateIncludesTags ? tagFrequencies.size() : 0;

    for (auto const field : _aggregateFields)
    {
      entryCount += field == TrackField::Title ? _titleFrequencies.size() : fieldFrequencies(field).size();
    }

    auto counts = OwnedAggregateValues{};
    counts.reserve(entryCount);
    auto const addAggregateValue =
      [&](std::string_view const value, std::uint32_t const frequency, AliasHandle const aliasHandle)
    {
      if (value.empty())
      {
        return;
      }

      if (auto const iter = counts.find(value); iter != counts.end())
      {
        iter->second.frequency += frequency;

        if (aliasHandle.source == AliasSource::Dictionary && iter->second.aliasHandle.source != AliasSource::Dictionary)
        {
          iter->second.aliasHandle = aliasHandle;
        }
      }
      else
      {
        counts.emplace(std::string{value}, AggregateValue{.frequency = frequency, .aliasHandle = aliasHandle});
      }
    };

    auto const& dictionary = _library.dictionary();

    for (auto const field : _aggregateFields)
    {
      if (field == TrackField::Title)
      {
        for (std::size_t index = 0; index < _titleFrequencies.size(); ++index)
        {
          auto const& entry = _titleFrequencies[index];
          addAggregateValue(entry.value, entry.frequency, AliasHandle{.source = AliasSource::Title, .index = index});
        }

        continue;
      }

      for (auto const& entry : fieldFrequencies(field))
      {
        addAggregateValue(dictionary.getOrDefault(entry.id),
                          entry.frequency,
                          AliasHandle{.source = AliasSource::Dictionary, .index = entry.aliasIndex});
      }
    }

    if (_aggregateIncludesTags)
    {
      for (auto const& entry : tagFrequencies)
      {
        addAggregateValue(dictionary.getOrDefault(entry.id),
                          entry.frequency,
                          AliasHandle{.source = AliasSource::Dictionary, .index = entry.aliasIndex});
      }
    }

    auto values = std::vector<VocabularyEntry>{};
    values.reserve(counts.size());

    for (auto const& [value, aggregate] : counts)
    {
      values.push_back(VocabularyEntry{
        .value = value,
        .frequency = aggregate.frequency,
        .aliases = aliasesFor(aggregate.aliasHandle, value),
      });
    }

    _aggregateValues = std::move(values);
    _aggregateValuesReady = true;
    ++_aggregateGeneration;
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

    _aggregateValuesReady = false;
    ++_aggregateGeneration;
    _valuesReady.fill(false);
  }
} // namespace ao::rt
