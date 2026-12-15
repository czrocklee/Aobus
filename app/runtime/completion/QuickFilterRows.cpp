// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "QuickFilterRows.h"

#include "QuickFilterIndex.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackView.h>
#include <ao/query/Field.h>
#include <ao/query/FieldIds.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/QuickFilterMatcher.h>
#include <ao/utility/TransparentStringHash.h>

#include <boost/unordered/unordered_flat_map.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace ao::rt
{
  namespace
  {
    constexpr std::size_t kRowBytes = std::size_t{48} * 1024 * 1024;
    constexpr std::size_t kMaxChangedTerms = 256;
    constexpr std::size_t kMaxChangedBytes = std::size_t{1024} * 1024;
    constexpr std::uint32_t kNoTitle = std::numeric_limits<std::uint32_t>::max();

    struct ValueCount final
    {
      std::uint32_t frequency = 0;
      std::uint32_t titleOrdinal = kNoTitle;
    };

    using ValueCounts = boost::unordered_flat_map<std::string_view, ValueCount, utility::TransparentStringHash>;
    using DictionaryVotes = boost::unordered_flat_map<std::uint32_t, std::uint32_t>;
    using TitleOrder = std::vector<std::string_view>;

    auto quickDictionaryFields()
    {
      static_assert(std::ranges::count(kQuickFilterFields, TrackField::Title) == 1);
      auto fields = std::array<query::Field, kQuickFilterFields.size() - 1>{};
      std::size_t index = 0;

      for (auto const field : kQuickFilterFields)
      {
        if (field != TrackField::Title)
        {
          auto const optField = trackFieldQueryField(field);
          AO_INVARIANT(optField && query::isDictionaryField(*optField));
          fields[index++] = *optField;
        }
      }

      return fields;
    }

    template<typename Vote>
    void visitDictionaryVotes(library::TrackView const& view, std::span<query::Field const> fields, Vote vote)
    {
      // Admitted tags are unique and nonzero. An ID in two fields or a field and a tag casts two votes.
      for (auto const field : fields)
      {
        if (auto const id = query::dictionaryFieldId(view, field); id != kInvalidDictionaryId)
        {
          vote(id);
        }
      }

      for (auto const id : view.tags())
      {
        vote(id);
      }
    }

    bool matchesDictionaryVotes(library::TrackView const& view,
                                std::span<query::Field const> fields,
                                std::span<DictionaryId const> remaining)
    {
      bool equal = true;
      visitDictionaryVotes(view,
                           fields,
                           [&](DictionaryId id)
                           {
                             if (remaining.empty() || remaining.front() != id)
                             {
                               equal = false;
                               return;
                             }

                             remaining = remaining.subspan(1);
                           });
      return equal && remaining.empty();
    }

    std::uint32_t countTitle(ValueCounts& counts,
                             std::string_view title,
                             bool recording,
                             std::optional<TitleOrder>& optTitleOrder)
    {
      if (title.empty())
      {
        return kNoTitle;
      }

      auto& count = counts[title];

      if (recording && count.frequency == 0)
      {
        count.titleOrdinal = static_cast<std::uint32_t>(counts.size() - 1);

        if (optTitleOrder)
        {
          optTitleOrder->push_back(title);
        }
      }

      ++count.frequency;
      return count.titleOrdinal;
    }

    void mergeDictionaryVotes(ValueCounts& counts,
                              DictionaryVotes const& votes,
                              library::DictionaryStore const& dictionary,
                              std::stop_token cancelled)
    {
      counts.reserve(counts.size() + votes.size());

      for (auto const& [id, frequency] : votes)
      {
        if (cancelled.stop_requested())
        {
          return;
        }

        if (auto const text = dictionary.getOrDefault(DictionaryId{id}); !text.empty())
        {
          counts[text].frequency += frequency;
        }
      }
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

    std::vector<VocabularyEntry> materializeValues(ValueCounts const& counts,
                                                   std::size_t titles,
                                                   std::optional<TitleOrder> const& optTitleOrder,
                                                   bool recording,
                                                   std::stop_token cancelled)
    {
      if (cancelled.stop_requested())
      {
        return {};
      }

      // Inline title bytes are borrowed from the read transaction, not the append-only dictionary.
      auto values = std::vector<VocabularyEntry>{};
      values.reserve(counts.size() + (recording ? kMaxChangedTerms : 0));

      if (optTitleOrder)
      {
        for (auto const text : *optTitleOrder)
        {
          if (cancelled.stop_requested())
          {
            return {};
          }

          values.push_back({.value = std::string{text}, .frequency = 1});
        }
      }
      else if (recording)
      {
        values.resize(titles);
      }

      for (auto const& [text, count] : counts)
      {
        if (cancelled.stop_requested())
        {
          return {};
        }

        if (!recording || count.titleOrdinal == kNoTitle)
        {
          values.push_back({.value = std::string{text}, .frequency = count.frequency});
        }
        else if (!optTitleOrder)
        {
          values[count.titleOrdinal] = {.value = std::string{text}, .frequency = count.frequency};
        }
        else if (count.frequency != 1)
        {
          values[count.titleOrdinal].frequency = count.frequency;
        }
      }

      return values;
    }
  } // namespace

  std::vector<VocabularyEntry> QuickFilterRows::collect(library::MusicLibrary const& library,
                                                        library::ReadTransaction const& transaction,
                                                        QuickFilterAliases::Cache& cache,
                                                        std::stop_token cancelled)
  {
    if (cancelled.stop_requested())
    {
      return {};
    }

    auto const fields = quickDictionaryFields();
    auto const reader = library.tracks().reader(transaction);
    auto const tracks = reader.entryCount();
    auto counts = ValueCounts{};
    counts.reserve(tracks);
    auto votes = DictionaryVotes{};
    auto optTitleOrder = std::optional<TitleOrder>{};
    // Each recorded vote occupies a row or an ID, bounding frequencies, offsets and title ordinals.
    static_assert((kRowBytes / std::min(sizeof(Row), sizeof(DictionaryId))) + kMaxChangedTerms < kNoTitle);
    bool recording = tracks != 0 && tracks <= kRowBytes / sizeof(Row);
    std::size_t slots = 0;

    if (recording)
    {
      _rows.reserve(tracks);
      auto const remaining = kRowBytes - (tracks * sizeof(Row));
      slots = remaining / sizeof(DictionaryId);

      // Staging titles avoids scattered writes in hash order. Row ordinals survive dropping these views for ID growth.
      if (tracks <= remaining / sizeof(std::string_view))
      {
        optTitleOrder.emplace().reserve(tracks);
      }
    }

    auto const disableRows = [&]
    {
      recording = false;
      decltype(_rows){}.swap(_rows);
      decltype(_ids){}.swap(_ids);
      optTitleOrder.reset();
    };
    auto const vote = [&](DictionaryId id)
    {
      ++votes[id.raw()];

      if (recording && !tryAppendId(id, slots, optTitleOrder))
      {
        disableRows();
      }
    };

    for (auto const& [track, view] : reader)
    {
      if (cancelled.stop_requested())
      {
        return {};
      }

      if (recording && (track == kInvalidTrackId || (!_rows.empty() && track <= _rows.back().track)))
      {
        disableRows();
      }

      auto const ordinal = countTitle(counts, view.metadata().title(), recording, optTitleOrder);

      if (recording)
      {
        _rows.push_back({.track = track, .title = ordinal, .firstId = static_cast<std::uint32_t>(_ids.size())});
      }

      visitDictionaryVotes(view, fields, vote);
    }

    auto const titles = counts.size();
    mergeDictionaryVotes(counts, votes, library.dictionary(), cancelled);
    DictionaryVotes{}.swap(votes);
    pruneAliases(cache, counts, cancelled);
    return materializeValues(counts, titles, optTitleOrder, recording, cancelled);
  }

  bool QuickFilterRows::tryRepair(library::MusicLibrary const& library,
                                  library::ReadTransaction const& transaction,
                                  std::span<TrackId const> pending,
                                  std::vector<VocabularyEntry>& values,
                                  QuickFilterIndex& index,
                                  QuickFilterAliases::Cache& cache,
                                  std::stop_token cancelled)
  {
    if (_rows.empty() || pending.empty() || cancelled.stop_requested())
    {
      return false;
    }

    auto const reader = library.tracks().reader(transaction);

    if (reader.entryCount() != _rows.size())
    {
      return false;
    }

    auto const fields = quickDictionaryFields();
    auto retired = std::array<std::uint32_t, kMaxChangedTerms>{};
    std::size_t retiredCount = 0;

    for (auto const track : pending)
    {
      if (cancelled.stop_requested())
      {
        return false;
      }

      auto const row = std::ranges::lower_bound(_rows, track, {}, &Row::track);

      if (row == _rows.end() || row->track != track)
      {
        return false;
      }

      auto const optView = reader.get(track);

      if (!optView)
      {
        return false;
      }

      // A mutation carries no field mask. Published dictionary IDs are immutable, so identical runs
      // prove every non-title contribution is unchanged without retaining the Track or its text.
      auto const end = row + 1 == _rows.end() ? _ids.size() : (row + 1)->firstId;
      auto const ids = std::span<DictionaryId const>{_ids}.subspan(row->firstId, end - row->firstId);

      auto const oldTitle = row->title;

      if (!matchesDictionaryVotes(*optView, fields, ids) ||
          !tryReplaceTitle(*row, optView->metadata().title(), values, index))
      {
        return false;
      }

      if (oldTitle != kNoTitle && values[oldTitle].frequency == 0)
      {
        if (!tryCharge(values[oldTitle].value.size()))
        {
          return false;
        }

        retired[retiredCount++] = oldTitle;
      }
    }

    if (cancelled.stop_requested())
    {
      return false;
    }

    // A later row can force a rebuild that still needs a provisionally retired spelling.
    for (auto const ordinal : std::span<std::uint32_t const>{retired}.first(retiredCount))
    {
      cache.erase(values[ordinal].value);
    }

    return true;
  }

  bool QuickFilterRows::tryAppendId(DictionaryId id, std::size_t slots, std::optional<TitleOrder>& optTitleOrder)
  {
    auto const used = _ids.size();

    if (used >= slots)
    {
      return false;
    }

    if (used == _ids.capacity())
    {
      // Both allocations coexist while reserve moves the old IDs.
      auto const available = slots - used;

      if (used >= available)
      {
        return false;
      }

      constexpr std::size_t kSampleIds = 1024;
      constexpr std::size_t kMaxEstimatedIdsPerTrack = 12;
      auto const estimate = used == 0
                              ? std::min(kSampleIds, _rows.capacity())
                              : _rows.capacity() * std::min(kMaxEstimatedIdsPerTrack, (used / _rows.size()) + 2);
      auto const requested = std::min(available, std::max(2 * used, estimate));

      if (optTitleOrder &&
          optTitleOrder->capacity() * sizeof(std::string_view) > (available - requested) * sizeof(DictionaryId))
      {
        optTitleOrder.reset();
      }

      _ids.reserve(requested);
    }

    _ids.push_back(id);
    return true;
  }

  bool QuickFilterRows::tryReplaceTitle(Row& row,
                                        std::string_view title,
                                        std::vector<VocabularyEntry>& values,
                                        QuickFilterIndex& index)
  {
    auto const oldTitle = row.title == kNoTitle ? std::string_view{} : std::string_view{values[row.title].value};

    if (oldTitle == title)
    {
      return true;
    }

    if ((!oldTitle.empty() && !index.canRepairValue(oldTitle)) || (!title.empty() && !index.canRepairValue(title)))
    {
      return false;
    }

    if (row.title != kNoTitle)
    {
      auto& previous = values[row.title];

      if (previous.frequency == 0)
      {
        return false;
      }

      --previous.frequency;
      index.refreshRank(values, row.title);
      row.title = kNoTitle;
    }

    if (title.empty())
    {
      return true;
    }

    if (auto const optOrdinal = index.findValue(values, title); optOrdinal)
    {
      auto& frequency = values[*optOrdinal].frequency;

      if (frequency == 0)
      {
        return false;
      }

      ++frequency;
      row.title = static_cast<std::uint32_t>(*optOrdinal);
      index.refreshRank(values, row.title);
      return true;
    }

    if (!tryCharge(title.size()))
    {
      return false;
    }

    row.title = static_cast<std::uint32_t>(values.size());
    values.push_back({.value = std::string{title}, .frequency = 1});
    return true;
  }

  bool QuickFilterRows::tryCharge(std::size_t bytes) noexcept
  {
    if (_changedTerms == kMaxChangedTerms || bytes > kMaxChangedBytes - _changedBytes)
    {
      return false;
    }

    ++_changedTerms;
    _changedBytes += bytes;
    return true;
  }
} // namespace ao::rt
