// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/rt/TrackField.h>
#include <ao/rt/completion/CompletionItem.h>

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

  /// Borrows the service. Use only on the service's owner thread.
  class QuickFilterMatcher final
  {
  public:
    explicit QuickFilterMatcher(CompletionService& service);

    std::vector<CompletionItem> complete(std::string_view prefix, std::size_t requestedLimit);

  private:
    CompletionService& _service;
  };
} // namespace ao::rt
