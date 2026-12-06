// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/TrackTable.h"

#include "test/MessageCatalogTestSupport.h"
#include "test/tui/RenderTestSupport.h"
#include "tui/NavigationPanel.h"
#include "tui/ShellText.h"
#include "tui/Style.h"
#include "tui/TerminalTrackColumnLayout.h"
#include "tui/TrackSection.h"
#include <ao/CoreIds.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/pixel.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    ftxui::Element trackTableView(std::span<rt::TrackRow const> const tracks,
                                  std::int32_t const selectedIndex,
                                  TrackId const playingTrackId,
                                  rt::TrackPresentationSpec const& presentation,
                                  TrackTableViewOptions const& options = {})
    {
      return ao::tui::trackTableView(
        ao::test::englishMessageCatalog(), tracks, selectedIndex, playingTrackId, presentation, options);
    }

    ftxui::Element trackTableView(std::span<rt::TrackRow const> const tracks,
                                  std::span<TrackSection const> const sections,
                                  std::int32_t const selectedIndex,
                                  TrackId const playingTrackId,
                                  rt::TrackPresentationSpec const& presentation,
                                  TrackTableViewOptions const& options = {})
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

      return static_cast<std::int32_t>(ftxui::string_width(std::string{line.substr(0, position)}));
    }

    // The widths at which a cell's placeholder contract must hold: a roomy
    // terminal and one that squeezes every column toward its minimum.
    constexpr auto kPlaceholderTableWidths = std::to_array<std::int32_t>({120, 48});

    RenderedElement renderTableAt(std::span<rt::TrackRow const> const tracks,
                                  rt::TrackPresentationSpec const& presentation,
                                  std::int32_t const selectedIndex,
                                  std::int32_t const columns,
                                  TrackTableViewOptions options = {})
    {
      options.availableColumns = columns;
      return renderElement(
        trackTableView(tracks, selectedIndex, kInvalidTrackId, presentation, std::move(options)), columns);
    }

    /// The first cell under @p headerLabel on the row that contains @p rowNeedle.
    ftxui::Pixel const& pixelUnder(RenderedElement const& rendered,
                                   std::string_view const headerLabel,
                                   std::string_view const rowNeedle)
    {
      auto const header = lineContaining(rendered.text, "Title");
      auto const rowLine = lineIndexContaining(rendered.text, rowNeedle);

      REQUIRE(rowLine >= 0);
      return rendered.screen.PixelAt(cellPosition(header, headerLabel), rowLine);
    }

    /// The cell holding the last character of a right-aligned value under
    /// @p headerLabel on the row that contains @p rowNeedle.
    ftxui::Pixel const& pixelAtEndOf(RenderedElement const& rendered,
                                     std::string_view const headerLabel,
                                     std::string_view const rowNeedle)
    {
      auto const header = lineContaining(rendered.text, "Title");
      auto const rowLine = lineIndexContaining(rendered.text, rowNeedle);
      auto const endColumn = cellPosition(header, headerLabel) + ftxui::string_width(std::string{headerLabel}) - 1;

      REQUIRE(rowLine >= 0);
      return rendered.screen.PixelAt(endColumn, rowLine);
    }

    std::vector<rt::TrackRow> manyTracks(std::size_t const count)
    {
      auto tracks = std::vector<rt::TrackRow>{};
      tracks.reserve(count);

      for (std::size_t index = 0; index < count; ++index)
      {
        tracks.push_back(rt::TrackRow{.id = TrackId{static_cast<std::uint32_t>(index + 1)},
                                      .title = std::format("Track {:05}", index),
                                      .artist = "Artist",
                                      .album = "Album",
                                      .duration = std::chrono::seconds{60},
                                      .trackNumber = static_cast<std::uint16_t>((index % 99) + 1)});
      }

      return tracks;
    }

    // Sectioned list of `sectionCount` equal-sized groups covering `perSection`
    // tracks each, matching the projection's contiguous row-range convention.
    std::vector<TrackSection> equalSections(std::size_t const sectionCount, std::size_t const perSection)
    {
      auto sections = std::vector<TrackSection>{};
      sections.reserve(sectionCount);

      for (std::size_t index = 0; index < sectionCount; ++index)
      {
        sections.push_back(TrackSection{
          .rowBegin = index * perSection, .rowCount = perSection, .primaryText = std::format("Album {:03}", index)});
      }

      return sections;
    }

    // Reference implementation of the header interleaving used by trackTableView
    // before virtualization, against which enumerateTrackTableRows is checked.
    std::vector<TrackTableRowRef> bruteForceTrackTableRows(std::span<TrackSection const> const sections,
                                                           std::size_t const trackCount)
    {
      auto rows = std::vector<TrackTableRowRef>{};
      std::size_t sectionIndex = 0;

      for (std::size_t trackIndex = 0; trackIndex < trackCount; ++trackIndex)
      {
        while (sectionIndex < sections.size() && sections[sectionIndex].rowBegin <= trackIndex)
        {
          rows.push_back(TrackTableRowRef{.isSectionHeader = true, .sectionIndex = sectionIndex});
          ++sectionIndex;
        }

        rows.push_back(TrackTableRowRef{.isSectionHeader = false, .trackIndex = trackIndex});
      }

      return rows;
    }

    bool isSameRowRef(TrackTableRowRef const& lhs, TrackTableRowRef const& rhs)
    {
      if (lhs.isSectionHeader != rhs.isSectionHeader)
      {
        return false;
      }

      return lhs.isSectionHeader ? lhs.sectionIndex == rhs.sectionIndex : lhs.trackIndex == rhs.trackIndex;
    }
  } // namespace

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
                                       {.resizeHandles = &handles,
                                        .tableBox = &tableBox,
                                        .trackRowHitRegions = &regions,
                                        .availableColumns = geometry.trackColumns,
                                        .emptyText = std::string(2 * static_cast<std::size_t>(columns), 'X')});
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
        CHECK(rendered.screen.PixelAt(1, selectedRow.y_min).background_color == Color::Default);
        CHECK(rendered.screen.PixelAt(2, selectedRow.y_min).background_color == Color::Yellow);
        CHECK(rendered.screen.PixelAt(columns - 3, selectedRow.y_min).background_color == Color::Yellow);
        CHECK(rendered.screen.PixelAt(columns - 2, selectedRow.y_min).background_color == Color::Default);
        auto const& scrollbar = rendered.screen.PixelAt(columns - 2, selectedRow.y_min).character;
        CHECK((!scrollbar.empty() && scrollbar != " ") == (count == 40));
      }
    }
  }

  TEST_CASE("TrackTable - track rows keep metadata columns aligned")
  {
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1},
                   .title = "Alpha",
                   .artist = "Artist One",
                   .album = "Album One",
                   .duration = std::chrono::seconds{65}},
      rt::TrackRow{.id = TrackId{2},
                   .title = "Beta",
                   .artist = "Artist Two",
                   .album = "Album Two",
                   .duration = std::chrono::seconds{125}},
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
        .id = TrackId{1}, .title = "今日から思い出（Live in church ver.）", .artist = "Aimer", .album = "After Dark"},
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
      .visibleFields = {rt::TrackField::Title, rt::TrackField::Year, rt::TrackField::Duration}};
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

  TEST_CASE("TrackTable credits - compact categories count every entry including duplicates")
  {
    auto const presentation = rt::TrackPresentationSpec{
      .visibleFields = {rt::TrackField::Conductor, rt::TrackField::Ensemble, rt::TrackField::Soloist}};
    auto const tracks = std::array{rt::TrackRow{.id = TrackId{1},
                                                .conductor = "A",
                                                .ensemble = "Group",
                                                .soloist = "Solo",
                                                .conductorCount = 3,
                                                .ensembleCount = 1,
                                                .soloistCount = 2}};

    for (auto const columns : {48, 120})
    {
      auto const rendered = renderTableAt(tracks, presentation, 0, columns);
      CHECK(rendered.text.contains("A +2"));
      CHECK(rendered.text.contains("Group"));
      CHECK(rendered.text.contains("Solo +1"));
      CHECK_FALSE(rendered.text.contains("Group +"));
    }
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
      .visibleFields = {rt::TrackField::Title, rt::TrackField::Artist, rt::TrackField::Album}};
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
      .visibleFields = {rt::TrackField::Title, rt::TrackField::Artist, rt::TrackField::Album}};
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
      .visibleFields = {rt::TrackField::Title, rt::TrackField::Artist, rt::TrackField::Album}};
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

  TEST_CASE("TrackTable - selected row style fills the table width")
  {
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1}, .title = "Alpha"},
      rt::TrackRow{.id = TrackId{2}, .title = "Beta"},
    };

    auto const rendered = renderElement(trackTableView(tracks, 1, TrackId{2}, rt::defaultTrackPresentationSpec()), 96);
    auto const row = lineIndexContaining(rendered.text, "Beta");

    REQUIRE(row >= 0);
    CHECK_FALSE(rendered.screen.PixelAt(2, row).inverted);
    checkInteractiveSurface(rendered.screen.PixelAt(2, row));
    CHECK_FALSE(rendered.screen.PixelAt(90, row).inverted);
    checkInteractiveSurface(rendered.screen.PixelAt(90, row));
  }

  TEST_CASE("TrackTable - an unfocused marked row reverses the terminal's own pair")
  {
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1}, .title = "Alpha"},
      rt::TrackRow{.id = TrackId{2}, .title = "Beta"},
    };
    auto const markedIds = std::unordered_set{TrackId{1}};

    auto const rendered = renderElement(trackTableView(tracks,
                                                       -1,
                                                       kInvalidTrackId,
                                                       rt::defaultTrackPresentationSpec(),
                                                       TrackTableViewOptions{.markedTrackIds = &markedIds}),
                                        96);
    auto const markedRow = lineIndexContaining(rendered.text, "Alpha");
    auto const plainRow = lineIndexContaining(rendered.text, "Beta");

    REQUIRE(markedRow >= 0);
    REQUIRE(plainRow >= 0);
    checkMarkedSurface(rendered.screen.PixelAt(2, markedRow));
    checkMarkedSurface(rendered.screen.PixelAt(90, markedRow));
    checkDefaultSurface(rendered.screen.PixelAt(2, plainRow));
    CHECK_FALSE(rendered.screen.PixelAt(2, plainRow).inverted);
  }

  TEST_CASE("TrackTable - a marked focused row reverses the interactive pair")
  {
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1}, .title = "Alpha"},
      rt::TrackRow{.id = TrackId{2}, .title = "Beta"},
    };
    auto const markedIds = std::unordered_set{TrackId{1}};

    auto const rendered = renderElement(trackTableView(tracks,
                                                       0,
                                                       kInvalidTrackId,
                                                       rt::defaultTrackPresentationSpec(),
                                                       TrackTableViewOptions{.markedTrackIds = &markedIds}),
                                        96);
    auto const row = lineIndexContaining(rendered.text, "Alpha");

    auto const plainRow = lineIndexContaining(rendered.text, "Beta");

    REQUIRE(row >= 0);
    REQUIRE(plainRow >= 0);

    // The interactive surface still owns the pair, and the reversal flips it, so
    // the focused row reports its own mark state without a dedicated cell.
    checkInteractiveSurface(rendered.screen.PixelAt(2, row));
    CHECK(rendered.screen.PixelAt(2, row).inverted);
    checkDefaultSurface(rendered.screen.PixelAt(2, plainRow));
    CHECK_FALSE(rendered.screen.PixelAt(2, plainRow).inverted);
  }

  TEST_CASE("TrackTable - the focused surface overrides the playing caret accent")
  {
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1}, .title = "Alpha"},
      rt::TrackRow{.id = TrackId{2}, .title = "Beta"},
    };

    auto const focused = renderElement(trackTableView(tracks, 0, TrackId{1}, rt::defaultTrackPresentationSpec()), 96);
    auto const focusedRow = lineIndexContaining(focused.text, "Alpha");

    REQUIRE(focusedRow >= 0);
    CHECK(focused.screen.PixelAt(0, focusedRow).character == ">");
    checkInteractiveSurface(focused.screen.PixelAt(0, focusedRow));

    auto const unfocused = renderElement(trackTableView(tracks, 1, TrackId{1}, rt::defaultTrackPresentationSpec()), 96);
    auto const unfocusedRow = lineIndexContaining(unfocused.text, "Alpha");

    REQUIRE(unfocusedRow >= 0);
    CHECK(unfocused.screen.PixelAt(0, unfocusedRow).character == ">");
    CHECK(unfocused.screen.PixelAt(0, unfocusedRow).foreground_color == ftxui::Color::Green);
  }

  TEST_CASE("TrackTable - a playing marked focused row keeps one readable pair")
  {
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1}, .title = "Alpha"},
      rt::TrackRow{.id = TrackId{2}, .title = "Beta"},
    };
    auto const markedIds = std::unordered_set{TrackId{1}};

    auto const rendered = renderElement(
      trackTableView(
        tracks, 0, TrackId{1}, rt::defaultTrackPresentationSpec(), TrackTableViewOptions{.markedTrackIds = &markedIds}),
      96);
    auto const row = lineIndexContaining(rendered.text, "Alpha");

    REQUIRE(row >= 0);
    CHECK(rendered.screen.PixelAt(0, row).character == ">");

    // All three states land on the same cell: the interactive pair overrides
    // the caret's own accent, and the mark reverses that pair rather than adding a
    // third color.
    checkInteractiveSurface(rendered.screen.PixelAt(0, row));
    CHECK(rendered.screen.PixelAt(0, row).inverted);
    checkInteractiveSurface(rendered.screen.PixelAt(2, row));
    CHECK(rendered.screen.PixelAt(2, row).inverted);
  }

  TEST_CASE("TrackTable - selected row is scrolled into a short viewport")
  {
    auto tracks = std::vector<rt::TrackRow>{};

    for (std::int32_t index = 0; index < 30; ++index)
    {
      tracks.push_back(rt::TrackRow{.id = TrackId{static_cast<std::uint32_t>(index + 1)},
                                    .title = std::format("Track {:02}", index),
                                    .trackNumber = static_cast<std::uint16_t>(index + 1)});
    }

    auto const presentation =
      rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::DisplayTrackNumber, rt::TrackField::Title}};
    auto const rendered = renderElement(trackTableView(tracks, 24, kInvalidTrackId, presentation), 48, 7);

    CHECK(rendered.text.contains("Track 24"));
    CHECK_FALSE(rendered.text.contains("Track 00"));
  }

  TEST_CASE("ShellText - track titles prefer metadata then filename then localized ID")
  {
    auto const& english = ao::test::englishMessageCatalog();
    auto row =
      rt::TrackRow{.id = TrackId{99}, .optUriPath = std::filesystem::path{"music/untitled.flac"}, .title = "Fugue"};
    CHECK(trackDisplayTitle(english, row) == "Fugue");

    row.title.clear();
    CHECK(trackDisplayTitle(english, row) == "untitled.flac");

    // A present path with no filename is not an absent path.
    row.optUriPath = std::filesystem::path{"music/"};
    CHECK(trackDisplayTitle(english, row).empty());

    row.optUriPath.reset();
    CHECK(trackDisplayTitle(english, row) == "Track 99");
    CHECK(trackDisplayTitle(ao::test::messageCatalog("de-AT"), row) == "Titel 99");
  }

  TEST_CASE("TrackTable - missing field values render one dim dash per column")
  {
    auto const presentation = rt::TrackPresentationSpec{
      .visibleFields = {
        rt::TrackField::DisplayTrackNumber, rt::TrackField::Title, rt::TrackField::Artist, rt::TrackField::Duration}};
    auto const tracks = std::array{rt::TrackRow{.id = TrackId{9}}};
    auto const markedIds = std::unordered_set{TrackId{9}};

    // One contract across projected widths: every missing value is a single
    // dash inside its column, dimmed, next to an undimmed title fallback.
    // Right-aligned columns end the dash on the header text's last cell.
    auto const checkDashes = [](RenderedElement const& rendered)
    {
      auto const row = lineContaining(rendered.text, "Track 9");

      REQUIRE_FALSE(row.empty());
      CHECK_FALSE(rendered.text.contains("--"));

      for (auto const* const dash : {&pixelUnder(rendered, "Artist", "Track 9"),
                                     &pixelAtEndOf(rendered, "Track #", "Track 9"),
                                     &pixelAtEndOf(rendered, "Duration", "Track 9")})
      {
        CHECK(dash->character == "-");
        CHECK(dash->dim);
      }

      CHECK_FALSE(
        rendered.screen.PixelAt(cellPosition(row, "Track 9"), lineIndexContaining(rendered.text, "Track 9")).dim);
    };

    SECTION("a plain row keeps the default surface")
    {
      for (auto const columns : kPlaceholderTableWidths)
      {
        auto const rendered = renderTableAt(tracks, presentation, -1, columns);

        checkDashes(rendered);
        checkDefaultSurface(pixelUnder(rendered, "Artist", "Track 9"));
      }
    }

    SECTION("a focused selected row composes the dash with the interactive surface")
    {
      for (auto const columns : kPlaceholderTableWidths)
      {
        auto const rendered = renderTableAt(tracks, presentation, 0, columns);

        checkDashes(rendered);
        checkInteractiveSurface(pixelUnder(rendered, "Artist", "Track 9"));
      }
    }

    SECTION("a marked row keeps the dash dim under the mark surface")
    {
      for (auto const columns : kPlaceholderTableWidths)
      {
        auto const rendered = renderTableAt(tracks, presentation, -1, columns, {.markedTrackIds = &markedIds});

        checkDashes(rendered);
        checkMarkedSurface(pixelUnder(rendered, "Artist", "Track 9"));
      }
    }

    SECTION("a marked focused row stacks both surfaces over the dash")
    {
      for (auto const columns : kPlaceholderTableWidths)
      {
        auto const rendered = renderTableAt(tracks, presentation, 0, columns, {.markedTrackIds = &markedIds});
        auto const& dash = pixelUnder(rendered, "Artist", "Track 9");

        checkDashes(rendered);
        checkInteractiveSurface(dash);
        CHECK(dash.inverted);
      }
    }
  }

  TEST_CASE("TrackTable - a literal dash value keeps full emphasis and column alignment")
  {
    auto const presentation = rt::TrackPresentationSpec{
      .visibleFields = {
        rt::TrackField::DisplayTrackNumber, rt::TrackField::Title, rt::TrackField::Artist, rt::TrackField::Duration}};
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1},
                   .title = "Named",
                   .artist = "-",
                   .duration = std::chrono::seconds{65},
                   .discNumber = 1,
                   .discTotal = 2,
                   .trackNumber = 2},
      rt::TrackRow{.id = TrackId{2}, .title = "Blank"},
    };
    auto const markedIds = std::unordered_set{TrackId{1}};

    // A literal dash, or a disc-track number containing one, is data in the
    // same cell as the missing-value placeholder: same column, no dim, and
    // real durations still align with the missing-duration dash.
    auto const check = [](RenderedElement const& rendered)
    {
      auto const& namedDash = pixelUnder(rendered, "Artist", "Named");
      auto const& blankDash = pixelUnder(rendered, "Artist", "Blank");

      CHECK(namedDash.character == "-");
      CHECK_FALSE(namedDash.dim);
      CHECK(blankDash.character == "-");
      CHECK(blankDash.dim);

      CHECK(pixelAtEndOf(rendered, "Track #", "Named").character == "2");
      CHECK_FALSE(pixelAtEndOf(rendered, "Track #", "Named").dim);
      CHECK(pixelAtEndOf(rendered, "Duration", "Named").character == "5");
      CHECK(pixelAtEndOf(rendered, "Duration", "Blank").character == "-");
      CHECK(pixelAtEndOf(rendered, "Duration", "Blank").dim);
    };

    SECTION("unselected rows keep the default surface")
    {
      for (auto const columns : kPlaceholderTableWidths)
      {
        auto const rendered = renderTableAt(tracks, presentation, -1, columns);

        check(rendered);
        checkDefaultSurface(pixelUnder(rendered, "Artist", "Named"));
      }
    }

    SECTION("the literal dash stays undimmed on its own focused selected row")
    {
      for (auto const columns : kPlaceholderTableWidths)
      {
        auto const rendered = renderTableAt(tracks, presentation, 0, columns);

        check(rendered);
        checkInteractiveSurface(pixelUnder(rendered, "Artist", "Named"));
      }
    }

    SECTION("the literal dash stays undimmed on a marked row")
    {
      for (auto const columns : kPlaceholderTableWidths)
      {
        auto const rendered = renderTableAt(tracks, presentation, -1, columns, {.markedTrackIds = &markedIds});

        check(rendered);
        checkMarkedSurface(pixelUnder(rendered, "Artist", "Named"));
      }
    }
  }

  TEST_CASE("TrackTable - title column expands on wide terminals")
  {
    auto const presentation =
      rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::Title, rt::TrackField::Duration}};
    auto const tracks = std::array{rt::TrackRow{
      .id = TrackId{1},
      .title = "A very long title that should still reveal the wide-terminal-tail marker",
      .duration = std::chrono::seconds{65},
    }};

    auto const text = renderText(
      trackTableView(tracks, -1, kInvalidTrackId, presentation, TrackTableViewOptions{.availableColumns = 140}), 140);

    CHECK(text.contains("wide-terminal-tail"));
  }

  TEST_CASE("TrackTable - computeTrackTableWindow disables windowing without a viewport")
  {
    auto const window = computeTrackTableWindow(50, 100, 0, kTrackTableOverscanRows);

    CHECK(window.startVisualRow == 0);
    CHECK(window.endVisualRow == 100);
    CHECK(window.topSpacerRows == 0);
    CHECK(window.bottomSpacerRows == 0);
  }

  TEST_CASE("TrackTable - computeTrackTableWindow keeps spacer sums equal to the total")
  {
    std::int32_t const overscan = 8;
    std::int32_t const total = 1000;
    std::int32_t const viewport = 40;
    auto const half = viewport + overscan;

    auto const check = [&](std::int32_t const selected)
    {
      auto const window = computeTrackTableWindow(selected, total, viewport, overscan);

      CHECK(window.topSpacerRows == window.startVisualRow);
      CHECK(window.bottomSpacerRows == total - window.endVisualRow);
      CHECK(window.startVisualRow >= 0);
      CHECK(window.endVisualRow <= total);
      CHECK(window.startVisualRow < window.endVisualRow);
      CHECK(window.topSpacerRows + (window.endVisualRow - window.startVisualRow) + window.bottomSpacerRows == total);
      CHECK(window.endVisualRow - window.startVisualRow <= (2 * half) + 1);
      return window;
    };

    auto const middle = check(500);
    CHECK(middle.startVisualRow == 500 - half);
    CHECK(middle.endVisualRow == 500 + half + 1);

    auto const top = check(10);
    CHECK(top.startVisualRow == 0);
    CHECK(top.topSpacerRows == 0);

    auto const bottom = check(990);
    CHECK(bottom.endVisualRow == total);
    CHECK(bottom.bottomSpacerRows == 0);

    // selected == -1 anchors at row 0, matching focusPosition(0, max(0, selected)).
    auto const negative = check(-1);
    CHECK(negative.startVisualRow == 0);
  }

  TEST_CASE("TrackTable - computeTrackTableWindow drops both spacers for short lists")
  {
    auto const window = computeTrackTableWindow(25, 50, 40, 8);

    CHECK(window.startVisualRow == 0);
    CHECK(window.endVisualRow == 50);
    CHECK(window.topSpacerRows == 0);
    CHECK(window.bottomSpacerRows == 0);
  }

  TEST_CASE("TrackTable - computeTrackTableWindow returns empty for an empty list")
  {
    auto const window = computeTrackTableWindow(0, 0, 40, 8);

    CHECK(window.startVisualRow == 0);
    CHECK(window.endVisualRow == 0);
    CHECK(window.topSpacerRows == 0);
    CHECK(window.bottomSpacerRows == 0);
  }

  TEST_CASE("TrackTable - enumerateTrackTableRows reproduces the full build across windows")
  {
    auto const noSections = std::vector<TrackSection>{};
    auto const grouped = equalSections(6, 5); // 30 tracks, headers at 0/5/10/15/20/25

    auto const check = [](std::span<TrackSection const> const sections, std::size_t const trackCount)
    {
      auto const full = bruteForceTrackTableRows(sections, trackCount);
      auto const totalVisualRows = static_cast<std::int32_t>(full.size());

      for (std::int32_t start = 0; start <= totalVisualRows; ++start)
      {
        for (std::int32_t end = start; end <= totalVisualRows + 2; ++end)
        {
          auto const windowed = enumerateTrackTableRows(sections, trackCount, start, end);
          auto const clampedEnd = std::min(end, totalVisualRows);
          auto const expectedSize = static_cast<std::size_t>(std::max(0, clampedEnd - start));

          REQUIRE(windowed.size() == expectedSize);

          for (std::size_t index = 0; index < windowed.size(); ++index)
          {
            CHECK(isSameRowRef(windowed[index], full[static_cast<std::size_t>(start) + index]));
          }
        }
      }
    };

    check(noSections, 20);
    check(grouped, 30);
  }

  TEST_CASE("TrackTable - enumerateTrackTableRows honors window boundaries")
  {
    auto const sections = std::vector{
      TrackSection{.rowBegin = 0, .rowCount = 2, .primaryText = "Album A"},
      TrackSection{.rowBegin = 2, .rowCount = 1, .primaryText = "Album B"},
    };
    // Visual rows: 0=header A, 1=track 0, 2=track 1, 3=header B, 4=track 2.
    SECTION("window starting on a header emits the header then its track")
    {
      auto const rows = enumerateTrackTableRows(sections, 3, 3, 5);

      REQUIRE(rows.size() == 2);
      CHECK(rows[0].isSectionHeader);
      CHECK(rows[0].sectionIndex == 1);
      CHECK_FALSE(rows[1].isSectionHeader);
      CHECK(rows[1].trackIndex == 2);
    }

    SECTION("window starting mid-section omits the enclosing header")
    {
      auto const rows = enumerateTrackTableRows(sections, 3, 2, 3);

      REQUIRE(rows.size() == 1);
      CHECK_FALSE(rows[0].isSectionHeader);
      CHECK(rows[0].trackIndex == 1);
    }
  }

  TEST_CASE("TrackTable - virtualized render is pixel-identical to the full build")
  {
    auto const tracks = manyTracks(5000);
    auto const presentation =
      rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::DisplayTrackNumber, rt::TrackField::Title}};
    std::int32_t const width = 80;
    std::int32_t const height = 30;

    auto const render = [&](std::int32_t const selected, std::int32_t const viewportRows)
    {
      return renderElement(
        trackTableView(tracks,
                       selected,
                       kInvalidTrackId,
                       presentation,
                       TrackTableViewOptions{.availableColumns = width, .viewportRows = viewportRows}),
        width,
        height);
    };

    for (auto const selected : {0, 2500, 4999})
    {
      auto const full = render(selected, 0);
      auto const windowed = render(selected, height);

      CHECK(full.text == windowed.text);
      CHECK(full.screen.ToString() == windowed.screen.ToString());
      CHECK(windowed.text.contains(std::format("Track {:05}", selected)));
    }
  }

  TEST_CASE("TrackTable - virtualized grouped render matches the full build")
  {
    auto const tracks = manyTracks(300);
    auto const sections = equalSections(10, 30);
    auto const presentation =
      rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::DisplayTrackNumber, rt::TrackField::Title}};
    std::int32_t const width = 80;
    std::int32_t const height = 24;
    std::int32_t const selected = 150; // deep in section 5

    auto const render = [&](std::int32_t const viewportRows)
    {
      return renderElement(
        trackTableView(tracks,
                       sections,
                       selected,
                       kInvalidTrackId,
                       presentation,
                       TrackTableViewOptions{.availableColumns = width, .viewportRows = viewportRows}),
        width,
        height);
    };

    auto const full = render(0);
    auto hitRegions = std::vector<TrackSectionRowHitRegion>{};
    auto const windowed = renderElement(
      trackTableView(
        tracks,
        sections,
        selected,
        kInvalidTrackId,
        presentation,
        TrackTableViewOptions{.sectionRowHitRegions = &hitRegions, .availableColumns = width, .viewportRows = height}),
      width,
      height);

    CHECK(full.text == windowed.text);
    CHECK(full.screen.ToString() == windowed.screen.ToString());
    // The enclosing section header for the selected row stays visible.
    auto const sectionLine = lineIndexContaining(windowed.text, "Album 005");
    REQUIRE(sectionLine >= 0);
    CHECK(windowed.text.contains(std::format("Track {:05}", selected)));

    auto const sectionRegion = std::ranges::find(hitRegions, 5, &TrackSectionRowHitRegion::sectionIndex);
    REQUIRE(sectionRegion != hitRegions.end());
    CHECK(sectionRegion->box.y_min == sectionLine);
    CHECK(sectionRegion->box.y_max == sectionLine);
  }

  TEST_CASE("TrackTable - virtualized render without selection matches the full build")
  {
    auto const tracks = manyTracks(4000);
    auto const presentation =
      rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::DisplayTrackNumber, rt::TrackField::Title}};
    std::int32_t const width = 72;
    std::int32_t const height = 20;

    auto const render = [&](std::int32_t const viewportRows)
    {
      return renderElement(
        trackTableView(tracks,
                       -1,
                       kInvalidTrackId,
                       presentation,
                       TrackTableViewOptions{.availableColumns = width, .viewportRows = viewportRows}),
        width,
        height);
    };

    auto const full = render(0);
    auto const windowed = render(height);

    CHECK(full.text == windowed.text);
    CHECK(full.screen.ToString() == windowed.screen.ToString());

    // No row is highlighted when nothing is selected (the clamped window anchor
    // must not leak into the selection highlight).
    for (std::int32_t row = 0; row < windowed.screen.dimy(); ++row)
    {
      CHECK_FALSE(windowed.screen.PixelAt(2, row).inverted);
    }
  }

  TEST_CASE("TrackTable - virtualization builds O(viewport) rows, not the whole library")
  {
    std::size_t const trackCount = 5000;
    std::int32_t const viewportRows = 40;
    auto const totalVisualRows = static_cast<std::int32_t>(trackCount);
    auto const selectedVisualRow = trackVisualRow(2500, {});
    auto const window =
      computeTrackTableWindow(selectedVisualRow, totalVisualRows, viewportRows, kTrackTableOverscanRows);
    auto const rows = enumerateTrackTableRows({}, trackCount, window.startVisualRow, window.endVisualRow);

    CHECK(rows.size() == static_cast<std::size_t>(window.endVisualRow - window.startVisualRow));
    CHECK(rows.size() <= static_cast<std::size_t>((2 * (viewportRows + kTrackTableOverscanRows)) + 1));
    CHECK(rows.size() < trackCount);
  }

  TEST_CASE("TrackTable - a frame prepares and reads only the rows of its window")
  {
    // Records the ranges a frame prepares, the rows it reads, and any read of
    // a row no earlier preparation covered.
    class RecordingRows final : public TrackTableRows
    {
    public:
      explicit RecordingRows(std::vector<rt::TrackRow> rows)
        : _rows{std::move(rows)}
      {
      }

      std::size_t size() const noexcept override { return _rows.size(); }

      void prepareRows(std::size_t const begin, std::size_t const end) const override
      {
        _prepared.emplace_back(begin, end);
      }

      rt::TrackRow const& rowAt(std::size_t const index) const override
      {
        auto const isPrepared = [index](std::pair<std::size_t, std::size_t> const& range)
        { return index >= range.first && index < range.second; };

        if (std::ranges::none_of(_prepared, isPrepared))
        {
          ++_unpreparedReadCount;
        }

        _read.push_back(index);
        return _rows[index];
      }

      std::vector<std::pair<std::size_t, std::size_t>> const& prepared() const noexcept { return _prepared; }
      std::vector<std::size_t> const& read() const noexcept { return _read; }
      std::size_t unpreparedReadCount() const noexcept { return _unpreparedReadCount; }

    private:
      std::vector<rt::TrackRow> _rows;
      mutable std::vector<std::pair<std::size_t, std::size_t>> _prepared{};
      mutable std::vector<std::size_t> _read{};
      mutable std::size_t _unpreparedReadCount = 0;
    };

    auto const presentation = rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::Title}};
    std::int32_t const width = 60;
    std::int32_t const viewportRows = 24;

    SECTION("an empty table prepares and reads nothing")
    {
      auto const rows = RecordingRows{{}};
      [[maybe_unused]] auto const rendered = renderElement(
        ao::tui::trackTableView(ao::test::englishMessageCatalog(),
                                rows,
                                {},
                                0,
                                kInvalidTrackId,
                                presentation,
                                TrackTableViewOptions{.availableColumns = width, .viewportRows = viewportRows}),
        width,
        viewportRows);

      CHECK(rows.prepared().empty());
      CHECK(rows.read().empty());
    }

    SECTION("a frame prepares exactly its window's rows")
    {
      auto const rows = RecordingRows{manyTracks(300)};
      auto const sections = equalSections(10, 30);
      std::int32_t const selected = 150;
      auto const rendered = renderElement(
        ao::tui::trackTableView(ao::test::englishMessageCatalog(),
                                rows,
                                sections,
                                selected,
                                kInvalidTrackId,
                                presentation,
                                TrackTableViewOptions{.availableColumns = width, .viewportRows = viewportRows}),
        width,
        viewportRows);

      REQUIRE(rows.prepared().size() == 1);
      auto const [begin, end] = rows.prepared().front();
      CHECK(begin <= static_cast<std::size_t>(selected));
      CHECK(static_cast<std::size_t>(selected) < end);
      CHECK(end - begin <= static_cast<std::size_t>((2 * (viewportRows + kTrackTableOverscanRows)) + 1));
      // Every read falls in the prepared range and every prepared row is read,
      // so the range is exactly the window's rows.
      CHECK(rows.unpreparedReadCount() == 0);
      CHECK(std::unordered_set<std::size_t>{rows.read().begin(), rows.read().end()}.size() == end - begin);
      CHECK(rendered.text.contains(std::format("Track {:05}", selected)));
    }
  }

  TEST_CASE("TrackTable - row cache reuses row elements without changing the rendered frame")
  {
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1}, .title = "Alpha", .artist = "Artist One", .duration = std::chrono::seconds{65}},
      rt::TrackRow{.id = TrackId{2},
                   .title = "今日から思い出（とても長いタイトルのテストケース）",
                   .artist = "Artist Two",
                   .duration = std::chrono::seconds{125}},
      rt::TrackRow{.id = TrackId{3}, .title = "Gamma", .artist = "Artist Three"},
    };
    auto const presentation = rt::defaultTrackPresentationSpec();
    auto const baseOptions = TrackTableViewOptions{.availableColumns = 118, .viewportRows = 0};

    auto const reference = renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation, baseOptions), 120);
    auto const playingReference = renderText(trackTableView(tracks, 1, TrackId{2}, presentation, baseOptions), 120);

    auto cache = TrackTableRowTextCache{};
    auto options = baseOptions;
    options.optRowTextCache = TrackTableRowCacheBinding{cache, 1};

    // First frame populates the cache and must render exactly what the
    // uncached path renders.
    auto const first = renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation, options), 120);
    CHECK(first == reference);
    CHECK(cache.cachedRowCount() == tracks.size());

    // A second frame with another selection and playing track reuses the cached
    // row bodies while wrapping the playing marker fresh outside the cache.
    auto const second = renderText(trackTableView(tracks, 1, TrackId{2}, presentation, options), 120);
    CHECK(second == playingReference);
    CHECK(cache.cachedRowCount() == tracks.size());
    auto const secondBeta = lineContaining(second, "思い出");
    CHECK(secondBeta.find('>') == 0);

    // Rendering back without a playing track while still hitting the warm cache
    // proves the '>' marker was not captured inside the cached row body.
    auto const warmWithoutPlaying = renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation, options), 120);
    CHECK(warmWithoutPlaying == reference);
    CHECK(cache.cachedRowCount() == tracks.size());

    // Clearing drops every cached row; the next frame repopulates identically.
    cache.clear();
    CHECK(cache.cachedRowCount() == 0);
    auto const afterClear = renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation, options), 120);
    CHECK(afterClear == reference);
    CHECK(cache.cachedRowCount() == tracks.size());
  }

  TEST_CASE("TrackTable - row cache eviction keeps the frame's columns alive")
  {
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1}, .title = "Alpha", .duration = std::chrono::seconds{65}},
      rt::TrackRow{.id = TrackId{2}, .title = "Beta", .duration = std::chrono::seconds{125}},
      rt::TrackRow{.id = TrackId{3}, .title = "Gamma", .duration = std::chrono::seconds{95}},
    };
    auto const presentation = rt::defaultTrackPresentationSpec();
    auto const baseOptions = TrackTableViewOptions{.availableColumns = 118, .viewportRows = 0};

    auto const reference = renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation, baseOptions), 120);

    // Two rows fit; rendering three distinct rows evicts mid-frame without
    // dangling the memoized columns span read by the header after the row loop.
    auto cache = TrackTableRowTextCache{2};
    auto options = baseOptions;
    options.optRowTextCache = TrackTableRowCacheBinding{cache, 1};

    auto const frame = renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation, options), 120);
    CHECK(frame == reference);
    CHECK(cache.cachedRowCount() <= cache.maxCachedRows());

    // A zero-capacity cache skips insertion instead of exceeding its bound.
    auto zeroCache = TrackTableRowTextCache{0};
    auto zeroOptions = baseOptions;
    zeroOptions.optRowTextCache = TrackTableRowCacheBinding{zeroCache, 1};
    auto const zeroFrame = renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation, zeroOptions), 120);
    CHECK(zeroFrame == reference);
    CHECK(zeroCache.cachedRowCount() == 0);
  }

  TEST_CASE("TrackTable - row cache invalidates on rowsRevision, layout, and locale changes and skips invalid ids")
  {
    auto tracks = std::vector{
      rt::TrackRow{.id = TrackId{1}, .title = "Original Title", .artist = "Artist One"},
      rt::TrackRow{.id = TrackId{2}, .title = "Second Track", .artist = "Artist Two"},
      // Empty title uses the localized fallback label so locale switches change
      // row bodies as well as column headers.
      rt::TrackRow{.id = TrackId{3}},
    };
    auto const presentation = rt::defaultTrackPresentationSpec();
    auto cache = TrackTableRowTextCache{};

    auto options = TrackTableViewOptions{
      .availableColumns = 118,
      .viewportRows = 0,
      .optRowTextCache = TrackTableRowCacheBinding{cache, 1},
    };

    auto const initialFrame = renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation, options), 120);
    CHECK(initialFrame.contains("Original Title"));

    // Mutating row text without bumping rowsRevision hits the cached body;
    // bumping rowsRevision invalidates and renders the updated text.
    tracks[0].title = "Updated Title";
    auto const staleFrame = renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation, options), 120);
    CHECK(staleFrame.contains("Original Title"));

    options.optRowTextCache = TrackTableRowCacheBinding{cache, 2};
    auto const refreshedFrame = renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation, options), 120);
    auto const refreshedReference =
      renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation, {.availableColumns = 118}), 120);
    CHECK(refreshedFrame == refreshedReference);
    CHECK(refreshedFrame.contains("Updated Title"));

    // Changing availableColumns / layout invalidates the cache even with the same rowsRevision.
    options.availableColumns = 60;
    auto const narrowFrame = renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation, options), 62);
    auto const narrowReference =
      renderText(trackTableView(tracks, 0, kInvalidTrackId, presentation, {.availableColumns = 60}), 62);
    CHECK(narrowFrame == narrowReference);

    // Changing catalog locale invalidates both cached row elements (row 3's
    // fallback title) and memoized column headers.
    auto const& zhCatalog = ao::test::messageCatalog("zh-Hans");
    auto const zhFrame =
      renderText(ao::tui::trackTableView(zhCatalog, tracks, 0, kInvalidTrackId, presentation, options), 62);
    auto const zhReference = renderText(
      ao::tui::trackTableView(zhCatalog, tracks, 0, kInvalidTrackId, presentation, {.availableColumns = 60}), 62);
    CHECK(zhFrame == zhReference);
    CHECK(zhFrame != narrowFrame);
    CHECK(narrowFrame.contains(trackDisplayTitle(ao::test::englishMessageCatalog(), tracks[2])));
    CHECK(zhFrame.contains(trackDisplayTitle(zhCatalog, tracks[2])));

    // Synthetic rows with kInvalidTrackId must never share a cached node in the same frame.
    cache.clear();
    options.availableColumns = 118;
    auto const syntheticRows = std::array{
      rt::TrackRow{.id = kInvalidTrackId, .title = "Synthetic One"},
      rt::TrackRow{.id = kInvalidTrackId, .title = "Synthetic Two"},
    };
    auto const syntheticFrame =
      renderText(trackTableView(syntheticRows, 0, kInvalidTrackId, presentation, options), 120);
    CHECK(syntheticFrame.contains("Synthetic One"));
    CHECK(syntheticFrame.contains("Synthetic Two"));
    CHECK(cache.cachedRowCount() == 0);
  }
} // namespace ao::tui::test
