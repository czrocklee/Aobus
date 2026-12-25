// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/track/TrackSection.h"

#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/TuiMessageId.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <utility>

namespace ao::tui
{
  std::string trackSectionDisplayName(i18n::MessageCatalog const& textCatalog, TrackSection const& section)
  {
    return section.primaryText.empty()
             ? std::string{i18n::requiredText(textCatalog, i18n::TuiMessageId::UntitledSection)}
             : section.primaryText;
  }

  std::int32_t trackVisualRow(std::int32_t const trackIndex, std::span<TrackSection const> const sections) noexcept
  {
    if (trackIndex < 0)
    {
      return -1;
    }

    std::int32_t headerCount = 0;

    for (auto const& section : sections)
    {
      if (std::cmp_less_equal(section.rowBegin, trackIndex))
      {
        ++headerCount;
      }
    }

    return trackIndex + headerCount;
  }

  std::int32_t trackIndexForVisualRow(std::int32_t const visualRow,
                                      std::size_t const trackCount,
                                      std::span<TrackSection const> const sections) noexcept
  {
    if (trackCount == 0)
    {
      return 0;
    }

    auto const maxVisualRow = static_cast<std::int32_t>(std::min<std::size_t>(
      trackCount + sections.size() - 1, static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())));
    auto const clampedVisualRow = std::clamp(visualRow, 0, maxVisualRow);
    std::int32_t headersBefore = 0;

    for (auto const& section : sections)
    {
      auto const headerRow = static_cast<std::int32_t>(section.rowBegin) + headersBefore;

      if (clampedVisualRow == headerRow)
      {
        return static_cast<std::int32_t>(std::min(section.rowBegin, trackCount - 1));
      }

      if (clampedVisualRow < headerRow)
      {
        break;
      }

      ++headersBefore;
    }

    auto const trackIndex = clampedVisualRow - headersBefore;
    auto const maxTrackIndex = static_cast<std::int32_t>(
      std::min<std::size_t>(trackCount - 1, static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())));
    return std::clamp(trackIndex, 0, maxTrackIndex);
  }
} // namespace ao::tui
