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
#include <array>
#include <bit>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::rt
{
  namespace
  {
    // ASCII folding preserves byte positions, so even a key ending inside a UTF-8
    // sequence is a valid search bound. Longer matches need the original value.
    using Key = std::pair<std::uint64_t, std::uint64_t>;
    constexpr std::size_t kKeyBytes = 2 * sizeof(std::uint64_t);

    std::uint64_t keyPart(std::string_view const text, unsigned char const padding) noexcept
    {
      std::uint64_t key = 0;

      for (std::size_t index = 0; index < sizeof(key); ++index)
      {
        auto const byte = index < text.size() ? static_cast<unsigned char>(completionLowerAscii(text[index])) : padding;
        key = (key << CHAR_BIT) | byte;
      }

      return key;
    }

    Key prefixKey(std::string_view const text, unsigned char const padding = 0) noexcept
    {
      auto const suffix = text.substr(std::min(text.size(), sizeof(std::uint64_t)));
      return {keyPart(text, padding), keyPart(suffix, padding)};
    }

    struct IndexedKey final
    {
      Key key;
      std::size_t index = 0;
    };

    constexpr std::size_t kMaxWordScanBytes = std::size_t{64} * 1024;
    constexpr std::size_t kMaxWordKeysPerValue = 32;
    constexpr std::size_t kMaxWordScanIndices = 4096;
    constexpr std::size_t kInitialWordKeys = 4096;
    constexpr std::size_t kWordIndexBytes = std::size_t{32} * 1024 * 1024;
    constexpr std::size_t kWordKeySlots =
      (kWordIndexBytes - (kMaxWordScanIndices * sizeof(std::size_t))) / sizeof(IndexedKey);

    bool tryAppendWordKeys(std::vector<IndexedKey>& keys,
                           std::span<VocabularyEntry const> vocabulary,
                           std::size_t index,
                           std::size_t limit)
    {
      auto const value = std::string_view{vocabulary[index].value};

      if (value.size() > kMaxWordScanBytes)
      {
        return false;
      }

      auto const first = keys.size();

      for (std::size_t offset = 1; offset < value.size(); ++offset)
      {
        if (!isCompletionWordDelimiter(value[offset - 1]))
        {
          continue;
        }

        // Adjacent separators can start different prefixes. Equal packed keys need only
        // one candidate because lookup checks every word in the original value.
        auto const key = prefixKey(value.substr(offset));
        auto const words = std::span{keys}.subspan(first);

        if (std::ranges::contains(words, key, &IndexedKey::key))
        {
          continue;
        }

        if (words.size() == kMaxWordKeysPerValue || keys.size() == limit)
        {
          keys.resize(first);
          return false;
        }

        if (keys.size() == keys.capacity())
        {
          auto const requested = keys.empty() ? std::min(vocabulary.size(), kInitialWordKeys) : 2 * keys.size();
          // Skip any intermediate capacity that could not coexist with the final allocation.
          keys.reserve(requested > kWordKeySlots - limit ? limit : std::min(requested, limit));
        }

        keys.push_back({.key = key, .index = index});
      }

      return true;
    }

    constexpr std::size_t kMinRadixSize = 96;
    constexpr std::size_t kBlockSize = 128;

    Key varyingKeyBits(std::span<IndexedKey const> entries)
    {
      auto const first = entries.front().key;
      auto varying = Key{};

      for (auto const& entry : entries)
      {
        varying.first |= entry.key.first ^ first.first;
        varying.second |= entry.key.second ^ first.second;
      }

      return varying;
    }

    // Partition on the highest differing bits, skipping shared prefixes. Each pass
    // fixes a byte or finishes the current half of the key, at most kKeyBytes passes.
    void sortPrefixKeys(std::span<IndexedKey> entries, std::span<IndexedKey> scratch, bool toScratch = false)
    {
      auto const useComparisonSort = entries.size() < kMinRadixSize;
      auto const varying = useComparisonSort ? Key{} : varyingKeyBits(entries);

      if (varying == Key{})
      {
        // Passes alternate buffers. Only leaves in the temporary buffer need a copy back.
        if (toScratch)
        {
          std::ranges::copy(entries, scratch.begin());
          entries = scratch.first(entries.size());
        }

        if (useComparisonSort)
        {
          std::ranges::sort(entries, {}, &IndexedKey::key);
        }

        return;
      }

      auto const diff = varying.first != 0 ? varying.first : varying.second;
      auto const shift = std::max(0, std::bit_width(diff) - CHAR_BIT);
      auto const bucket = [&](IndexedKey const& entry)
      {
        auto const part = varying.first != 0 ? entry.key.first : entry.key.second;
        return static_cast<unsigned char>(part >> shift);
      };
      auto ends = std::array<std::size_t, UCHAR_MAX + 1>{};

      for (auto const& entry : entries)
      {
        ++ends[bucket(entry)];
      }

      std::exclusive_scan(ends.begin(), ends.end(), ends.begin(), std::size_t{});

      for (auto const& entry : entries)
      {
        scratch[ends[bucket(entry)]++] = entry;
      }

      std::size_t start = 0;

      for (auto const end : ends)
      {
        if (end != start)
        {
          sortPrefixKeys(scratch.subspan(start, end - start), entries.subspan(start, end - start), !toScratch);
        }

        start = end;
      }
    }

    std::span<IndexedKey const> prefixRange(std::span<IndexedKey const> const entries, std::string_view const prefix)
    {
      auto const low = prefixKey(prefix);
      auto const high = prefixKey(prefix, std::numeric_limits<unsigned char>::max());
      auto const begin = std::ranges::lower_bound(entries, low, {}, &IndexedKey::key);
      auto const end = std::ranges::upper_bound(begin, entries.end(), high, {}, &IndexedKey::key);
      return {begin, end};
    }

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
  } // namespace

  class QuickFilterMatcher::Index final
  {
  public:
    explicit Index(std::span<VocabularyEntry const> vocabulary);

    /// The vocabulary must come from the same aggregate generation used to build this index.
    std::vector<CompletionItem> matches(std::span<VocabularyEntry const> vocabulary,
                                        std::string_view prefix,
                                        std::size_t limit);

  private:
    std::vector<VocabularyEntry const*> directMatches(std::span<VocabularyEntry const> vocabulary,
                                                      std::string_view prefix,
                                                      std::size_t limit) const;

    std::vector<IndexedKey> _valueKeys;
    std::vector<std::size_t> _blockLeaders;
    std::vector<IndexedKey> _wordKeys;
    std::vector<std::size_t> _wordScanIndices;
    std::size_t _wordScanFrom = 0;
    std::vector<IndexedKey> _aliasKeys;
    std::vector<std::uint32_t> _seenStamps;
    std::uint32_t _seenStamp = 0;
  };

  QuickFilterMatcher::Index::Index(std::span<VocabularyEntry const> const vocabulary)
    : _wordScanFrom{vocabulary.size()}
  {
    _seenStamps.resize(vocabulary.size());
    _valueKeys.reserve(vocabulary.size());

    for (std::size_t index = 0; index < vocabulary.size(); ++index)
    {
      auto const& entry = vocabulary[index];
      auto const value = std::string_view{entry.value};
      _valueKeys.push_back({.key = prefixKey(value), .index = index});

      for (auto const& alias : entry.aliases)
      {
        _aliasKeys.push_back({.key = prefixKey(alias), .index = index});
      }
    }

    // W keys need W + max(0, W - shared) slots including the extra radix scratch.
    auto const otherKeys = std::max(_valueKeys.size(), _aliasKeys.size());
    auto const shared = otherKeys < kMinRadixSize ? 0 : std::min(kWordKeySlots, otherKeys);
    // Even when scratch is fully shared, the initial chunk must fit during growth.
    auto const wordLimit = std::min((kWordKeySlots + shared) / 2, kWordKeySlots - kInitialWordKeys);

    for (std::size_t index = 0; index < vocabulary.size(); ++index)
    {
      if (_wordKeys.size() == wordLimit || _wordScanIndices.size() == kMaxWordScanIndices)
      {
        _wordScanFrom = index;
        break;
      }

      if (!tryAppendWordKeys(_wordKeys, vocabulary, index, wordLimit))
      {
        if (_wordScanIndices.empty())
        {
          _wordScanIndices.reserve(std::min(kMaxWordScanIndices, vocabulary.size()));
        }

        _wordScanIndices.push_back(index);
      }
    }

    auto const largest = std::max(otherKeys, _wordKeys.size());
    auto scratch = std::vector<IndexedKey>(largest < kMinRadixSize ? 0 : largest);
    sortPrefixKeys(_valueKeys, scratch);

    for (std::size_t first = 0; first < _valueKeys.size(); first += kBlockSize)
    {
      auto const block = std::span{_valueKeys}.subspan(first, std::min(kBlockSize, _valueKeys.size() - first));
      auto const leader = std::ranges::min_element(
        block, isRankedBefore, [&](IndexedKey const& key) -> auto const& { return vocabulary[key.index]; });
      _blockLeaders.push_back(leader->index);
    }

    sortPrefixKeys(_wordKeys, scratch);
    sortPrefixKeys(_aliasKeys, scratch);
  }

  std::vector<VocabularyEntry const*> QuickFilterMatcher::Index::directMatches(
    std::span<VocabularyEntry const> vocabulary,
    std::string_view prefix,
    std::size_t limit) const
  {
    auto matches = std::vector<VocabularyEntry const*>{};
    matches.reserve(limit + 1);
    auto candidates = prefixRange(_valueKeys, prefix);

    while (!candidates.empty())
    {
      auto const offset = static_cast<std::size_t>(candidates.data() - _valueKeys.data());
      auto const count = std::min(candidates.size(), kBlockSize - (offset % kBlockSize));
      auto const block = candidates.first(count);
      candidates = candidates.subspan(count);

      // Even the best entry in the whole block must improve the cutoff. This is also
      // conservative at range boundaries and for long prefixes sharing a packed key.
      if (matches.size() == limit && !isRankedBefore(vocabulary[_blockLeaders[offset / kBlockSize]], *matches.back()))
      {
        continue;
      }

      for (auto const& key : block)
      {
        auto const& entry = vocabulary[key.index];

        if (matches.size() == limit && !isRankedBefore(entry, *matches.back()))
        {
          continue;
        }

        if (entry.value.size() >= prefix.size() &&
            (prefix.size() <= kKeyBytes ||
             startsWithCompletionPrefixInsensitive(
               std::string_view{entry.value}.substr(kKeyBytes), prefix.substr(kKeyBytes))))
        {
          insertMatch(matches, entry, 0, limit);
        }
      }
    }

    return matches;
  }

  std::vector<CompletionItem> QuickFilterMatcher::Index::matches(std::span<VocabularyEntry const> const vocabulary,
                                                                 std::string_view const prefix,
                                                                 std::size_t const requestedLimit)
  {
    auto const limit = std::min(requestedLimit, kCompletionResultLimit);
    auto matches = directMatches(vocabulary, prefix, limit);
    auto const beginTier = [&](auto accepts)
    {
      if (++_seenStamp == 0)
      {
        std::ranges::fill(_seenStamps, 0);
        ++_seenStamp;
      }

      auto const tierStart = static_cast<std::ptrdiff_t>(matches.size());

      return [&, tierStart, accepts](std::size_t index)
      {
        if (_seenStamps[index] == _seenStamp)
        {
          return;
        }

        _seenStamps[index] = _seenStamp;
        auto const& entry = vocabulary[index];

        if ((matches.size() == limit && !isRankedBefore(entry, *matches.back())) || !accepts(entry))
        {
          return;
        }

        insertMatch(matches, entry, tierStart, limit);
      };
    };

    if (matches.size() < limit)
    {
      auto const considerWord = beginTier(
        [prefix](VocabularyEntry const& entry)
        {
          auto const optOffset = findCompletionWordPrefixInsensitive(entry.value, prefix);
          return optOffset && *optOffset != 0;
        });
      std::ranges::for_each(prefixRange(_wordKeys, prefix), considerWord, &IndexedKey::index);
      std::ranges::for_each(_wordScanIndices, considerWord);

      for (auto index = _wordScanFrom; index < vocabulary.size(); ++index)
      {
        considerWord(index);
      }
    }

    auto const optAliasKey = matches.size() < limit ? makeCompletionAliasPrefixKey(prefix) : std::nullopt;

    if (optAliasKey)
    {
      auto const considerAlias = beginTier([&](VocabularyEntry const& entry)
                                           { return matchesCompletionVocabularyAlias(entry, prefix, *optAliasKey); });
      std::ranges::for_each(prefixRange(_aliasKeys, *optAliasKey), considerAlias, &IndexedKey::index);
    }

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

  QuickFilterMatcher::QuickFilterMatcher(CompletionService& service)
    : _service{service}
  {
  }

  QuickFilterMatcher::~QuickFilterMatcher() = default;

  std::vector<CompletionItem> QuickFilterMatcher::complete(std::string_view prefix, std::size_t limit)
  {
    if (limit == 0)
    {
      // Keep the owner-thread check without materializing or replacing the aggregate.
      std::ignore = _service.aggregateGeneration();
      return {};
    }

    auto const vocabulary = _service.aggregateValues({.fields = kQuickFilterFields, .includeTags = true});

    if (auto const generation = _service.aggregateGeneration(); !_indexPtr || _generation != generation)
    {
      // Release the stale tables before allocating their replacements and sort scratch.
      _indexPtr.reset();
      _indexPtr = std::make_unique<Index>(vocabulary);
      _generation = generation;
    }

    return _indexPtr->matches(vocabulary, prefix, limit);
  }
} // namespace ao::rt
