// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "library/testing/TrackTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/library/LibraryController.h"
#include "tui/test/support/LibraryControllerTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("LibraryController - revealTrack selects a visible track")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack("First");
    auto const secondId = fixture.addTrack("Second");

    auto controller = fixture.makeController();

    CHECK(ao::test::requireValue(controller.revealTrack(secondId)) == "Revealed Second");
    CHECK(controller.selectedTrack() == 1);
    REQUIRE(controller.selectedTrackRow() != nullptr);
    CHECK(controller.selectedTrackRow()->id == secondId);
  }

  TEST_CASE("LibraryController - revealTrack opens an unfiltered view and preserves the previous filter")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack("First");
    auto const hiddenId = fixture.addTrack("Hidden");

    auto controller = fixture.makeController();

    auto const invalidRes = controller.revealTrack(kInvalidTrackId);
    REQUIRE_FALSE(invalidRes);
    CHECK(invalidRes.error().message == "No current track");

    controller.setFilterDraft({.text = "First"});
    REQUIRE(controller.applyFilter());
    REQUIRE(controller.tracks().size() == 1);
    auto const filteredView = controller.activeViewId();
    auto const expression = fixture.runtime().views().trackListState(filteredView).filterExpression;
    CHECK(ao::test::requireValue(controller.revealTrack(hiddenId)) == "Revealed Hidden");
    CHECK(controller.activeViewId() != filteredView);
    CHECK(controller.tracks()[controller.selectedTrack()].id == hiddenId);
    CHECK(fixture.runtime().views().trackListState(filteredView).filterExpression == expression);
    REQUIRE(controller.navigateHistory(false));
    CHECK(controller.activeViewId() == filteredView);
    REQUIRE(controller.tracks().size() == 1);
    CHECK(controller.tracks().front().title == "First");
    REQUIRE(controller.navigateHistory(true));
    CHECK(controller.tracks().size() == 2);
  }

  TEST_CASE("LibraryController - revealing a track leaves no extra Back stop after a column sort")
  {
    auto fixture = LibraryControllerFixture{};
    auto const trackA = fixture.addTrack({.title = "Only in A", .artist = "Artist A"});
    auto const otherB = fixture.addTrack({.title = "Earlier in B", .artist = "Artist B"});
    auto const targetB = fixture.addTrack({.title = "Target in B", .artist = "Artist B"});
    auto const outside = fixture.addTrack({.title = "Outside both views", .artist = "Artist C"});
    auto controller = fixture.makeController();
    auto& workspace = fixture.runtime().workspace();
    auto const home = controller.activeViewId();
    auto expectedHome = home;

    REQUIRE(controller.navigateToArtist("Artist A"));
    auto const viewA = controller.activeViewId();
    auto const filterA = std::string{controller.filterDraft()};
    REQUIRE(controller.navigateToArtist("Artist B"));
    auto const viewB = controller.activeViewId();
    auto const filterB = std::string{controller.filterDraft()};
    REQUIRE(controller.tracks().size() == 2);
    REQUIRE(controller.tracks().front().id == otherB);
    REQUIRE(controller.navigateHistory(false));
    REQUIRE(controller.activeViewId() == viewA);
    REQUIRE(controller.sortByColumn("title"));
    REQUIRE(controller.canNavigateForward());

    auto expectedTrack = outside;

    SECTION("The exact preferred filtered view wins over a plain view of the same List")
    {
      expectedTrack = targetB;
      REQUIRE(controller.revealTrack(targetB, viewB, rt::kAllTracksListId));
      CHECK(controller.activeViewId() == viewB);
      CHECK(controller.filterDraft() == filterB);
      CHECK(controller.tracks().size() == 2);
    }

    SECTION("A preferred view that excludes the track falls back to the open plain view")
    {
      REQUIRE(controller.revealTrack(outside, viewB));
      CHECK(controller.activeViewId() == home);
      CHECK(controller.filterDraft().empty());
    }

    SECTION("Fallback opens a plain view when no plain view is open")
    {
      REQUIRE(workspace.closeView(home));
      REQUIRE(controller.revealTrack(outside, viewB));
      expectedHome = controller.activeViewId();
      CHECK(expectedHome != home);
      CHECK(controller.filterDraft().empty());
      CHECK(controller.tracks().size() == 4);
    }

    auto const destination = controller.activeViewId();
    CHECK(workspace.snapshot().activeViewId == destination);
    auto const& views = fixture.runtime().views();
    CHECK(views.trackListState(viewB).filterExpression == filterB);
    CHECK(views.trackListState(destination).selection == std::vector{expectedTrack});
    auto const* selected = controller.selectedTrackRow();
    REQUIRE(selected != nullptr);
    CHECK(selected->id == expectedTrack);
    CHECK_FALSE(controller.canNavigateForward());

    REQUIRE(controller.navigateHistory(false));
    CHECK(controller.activeViewId() == viewA);
    CHECK(controller.filterDraft() == filterA);
    CHECK(controller.activePresentation().optColumnSort == rt::TrackColumnSort{.column = rt::TrackField::Title});
    REQUIRE(controller.tracks().size() == 1);
    CHECK(controller.tracks().front().id == trackA);

    REQUIRE(controller.navigateHistory(false));
    CHECK(controller.activeViewId() == expectedHome);
    CHECK(controller.filterDraft().empty());
    CHECK_FALSE(controller.activePresentation().optColumnSort);
    CHECK_FALSE(controller.canNavigateBack());
  }

  TEST_CASE(
    "LibraryController - in-place playback reveal follows live rows without discarding the filter draft or marks")
  {
    auto fixture = LibraryControllerFixture{};
    auto const target = fixture.addTrack(library::test::TrackSpec{.title = "Alpha", .album = "Z"});
    auto const other = fixture.addTrack(library::test::TrackSpec{.title = "Beta", .album = "A"});
    auto controller = fixture.makeController();
    REQUIRE(controller.setPresentation(rt::BuiltinPreset::Songs));
    REQUIRE(controller.tracks().size() == 2);
    REQUIRE(controller.tracks().front().id == target);
    auto const viewId = controller.activeViewId();
    auto& views = fixture.runtime().views();
    std::int32_t expectedRow = 0;

    SECTION("A replaced projection makes a hidden track visible again")
    {
      controller.setFilterDraft({.text = "Beta"});
      REQUIRE(controller.applyFilter());
      REQUIRE(controller.tracks().size() == 1);
      REQUIRE(controller.tracks().front().id == other);
      controller.toggleFocusedMark();
      REQUIRE(views.setFilter(viewId, ""));
    }

    SECTION("An in-place presentation change reorders and groups the still-visible target")
    {
      controller.setSelectedTrackIndex(1);
      controller.toggleFocusedMark();
      REQUIRE(fixture.runtime().workspace().setActivePresentation(rt::BuiltinPreset::Albums, {.recordHistory = false}));
      expectedRow = 1;
    }

    controller.setFilterDraft({.text = "unfinished"});
    CHECK(ao::test::requireValue(controller.revealPlayingTrack(target, rt::kAllTracksListId)) == "Revealed Alpha");
    REQUIRE(controller.tracks().size() == 2);
    CHECK(controller.selectedTrack() == expectedRow);
    CHECK(controller.tracks()[controller.selectedTrack()].id == target);
    CHECK(controller.filterDraft() == "unfinished");
    CHECK(controller.markedIds() == std::unordered_set{other});
    CHECK(controller.activeViewId() == viewId);
  }

  TEST_CASE("LibraryController - revealTrack selects a track after presentation reorder")
  {
    auto fixture = LibraryControllerFixture{};
    auto const lastId = fixture.addTrack(library::test::TrackSpec{
      .title = "B One",
      .artist = "Artist",
      .album = "Album B",
      .albumArtist = "Artist",
      .uri = "b1.flac",
      .year = 2021,
    });
    auto const targetId = fixture.addTrack(library::test::TrackSpec{
      .title = "A One",
      .artist = "Artist",
      .album = "Album A",
      .albumArtist = "Artist",
      .uri = "a1.flac",
      .year = 2020,
    });
    auto const secondId = fixture.addTrack(library::test::TrackSpec{
      .title = "A Two",
      .artist = "Artist",
      .album = "Album A",
      .albumArtist = "Artist",
      .uri = "a2.flac",
      .year = 2020,
    });

    auto controller = fixture.makeController();
    REQUIRE(controller.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
    REQUIRE(controller.tracks().size() == 3);
    CHECK(controller.tracks()[0].id == targetId);
    CHECK(controller.tracks()[1].id == secondId);
    CHECK(controller.tracks()[2].id == lastId);

    CHECK(ao::test::requireValue(controller.revealTrack(targetId)) == "Revealed A One");
    CHECK(controller.selectedTrack() == 0);
    REQUIRE(controller.selectedTrackRow() != nullptr);
    CHECK(controller.selectedTrackRow()->id == targetId);
  }

  TEST_CASE("LibraryController - section jumps keep track selection flat")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack(
      library::test::TrackSpec{.title = "A One", .artist = "Artist", .album = "Album A", .albumArtist = "Artist"});
    fixture.addTrack(
      library::test::TrackSpec{.title = "A Two", .artist = "Artist", .album = "Album A", .albumArtist = "Artist"});
    fixture.addTrack(
      library::test::TrackSpec{.title = "B One", .artist = "Artist", .album = "Album B", .albumArtist = "Artist"});

    auto controller = fixture.makeController();
    REQUIRE(controller.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
    REQUIRE(controller.sections().size() == 2);

    controller.setSelectedTrackIndex(1);
    CHECK(controller.jumpToAdjacentSection(1) == "Section: Album B");
    CHECK(controller.selectedTrack() == 2);

    CHECK(controller.jumpToAdjacentSection(-1) == "Section: Album A");
    CHECK(controller.selectedTrack() == 0);
  }

  TEST_CASE("LibraryController - section-boundary jumps preserve focus and effective selection")
  {
    auto const delta = GENERATE(-1, 1);
    CAPTURE(delta);
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "A 1", .album = "Album A", .albumArtist = "Artist"});
    auto const firstBoundaryId =
      fixture.addTrack(library::test::TrackSpec{.title = "A 2", .album = "Album A", .albumArtist = "Artist"});
    fixture.addTrack(library::test::TrackSpec{.title = "B 1", .album = "Album B", .albumArtist = "Artist"});
    fixture.addTrack(library::test::TrackSpec{.title = "B 2", .album = "Album B", .albumArtist = "Artist"});
    auto const lastBoundaryId =
      fixture.addTrack(library::test::TrackSpec{.title = "B 3", .album = "Album B", .albumArtist = "Artist"});
    auto controller = fixture.makeController();
    REQUIRE(controller.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
    REQUIRE(controller.sections().size() == 2);
    REQUIRE(controller.sections()[0].rowBegin == 0);
    REQUIRE(controller.sections()[0].rowCount == 2);
    REQUIRE(controller.sections()[1].rowBegin == 2);
    REQUIRE(controller.sections()[1].rowCount == 3);
    auto const selectedIndex = delta < 0 ? 1 : 4;
    auto const expectedId = delta < 0 ? firstBoundaryId : lastBoundaryId;
    controller.setSelectedTrackIndex(selectedIndex);
    REQUIRE(controller.selectedTrackRow() != nullptr);
    REQUIRE(controller.selectedTrackRow()->id == expectedId);

    SECTION("unmarked focus is the effective selection")
    {
      REQUIRE(controller.markedIds().empty());
      REQUIRE_FALSE(controller.isVisualSelectionActive());
    }

    SECTION("independent marks survive the boundary")
    {
      controller.setSelectedTrackIndex(0);
      controller.toggleFocusedMark();
      controller.setSelectedTrackIndex(selectedIndex);
      REQUIRE(controller.markedIds().size() == 1);
    }

    SECTION("an active visual range survives the boundary")
    {
      controller.setSelectedTrackIndex(selectedIndex - 1);
      controller.toggleVisualSelection();
      controller.setSelectedTrackIndex(selectedIndex);
      REQUIRE(controller.isVisualSelectionActive());
      REQUIRE(controller.selectedTrackIds().size() == 2);
    }

    auto const marksBefore = controller.markedIds();
    auto const selectionBefore = controller.selectedTrackIds();
    auto const visualBefore = controller.isVisualSelectionActive();
    auto const publishedBefore = fixture.runtime().views().trackListState(controller.activeViewId()).selection;
    REQUIRE(publishedBefore == selectionBefore);

    for (std::int32_t attempt = 0; attempt < 2; ++attempt)
    {
      CAPTURE(attempt);
      CHECK(controller.jumpToAdjacentSection(delta) == (delta < 0 ? "Section: Album A" : "Section: Album B"));
      CHECK(controller.selectedTrack() == selectedIndex);
      REQUIRE(controller.selectedTrackRow() != nullptr);
      CHECK(controller.selectedTrackRow()->id == expectedId);
      CHECK(controller.markedIds() == marksBefore);
      CHECK(controller.selectedTrackIds() == selectionBefore);
      CHECK(controller.isVisualSelectionActive() == visualBefore);
      CHECK(fixture.runtime().views().trackListState(controller.activeViewId()).selection == publishedBefore);
    }
  }

  TEST_CASE("LibraryController - single-section jumps preserve an interior row")
  {
    auto const delta = GENERATE(-1, 1);
    CAPTURE(delta);
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "One", .album = "Only Album", .albumArtist = "Artist"});
    auto const secondId =
      fixture.addTrack(library::test::TrackSpec{.title = "Two", .album = "Only Album", .albumArtist = "Artist"});
    auto controller = fixture.makeController();
    REQUIRE(controller.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
    REQUIRE(controller.sections().size() == 1);
    REQUIRE(controller.sections()[0].rowCount == 2);
    controller.setSelectedTrackIndex(1);
    REQUIRE(controller.selectedTrackRow() != nullptr);
    REQUIRE(controller.selectedTrackRow()->id == secondId);
    REQUIRE(controller.jumpToAdjacentSection(delta) == "Section: Only Album");
    CHECK(controller.selectedTrack() == 1);
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{secondId});
    CHECK(fixture.runtime().views().trackListState(controller.activeViewId()).selection ==
          std::vector<TrackId>{secondId});
  }

  TEST_CASE("LibraryController - section selection reports empty and invalid states")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack("First");

    auto controller = fixture.makeController();
    REQUIRE(controller.setPresentation(rt::BuiltinPreset::Songs) == "View: songs");
    REQUIRE(controller.sections().empty());

    CHECK(controller.jumpToAdjacentSection(1) == "No sections in this view");
    CHECK(controller.selectSection(0) == "No section selected");
    CHECK(controller.selectSection(-1) == "No section selected");
    CHECK(controller.selectedTrack() == 0);
  }

  TEST_CASE("LibraryController - reveal finishes a visual range without extending its marks")
  {
    auto fixture = LibraryControllerFixture{};
    auto const first = fixture.addTrack("First");
    auto const second = fixture.addTrack("Second");
    auto controller = fixture.makeController();
    controller.toggleVisualSelection();
    REQUIRE(controller.markedIds() == std::unordered_set<TrackId>{first});
    CHECK(ao::test::requireValue(controller.revealTrack(second)) == "Revealed Second");
    CHECK_FALSE(controller.isVisualSelectionActive());
    CHECK(controller.markedIds() == std::unordered_set<TrackId>{first});
    CHECK(controller.tracks()[controller.selectedTrack()].id == second);
  }

  TEST_CASE("LibraryController - reveal prefers a source view and tolerates a removed source")
  {
    auto fixture = LibraryControllerFixture{};
    auto const target = fixture.addTrack("Target");
    fixture.addTrack("Other");
    auto const sourceList = fixture.addList("Source");
    auto const sourceView = ao::test::requireValue(fixture.runtime().workspace().navigate({.target = sourceList}));
    auto controller = fixture.makeController();
    controller.setFilterDraft({.text = "Other"});
    REQUIRE(controller.applyFilter());
    auto const filteredView = controller.activeViewId();
    auto const plainSource = ao::test::requireValue(fixture.runtime().workspace().navigate({.target = sourceList}));
    REQUIRE(fixture.runtime().workspace().focusView(filteredView));

    SECTION("An existing source view is reused")
    {
      CHECK(ao::test::requireValue(controller.revealTrack(target, plainSource, sourceList)) == "Revealed Target");
      CHECK(controller.activeViewId() == plainSource);
      REQUIRE(controller.navigateHistory(false));
      CHECK(controller.activeViewId() == filteredView);
    }

    SECTION("A closed source view falls back without changing the filtered view")
    {
      REQUIRE(fixture.runtime().workspace().closeView(plainSource));
      CHECK(ao::test::requireValue(controller.revealTrack(target, plainSource, kInvalidListId)) == "Revealed Target");
      CHECK(controller.currentListId() == rt::kAllTracksListId);
      CHECK_FALSE(fixture.runtime().views().trackListState(sourceView).filterExpression.empty());
    }
  }

  TEST_CASE("LibraryController - reveal of a missing subject leaves the workspace intact")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstId = fixture.addTrack("First");
    auto controller = fixture.makeController();
    auto const before = fixture.runtime().workspace().snapshot();
    auto const selected = controller.selectedTrackIds();
    REQUIRE(selected == std::vector{firstId});

    controller.setFilterDraft({.text = "unfinished"});
    controller.toggleVisualSelection();
    auto const rowsRevision = controller.trackRowsRevision();
    bool selectionChanged = false;
    auto const sub = fixture.runtime().views().onSelectionChanged([&](rt::ViewService::SelectionChanged const&)
                                                                  { selectionChanged = true; });

    SECTION("Direct track lookup")
    {
      auto const res = controller.revealTrack(TrackId{999999});
      REQUIRE_FALSE(res);
      CHECK(res.error().message == "Could not locate the current track in the library");
    }

    SECTION("Playback source lookup")
    {
      auto const res = controller.revealPlayingTrack(TrackId{999999}, rt::kAllTracksListId);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotFound);
      CHECK(std::string_view{res.error().location.file_name()}.ends_with("WorkspaceService.cpp"));
      CHECK(res.error().message == "Could not locate the current track in the library");
    }

    CHECK_FALSE(selectionChanged);
    CHECK(controller.filterDraft() == "unfinished");
    CHECK(controller.isVisualSelectionActive());
    CHECK(controller.trackRowsRevision() == rowsRevision);
    CHECK(fixture.runtime().workspace().snapshot() == before);
    CHECK(controller.activeViewId() == before.activeViewId);
    CHECK(controller.selectedTrackIds() == selected);
    REQUIRE(controller.tracks().size() == 1);
    CHECK(controller.tracks().front().id == firstId);
  }
} // namespace ao::tui::test
