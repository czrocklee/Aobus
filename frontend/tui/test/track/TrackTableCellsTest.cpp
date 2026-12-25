// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/shell/ShellText.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/test/support/TrackTableTestSupport.h"
#include "tui/track/TerminalTrackColumnLayout.h"
#include "tui/track/TrackTable.h"
#include <ao/CoreIds.h>
#include <ao/library/FileStatus.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/screen/pixel.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace ao::tui::test
{
  namespace
  {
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

    /// The cell holding the last character of a right-aligned value under
    /// @p headerLabel on the row that contains @p rowNeedle.
    ftxui::Pixel const& pixelAtEndOf(RenderedElement const& rendered,
                                     std::string_view const headerLabel,
                                     std::string_view const rowNeedle)
    {
      auto const header = lineContaining(rendered.text, "Title");
      auto const rowLine = lineIndexContaining(rendered.text, rowNeedle);
      auto const endColumn = cellPosition(header, headerLabel) + ftxui::string_width(headerLabel) - 1;

      REQUIRE(rowLine >= 0);
      return rendered.screen.PixelAt(endColumn, rowLine);
    }
  } // namespace

  TEST_CASE("TrackTable credits - compact categories count every entry including duplicates")
  {
    auto const presentation = rt::TrackPresentationSpec{
      .visibleFields = {rt::TrackField::Conductor, rt::TrackField::Ensemble, rt::TrackField::Soloist},
    };
    auto const tracks = std::array{
      rt::TrackRow{
        .id = TrackId{1},
        .conductor = "A",
        .ensemble = "Group",
        .soloist = "Solo",
        .conductorCount = 3,
        .ensembleCount = 1,
        .soloistCount = 2,
      },
    };

    for (auto const columns : {48, 120})
    {
      auto const rendered = renderTableAt(tracks, presentation, 0, columns);
      CHECK(rendered.text.contains("A +2"));
      CHECK(rendered.text.contains("Group"));
      CHECK(rendered.text.contains("Solo +1"));
      CHECK_FALSE(rendered.text.contains("Group +"));
    }
  }

  TEST_CASE("TrackTable - file issues remain visible when all data columns are hidden")
  {
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1}, .title = "Hidden", .status = library::FileStatus::Missing},
      rt::TrackRow{.id = TrackId{2}, .status = library::FileStatus::Error},
      rt::TrackRow{.id = TrackId{3}},
    };
    auto const presentation = rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::Title}};
    auto const layout = TerminalTrackColumnLayout{.availableColumns = 24};
    auto const rendered =
      renderElement(trackTableView(tracks, 0, TrackId{1}, presentation, {.columnLayout = &layout}), 24);
    REQUIRE_FALSE(rendered.text.contains("Hidden"));
    auto const playing = lineIndexContaining(rendered.text, ">");
    REQUIRE(playing >= 0);
    REQUIRE(playing + 2 < rendered.screen.dimy());
    CHECK(rendered.screen.PixelAt(2, playing).character == "?");
    CHECK(rendered.screen.PixelAt(2, playing + 1).character == "!");
    CHECK(rendered.screen.PixelAt(2, playing + 2).character == " ");
  }

  TEST_CASE("TrackTable - file issues stay distinct from playback and marks without shifting columns")
  {
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1}, .title = "Alpha", .artist = "One", .status = library::FileStatus::Missing},
      rt::TrackRow{.id = TrackId{2}, .title = "Beta", .artist = "Two", .status = library::FileStatus::Error},
      rt::TrackRow{.id = TrackId{3}, .title = "Gamma", .artist = "Three"},
    };
    auto const markedIds = std::unordered_set{TrackId{1}};
    auto const presentation =
      rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::Title, rt::TrackField::Artist}};
    auto const options = TrackTableViewOptions{.availableColumns = 25, .markedTrackIds = &markedIds};
    auto const rendered = renderElement(trackTableView(tracks, 0, TrackId{1}, presentation, options), 25);
    auto const missing = lineIndexContaining(rendered.text, "Alpha");
    auto const error = lineIndexContaining(rendered.text, "Beta");
    auto const available = lineIndexContaining(rendered.text, "Gamma");
    REQUIRE(missing >= 0);
    REQUIRE(error >= 0);
    REQUIRE(available >= 0);
    CHECK(rendered.screen.PixelAt(0, missing).character == ">");
    auto const& marker = rendered.screen.PixelAt(2, missing);
    CHECK(marker.character == "?");
    CHECK_FALSE(marker.dim);
    CHECK(marker.inverted);
    checkInteractiveSurface(marker);
    CHECK(rendered.screen.PixelAt(2, error).character == "!");
    CHECK(rendered.screen.PixelAt(2, available).character == " ");
    CHECK(std::ranges::count(rendered.text, '?') == 1);
    CHECK(std::ranges::count(rendered.text, '!') == 1);
    CHECK(textColumn(rendered.text, "Alpha") == 4);
    CHECK(textColumn(rendered.text, "Beta") == 4);
    CHECK(textColumn(rendered.text, "Gamma") == 4);
    CHECK(textColumn(rendered.text, "One") == 15);
    CHECK(textColumn(rendered.text, "Two") == 15);
    CHECK(textColumn(rendered.text, "Three") == 15);
  }

  TEST_CASE("TrackTable - monochrome focus and marks stay independent on a playing row with a file issue")
  {
    auto const restore = usePalette(ftxui::Terminal::Color::Palette1);
    auto const tracks = std::array{
      rt::TrackRow{.id = TrackId{1}, .title = "Alpha", .status = library::FileStatus::Error},
      rt::TrackRow{.id = TrackId{2}, .title = "Beta", .status = library::FileStatus::Missing},
    };
    auto const markedIds = std::unordered_set{TrackId{1}};
    auto const presentation = rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::Title}};
    auto const options = TrackTableViewOptions{.availableColumns = 24, .markedTrackIds = &markedIds};

    for (auto const selected : {0, 1})
    {
      auto const rendered = renderElement(trackTableView(tracks, selected, TrackId{1}, presentation, options), 24);
      auto const playing = lineIndexContaining(rendered.text, "> ! Alpha");
      auto const other = lineIndexContaining(rendered.text, "? Beta");
      REQUIRE(playing >= 0);
      REQUIRE(other >= 0);

      for (auto const column : {0, 2, 4, 22})
      {
        auto const& marked = rendered.screen.PixelAt(column, playing);
        auto const& unmarked = rendered.screen.PixelAt(column, other);
        checkInteractiveSurface(marked, selected == 0);
        checkInteractiveSurface(unmarked, selected == 1);
        CHECK(marked.inverted);
        CHECK_FALSE(unmarked.inverted);
      }
    }
  }

  TEST_CASE("TrackTable - a status-only revision updates the cached file marker")
  {
    auto tracks = std::array{rt::TrackRow{.id = TrackId{1}, .title = "Alpha"}};
    auto const presentation = rt::TrackPresentationSpec{.visibleFields = {rt::TrackField::Title}};
    auto cache = TrackTableRowTextCache{};
    auto const marker = [&](std::uint64_t const revision)
    {
      auto const options = TrackTableViewOptions{.optRowTextCache = TrackTableRowCacheBinding{cache, revision}};
      auto const rendered = renderTableAt(tracks, presentation, 0, 48, options);
      auto const row = lineIndexContaining(rendered.text, "Alpha");
      REQUIRE(row >= 0);
      return rendered.screen.PixelAt(2, row).character;
    };

    CHECK(marker(1) == " ");
    REQUIRE(cache.cachedRowCount() == 1);
    tracks.front().status = library::FileStatus::Missing;
    CHECK(marker(2) == "?");
    tracks.front().status = library::FileStatus::Error;
    CHECK(marker(3) == "!");
    tracks.front().status = library::FileStatus::Available;
    CHECK(marker(4) == " ");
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

    checkInteractiveSurface(rendered.screen.PixelAt(2, row));
    CHECK(rendered.screen.PixelAt(2, row).inverted);
    checkDefaultSurface(rendered.screen.PixelAt(2, plainRow));
    CHECK_FALSE(rendered.screen.PixelAt(2, plainRow).inverted);
  }

  TEST_CASE("TrackTable - the playing caret stays emphasized outside the focused row")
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
    auto const& caret = unfocused.screen.PixelAt(0, unfocusedRow);
    checkDefaultSurface(caret);
    CHECK(caret.bold);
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

    checkInteractiveSurface(rendered.screen.PixelAt(0, row));
    CHECK(rendered.screen.PixelAt(0, row).inverted);
    checkInteractiveSurface(rendered.screen.PixelAt(2, row));
    CHECK(rendered.screen.PixelAt(2, row).inverted);
  }

  TEST_CASE("ShellText - track titles prefer metadata then filename then localized ID")
  {
    auto const& english = ao::test::englishMessageCatalog();
    auto row =
      rt::TrackRow{.id = TrackId{99}, .optUriPath = std::filesystem::path{"music/untitled.flac"}, .title = "Fugue"};
    CHECK(trackDisplayTitle(english, row) == "Fugue");

    row.title.clear();
    CHECK(trackDisplayTitle(english, row) == "untitled.flac");

    row.optUriPath = std::filesystem::path{"music/"};
    CHECK(trackDisplayTitle(english, row).empty());

    row.optUriPath.reset();
    CHECK(trackDisplayTitle(english, row) == "Track 99");
    CHECK(trackDisplayTitle(ao::test::messageCatalog("de-AT"), row) == "Titel 99");
  }

  TEST_CASE("TrackTable - missing field values render one dim dash per column")
  {
    auto const presentation = rt::TrackPresentationSpec{
      .visibleFields =
        {
          rt::TrackField::DisplayTrackNumber,
          rt::TrackField::Title,
          rt::TrackField::Artist,
          rt::TrackField::Duration,
        },
    };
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

      for (auto const* const dash : {
             &pixelUnder(rendered, "Artist", "Track 9"),
             &pixelAtEndOf(rendered, "Track #", "Track 9"),
             &pixelAtEndOf(rendered, "Duration", "Track 9"),
           })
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
      .visibleFields =
        {
          rt::TrackField::DisplayTrackNumber,
          rt::TrackField::Title,
          rt::TrackField::Artist,
          rt::TrackField::Duration,
        },
    };
    auto const tracks = std::array{
      rt::TrackRow{
        .id = TrackId{1},
        .title = "Named",
        .artist = "-",
        .duration = std::chrono::seconds{65},
        .discNumber = 1,
        .discTotal = 2,
        .trackNumber = 2,
      },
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
} // namespace ao::tui::test
