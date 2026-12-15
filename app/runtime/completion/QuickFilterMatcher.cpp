// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/completion/QuickFilterMatcher.h>

#include <ao/query/Expression.h>
#include <ao/query/Serializer.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/CompletionText.h>
#include <ao/rt/completion/CompletionVocabulary.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace ao::rt
{
  namespace
  {
    bool isRankedBefore(VocabularyEntry const& lhs, VocabularyEntry const& rhs)
    {
      return lhs.frequency > rhs.frequency || (lhs.frequency == rhs.frequency && lhs.value < rhs.value);
    }

    void insertMatch(std::vector<VocabularyEntry const*>& matches,
                     VocabularyEntry const& entry,
                     std::ptrdiff_t tierStart,
                     std::size_t limit)
    {
      auto const position = std::ranges::lower_bound(matches.begin() + tierStart,
                                                     matches.end(),
                                                     entry,
                                                     isRankedBefore,
                                                     [](auto const* item) -> auto const& { return *item; });
      matches.insert(position, &entry);

      if (matches.size() > limit)
      {
        matches.pop_back();
      }
    }

    void considerMatch(std::vector<VocabularyEntry const*>& matches,
                       VocabularyEntry const& entry,
                       std::ptrdiff_t tierStart,
                       std::size_t limit)
    {
      if (matches.size() == limit && !isRankedBefore(entry, *matches.back()))
      {
        return;
      }

      insertMatch(matches, entry, tierStart, limit);
    }

    std::vector<CompletionItem> makeCompletionItems(std::span<VocabularyEntry const* const> matches)
    {
      auto items = std::vector<CompletionItem>{};
      items.reserve(matches.size());

      for (auto const* const entry : matches)
      {
        items.push_back(CompletionItem{
          .displayText = entry->value,
          .insertText = query::serialize(query::ConstantExpression{entry->value}),
          .detail = CompletionDetail::makeUsageFrequency(entry->frequency),
          .rank = static_cast<std::uint32_t>(items.size()),
        });
      }

      return items;
    }
  } // namespace

  QuickFilterMatcher::QuickFilterMatcher(CompletionService& service)
    : _service{service}
  {
  }

  std::vector<CompletionItem> QuickFilterMatcher::complete(std::string_view prefix, std::size_t requestedLimit)
  {
    if (requestedLimit == 0)
    {
      _service.requireOwnerThread();
      return {};
    }

    auto const limit = std::min(requestedLimit, kCompletionResultLimit);
    auto const vocabulary = _service.aggregateValues({.fields = kQuickFilterFields, .includeTags = true});
    auto matches = std::vector<VocabularyEntry const*>{};
    auto wordMatches = std::vector<VocabularyEntry const*>{};
    matches.reserve(limit + 1);
    wordMatches.reserve(limit + 1);

    for (auto const& entry : vocabulary)
    {
      if (auto const optOffset = findCompletionWordPrefixInsensitive(entry.value, prefix); optOffset)
      {
        considerMatch(*optOffset == 0 ? matches : wordMatches, entry, 0, limit);
      }
    }

    matches.append_range(std::span{wordMatches}.first(std::min(wordMatches.size(), limit - matches.size())));
    auto const optAliasKey = matches.size() < limit ? makeCompletionAliasPrefixKey(prefix) : std::nullopt;

    if (optAliasKey)
    {
      auto const tierStart = static_cast<std::ptrdiff_t>(matches.size());

      for (auto const& entry : vocabulary)
      {
        if (matchesCompletionVocabularyAlias(entry, prefix, *optAliasKey))
        {
          considerMatch(matches, entry, tierStart, limit);
        }
      }
    }

    return makeCompletionItems(matches);
  }
} // namespace ao::rt
