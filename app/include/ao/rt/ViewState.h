// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/VirtualListIds.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ao::rt
{
  struct TrackListViewState final
  {
    ViewId id{};
    ListId listId{};
    std::string filterExpression{};
    std::optional<Error> optFilterError = std::nullopt;
    std::vector<TrackId> selection{};
    TrackPresentationSpec presentation{};
  };

  struct TrackListViewConfig final
  {
    ListId listId = kAllTracksListId;
    std::string filterExpression{};
    std::optional<TrackPresentationSpec> optPresentation{};
  };

  enum class GlobalViewKind : std::uint8_t
  {
    AllTracks,
  };
} // namespace ao::rt
