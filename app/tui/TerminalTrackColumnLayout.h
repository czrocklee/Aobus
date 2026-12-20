// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/rt/TrackField.h>

#include <cstdint>
#include <vector>

namespace ao::tui
{
  inline constexpr std::int32_t kMinimumTrackColumnWidthColumns = 8;

  struct TerminalTrackColumn final
  {
    rt::TrackField field = rt::TrackField::Title;
    std::int32_t columns = kMinimumTrackColumnWidthColumns;

    bool operator==(TerminalTrackColumn const&) const = default;
  };

  struct TerminalTrackColumnLayout final
  {
    std::vector<TerminalTrackColumn> columns{};
    std::int32_t availableColumns = 0;

    bool operator==(TerminalTrackColumnLayout const&) const = default;
  };
} // namespace ao::tui
