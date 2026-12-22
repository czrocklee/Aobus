// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/shell/ShellText.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/test/support/TrackTableTestSupport.h"
#include "tui/track/TrackSection.h"
#include "tui/track/TrackTable.h"
#include "tui/track/TrackTableHitRegions.h"
#include "tui/track/TrackTableRows.h"
#include <ao/CoreIds.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    // Sectioned list of `sectionCount` equal-sized groups covering `perSection`
    // tracks each, matching the projection's contiguous row-range convention.
    std::vector<TrackSection> equalSections(std::size_t const sectionCount, std::size_t const perSection)
    {
      auto sections = std::vector<TrackSection>{};
      sections.reserve(sectionCount);

      for (std::size_t index = 0; index < sectionCount; ++index)
      {
        sections.push_back(TrackSection{
          .rowBegin = index * perSection,
          .rowCount = perSection,
          .primaryText = std::format("Album {:03}", index),
        });
      }

      return sections;
    }

    // Reference implementation of the header interleaving, against which enumerateTrackTableRows is checked.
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
      rt::TrackRow{
        .id = TrackId{2},
        .title = "今日から思い出（とても長いタイトルのテストケース）",
        .artist = "Artist Two",
        .duration = std::chrono::seconds{125},
      },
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
