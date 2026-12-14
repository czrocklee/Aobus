// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/rt/TrackField.h>
#include <ao/rt/completion/CompletionItem.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace ao::rt
{
  class CompletionService;

  inline constexpr auto kQuickFilterFields = std::to_array<TrackField>({
    TrackField::Title,
    TrackField::Artist,
    TrackField::Album,
    TrackField::AlbumArtist,
    TrackField::Genre,
    TrackField::Composer,
    TrackField::Work,
  });

  /// Borrows the service on its owner thread. Reuse across keystrokes to retain the index.
  class QuickFilterMatcher final
  {
  public:
    explicit QuickFilterMatcher(CompletionService& service);
    ~QuickFilterMatcher();
    QuickFilterMatcher(QuickFilterMatcher const&) = delete;
    QuickFilterMatcher& operator=(QuickFilterMatcher const&) = delete;
    QuickFilterMatcher(QuickFilterMatcher&&) = delete;
    QuickFilterMatcher& operator=(QuickFilterMatcher&&) = delete;

    std::vector<CompletionItem> complete(std::string_view prefix, std::size_t limit);

  private:
    class Index;

    CompletionService& _service;
    std::uint64_t _generation = 0;
    std::unique_ptr<Index> _indexPtr;
  };
} // namespace ao::rt
