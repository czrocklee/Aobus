// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/track/TrackTable.h"

#include "tui/common/Style.h"
#include "tui/list/NavigationGeometry.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/test/support/TrackTableTestSupport.h"
#include "tui/track/TerminalTrackColumnLayout.h"
#include "tui/track/TrackSection.h"
#include "tui/track/TrackTableHitRegions.h"
#include <ao/CoreIds.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/pixel.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("TrackTable - framed rows share the right padding with the scrollbar")
  {
    using namespace ftxui;
    auto const presentation = rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::Title}};

    for (auto const count : {0U, 2U, 40U})
    {
      for (auto const columns : {80, 140})
      {
        auto const tracks = manyTracks(count);
        auto const geometry = navigationGeometry(columns, 0, false);
        auto regions = std::vector<TrackRowHitRegion>{};
        auto handles = std::vector<TrackColumnResizeHandle>{};
        auto tableBox = Box{};
        auto tablePtr = trackTableView(tracks,
                                       0,
                                       kInvalidTrackId,
                                       presentation,
                                       {
                                         .resizeHandles = &handles,
                                         .tableBox = &tableBox,
                                         .trackRowHitRegions = &regions,
                                         .availableColumns = geometry.trackColumns,
                                         .emptyText = std::string(2 * static_cast<std::size_t>(columns), 'X'),
                                       });
        auto const rendered =
          renderElement(style::titledPanel("", style::scrollablePanelBody(std::move(tablePtr))), columns, 10);
        CHECK(tableBox.x_min == 2);
        CHECK(tableBox.x_max == columns - 2);
        REQUIRE(handles.size() == 1);
        CHECK(handles.front().availableColumns == tableBox.x_max - tableBox.x_min + 1);

        if (count == 0)
        {
          CHECK(regions.empty());

          for (std::int32_t row = 2; row < 9; ++row)
          {
            auto const& gutter = rendered.screen.PixelAt(columns - 2, row).character;
            CHECK((gutter.empty() || gutter == " "));
          }

          continue;
        }

        REQUIRE_FALSE(regions.empty());
        auto const selectedRow = regions.front().box;
        CHECK(selectedRow.x_min == 2);
        CHECK(selectedRow.x_max == columns - 3);
        checkDefaultSurface(rendered.screen.PixelAt(1, selectedRow.y_min));
        checkInteractiveSurface(rendered.screen.PixelAt(2, selectedRow.y_min));
        checkInteractiveSurface(rendered.screen.PixelAt(columns - 3, selectedRow.y_min));
        checkDefaultSurface(rendered.screen.PixelAt(columns - 2, selectedRow.y_min));
        auto const& scrollbar = rendered.screen.PixelAt(columns - 2, selectedRow.y_min).character;
        CHECK((!scrollbar.empty() && scrollbar != " ") == (count == 40));
      }
    }
  }

  TEST_CASE("TrackTable - track rows keep metadata columns aligned")
  {
    auto const tracks = std::array{
      rt::TrackRow{
        .id = TrackId{1},
        .title = "Alpha",
        .artist = "Artist One",
        .album = "Album One",
        .duration = std::chrono::seconds{65},
      },
      rt::TrackRow{
        .id = TrackId{2},
        .title = "Beta",
        .artist = "Artist Two",
        .album = "Album Two",
        .duration = std::chrono::seconds{125},
      },
    };

    auto const rendered =
      renderElement(trackTableView(tracks, -1, TrackId{2}, rt::defaultTrackPresentationSpec()), 180);
    auto const header = lineContaining(rendered.text, "Title");
    auto const first = lineContaining(rendered.text, "Alpha");
    auto const second = lineContaining(rendered.text, "Beta");

    REQUIRE_FALSE(header.empty());
    REQUIRE_FALSE(first.empty());
    REQUIRE_FALSE(second.empty());

    CHECK(cellPosition(first, "Artist One") == cellPosition(header, "Artist"));
    CHECK(cellPosition(second, "Artist Two") == cellPosition(header, "Artist"));
    CHECK(cellPosition(first, "Album One") == cellPosition(header, "Album"));
    CHECK(cellPosition(second, "Album Two") == cellPosition(header, "Album"));
    CHECK(cellPosition(first, "1:05") + ftxui::string_width("1:05") ==
          cellPosition(header, "Duration") + ftxui::string_width("Duration"));
    CHECK(cellPosition(second, "2:05") + ftxui::string_width("2:05") ==
          cellPosition(header, "Duration") + ftxui::string_width("Duration"));
    CHECK(cellPosition(first, " ╎ ") == cellPosition(header, " | "));
    CHECK(cellPosition(second, " ╎ ") == cellPosition(header, " | "));
    CHECK(pixelUnder(rendered, "|", "Alpha").dim);
  }

  TEST_CASE("TrackTable - wide glyph titles do not shift metadata columns")
  {
    auto const tracks = std::array{
      rt::TrackRow{
        .id = TrackId{1},
        .title = "今日から思い出（Live in church ver.）",
        .artist = "Aimer",
        .album = "After Dark",
      },
      rt::TrackRow{.id = TrackId{2}, .title = "ASCII title", .artist = "Artist Two", .album = "Album Two"},
    };

    auto const text = renderText(trackTableView(tracks, -1, kInvalidTrackId, rt::defaultTrackPresentationSpec()), 180);
    auto const header = lineContaining(text, "Title");
    auto const first = lineContaining(text, "今日から思い出");
    auto const second = lineContaining(text, "ASCII title");

    REQUIRE_FALSE(header.empty());
    REQUIRE_FALSE(first.empty());
    REQUIRE_FALSE(second.empty());

    CHECK(cellPosition(first, "Aimer") == cellPosition(header, "Artist"));
    CHECK(cellPosition(second, "Artist Two") == cellPosition(header, "Artist"));
    CHECK(cellPosition(first, "After Dark") == cellPosition(header, "Album"));
    CHECK(cellPosition(second, "Album Two") == cellPosition(header, "Album"));
  }

  TEST_CASE("TrackTable - playing marker uses its own leading column")
  {
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1}, .title = "Alpha", .trackNumber = 7},
      rt::TrackRow{.id = TrackId{2}, .title = "Beta", .trackNumber = 8},
    };

    auto const text = renderText(trackTableView(tracks, -1, TrackId{2}, rt::defaultTrackPresentationSpec()));
    auto const first = lineContaining(text, "Alpha");
    auto const second = lineContaining(text, "Beta");

    REQUIRE_FALSE(first.empty());
    REQUIRE_FALSE(second.empty());

    CHECK_FALSE(first.contains('>'));
    CHECK(second.find('>') == 0);
    CHECK(cellPosition(first, "7") == cellPosition(second, "8"));
  }

  TEST_CASE("TrackTable - empty state remains visible")
  {
    auto const tracks = std::span<rt::TrackRow const>{};
    auto const text = renderText(trackTableView(tracks, 0, kInvalidTrackId, rt::defaultTrackPresentationSpec()));

    CHECK(text.contains("Title"));
    CHECK(text.contains("This List has no tracks. Choose another List to browse."));
  }

  TEST_CASE("TrackTable - presentation controls visible columns")
  {
    auto const presentation = rt::TrackPresentationSpec{
      .visibleFields = {rt::TrackField::Title, rt::TrackField::Year, rt::TrackField::Duration},
    };
    auto const tracks =
      std::array{rt::TrackRow{.id = TrackId{1}, .title = "Alpha", .duration = std::chrono::seconds{65}, .year = 2026}};

    auto const text = renderText(trackTableView(tracks, -1, kInvalidTrackId, presentation));

    CHECK(text.contains("Title"));
    CHECK(text.contains("Year"));
    CHECK(text.contains("Duration"));
    CHECK_FALSE(text.contains("Artist"));
    CHECK_FALSE(text.contains("Album"));
    CHECK(text.contains("2026"));
    CHECK(text.contains("1:05"));
  }

  TEST_CASE("TrackTable - maps track rows through section headers")
  {
    auto const sections = std::vector{
      TrackSection{.rowBegin = 0, .rowCount = 2, .primaryText = "Album A"},
      TrackSection{.rowBegin = 2, .rowCount = 1, .primaryText = "Album B"},
    };

    CHECK(trackVisualRow(0, sections) == 1);
    CHECK(trackVisualRow(-1, sections) == -1);
    CHECK(trackVisualRow(1, sections) == 2);
    CHECK(trackVisualRow(2, sections) == 4);
    CHECK(trackIndexForVisualRow(0, 3, sections) == 0);
    CHECK(trackIndexForVisualRow(1, 3, sections) == 0);
    CHECK(trackIndexForVisualRow(2, 3, sections) == 1);
    CHECK(trackIndexForVisualRow(3, 3, sections) == 2);
    CHECK(trackIndexForVisualRow(4, 3, sections) == 2);
  }

  TEST_CASE("TrackTable - only manual column sorting marks a header with its direction")
  {
    auto const tracks = std::array{rt::TrackRow{.id = TrackId{1}, .title = "Alpha"}};
    auto presentation = rt::builtinTrackPresentationPreset(rt::BuiltinPreset::Songs).spec;
    auto const tableText = [&] { return renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation), 80); };

    CHECK_FALSE(tableText().contains("↑"));
    presentation.optColumnSort = rt::TrackColumnSort{.column = rt::TrackField::Duration, .ascending = false};
    auto const durationSort = tableText();
    CHECK(durationSort.contains("↓ Dur"));
    CHECK_FALSE(durationSort.contains("↑"));

    presentation.optColumnSort = rt::TrackColumnSort{.column = rt::TrackField::Artist};
    auto const artistSort = tableText();
    CHECK(artistSort.contains("↑ Artist"));
    CHECK_FALSE(artistSort.contains("↑ Title"));
    CHECK_FALSE(artistSort.contains("↓"));
  }

  TEST_CASE("TrackTable - grouped sections render as non-selectable headers")
  {
    auto const presentation =
      rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::Title, rt::TrackField::Duration}};
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1}, .title = "A One", .duration = std::chrono::seconds{61}},
      rt::TrackRow{.id = TrackId{2}, .title = "A Two", .duration = std::chrono::seconds{62}},
      rt::TrackRow{.id = TrackId{3}, .title = "B One", .duration = std::chrono::seconds{63}},
    };
    auto const sections = std::vector{
      TrackSection{.rowBegin = 0, .rowCount = 2, .primaryText = "Album A", .secondaryText = "Artist"},
      TrackSection{.rowBegin = 2, .rowCount = 1, .primaryText = "Album B", .secondaryText = "Artist"},
    };
    auto sectionHitRegions = std::vector<TrackSectionRowHitRegion>{};

    auto const rendered =
      renderElement(trackTableView(tracks,
                                   sections,
                                   2,
                                   kInvalidTrackId,
                                   presentation,
                                   TrackTableViewOptions{.sectionRowHitRegions = &sectionHitRegions}),
                    100);
    auto const albumALine = lineIndexContaining(rendered.text, "Album A");
    auto const firstTrackLine = lineIndexContaining(rendered.text, "A One");
    auto const albumBLine = lineIndexContaining(rendered.text, "Album B");
    auto const selectedTrackLine = lineIndexContaining(rendered.text, "B One");

    REQUIRE(albumALine >= 0);
    REQUIRE(firstTrackLine >= 0);
    REQUIRE(albumBLine >= 0);
    REQUIRE(selectedTrackLine >= 0);
    CHECK(albumALine < firstTrackLine);
    CHECK(albumBLine < selectedTrackLine);
    auto const optArtist = findTextCells(rendered.screen, "Artist");
    REQUIRE(optArtist);
    CHECK(optArtist->y_min == albumALine);
    checkSecondaryText(rendered.screen.PixelAt(optArtist->x_min, albumALine));
    CHECK_FALSE(rendered.screen.PixelAt(2, albumBLine).inverted);
    CHECK_FALSE(rendered.screen.PixelAt(2, selectedTrackLine).inverted);
    checkInteractiveSurface(rendered.screen.PixelAt(2, selectedTrackLine));
    REQUIRE(sectionHitRegions.size() == 2);
    CHECK(sectionHitRegions[1].sectionIndex == 1);
    CHECK(sectionHitRegions[1].box.y_min == albumBLine);
  }

  TEST_CASE("TrackTable - negative selection does not highlight section headers")
  {
    auto const presentation =
      rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::Title, rt::TrackField::Duration}};
    auto const tracks =
      std::array{rt::TrackRow{.id = TrackId{1}, .title = "A One", .duration = std::chrono::seconds{61}}};
    auto const sections = std::vector{TrackSection{.rowBegin = 0, .rowCount = 1, .primaryText = "Album A"}};

    auto const rendered = renderElement(trackTableView(tracks, sections, -1, kInvalidTrackId, presentation), 100);
    auto const sectionLine = lineIndexContaining(rendered.text, "Album A");
    auto const trackLine = lineIndexContaining(rendered.text, "A One");

    REQUIRE(sectionLine >= 0);
    REQUIRE(trackLine >= 0);
    CHECK_FALSE(rendered.screen.PixelAt(2, sectionLine).inverted);
    CHECK_FALSE(rendered.screen.PixelAt(2, trackLine).inverted);
  }

  TEST_CASE("TrackTable - projected column widths reposition following columns")
  {
    auto const presentation =
      rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::Title, rt::TrackField::Duration}};
    auto const tracks =
      std::array{rt::TrackRow{.id = TrackId{1}, .title = "Alpha", .duration = std::chrono::seconds{65}}};
    auto const defaultText = renderText(trackTableView(tracks, -1, kInvalidTrackId, presentation), 120);
    auto const defaultHeader = lineContaining(defaultText, "Duration");
    auto const resizedLayout = TerminalTrackColumnLayout{
      .columns =
        {
          TerminalTrackColumn{.field = rt::TrackField::Title, .columns = 12},
          TerminalTrackColumn{.field = rt::TrackField::Duration, .columns = 8},
        },
      .availableColumns = 120,
    };

    auto const resizedText = renderText(
      trackTableView(tracks, -1, kInvalidTrackId, presentation, TrackTableViewOptions{.columnLayout = &resizedLayout}),
      120);
    auto const resizedHeader = lineContaining(resizedText, "Duration");

    REQUIRE_FALSE(defaultHeader.empty());
    REQUIRE_FALSE(resizedHeader.empty());
    CHECK(cellPosition(resizedHeader, "Duration") < cellPosition(defaultHeader, "Duration"));
  }

  TEST_CASE("TrackTable - available terminal width expands flexible columns")
  {
    auto const presentation = rt::TrackPresentationSpec{
      .visibleFields = {rt::TrackField::Title, rt::TrackField::Artist, rt::TrackField::Album},
    };
    auto const tracks =
      std::array{rt::TrackRow{.id = TrackId{1}, .title = "Alpha", .artist = "Artist", .album = "Album"}};
    auto narrowHandles = std::vector<TrackColumnResizeHandle>{};
    auto wideHandles = std::vector<TrackColumnResizeHandle>{};

    auto const narrowRendered =
      renderElement(trackTableView(tracks,
                                   -1,
                                   kInvalidTrackId,
                                   presentation,
                                   TrackTableViewOptions{.resizeHandles = &narrowHandles, .availableColumns = 100}),
                    100);
    auto const wideRendered =
      renderElement(trackTableView(tracks,
                                   -1,
                                   kInvalidTrackId,
                                   presentation,
                                   TrackTableViewOptions{.resizeHandles = &wideHandles, .availableColumns = 120}),
                    120);

    REQUIRE_FALSE(narrowRendered.text.empty());
    REQUIRE_FALSE(wideRendered.text.empty());
    REQUIRE(narrowHandles.size() == 3);
    REQUIRE(wideHandles.size() == 3);
    CHECK(wideHandles[0].columns > narrowHandles[0].columns);
    CHECK(wideHandles[1].columns > narrowHandles[1].columns);
    CHECK(wideHandles[2].columns > narrowHandles[2].columns);
    CHECK(narrowHandles[0].availableColumns == 100);
    CHECK(wideHandles[0].availableColumns == 120);
  }

  TEST_CASE("TrackTable - renderer consumes projected widths without re-solving")
  {
    auto const presentation = rt::TrackPresentationSpec{
      .visibleFields = {rt::TrackField::Title, rt::TrackField::Artist, rt::TrackField::Album},
    };
    auto const tracks =
      std::array{rt::TrackRow{.id = TrackId{1}, .title = "Alpha", .artist = "Artist", .album = "Album"}};
    auto const narrowLayout = TerminalTrackColumnLayout{
      .columns =
        {
          TerminalTrackColumn{.field = rt::TrackField::Title, .columns = 12},
          TerminalTrackColumn{.field = rt::TrackField::Artist, .columns = 30},
          TerminalTrackColumn{.field = rt::TrackField::Album, .columns = 48},
        },
      .availableColumns = 100,
    };
    auto const wideLayout = TerminalTrackColumnLayout{
      .columns =
        {
          TerminalTrackColumn{.field = rt::TrackField::Title, .columns = 12},
          TerminalTrackColumn{.field = rt::TrackField::Artist, .columns = 40},
          TerminalTrackColumn{.field = rt::TrackField::Album, .columns = 58},
        },
      .availableColumns = 120,
    };
    auto narrowHandles = std::vector<TrackColumnResizeHandle>{};
    auto wideHandles = std::vector<TrackColumnResizeHandle>{};

    auto const narrowRendered = renderElement(
      trackTableView(tracks,
                     -1,
                     kInvalidTrackId,
                     presentation,
                     TrackTableViewOptions{.columnLayout = &narrowLayout, .resizeHandles = &narrowHandles}),
      100);
    auto const wideRendered =
      renderElement(trackTableView(tracks,
                                   -1,
                                   kInvalidTrackId,
                                   presentation,
                                   TrackTableViewOptions{.columnLayout = &wideLayout, .resizeHandles = &wideHandles}),
                    120);

    REQUIRE_FALSE(narrowRendered.text.empty());
    REQUIRE_FALSE(wideRendered.text.empty());
    REQUIRE(narrowHandles.size() == 3);
    REQUIRE(wideHandles.size() == 3);
    CHECK(narrowHandles[0].columns == 12);
    CHECK(wideHandles[0].columns == 12);
    CHECK(wideHandles[1].columns > narrowHandles[1].columns);
    CHECK(wideHandles[2].columns > narrowHandles[2].columns);
    CHECK(narrowHandles[0].box.x_max - narrowHandles[0].box.x_min + 1 == 12);
    CHECK(wideHandles[0].box.x_min == narrowHandles[0].box.x_min);
    CHECK(wideHandles[0].box.x_max == narrowHandles[0].box.x_max);
    CHECK(narrowHandles[1].box.x_max - narrowHandles[1].box.x_min + 1 == 30);
    CHECK(wideHandles[1].box.x_max - wideHandles[1].box.x_min + 1 == 40);
    CHECK(narrowHandles[2].box.x_max - narrowHandles[2].box.x_min + 1 == 47);
    CHECK(wideHandles[2].box.x_max - wideHandles[2].box.x_min + 1 == 57);
    CHECK(wideHandles[2].box.x_min == narrowHandles[2].box.x_min + 10);
  }

  TEST_CASE("TrackTable - narrow available width clamps columns to terminal minimum")
  {
    auto const presentation = rt::TrackPresentationSpec{
      .visibleFields = {rt::TrackField::Title, rt::TrackField::Artist, rt::TrackField::Album},
    };
    auto const tracks =
      std::array{rt::TrackRow{.id = TrackId{1}, .title = "Alpha", .artist = "Artist", .album = "Album"}};
    auto handles = std::vector<TrackColumnResizeHandle>{};

    auto const rendered =
      renderElement(trackTableView(tracks,
                                   -1,
                                   kInvalidTrackId,
                                   presentation,
                                   TrackTableViewOptions{.resizeHandles = &handles, .availableColumns = 30}),
                    40);

    REQUIRE_FALSE(rendered.text.empty());
    REQUIRE(handles.size() == 3);
    CHECK(handles[0].columns == kMinimumTrackColumnWidthColumns);
    CHECK(handles[1].columns == kMinimumTrackColumnWidthColumns);
    CHECK(handles[2].columns == kMinimumTrackColumnWidthColumns);
  }

  TEST_CASE("TrackTable - header exposes resize handles")
  {
    auto const presentation =
      rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::Title, rt::TrackField::Duration}};
    auto const tracks =
      std::array{rt::TrackRow{.id = TrackId{1}, .title = "Alpha", .duration = std::chrono::seconds{65}}};
    auto handles = std::vector<TrackColumnResizeHandle>{};

    auto const rendered = renderElement(
      trackTableView(tracks, -1, kInvalidTrackId, presentation, TrackTableViewOptions{.resizeHandles = &handles}), 120);

    REQUIRE_FALSE(rendered.text.empty());
    REQUIRE(handles.size() == 2);
    CHECK(handles[0].field == rt::TrackField::Title);
    CHECK(handles[0].columns > 0);
    CHECK(handles[0].box.x_min < handles[0].box.x_max);
    CHECK(handles[0].box.y_min == handles[0].box.y_max);
    // The handle ends at its cell; the visible rule follows its one-cell gutter.
    CHECK(rendered.screen.PixelAt(handles[0].box.x_max + 1, handles[0].box.y_min).character == " ");
    CHECK(rendered.screen.PixelAt(handles[0].box.x_max + 2, handles[0].box.y_min).character == "|");
  }

  TEST_CASE("TrackTable - selected row is scrolled into a short viewport")
  {
    auto tracks = std::vector<rt::TrackRow>{};

    for (std::int32_t index = 0; index < 30; ++index)
    {
      tracks.push_back(rt::TrackRow{
        .id = TrackId{static_cast<std::uint32_t>(index + 1)},
        .title = std::format("Track {:02}", index),
        .trackNumber = static_cast<std::uint16_t>(index + 1),
      });
    }

    auto const presentation =
      rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::DisplayTrackNumber, rt::TrackField::Title}};
    auto const rendered = renderElement(trackTableView(tracks, 24, kInvalidTrackId, presentation), 48, 7);

    CHECK(rendered.text.contains("Track 24"));
    CHECK_FALSE(rendered.text.contains("Track 00"));
  }

  TEST_CASE("TrackTable - title column expands on wide terminals")
  {
    auto const presentation =
      rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::Title, rt::TrackField::Duration}};
    auto const tracks = std::array{
      rt::TrackRow{
        .id = TrackId{1},
        .title = "A very long title that should still reveal the wide-terminal-tail marker",
        .duration = std::chrono::seconds{65},
      },
    };

    auto const text = renderText(
      trackTableView(tracks, -1, kInvalidTrackId, presentation, TrackTableViewOptions{.availableColumns = 140}), 140);

    CHECK(text.contains("wide-terminal-tail"));
  }
} // namespace ao::tui::test
