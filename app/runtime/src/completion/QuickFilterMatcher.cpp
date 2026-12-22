// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/completion/QuickFilterMatcher.h>

#include "runtime/completion/QuickFilterIndex.h"
#include "runtime/completion/QuickFilterPreparation.h"
#include <ao/Contract.h>
#include <ao/query/Expression.h>
#include <ao/query/Serializer.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/CompletionStatus.h>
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

    constexpr std::size_t kMaxWordScanBytes = std::size_t{64} * 1024;
    constexpr std::size_t kMaxWordKeysPerValue = 32;
    constexpr std::size_t kMaxWordScanGroups = 4096;
    constexpr std::size_t kWordScanGroupSize = std::numeric_limits<std::uint32_t>::digits;
    constexpr std::size_t kInitialWordKeys = 4096;
    constexpr std::size_t kWordIndexBytes = std::size_t{32} * 1024 * 1024;

    struct WordKeyBudget final
    {
      std::size_t limit;
      std::size_t maxIntermediate;
    };

    enum class WordIndexing : std::uint8_t
    {
      Indexed,
      ScanValue,
      Exhausted,
    };

    WordIndexing appendWordKeys(std::vector<QuickFilterKey>& keys,
                                std::span<VocabularyEntry const> vocabulary,
                                std::size_t index,
                                WordKeyBudget budget)
    {
      if (keys.size() == budget.limit)
      {
        return WordIndexing::Exhausted;
      }

      auto const value = std::string_view{vocabulary[index].value};

      if (value.size() > kMaxWordScanBytes)
      {
        return WordIndexing::ScanValue;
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

        if (std::ranges::contains(words, key, &QuickFilterKey::key))
        {
          continue;
        }

        bool const tooManyWords = words.size() == kMaxWordKeysPerValue;

        if (tooManyWords || keys.size() == budget.limit)
        {
          keys.resize(first);
          return tooManyWords ? WordIndexing::ScanValue : WordIndexing::Exhausted;
        }

        if (keys.size() == keys.capacity())
        {
          auto const requested = keys.empty() ? std::min(vocabulary.size(), kInitialWordKeys) : 2 * keys.size();
          // Skip any intermediate capacity that could not coexist with the final allocation.
          keys.reserve(requested > budget.maxIntermediate ? budget.limit : std::min(requested, budget.limit));
        }

        keys.push_back({.key = key, .index = index});
      }

      return WordIndexing::Indexed;
    }

    constexpr std::size_t kMinRadixSize = 96;
    constexpr std::size_t kBlockSize = 128;
    constexpr std::size_t kMaxRepairCandidates = 4096;

    Key varyingKeyBits(std::span<QuickFilterKey const> entries)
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
    void sortPrefixKeys(std::span<QuickFilterKey> entries, std::span<QuickFilterKey> scratch, bool toScratch = false)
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
          std::ranges::sort(entries, {}, &QuickFilterKey::key);
        }

        return;
      }

      auto const diff = varying.first != 0 ? varying.first : varying.second;
      auto const shift = std::max(0, std::bit_width(diff) - CHAR_BIT);
      auto const bucket = [&](QuickFilterKey const& entry)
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

    std::span<QuickFilterKey const> prefixRange(std::span<QuickFilterKey const> const entries,
                                                std::string_view const prefix)
    {
      auto const low = prefixKey(prefix);
      auto const high = prefixKey(prefix, std::numeric_limits<unsigned char>::max());
      auto const begin = std::ranges::lower_bound(entries, low, {}, &QuickFilterKey::key);
      auto const end = std::ranges::upper_bound(begin, entries.end(), high, {}, &QuickFilterKey::key);
      return {begin, end};
    }

    bool isRankedBefore(VocabularyEntry const& lhs, VocabularyEntry const& rhs)
    {
      return lhs.frequency > rhs.frequency || (lhs.frequency == rhs.frequency && lhs.value < rhs.value);
    }

    // Equal packed keys let the best candidate lead a block without disturbing prefix order.
    void promoteWordLeaders(std::span<QuickFilterKey> keys,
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
              block, isRankedBefore, [&](QuickFilterKey const& key) -> auto const& { return vocabulary[key.index]; });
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
    void visitWordKeys(std::span<QuickFilterKey const> keys,
                       std::string_view prefix,
                       Consider consider,
                       CanSkip canSkip)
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

        std::ranges::for_each(block, consider, &QuickFilterKey::index);
      }

      std::ranges::for_each(candidates, consider, &QuickFilterKey::index);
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

  void QuickFilterAliases::append(std::span<std::string const> aliases, std::size_t index)
  {
    for (auto const& alias : aliases)
    {
      keys.push_back({.key = prefixKey(alias), .index = index});
    }
  }

  void QuickFilterAliases::sort()
  {
    auto scratch = std::vector<QuickFilterKey>(keys.size() < kMinRadixSize ? 0 : keys.size());
    sortPrefixKeys(keys, scratch);
  }

  bool QuickFilterAliases::matches(VocabularyEntry const& entry,
                                   bool indexed,
                                   std::string_view prefix,
                                   std::string_view aliasKey) const
  {
    if (!indexed || aliasKey.size() > kKeyBytes)
    {
      auto const it = cache.find(entry.value);
      AO_INVARIANT(!indexed || it != cache.end());

      if (it == cache.end() ||
          std::ranges::none_of(it->second, [&](std::string_view alias) { return alias.starts_with(aliasKey); }))
      {
        return false;
      }
    }

    return !findCompletionWordPrefixInsensitive(entry.value, prefix);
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

      _valueKeys.push_back({.key = prefixKey(vocabulary[index].value), .index = index});
    }

    // W keys need W + max(0, W - shared) slots including the extra radix scratch.
    constexpr std::size_t kWordKeySlots =
      (kWordIndexBytes - (kMaxWordScanGroups * sizeof(WordScanGroup))) / sizeof(QuickFilterKey);
    auto const shared = _valueKeys.size() < kMinRadixSize ? 0 : std::min(kWordKeySlots, _valueKeys.size());
    // Even when scratch is fully shared, the initial chunk must fit during growth.
    auto const wordLimit = std::min((kWordKeySlots + shared) / 2, kWordKeySlots - kInitialWordKeys);
    auto const budget = WordKeyBudget{.limit = wordLimit, .maxIntermediate = kWordKeySlots - wordLimit};

    for (std::size_t index = 0; index < vocabulary.size(); ++index)
    {
      if (stopToken.stop_requested())
      {
        return;
      }

      auto const outcome = appendWordKeys(_wordKeys, vocabulary, index, budget);

      if (outcome == WordIndexing::Exhausted || (outcome == WordIndexing::ScanValue && !tryAddWordException(index)))
      {
        _wordScanFrom = index;
        break;
      }
    }

    auto const largest = std::max(_valueKeys.size(), _wordKeys.size());
    auto scratch = std::vector<QuickFilterKey>(largest < kMinRadixSize ? 0 : largest);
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

    if (_wordScanFrom < vocabulary.size() && !stopToken.stop_requested())
    {
      // The growth reserve can hold summaries only once the extra radix scratch is gone.
      decltype(scratch){}.swap(scratch);
      buildWordSummaries(vocabulary.subspan(_wordScanFrom), stopToken);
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
    auto const key = std::ranges::find(range, ordinal, &QuickFilterKey::index);
    AO_INVARIANT(key != range.end());
    auto const block = static_cast<std::size_t>(std::to_address(key) - _valueKeys.data()) / kBlockSize;
    _blockLeaders[block] = blockLeader(vocabulary, block);
  }

  std::span<QuickFilterKey const> QuickFilterIndex::valueKeyRange(std::string_view text) const
  {
    return std::ranges::equal_range(_valueKeys, prefixKey(text), {}, &QuickFilterKey::key);
  }

  std::size_t QuickFilterIndex::blockLeader(std::span<VocabularyEntry const> vocabulary, std::size_t block) const
  {
    auto const first = block * kBlockSize;
    auto const keys = std::span{_valueKeys}.subspan(first, std::min(kBlockSize, _valueKeys.size() - first));
    auto const leader = std::ranges::min_element(
      keys, isRankedBefore, [&](QuickFilterKey const& key) -> auto const& { return vocabulary[key.index]; });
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
        considerMatch(matches, entry, 0, limit);
      }
    }

    return matches;
  }

  void QuickFilterIndex::WordSummary::add(std::string_view word) noexcept
  {
    constexpr std::size_t kShortPrefixBytes = 3;
    constexpr std::size_t kLongPrefixBytes = 5;
    initials |= wordInitialBit(word.front());

    if (word.size() < kShortPrefixBytes)
    {
      return;
    }

    constexpr std::uint32_t kFnvOffsetBasis = 2166136261U;
    constexpr std::uint32_t kFnvPrime = 16777619;
    constexpr std::uint32_t kBitIndexShift = 26;
    std::uint32_t hash = kFnvOffsetBasis;
    auto const extend = [&](std::string_view bytes)
    {
      for (auto const byte : bytes)
      {
        hash = (hash ^ static_cast<unsigned char>(completionLowerAscii(byte))) * kFnvPrime;
      }

      return std::uint64_t{1} << (hash >> kBitIndexShift);
    };
    firstThree |= extend(word.substr(0, kShortPrefixBytes));

    if (word.size() >= kLongPrefixBytes)
    {
      firstFive |= extend(word.substr(kShortPrefixBytes, kLongPrefixBytes - kShortPrefixBytes));
    }
  }

  bool QuickFilterIndex::WordSummary::canMatch(WordSummary const& prefix) const noexcept
  {
    // Each required bit must occur somewhere in the block. Collisions only add candidates.
    return (initials & prefix.initials) == prefix.initials && (firstThree & prefix.firstThree) == prefix.firstThree &&
           (firstFive & prefix.firstFive) == prefix.firstFive;
  }

  bool QuickFilterIndex::tryAddWordException(std::size_t index)
  {
    auto const group = index / kWordScanGroupSize;

    if (!std::in_range<std::uint32_t>(group))
    {
      return false;
    }

    if (_wordScanGroups.empty())
    {
      auto const groups = 1 + ((_valueKeys.size() - 1) / kWordScanGroupSize);
      _wordScanGroups.reserve(std::min(kMaxWordScanGroups, groups));
    }

    if (_wordScanGroups.empty() || _wordScanGroups.back().index != group)
    {
      if (_wordScanGroups.size() == kMaxWordScanGroups)
      {
        return false;
      }

      _wordScanGroups.push_back({.index = static_cast<std::uint32_t>(group)});
    }

    _wordScanGroups.back().mask |= std::uint32_t{1} << (index % kWordScanGroupSize);
    return true;
  }

  void QuickFilterIndex::buildWordSummaries(std::span<VocabularyEntry const> tail, std::stop_token const& stopToken)
  {
    constexpr std::size_t kMinBlockSize = 64;
    constexpr std::size_t kMaxBlocks = kInitialWordKeys * sizeof(QuickFilterKey) / sizeof(WordSummary);

    if (tail.size() < kMinBlockSize)
    {
      return;
    }

    _wordSummaryBlockSize = std::max(kMinBlockSize, 1 + ((tail.size() - 1) / kMaxBlocks));
    _wordSummaries.resize(1 + ((tail.size() - 1) / _wordSummaryBlockSize));

    for (auto& summary : _wordSummaries)
    {
      auto const block = tail.first(std::min(tail.size(), _wordSummaryBlockSize));
      tail = tail.subspan(block.size());

      for (auto const& entry : block)
      {
        if (stopToken.stop_requested())
        {
          return;
        }

        auto const text = std::string_view{entry.value};

        if (text.size() > kMaxWordScanBytes)
        {
          constexpr std::uint64_t kAllBits = std::numeric_limits<std::uint64_t>::max();
          summary = {.initials = kAllBits, .firstThree = kAllBits, .firstFive = kAllBits};
          break;
        }

        for (std::size_t offset = 1; offset < text.size(); ++offset)
        {
          if (isCompletionWordDelimiter(text[offset - 1]))
          {
            summary.add(text.substr(offset));
          }
        }
      }
    }
  }

  template<typename Consider>
  void QuickFilterIndex::visitWordFallbacks(std::string_view prefix,
                                            std::size_t valueCount,
                                            Consider const& consider) const
  {
    for (auto const& group : _wordScanGroups)
    {
      auto const first = static_cast<std::size_t>(group.index) * kWordScanGroupSize;

      for (auto mask = group.mask; mask != 0; mask &= mask - 1)
      {
        consider(first + static_cast<std::size_t>(std::countr_zero(mask)));
      }
    }

    auto first = _wordScanFrom;

    if (!_wordSummaries.empty())
    {
      auto required = WordSummary{};
      required.add(prefix);

      for (auto const& summary : _wordSummaries)
      {
        // The final block ends at the original snapshot, never at a repair append.
        auto const end = first + std::min(_wordSummaryBlockSize, _valueKeys.size() - first);

        if (summary.canMatch(required))
        {
          for (auto index = first; index < end; ++index)
          {
            consider(index);
          }
        }

        first = end;
      }
    }

    for (auto index = first; index < valueCount; ++index)
    {
      consider(index);
    }
  }

  QuickFilterMatches QuickFilterIndex::matches(std::span<VocabularyEntry const> const vocabulary,
                                               std::string_view const prefix,
                                               std::size_t const requestedLimit,
                                               QuickFilterAliases const* aliases)
  {
    AO_EXPECTS(requestedLimit > 0);
    auto const limit = std::min(requestedLimit, kCompletionResultLimit);
    auto status = CompletionStatus{};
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
        // Appended values are visited exactly once per tier.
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

    if (!prefix.empty() && matches.size() < limit)
    {
      auto const considerWord = beginTier(
        [vocabulary, prefix](std::size_t index)
        {
          auto const optOffset = findCompletionWordPrefixInsensitive(vocabulary[index].value, prefix);
          return optOffset && *optOffset != 0;
        });
      bool const ranked = (_dirtyWordInitials & wordInitialBit(prefix.front())) == 0;
      visitWordKeys(
        _wordKeys,
        prefix,
        considerWord,
        [&](std::size_t leader)
        { return ranked && matches.size() == limit && !isRankedBefore(vocabulary[leader], *matches.back()); });
      visitWordFallbacks(prefix, vocabulary.size(), considerWord);
    }

    auto const optAliasKey = matches.size() < limit ? makeCompletionAliasPrefixKey(prefix) : std::nullopt;

    if (optAliasKey)
    {
      if (aliases == nullptr)
      {
        status = CompletionStatus::pending();
      }
      else if (aliases->optError)
      {
        status = CompletionStatus::aliasFailed(*aliases->optError);
      }
      else
      {
        auto const considerAlias =
          beginTier([&](std::size_t index)
                    { return aliases->matches(vocabulary[index], index < _valueKeys.size(), prefix, *optAliasKey); });
        std::ranges::for_each(prefixRange(aliases->keys, *optAliasKey), considerAlias, &QuickFilterKey::index);

        for (auto index = _valueKeys.size(); index < vocabulary.size(); ++index)
        {
          considerAlias(index);
        }
      }
    }

    return {.items = makeCompletionItems(matches), .status = status};
  }

  QuickFilterMatcher::QuickFilterMatcher(CompletionService& service)
    : _service{service}
  {
  }

  QuickFilterMatches QuickFilterMatcher::query(std::string_view prefix, std::size_t limit)
  {
    _service.requireOwnerThread();

    if (QuickFilterPreparation* const preparation = _service._quickPreparationPtr.get(); preparation != nullptr)
    {
      return preparation->query(prefix, limit);
    }

    return {.items = complete(prefix, limit)};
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
