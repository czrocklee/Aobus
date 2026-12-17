// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/rt/TrackField.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionStatus.h>

#include <array>
#include <cstddef>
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

  struct QuickFilterMatches final
  {
    std::vector<CompletionItem> items;
    CompletionStatus status{};
  };

  /// Borrows the service. Use only on the service's owner thread.
  class QuickFilterMatcher final
  {
  public:
    explicit QuickFilterMatcher(CompletionService& service);

    /// Synchronous unless the service opted into preparation. If pending, query current input again
    /// on the service's next quick-ready notification.
    QuickFilterMatches query(std::string_view prefix, std::size_t limit);
    /// Always completes synchronously, even when the service has preparation enabled.
    std::vector<CompletionItem> complete(std::string_view prefix, std::size_t requestedLimit);

  private:
    CompletionService& _service;
  };
} // namespace ao::rt
