// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/library/LibraryTrackRows.h"

#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibrarySnapshot.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <memory>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    struct TrackRowsFixture final
    {
      ao::test::TempDir tempDir{};
      std::unique_ptr<rt::AppRuntimeOwner> runtimeOwnerPtr{rt::test::makeStateOnlyRuntime(tempDir)};
      std::vector<TrackId> ids{};

      explicit TrackRowsFixture(std::size_t const trackCount)
      {
        for (std::size_t index = 0; index < trackCount; ++index)
        {
          ids.push_back(rt::test::addRuntimeTrack(*runtimeOwnerPtr,
                                                  library::test::TrackSpec{
                                                    .title = std::format("Track {}", index),
                                                    .uri = std::format("row-{}.flac", index),
                                                  }));
        }
      }

      rt::Library const& library() const noexcept { return runtimeOwnerPtr->runtime().library(); }
    };
  } // namespace

  TEST_CASE("LibraryTrackRows - prepared windows read once and stay within the bound")
  {
    auto const fixture = TrackRowsFixture{8};
    auto rows = LibraryTrackRows{fixture.library(), 4};
    rows.assign(fixture.ids, rt::TrackRowPathMode::Omit);
    REQUIRE(rows.size() == 8);
    CHECK(rows.cachedRowCount() == 0);

    rows.prepareRows(0, 3);
    CHECK(rows.cachedRowCount() == 3);
    auto const* const kept = &rows[1];

    SECTION("a prepared row is not read again")
    {
      rows.prepareRows(1, 3);
      CHECK(&rows[1] == kept);
      CHECK(rows.cachedRowCount() == 3);
    }

    SECTION("a window past the bound drops rows outside it")
    {
      rows.prepareRows(3, 6);
      CHECK(rows.cachedRowCount() == 3);

      for (std::size_t index = 3; index < 6; ++index)
      {
        CHECK(rows[index].title == std::format("Track {}", index));
      }

      CHECK(rows.cachedRowCount() == 3);
    }

    SECTION("a window larger than the bound is kept whole")
    {
      rows.prepareRows(0, 8);
      CHECK(rows.cachedRowCount() == 8);
    }
  }

  TEST_CASE("LibraryTrackRows - direct reads outside the window make room without dropping the prepared window")
  {
    auto const fixture = TrackRowsFixture{8};

    SECTION("reads outside the window make room among themselves")
    {
      auto rows = LibraryTrackRows{fixture.library(), 4};
      rows.assign(fixture.ids, rt::TrackRowPathMode::Omit);
      rows.prepareRows(0, 2);
      auto const* const windowRow = &rows[1];

      CHECK(rows[2].title == "Track 2");
      CHECK(rows[3].title == "Track 3");
      CHECK(rows.cachedRowCount() == 4);
      CHECK(rows[4].title == "Track 4");
      CHECK(rows.cachedRowCount() == 3);
      CHECK(&rows[1] == windowRow);
    }

    SECTION("a window that fills the bound leaves room for one row outside it")
    {
      auto rows = LibraryTrackRows{fixture.library(), 2};
      rows.assign(fixture.ids, rt::TrackRowPathMode::Omit);
      rows.prepareRows(0, 2);
      auto const* const windowRow = &rows[0];
      REQUIRE(rows.cachedRowCount() == 2);

      CHECK(rows[2].title == "Track 2");
      CHECK(rows.cachedRowCount() == 3);
      CHECK(rows[3].title == "Track 3");
      CHECK(rows.cachedRowCount() == 3);
      CHECK(&rows[0] == windowRow);

      rows.prepareRows(0, 2);
      CHECK(rows.cachedRowCount() == 2);
    }

    SECTION("a window whose rows are all cached still trims the cache to the bound")
    {
      auto rows = LibraryTrackRows{fixture.library(), 2};
      rows.assign(fixture.ids, rt::TrackRowPathMode::Omit);
      rows.prepareRows(0, 3);
      CHECK(rows.cachedRowCount() == 3);
      CHECK(rows[5].title == "Track 5");
      CHECK(rows.cachedRowCount() == 4);

      rows.prepareRows(0, 2);
      CHECK(rows.cachedRowCount() == 2);
    }
  }

  TEST_CASE("LibraryTrackRows - eviction, clearing, and a new path mode read rows again")
  {
    auto fixture = TrackRowsFixture{3};
    auto rows = LibraryTrackRows{fixture.library()};
    rows.assign(fixture.ids, rt::TrackRowPathMode::Omit);
    rows.prepareRows(0, 3);
    REQUIRE(rows.cachedRowCount() == 3);
    CHECK_FALSE(rows[0].optUriPath);

    SECTION("evicting one id keeps the others")
    {
      rows.evict(std::vector{fixture.ids[1]});
      CHECK(rows.cachedRowCount() == 2);
      CHECK(rows[1].title == "Track 1");
      CHECK(rows.cachedRowCount() == 3);
    }

    SECTION("evicting every row keeps the order")
    {
      rows.evictAll();
      CHECK(rows.cachedRowCount() == 0);
      CHECK(rows.size() == 3);
      CHECK(rows[2].title == "Track 2");
    }

    SECTION("clearing empties the order and the cache")
    {
      rows.clear();
      CHECK(rows.empty());
      CHECK(rows.cachedRowCount() == 0);
      CHECK(rows.idAt(0) == kInvalidTrackId);
    }

    SECTION("reassigning a new order with the same mode keeps every row")
    {
      auto reversed = fixture.ids;
      std::ranges::reverse(reversed);
      rows.assign(reversed, rt::TrackRowPathMode::Omit);
      CHECK(rows.cachedRowCount() == 3);
      CHECK(rows[0].title == "Track 2");
    }

    SECTION("a different path mode drops every row")
    {
      rows.assign(fixture.ids, rt::TrackRowPathMode::Resolve);
      CHECK(rows.cachedRowCount() == 0);
      CHECK(rows[0].optUriPath);
    }
  }

  TEST_CASE("LibraryTrackRows - a prepared window is clamped to the order")
  {
    auto const fixture = TrackRowsFixture{3};
    auto rows = LibraryTrackRows{fixture.library(), 2};
    rows.assign(fixture.ids, rt::TrackRowPathMode::Omit);

    SECTION("a window past the end reads only rows the order holds")
    {
      rows.prepareRows(1, 10);
      CHECK(rows.cachedRowCount() == 2);
      CHECK(rows[2].title == "Track 2");
    }

    SECTION("an inverted window reads nothing and protects no row")
    {
      rows.prepareRows(0, 2);
      REQUIRE(rows.cachedRowCount() == 2);

      rows.prepareRows(3, 1);
      CHECK(rows.cachedRowCount() == 2);

      // With no window to keep, making room drops every cached row.
      CHECK(rows[2].title == "Track 2");
      CHECK(rows.cachedRowCount() == 1);
    }
  }

  TEST_CASE("LibraryTrackRows - positions resolve with or without a matching hint")
  {
    auto fixture = TrackRowsFixture{3};
    auto rows = LibraryTrackRows{fixture.library()};
    rows.assign(fixture.ids, rt::TrackRowPathMode::Omit);

    CHECK(rows.indexOf(fixture.ids[2], std::size_t{2}) == std::size_t{2});
    CHECK(rows.indexOf(fixture.ids[2], std::size_t{0}) == std::size_t{2});
    CHECK(rows.indexOf(fixture.ids[1]) == std::size_t{1});
    CHECK_FALSE(rows.indexOf(kInvalidTrackId));

    auto const reordered = std::vector{fixture.ids[2], fixture.ids[0]};
    rows.assign(reordered, rt::TrackRowPathMode::Omit);
    CHECK(rows.indexOf(fixture.ids[0]) == std::size_t{1});
    CHECK_FALSE(rows.indexOf(fixture.ids[1]));
    CHECK(rows.idAt(1) == fixture.ids[0]);
    CHECK(rows.idAt(2) == kInvalidTrackId);
  }

  TEST_CASE("LibraryTrackRows - a track the library does not hold reads as an id-only placeholder")
  {
    auto fixture = TrackRowsFixture{1};
    auto const absent = TrackId{fixture.ids.front().raw() + 1000};
    auto rows = LibraryTrackRows{fixture.library()};
    rows.assign(std::vector{fixture.ids.front(), absent}, rt::TrackRowPathMode::Omit);

    CHECK(rows.findRow(0) != nullptr);
    CHECK(rows.findRow(1) == nullptr);
    CHECK(rows.findRow(2) == nullptr);
    CHECK(rows[1].id == absent);
    CHECK(rows[1].title.empty());
  }
} // namespace ao::tui::test
