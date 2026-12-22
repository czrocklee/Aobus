// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "runtime/completion/QuickFilterIndex.h"
#include <ao/CoreIds.h>
#include <ao/rt/completion/CompletionService.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stop_token>
#include <string_view>
#include <vector>

namespace ao::library
{
  class MusicLibrary;
  class ReadTransaction;
}

namespace ao::rt
{
  class QuickFilterRows final
  {
  public:
    bool empty() const noexcept { return _rows.empty(); }

    std::vector<VocabularyEntry> collect(library::MusicLibrary const& library,
                                         library::ReadTransaction const& transaction,
                                         QuickFilterAliases::Cache& cache,
                                         std::stop_token cancelled);

    /// Exclusive worker access. On failure discard the rows, values and index before rebuilding.
    bool tryRepair(library::MusicLibrary const& library,
                   library::ReadTransaction const& transaction,
                   std::span<TrackId const> pending,
                   std::vector<VocabularyEntry>& values,
                   QuickFilterIndex& index,
                   QuickFilterAliases::Cache& cache,
                   std::stop_token cancelled);

  private:
    struct Row final
    {
      TrackId track;
      std::uint32_t title = std::numeric_limits<std::uint32_t>::max();
      std::uint32_t firstId = 0;
    };

    bool tryAppendId(DictionaryId id, std::size_t slots, std::optional<std::vector<std::string_view>>& optTitleOrder);
    bool tryReplaceTitle(Row& row,
                         std::string_view title,
                         std::vector<VocabularyEntry>& values,
                         QuickFilterIndex& index);
    bool tryCharge(std::size_t bytes) noexcept;

    std::vector<Row> _rows;
    std::vector<DictionaryId> _ids;
    std::size_t _changedTerms = 0;
    std::size_t _changedBytes = 0;
  };
} // namespace ao::rt
