// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/rt/TrackField.h>

#include <ftxui/screen/box.hpp>

#include <cstdint>

namespace ao::tui
{
  struct TrackColumnResizeHandle final
  {
    rt::TrackField field = rt::TrackField::Title;
    bool nextSortAscending = true;
    // The full header cell, used for sorting as well as to locate its resize edge.
    ftxui::Box box{};
    std::int32_t columns = 0;
    std::int32_t availableColumns = 0;
  };

  struct TrackSectionRowHitRegion final
  {
    std::int32_t sectionIndex = -1;
    ftxui::Box box{};
  };

  struct TrackRowHitRegion final
  {
    TrackId id = kInvalidTrackId;
    std::int32_t rowIndex = -1;
    ftxui::Box box{};
  };
} // namespace ao::tui
