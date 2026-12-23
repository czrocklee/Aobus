// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/test/support/TrackTableTestSupport.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/TrackSection.h"
#include "tui/track/TrackTable.h"
#include <ao/CoreIds.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/pixel.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ao::tui::test
{
  ftxui::Element trackTableView(std::span<rt::TrackRow const> const tracks,
                                std::int32_t const selectedIndex,
                                TrackId const playingTrackId,
                                rt::TrackPresentationSpec const& presentation,
                                TrackTableViewOptions const& options)
  {
    return ao::tui::trackTableView(
      ao::test::englishMessageCatalog(), tracks, selectedIndex, playingTrackId, presentation, options);
  }

  ftxui::Element trackTableView(std::span<rt::TrackRow const> const tracks,
                                std::span<TrackSection const> const sections,
                                std::int32_t const selectedIndex,
                                TrackId const playingTrackId,
                                rt::TrackPresentationSpec const& presentation,
                                TrackTableViewOptions const& options)
  {
    return ao::tui::trackTableView(
      ao::test::englishMessageCatalog(), tracks, sections, selectedIndex, playingTrackId, presentation, options);
  }

  std::string lineContaining(std::string_view text, std::string_view needle)
  {
    auto const position = text.find(needle);

    if (position == std::string_view::npos)
    {
      return {};
    }

    auto const lineBegin = text.rfind('\n', position);
    auto const lineEnd = text.find('\n', position);
    auto const begin = lineBegin == std::string_view::npos ? 0 : lineBegin + 1;
    auto const end = lineEnd == std::string_view::npos ? text.size() : lineEnd;
    return std::string{text.substr(begin, end - begin)};
  }

  std::int32_t cellPosition(std::string_view line, std::string_view needle)
  {
    auto const position = line.find(needle);

    CAPTURE(line, needle);
    REQUIRE(position != std::string_view::npos);

    return static_cast<std::int32_t>(ftxui::string_width(line.substr(0, position)));
  }

  ftxui::Pixel const& pixelUnder(RenderedElement const& rendered,
                                 std::string_view const headerLabel,
                                 std::string_view const rowNeedle)
  {
    auto const header = lineContaining(rendered.text, "Title");
    auto const rowLine = lineIndexContaining(rendered.text, rowNeedle);

    REQUIRE(rowLine >= 0);
    return rendered.screen.PixelAt(cellPosition(header, headerLabel), rowLine);
  }

  std::vector<rt::TrackRow> manyTracks(std::size_t const count)
  {
    auto tracks = std::vector<rt::TrackRow>{};
    tracks.reserve(count);

    for (std::size_t index = 0; index < count; ++index)
    {
      tracks.push_back(rt::TrackRow{
        .id = TrackId{static_cast<std::uint32_t>(index + 1)},
        .title = std::format("Track {:05}", index),
        .artist = "Artist",
        .album = "Album",
        .duration = std::chrono::seconds{60},
        .trackNumber = static_cast<std::uint16_t>((index % 99) + 1),
      });
    }

    return tracks;
  }
} // namespace ao::tui::test
