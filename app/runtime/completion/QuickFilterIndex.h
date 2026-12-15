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
  };

  class QuickFilterIndex final
  {
  public:
    /// Discard the index if cancellation was requested during construction.
    explicit QuickFilterIndex(std::span<VocabularyEntry const> vocabulary, std::stop_token stopToken = {});
    void publishAliases(QuickFilterAliases aliases);
    QuickFilterAliases::Cache takeAliasCache();
    /// The vocabulary must come from the same generation used to build this index.
    QuickFilterMatches matches(std::span<VocabularyEntry const> vocabulary,
                               std::string_view prefix,
                               std::size_t limit,
                               bool aliasesReady);

  private:
    std::vector<VocabularyEntry const*> directMatches(std::span<VocabularyEntry const> vocabulary,
                                                      std::string_view prefix,
                                                      std::size_t limit) const;

    std::vector<QuickFilterKey> _valueKeys;
    std::vector<std::size_t> _blockLeaders;
    std::vector<QuickFilterKey> _wordKeys;
    std::vector<std::size_t> _wordScanIndices;
    std::size_t _wordScanFrom = 0;
    QuickFilterAliases _aliases;
    std::vector<std::uint32_t> _seenStamps;
    std::uint32_t _seenStamp = 0;
  };
} // namespace ao::rt
