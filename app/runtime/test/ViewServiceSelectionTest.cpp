// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/ViewServiceTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/source/TrackSourceCache.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <vector>

namespace ao::rt::test
{
  TEST_CASE("ViewService - selectionDuration sums selected track durations")
  {
    auto env = ViewServiceFixture{};
    // Seed exact stored durations; authoring fixtures derive them from their audio file.
    auto const trackA = library::test::addTrackWithUniqueFixtureUri(
      env.libraryFixture.library(),
      library::test::TrackSpec{.title = "A", .duration = std::chrono::milliseconds{1234}});
    auto const trackB = library::test::addTrackWithUniqueFixtureUri(
      env.libraryFixture.library(),
      library::test::TrackSpec{.title = "B", .duration = std::chrono::milliseconds{5678}});

    auto& service = env.service;
    auto const result = env.requireView();

    SECTION("an empty selection has zero duration")
    {
      CHECK(service.selectionDuration(result) == std::chrono::milliseconds{0});
    }

    SECTION("the selection's durations are summed")
    {
      REQUIRE(service.setSelection(result, {trackA, trackB}));
      CHECK(service.selectionDuration(result) == std::chrono::milliseconds{6912});
    }

    SECTION("ids missing from the library are skipped")
    {
      REQUIRE(service.setSelection(result, {trackA, TrackId{9999}}));
      CHECK(service.selectionDuration(result) == std::chrono::milliseconds{1234});
    }

    SECTION("an unknown view has zero duration")
    {
      CHECK(service.selectionDuration(ViewId{999}) == std::chrono::milliseconds{0});
    }
  }

  TEST_CASE("ViewService - firstVisibleSelectedTrack skips filtered rows without changing selection order")
  {
    auto fixture = ViewServiceFixture{};
    auto const firstSelected = fixture.addTrack({.title = "Zulu"});
    auto const nextSelected = fixture.addTrack({.title = "Alpha"});
    fixture.cachePtr->reloadAllTracks();
    auto presentation = defaultTrackPresentationSpec();
    presentation.sortBy = {{.field = TrackSortField::Title, .ascending = true}};
    auto const viewId = fixture.requireView({.optPresentation = presentation});
    auto& views = fixture.service;
    auto const selection = std::vector{firstSelected, nextSelected};
    REQUIRE(views.setSelection(viewId, selection));
    auto const originalProjectionPtr = fixture.requireProjection(viewId);
    REQUIRE(originalProjectionPtr->size() == 2);
    REQUIRE(originalProjectionPtr->trackIdAt(0) == nextSelected);
    CHECK(views.firstVisibleSelectedTrack(viewId) == firstSelected);

    REQUIRE(views.setFilter(viewId, R"($title = "Alpha")"));
    fixture.drainCallbacks();

    CHECK(views.firstVisibleSelectedTrack(viewId) == nextSelected);
    CHECK(views.trackListState(viewId).selection == selection);
  }

  TEST_CASE("ViewService - a nested selection for another view does not suppress the outer notification")
  {
    auto env = ViewServiceFixture{};
    auto& service = env.service;
    auto const outerSelection = std::vector{env.addTrack({.title = "Outer"})};
    auto const nestedSelection = std::vector{env.addTrack({.title = "Nested"})};
    auto const outerView = env.requireView();
    auto const nestedView = env.requireView({.filterExpression = R"($title = "Nested")"});
    REQUIRE(outerView != nestedView);
    auto notifications = std::vector<ViewService::SelectionChanged>{};
    bool nestedSelectionSucceeded = false;

    auto const firstSub = service.onSelectionChanged(
      [&](ViewService::SelectionChanged const& event)
      {
        if (event.viewId == outerView)
        {
          nestedSelectionSucceeded = service.setSelection(nestedView, nestedSelection).has_value();
        }
      });
    auto const laterSub =
      service.onSelectionChanged([&](ViewService::SelectionChanged const& event) { notifications.push_back(event); });

    REQUIRE(service.setSelection(outerView, outerSelection));

    CHECK(nestedSelectionSucceeded);
    CHECK(service.trackListState(outerView).selection == outerSelection);
    CHECK(service.trackListState(nestedView).selection == nestedSelection);
    REQUIRE(notifications.size() == 2);
    CHECK(notifications[0].viewId == nestedView);
    CHECK(notifications[0].selection == nestedSelection);
    CHECK(notifications[1].viewId == outerView);
    CHECK(notifications[1].selection == outerSelection);
  }

  TEST_CASE("ViewService - closing a view during selection delivery skips later subscribers")
  {
    auto env = ViewServiceFixture{};
    auto& service = env.service;
    auto const selection = std::vector{env.addTrack({.title = "Selected"})};
    auto const viewId = env.requireView();
    auto firstSelection = std::vector<TrackId>{};
    auto laterNotifications = std::vector<ViewService::SelectionChanged>{};
    bool closeSucceeded = false;

    auto const firstSub = service.onSelectionChanged(
      [&](ViewService::SelectionChanged const& event)
      {
        if (event.viewId == viewId)
        {
          firstSelection = event.selection;
          closeSucceeded = env.workspace.closeView(viewId).has_value();
        }
      });
    auto const laterSub = service.onSelectionChanged([&](ViewService::SelectionChanged const& event)
                                                     { laterNotifications.push_back(event); });

    REQUIRE(service.setSelection(viewId, selection));

    CHECK(firstSelection == selection);
    CHECK(closeSucceeded);
    CHECK_FALSE(service.findTrackListState(viewId));
    CHECK(laterNotifications.empty());
  }

  TEST_CASE("ViewService - returning to the same selection does not revive a superseded notification")
  {
    auto env = ViewServiceFixture{};
    auto& service = env.service;
    auto const outerSelection = std::vector{env.addTrack({.title = "Outer"})};
    auto const intermediateSelection = std::vector{env.addTrack({.title = "Intermediate"})};
    auto const viewId = env.requireView();
    auto laterSelections = std::vector<std::vector<TrackId>>{};
    bool changedSelection = false;
    bool intermediateSelectionSucceeded = false;
    bool restoredSelectionSucceeded = false;

    auto const firstSub = service.onSelectionChanged(
      [&](ViewService::SelectionChanged const& event)
      {
        if (event.selection == outerSelection && !changedSelection)
        {
          changedSelection = true;
          intermediateSelectionSucceeded = service.setSelection(viewId, intermediateSelection).has_value();
          restoredSelectionSucceeded = service.setSelection(viewId, outerSelection).has_value();
        }
      });
    auto const laterSub = service.onSelectionChanged([&](ViewService::SelectionChanged const& event)
                                                     { laterSelections.push_back(event.selection); });

    REQUIRE(service.setSelection(viewId, outerSelection));

    CHECK(intermediateSelectionSucceeded);
    CHECK(restoredSelectionSucceeded);
    CHECK(service.trackListState(viewId).selection == outerSelection);
    CHECK(laterSelections == std::vector{intermediateSelection, outerSelection});
  }

  TEST_CASE("ViewService - selection mutation reports missing views")
  {
    auto env = ViewServiceFixture{};
    auto& service = env.service;
    auto const missingRes = service.setSelection(ViewId{999}, {});
    REQUIRE_FALSE(missingRes);
    CHECK(missingRes.error().code == Error::Code::NotFound);

    auto const view = env.requireView();
    REQUIRE(env.workspace.closeView(view));
    auto const removedRes = service.setSelection(view, {});
    REQUIRE_FALSE(removedRes);
    CHECK(removedRes.error().code == Error::Code::NotFound);
  }
} // namespace ao::rt::test
