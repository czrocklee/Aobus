// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/completion/CompletionItem.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace ao::rt
{
  class CompletionService;
  class QuickFilterIndex;

  inline constexpr auto kQuickFilterFields = std::to_array<TrackField>({
    TrackField::Title,
    TrackField::Artist,
    TrackField::Album,
    TrackField::AlbumArtist,
    TrackField::Genre,
    TrackField::Composer,
    TrackField::Work,
  });

  struct QuickFilterMatches final
  {
    std::vector<CompletionItem> items;
    bool isFinal = true;
    std::optional<Error::Code> optAliasError{};
  };

  /// Borrows the service on its owner thread. Reuse across keystrokes to retain the synchronous index.
  class QuickFilterMatcher final
  {
  public:
    explicit QuickFilterMatcher(CompletionService& service);
    ~QuickFilterMatcher();
    QuickFilterMatcher(QuickFilterMatcher const&) = delete;
    QuickFilterMatcher& operator=(QuickFilterMatcher const&) = delete;
    QuickFilterMatcher(QuickFilterMatcher&&) = delete;
    QuickFilterMatcher& operator=(QuickFilterMatcher&&) = delete;

    /// If the result is not final, query current input again on the service's next quick-ready notification.
    QuickFilterMatches query(std::string_view prefix, std::size_t limit);
    /// Always completes synchronously, even when the service has preparation enabled.
    std::vector<CompletionItem> complete(std::string_view prefix, std::size_t limit);

  private:
    CompletionService& _service;
    std::uint64_t _generation = 0;
    std::unique_ptr<QuickFilterIndex> _indexPtr;
  };
} // namespace ao::rt
