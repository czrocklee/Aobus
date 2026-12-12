// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "TrackFilterPolicy.h"
#include <ao/query/Expression.h>
#include <ao/query/Serializer.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/CompletionText.h>
#include <ao/rt/completion/CompletionVocabulary.h>
#include <ao/uimodel/library/track/TrackFilter.h>
#include <ao/utility/String.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::uimodel
{
  namespace
  {
    // Completion matching folds ASCII case only and compares every other byte
    // verbatim, so a folded key is exactly the comparison key the matcher uses.
    std::string foldCompletionKey(std::string_view const text)
    {
      auto key = std::string{};
      key.reserve(text.size());

      for (char const ch : text)
      {
        key.push_back(utility::toAsciiLower(ch));
      }

      return key;
    }

    // Word starts after an ASCII non-alphanumeric byte, matching
    // findCompletionWordPrefixInsensitive (a non-ASCII byte is not a delimiter).
    // Only the first kWordKeyLength folded bytes are indexed; longer prefixes are
    // verified against the full value at query time.
    constexpr std::size_t kWordKeyLength = 8;

    bool isCompletionWordStart(std::string_view const candidate, std::size_t const offset)
    {
      auto const previous = static_cast<unsigned char>(candidate[offset - 1]);
      return previous <= utility::kAsciiMax && !utility::isAsciiAlphaNumeric(candidate[offset - 1]);
    }

    constexpr unsigned char kMaxByteValue = 0xFFU;

    std::string prefixSuccessor(std::string_view const prefix)
    {
      auto successor = std::string{prefix};

      while (!successor.empty() && static_cast<unsigned char>(successor.back()) == kMaxByteValue)
      {
        successor.pop_back();
      }

      if (!successor.empty())
      {
        // Increment through unsigned char: ++ on a signed char holding 0x7F overflows.
        successor.back() = static_cast<char>(static_cast<unsigned char>(successor.back()) + 1U);
      }

      return successor;
    }

    template<typename KeyEntries>
    std::pair<std::size_t, std::size_t> prefixRange(KeyEntries const& keyEntries, std::string_view const prefix)
    {
      if (prefix.empty())
      {
        return {0, keyEntries.size()};
      }

      // Project to string_view so each comparison is a view, never a string copy.
      auto const byFirst = [](auto const& keyEntry) { return std::string_view{keyEntry.first}; };
      auto const begin = std::ranges::lower_bound(keyEntries, prefix, std::less<>{}, byFirst);
      auto const successor = prefixSuccessor(prefix);
      auto const end = successor.empty()
                         ? keyEntries.end()
                         : std::ranges::lower_bound(keyEntries, std::string_view{successor}, std::less<>{}, byFirst);
      return {static_cast<std::size_t>(begin - keyEntries.begin()), static_cast<std::size_t>(end - keyEntries.begin())};
    }

    bool isRankedBefore(rt::VocabularyEntry const& lhs, rt::VocabularyEntry const& rhs)
    {
      return lhs.frequency > rhs.frequency || (lhs.frequency == rhs.frequency && lhs.value < rhs.value);
    }

    void insertRanked(std::vector<rt::VocabularyEntry const*>& matches,
                      rt::VocabularyEntry const& entry,
                      std::size_t const limit)
    {
      auto const position = std::ranges::lower_bound(matches,
                                                     &entry,
                                                     [](rt::VocabularyEntry const* lhs, rt::VocabularyEntry const* rhs)
                                                     { return isRankedBefore(*lhs, *rhs); });

      if (matches.size() < limit)
      {
        matches.insert(position, &entry);
      }
      else if (position != matches.end())
      {
        matches.insert(position, &entry);
        matches.pop_back();
      }
    }
  } // namespace

  // Sorted folded-key tables over one materialized aggregate vocabulary. Direct
  // matches are a prefix range over valueKeys; word and alias matches fall back to
  // their own ranges and are verified with the exact matcher, so results are
  // identical to a full scan at a fraction of the cost.
  struct TrackFilterCompleter::PrefixIndex final
  {
    // Identifies one materialized aggregate-vocabulary span by address, size, and
    // the service's aggregate generation.
    struct SpanKey final
    {
      void const* data = nullptr;
      std::size_t size = 0;
      std::uint64_t generation = 0;

      bool operator==(SpanKey const&) const = default;
    };

    std::vector<std::pair<std::string, std::uint32_t>> valueKeys;
    std::vector<std::pair<std::string, std::uint32_t>> wordKeys;
    std::vector<std::pair<std::string, std::uint32_t>> aliasKeys;
    SpanKey indexKey{};
    // Dedup scratch reused across bestMatches stages: one stamp per stage, so no
    // per-keystroke allocation scales with the vocabulary.
    mutable std::vector<std::uint32_t> seenStamps;
    mutable std::uint32_t seenStamp = 0;

    std::uint32_t nextSeenStamp() const
    {
      if (++seenStamp == 0)
      {
        std::ranges::fill(seenStamps, 0);
        ++seenStamp;
      }

      return seenStamp;
    }

    explicit PrefixIndex(std::span<rt::VocabularyEntry const> const vocabulary)
    {
      valueKeys.reserve(vocabulary.size());
      seenStamps.assign(vocabulary.size(), 0);

      for (std::size_t index = 0; index < vocabulary.size(); ++index)
      {
        auto const& entry = vocabulary[index];
        valueKeys.emplace_back(foldCompletionKey(entry.value), static_cast<std::uint32_t>(index));

        for (std::size_t offset = 1; offset < entry.value.size(); ++offset)
        {
          if (!isCompletionWordStart(entry.value, offset))
          {
            continue;
          }

          // Folding is per-byte, so folding the first kWordKeyLength bytes is
          // equivalent to folding the whole suffix and truncating.
          auto key = foldCompletionKey(std::string_view{entry.value}.substr(offset, kWordKeyLength));
          wordKeys.emplace_back(std::move(key), static_cast<std::uint32_t>(index));
        }

        for (auto const& alias : entry.aliases)
        {
          aliasKeys.emplace_back(alias, static_cast<std::uint32_t>(index));
        }
      }

      auto const byKey = [](auto const& lhs, auto const& rhs)
      { return lhs.first != rhs.first ? lhs.first < rhs.first : lhs.second < rhs.second; };
      std::ranges::sort(valueKeys, byKey);
      std::ranges::sort(wordKeys, byKey);
      std::ranges::sort(aliasKeys, byKey);
    }

    std::vector<rt::VocabularyEntry const*> bestMatches(std::span<rt::VocabularyEntry const> const vocabulary,
                                                        std::string_view const prefix,
                                                        std::size_t const limit) const
    {
      auto directMatches = std::vector<rt::VocabularyEntry const*>{};

      auto const foldedPrefix = foldCompletionKey(prefix);
      auto const [directBegin, directEnd] = prefixRange(valueKeys, foldedPrefix);

      // A short prefix can match most of the vocabulary; selecting the top `limit`
      // by rank in one pass beats a sorted insert per candidate.
      if (directEnd - directBegin > limit)
      {
        directMatches.reserve(directEnd - directBegin);

        for (std::size_t position = directBegin; position < directEnd; ++position)
        {
          directMatches.push_back(&vocabulary[valueKeys[position].second]);
        }

        auto const byRank = [](rt::VocabularyEntry const* lhs, rt::VocabularyEntry const* rhs)
        { return isRankedBefore(*lhs, *rhs); };
        std::ranges::nth_element(directMatches, directMatches.begin() + static_cast<std::ptrdiff_t>(limit), byRank);
        directMatches.resize(limit);
        std::ranges::sort(directMatches, byRank);
      }
      else
      {
        directMatches.reserve(limit + 1);

        for (std::size_t position = directBegin; position < directEnd; ++position)
        {
          insertRanked(directMatches, vocabulary[valueKeys[position].second], limit);
        }
      }

      auto matches = std::move(directMatches);
      auto const appendBucket = [&](std::vector<rt::VocabularyEntry const*> const& bucket)
      {
        auto const count = std::min(bucket.size(), limit - matches.size());
        matches.insert(matches.end(), bucket.begin(), bucket.begin() + static_cast<std::ptrdiff_t>(count));
      };

      if (matches.size() < limit)
      {
        appendBucket(collectWordMatches(vocabulary, prefix, foldedPrefix, limit - matches.size()));
      }

      if (matches.size() >= limit)
      {
        return matches;
      }

      auto const optAliasKey = rt::makeCompletionAliasPrefixKey(prefix);

      if (!optAliasKey)
      {
        return matches;
      }

      appendBucket(collectAliasMatches(vocabulary, prefix, *optAliasKey, limit - matches.size()));
      return matches;
    }

    // Word matches fall back from direct prefix hits: the index only keeps the
    // first kWordKeyLength folded bytes of each word, so longer prefixes are
    // verified with the exact matcher against the full value.
    std::vector<rt::VocabularyEntry const*> collectWordMatches(std::span<rt::VocabularyEntry const> const vocabulary,
                                                               std::string_view const prefix,
                                                               std::string_view const foldedPrefix,
                                                               std::size_t const limit) const
    {
      auto wordPrefix = std::string{foldedPrefix};
      wordPrefix.resize(std::min(wordPrefix.size(), kWordKeyLength));
      auto const [wordBegin, wordEnd] = prefixRange(wordKeys, wordPrefix);

      if (wordBegin == wordEnd)
      {
        return {};
      }

      auto wordMatches = std::vector<rt::VocabularyEntry const*>{};
      wordMatches.reserve(limit + 1);
      auto const stamp = nextSeenStamp();

      for (std::size_t position = wordBegin; position < wordEnd; ++position)
      {
        auto const entryIndex = wordKeys[position].second;

        if (seenStamps[entryIndex] == stamp)
        {
          continue;
        }

        seenStamps[entryIndex] = stamp;
        auto const& entry = vocabulary[entryIndex];
        auto const optMatchOffset = rt::findCompletionWordPrefixInsensitive(entry.value, prefix);

        if (optMatchOffset && *optMatchOffset != 0)
        {
          insertRanked(wordMatches, entry, limit);
        }
      }

      return wordMatches;
    }

    std::vector<rt::VocabularyEntry const*> collectAliasMatches(std::span<rt::VocabularyEntry const> const vocabulary,
                                                                std::string_view const prefix,
                                                                std::string_view const aliasKey,
                                                                std::size_t const limit) const
    {
      auto const [aliasBegin, aliasEnd] = prefixRange(aliasKeys, aliasKey);

      if (aliasBegin == aliasEnd)
      {
        return {};
      }

      auto aliasMatches = std::vector<rt::VocabularyEntry const*>{};
      aliasMatches.reserve(limit + 1);
      auto const stamp = nextSeenStamp();

      for (std::size_t position = aliasBegin; position < aliasEnd; ++position)
      {
        auto const entryIndex = aliasKeys[position].second;

        if (seenStamps[entryIndex] == stamp)
        {
          continue;
        }

        seenStamps[entryIndex] = stamp;

        if (rt::matchesCompletionVocabularyAlias(vocabulary[entryIndex], prefix, aliasKey))
        {
          insertRanked(aliasMatches, vocabulary[entryIndex], limit);
        }
      }

      return aliasMatches;
    }
  };

  TrackFilterCompleter::TrackFilterCompleter(rt::CompletionService& vocabulary)
    : _vocabulary{vocabulary}, _expressionCompleter{vocabulary}
  {
  }

  TrackFilterCompleter::~TrackFilterCompleter() = default;

  std::optional<rt::CompletionResult> TrackFilterCompleter::complete(std::string_view text,
                                                                     std::size_t cursor,
                                                                     std::size_t limit)
  {
    if (cursor > text.size() || limit == 0)
    {
      return std::nullopt;
    }

    if (detail::isExplicitTrackFilterExpression(text))
    {
      return _expressionCompleter.complete(text, cursor, limit);
    }

    auto const optToken = detail::analyzeQuickFilterCompletion(text, cursor);

    if (!optToken)
    {
      return std::nullopt;
    }

    auto const resultLimit = std::min(limit, rt::kCompletionResultLimit);
    auto const vocabulary = _vocabulary.aggregateValues(rt::TrackValueVocabularySpec{
      .fields = std::span{detail::kQuickFilterFields},
      .includeTags = true,
    });

    auto const indexKey = PrefixIndex::SpanKey{
      .data = vocabulary.data(),
      .size = vocabulary.size(),
      .generation = _vocabulary.aggregateGeneration(),
    };

    if (!_indexPtr || _indexPtr->indexKey != indexKey)
    {
      _indexPtr = std::make_unique<PrefixIndex>(vocabulary);
      _indexPtr->indexKey = indexKey;
    }

    auto const matches = _indexPtr->bestMatches(vocabulary, optToken->prefix, resultLimit);

    if (matches.empty())
    {
      return std::nullopt;
    }

    auto items = std::vector<rt::CompletionItem>{};
    items.reserve(matches.size());

    for (auto const* const entry : matches)
    {
      items.push_back(rt::CompletionItem{
        .displayText = entry->value,
        .insertText = query::serialize(query::ConstantExpression{entry->value}),
        .detail = rt::CompletionDetail::makeUsageFrequency(entry->frequency),
        .rank = static_cast<std::uint32_t>(items.size()),
      });
    }

    return rt::CompletionResult{
      .replaceBegin = optToken->replaceBegin,
      .replaceEnd = optToken->replaceEnd,
      .items = std::move(items),
    };
  }
} // namespace ao::uimodel
