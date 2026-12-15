// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/QuickFilterMatcher.h>
#include <ao/utility/TransparentStringHash.h>

#include <boost/unordered/unordered_flat_map.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::rt
{
  struct QuickFilterKey final
  {
    std::pair<std::uint64_t, std::uint64_t> key;
    std::size_t index = 0;
  };

  struct QuickFilterAliases final
  {
    using Cache =
      boost::unordered_flat_map<std::string, std::vector<std::string>, utility::TransparentStringHash, std::equal_to<>>;

    Cache cache;
    std::vector<QuickFilterKey> keys;
    std::optional<Error::Code> optError;

    void append(std::span<std::string const> aliases, std::size_t index);
    void sort();
    /// The packed alias key must already match the prefix.
    bool matches(VocabularyEntry const& entry, std::string_view prefix, std::string_view aliasKey) const;
  };

  class QuickFilterIndex final
  {
  public:
    /// Discard the index if cancellation was requested during construction.
    QuickFilterIndex(std::span<VocabularyEntry const> vocabulary, std::stop_token stopToken);
    /// Requires a nonzero limit. Borrows the worker's aliases for this call only.
    /// Null means literal results may still gain aliases.
    QuickFilterMatches matches(std::span<VocabularyEntry const> vocabulary,
                               std::string_view prefix,
                               std::size_t requestedLimit,
                               QuickFilterAliases const* aliases);

  private:
    struct WordScanGroup final
    {
      std::uint32_t index = 0;
      std::uint32_t mask = 0;
    };

    struct WordSummary final
    {
      std::uint64_t initials = 0;
      std::uint64_t firstThree = 0;
      std::uint64_t firstFive = 0;

      void add(std::string_view word) noexcept;
      bool canMatch(WordSummary const& prefix) const noexcept;
    };

    bool tryAddWordException(std::size_t index);
    void buildWordSummaries(std::span<VocabularyEntry const> tail, std::stop_token const& stopToken);
    template<typename Consider>
    void visitWordFallbacks(std::string_view prefix, std::size_t valueCount, Consider const& consider) const;
    std::vector<VocabularyEntry const*> directMatches(std::span<VocabularyEntry const> vocabulary,
                                                      std::string_view prefix,
                                                      std::size_t limit) const;

    std::vector<QuickFilterKey> _valueKeys;
    std::vector<std::size_t> _blockLeaders;
    std::vector<QuickFilterKey> _wordKeys;
    std::vector<WordScanGroup> _wordScanGroups;
    std::size_t _wordScanFrom = 0;
    std::vector<WordSummary> _wordSummaries;
    std::size_t _wordSummaryBlockSize = 0;
    std::vector<std::uint32_t> _seenStamps;
    std::uint32_t _seenStamp = 0;
  };
} // namespace ao::rt
