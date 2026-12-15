// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/completion/QuickFilterMatcher.h>

#include "QuickFilterIndex.h"
#include "QuickFilterPreparation.h"
#include <ao/Contract.h>
#include <ao/Error.h>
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
#include <stop_token>
#include <string>
#include <string_view>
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

    using IndexedKey = QuickFilterKey;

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
    constexpr std::size_t kMaxRepairCandidates = 4096;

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

    // Equal packed keys let the best candidate lead a block without disturbing prefix order.
    void promoteWordLeaders(std::span<IndexedKey> keys,
                            std::span<VocabularyEntry const> vocabulary,
                            std::stop_token const& cancelled)
    {
      while (keys.size() >= kBlockSize && !cancelled.stop_requested())
      {
        auto const block = keys.first(kBlockSize);
        keys = keys.subspan(kBlockSize);

        if (block.front().key != block.back().key)
        {
          continue;
        }

        if (auto const leader = std::ranges::min_element(
              block, isRankedBefore, [&](IndexedKey const& key) -> auto const& { return vocabulary[key.index]; });
            leader != block.begin())
        {
          std::swap(block.front(), *leader);
        }
      }
    }

    std::uint64_t wordInitialBit(char initial) noexcept
    {
      auto const byte = static_cast<unsigned char>(completionLowerAscii(initial));
      return std::uint64_t{1} << (byte % std::numeric_limits<std::uint64_t>::digits);
    }

    template<typename Consider, typename CanSkip>
    void visitWordKeys(std::span<IndexedKey const> keys, std::string_view prefix, Consider consider, CanSkip canSkip)
    {
      auto candidates = prefixRange(keys, prefix);

      while (candidates.size() >= kBlockSize)
      {
        auto const offset = static_cast<std::size_t>(candidates.data() - keys.data());
        auto const count = kBlockSize - (offset % kBlockSize);
        auto const block = candidates.first(count);
        candidates = candidates.subspan(count);

        if (count == kBlockSize && block.front().key == block.back().key && canSkip(block.front().index))
        {
          continue;
        }

        std::ranges::for_each(block, consider, &IndexedKey::index);
      }

      std::ranges::for_each(candidates, consider, &IndexedKey::index);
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

    void appendAliasKeys(std::vector<IndexedKey>& keys, std::span<std::string const> aliases, std::size_t index)
    {
      for (auto const& alias : aliases)
      {
        keys.push_back({.key = prefixKey(alias), .index = index});
      }
    }
  } // namespace

  void QuickFilterAliases::append(std::span<std::string const> aliases, std::size_t index)
  {
    appendAliasKeys(keys, aliases, index);
  }

  void QuickFilterAliases::sort()
  {
    auto scratch = std::vector<IndexedKey>(keys.size() < kMinRadixSize ? 0 : keys.size());
    sortPrefixKeys(keys, scratch);
  }

  QuickFilterIndex::QuickFilterIndex(std::span<VocabularyEntry const> const vocabulary, std::stop_token stopToken)
    : _wordScanFrom{vocabulary.size()}
  {
    _seenStamps.resize(vocabulary.size());
    _valueKeys.reserve(vocabulary.size());

    for (std::size_t index = 0; index < vocabulary.size(); ++index)
    {
      if (stopToken.stop_requested())
      {
        return;
      }

      auto const& entry = vocabulary[index];
      _valueKeys.push_back({.key = prefixKey(entry.value), .index = index});
      appendAliasKeys(_syncAliasKeys, entry.aliases, index);
    }

    // W keys need W + max(0, W - shared) slots including the extra radix scratch.
    auto const otherKeys = std::max(_valueKeys.size(), _syncAliasKeys.size());
    auto const shared = otherKeys < kMinRadixSize ? 0 : std::min(kWordKeySlots, otherKeys);
    // Even when scratch is fully shared, the initial chunk must fit during growth.
    auto const wordLimit = std::min((kWordKeySlots + shared) / 2, kWordKeySlots - kInitialWordKeys);

    for (std::size_t index = 0; index < vocabulary.size(); ++index)
    {
      if (stopToken.stop_requested())
      {
        return;
      }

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
      if (stopToken.stop_requested())
      {
        return;
      }

      _blockLeaders.push_back(blockLeader(vocabulary, first / kBlockSize));
    }

    sortPrefixKeys(_wordKeys, scratch);
    promoteWordLeaders(_wordKeys, vocabulary, stopToken);

    if (!stopToken.stop_requested())
    {
      sortPrefixKeys(_syncAliasKeys, scratch);
    }
  }

  bool QuickFilterIndex::canRepairValue(std::string_view text) const
  {
    return valueKeyRange(text).size() <= kMaxRepairCandidates;
  }

  std::optional<std::size_t> QuickFilterIndex::findValue(std::span<VocabularyEntry const> vocabulary,
                                                         std::string_view value) const
  {
    for (auto const& key : valueKeyRange(value))
    {
      if (vocabulary[key.index].value == value)
      {
        return key.index;
      }
    }

    for (auto index = _valueKeys.size(); index < vocabulary.size(); ++index)
    {
      if (vocabulary[index].value == value)
      {
        return index;
      }
    }

    return std::nullopt;
  }

  void QuickFilterIndex::refreshRank(std::span<VocabularyEntry const> vocabulary, std::size_t ordinal)
  {
    if (ordinal >= _valueKeys.size())
    {
      return;
    }

    auto const& value = vocabulary[ordinal].value;

    // Initial collisions only disable pruning until the next full build.
    if (ordinal < _wordScanFrom && value.size() <= kMaxWordScanBytes)
    {
      for (std::size_t offset = 1; offset < value.size(); ++offset)
      {
        if (isCompletionWordDelimiter(value[offset - 1]))
        {
          _dirtyWordInitials |= wordInitialBit(value[offset]);
        }
      }
    }

    auto const range = valueKeyRange(value);
    auto const key = std::ranges::find(range, ordinal, &IndexedKey::index);
    AO_INVARIANT(key != range.end());
    auto const block = static_cast<std::size_t>(std::to_address(key) - _valueKeys.data()) / kBlockSize;
    _blockLeaders[block] = blockLeader(vocabulary, block);
  }

  std::span<QuickFilterKey const> QuickFilterIndex::valueKeyRange(std::string_view text) const
  {
    return std::ranges::equal_range(_valueKeys, prefixKey(text), {}, &IndexedKey::key);
  }

  std::size_t QuickFilterIndex::blockLeader(std::span<VocabularyEntry const> vocabulary, std::size_t block) const
  {
    auto const first = block * kBlockSize;
    auto const keys = std::span{_valueKeys}.subspan(first, std::min(kBlockSize, _valueKeys.size() - first));
    auto const leader = std::ranges::min_element(
      keys, isRankedBefore, [&](IndexedKey const& key) -> auto const& { return vocabulary[key.index]; });
    return leader->index;
  }

  std::vector<VocabularyEntry const*> QuickFilterIndex::directMatches(std::span<VocabularyEntry const> vocabulary,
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

        if (entry.frequency == 0 || (matches.size() == limit && !isRankedBefore(entry, *matches.back())))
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

    for (auto const& entry : vocabulary.subspan(_valueKeys.size()))
    {
      if (entry.frequency != 0 && startsWithCompletionPrefixInsensitive(entry.value, prefix))
      {
        insertMatch(matches, entry, 0, limit);
      }
    }

    return matches;
  }

  struct QuickFilterIndex::AliasView final
  {
    std::span<IndexedKey const> keys;
    QuickFilterAliases::Cache const* cache = nullptr;
    std::optional<Error::Code> optError{};

    bool matches(VocabularyEntry const& entry, bool indexed, std::string_view prefix, std::string_view aliasKey) const
    {
      if (cache == nullptr)
      {
        return matchesCompletionVocabularyAlias(entry, prefix, aliasKey);
      }

      if (!indexed || aliasKey.size() > kKeyBytes)
      {
        auto const it = cache->find(entry.value);
        AO_INVARIANT(!indexed || it != cache->end());

        if (it == cache->end() ||
            std::ranges::none_of(it->second, [&](std::string_view alias) { return alias.starts_with(aliasKey); }))
        {
          return false;
        }
      }

      return !findCompletionWordPrefixInsensitive(entry.value, prefix);
    }
  };

  std::vector<CompletionItem> QuickFilterIndex::complete(std::span<VocabularyEntry const> vocabulary,
                                                         std::string_view prefix,
                                                         std::size_t limit)
  {
    auto const aliases = AliasView{.keys = _syncAliasKeys};
    return lookup(vocabulary, prefix, limit, &aliases).items;
  }

  QuickFilterMatches QuickFilterIndex::matches(std::span<VocabularyEntry const> vocabulary,
                                               std::string_view prefix,
                                               std::size_t limit,
                                               QuickFilterAliases const* aliases)
  {
    if (aliases == nullptr)
    {
      return lookup(vocabulary, prefix, limit, nullptr);
    }

    auto const view = AliasView{.keys = aliases->keys, .cache = &aliases->cache, .optError = aliases->optError};
    return lookup(vocabulary, prefix, limit, &view);
  }

  QuickFilterMatches QuickFilterIndex::lookup(std::span<VocabularyEntry const> const vocabulary,
                                              std::string_view const prefix,
                                              std::size_t const requestedLimit,
                                              AliasView const* aliases)
  {
    auto const limit = std::min(requestedLimit, kCompletionResultLimit);
    auto result = QuickFilterMatches{};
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
        // The unindexed suffix is visited exactly once per tier.
        if (index < _seenStamps.size())
        {
          if (_seenStamps[index] == _seenStamp)
          {
            return;
          }

          _seenStamps[index] = _seenStamp;
        }

        auto const& entry = vocabulary[index];

        if (entry.frequency == 0 || (matches.size() == limit && !isRankedBefore(entry, *matches.back())) ||
            !accepts(index))
        {
          return;
        }

        insertMatch(matches, entry, tierStart, limit);
      };
    };

    if (matches.size() < limit)
    {
      auto const considerWord = beginTier(
        [vocabulary, prefix](std::size_t index)
        {
          auto const optOffset = findCompletionWordPrefixInsensitive(vocabulary[index].value, prefix);
          return optOffset && *optOffset != 0;
        });
      bool const ranked = !prefix.empty() && (_dirtyWordInitials & wordInitialBit(prefix.front())) == 0;
      visitWordKeys(
        _wordKeys,
        prefix,
        considerWord,
        [&](std::size_t leader)
        { return ranked && matches.size() == limit && !isRankedBefore(vocabulary[leader], *matches.back()); });
      std::ranges::for_each(_wordScanIndices, considerWord);

      for (auto index = _wordScanFrom; index < vocabulary.size(); ++index)
      {
        considerWord(index);
      }
    }

    auto const optAliasKey = matches.size() < limit ? makeCompletionAliasPrefixKey(prefix) : std::nullopt;

    result.isFinal = aliases != nullptr || !optAliasKey;
    result.optAliasError = optAliasKey && aliases != nullptr ? aliases->optError : std::nullopt;

    if (optAliasKey && aliases != nullptr && !result.optAliasError)
    {
      auto const considerAlias =
        beginTier([&](std::size_t index)
                  { return aliases->matches(vocabulary[index], index < _valueKeys.size(), prefix, *optAliasKey); });
      std::ranges::for_each(prefixRange(aliases->keys, *optAliasKey), considerAlias, &IndexedKey::index);

      for (auto index = _valueKeys.size(); index < vocabulary.size(); ++index)
      {
        considerAlias(index);
      }
    }

    auto& items = result.items;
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

    return result;
  }

  QuickFilterMatcher::QuickFilterMatcher(CompletionService& service)
    : _service{service}
  {
  }

  QuickFilterMatcher::~QuickFilterMatcher() = default;

  QuickFilterMatches QuickFilterMatcher::query(std::string_view prefix, std::size_t limit)
  {
    _service.requireOwnerThread();

    if (QuickFilterPreparation* const preparation = _service._quickPreparationPtr.get(); preparation != nullptr)
    {
      return preparation->query(prefix, limit);
    }

    return {.items = complete(prefix, limit)};
  }

  std::vector<CompletionItem> QuickFilterMatcher::complete(std::string_view prefix, std::size_t limit)
  {
    if (limit == 0)
    {
      _service.requireOwnerThread();
      return {};
    }

    auto const vocabulary = _service.aggregateValues({.fields = kQuickFilterFields, .includeTags = true});

    if (auto const generation = _service.aggregateGeneration(); !_indexPtr || _generation != generation)
    {
      // Release the stale tables before allocating their replacements and sort scratch.
      _indexPtr.reset();
      _indexPtr = std::make_unique<QuickFilterIndex>(vocabulary);
      _generation = generation;
    }

    return _indexPtr->complete(vocabulary, prefix, limit);
  }
} // namespace ao::rt
