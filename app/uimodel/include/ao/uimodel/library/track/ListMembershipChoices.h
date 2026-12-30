// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace ao::rt
{
  class LibrarySnapshot;
  class TextOrderingPolicy;
}

namespace ao::uimodel
{
  enum class ListMembershipScope : std::uint8_t
  {
    Eligible,
    OutsideParent,
    Unavailable,
  };

  struct ListMembershipChoice final
  {
    WritableTagListTarget target;
    std::size_t memberCount = 0;
    ListMembershipScope scope = ListMembershipScope::Unavailable;
  };

  /// Counts only selected members inside each parent scope. Supply unique, nonempty, existing IDs.
  Result<std::vector<ListMembershipChoice>> listMembershipChoices(rt::LibrarySnapshot const& snapshot,
                                                                  std::span<TrackId const> ids,
                                                                  rt::TextOrderingPolicy const* ordering);

  bool isSharedMembershipTag(rt::LibrarySnapshot const& snapshot, ListId exceptListId, std::string_view tag);

  /// A virtual parent admits every nonempty selection of existing tracks.
  bool isSelectionInListScope(rt::LibrarySnapshot const& snapshot, ListId parentId, std::span<TrackId const> ids);
} // namespace ao::uimodel
