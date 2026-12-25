// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::tui
{
  struct TrackSection final
  {
    std::size_t rowBegin = 0;
    std::size_t rowCount = 0;
    std::string primaryText{};
    std::string secondaryText{};
    std::string tertiaryText{};
    ResourceId imageId{kInvalidResourceId};
  };

  std::string trackSectionDisplayName(i18n::MessageCatalog const& textCatalog, TrackSection const& section);

  std::int32_t trackVisualRow(std::int32_t trackIndex, std::span<TrackSection const> sections) noexcept;
  std::int32_t trackIndexForVisualRow(std::int32_t visualRow,
                                      std::size_t trackCount,
                                      std::span<TrackSection const> sections) noexcept;
} // namespace ao::tui
