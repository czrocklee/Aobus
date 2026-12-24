// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>

#include <cstdint>
#include <vector>

namespace ao::tui
{
  enum class TrackSelectionScope : std::uint8_t
  {
    Focused,
    Marked,
    MarkedWithoutFocus,
  };

  struct TrackSelection final
  {
    std::vector<TrackId> ids{};
    TrackSelectionScope scope = TrackSelectionScope::Focused;
  };
} // namespace ao::tui
