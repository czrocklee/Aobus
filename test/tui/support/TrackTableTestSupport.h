// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "tui/track/TrackSection.h"
#include "tui/track/TrackTable.h"
#include <ao/CoreIds.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/pixel.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ao::tui::test
{
  struct RenderedElement;

  ftxui::Element trackTableView(std::span<rt::TrackRow const> tracks,
                                std::int32_t selectedIndex,
                                TrackId playingTrackId,
                                rt::TrackPresentationSpec const& presentation,
                                TrackTableViewOptions const& options = {});

  ftxui::Element trackTableView(std::span<rt::TrackRow const> tracks,
                                std::span<TrackSection const> sections,
                                std::int32_t selectedIndex,
                                TrackId playingTrackId,
                                rt::TrackPresentationSpec const& presentation,
                                TrackTableViewOptions const& options = {});

  std::string lineContaining(std::string_view text, std::string_view needle);

  std::int32_t cellPosition(std::string_view line, std::string_view needle);

  /// The first cell under @p headerLabel on the row that contains @p rowNeedle.
  ftxui::Pixel const& pixelUnder(RenderedElement const& rendered,
                                 std::string_view headerLabel,
                                 std::string_view rowNeedle);

  std::vector<rt::TrackRow> manyTracks(std::size_t count);
} // namespace ao::tui::test
