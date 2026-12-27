// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "tui/library/LibraryController.h"
#include "tui/list/ListNavigationModel.h"
#include "tui/test/support/LibraryControllerTestSupport.h"
#include "tui/track/TrackSelection.h"
#include <ao/CoreIds.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/rt/library/LibraryCommands.h>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <unordered_set>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("LibraryController - marks are independent of focus and publish effective ids")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstId = fixture.addTrack("First");
    auto const secondId = fixture.addTrack("Second");
    auto const thirdId = fixture.addTrack("Third");
    auto controller = fixture.makeController();
    REQUIRE(controller.tracks().size() == 3);

    auto const focused = controller.trackSelection();
    CHECK(focused.ids == std::vector<TrackId>{firstId});
    CHECK(focused.scope == TrackSelectionScope::Focused);

    controller.toggleFocusedMark();
    CHECK(controller.markedIds().contains(firstId));
    auto const marked = controller.trackSelection();
    CHECK(marked.ids == focused.ids);
    CHECK(marked.scope == TrackSelectionScope::Marked);

    controller.moveTrackSelection(1);
    CHECK(controller.selectedTrack() == 1);
    auto const offCursor = controller.trackSelection();
    CHECK(offCursor.ids == marked.ids);
    CHECK(offCursor.scope == TrackSelectionScope::MarkedWithoutFocus);

    controller.toggleFocusedMark();
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId, secondId});

    controller.moveTrackSelection(1);
    REQUIRE(controller.selectedTrackRow() != nullptr);
    CHECK(controller.selectedTrackRow()->id == thirdId);
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId, secondId});

    auto const& published = fixture.runtime().views().trackListState(controller.activeViewId()).selection;
    CHECK(published == std::vector<TrackId>{firstId, secondId});
  }

  TEST_CASE("LibraryController - a visual selection grows with the focus and confirms into the marked set")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstId = fixture.addTrack("First");
    auto const secondId = fixture.addTrack("Second");
    auto const thirdId = fixture.addTrack("Third");
    auto controller = fixture.makeController();

    controller.toggleVisualSelection();
    CHECK(controller.isVisualSelectionActive());
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId});

    controller.moveTrackSelection(2);
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId, secondId, thirdId});

    // Retreating re-derives the range instead of accumulating what it passed over.
    controller.moveTrackSelection(-1);
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId, secondId});

    controller.toggleVisualSelection();
    CHECK_FALSE(controller.isVisualSelectionActive());
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId, secondId});

    controller.moveTrackSelection(1);
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId, secondId});
  }

  TEST_CASE("LibraryController - cancelling a visual selection restores the marks it started from")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstId = fixture.addTrack("First");
    auto const secondId = fixture.addTrack("Second");
    auto const thirdId = fixture.addTrack("Third");
    auto controller = fixture.makeController();

    controller.toggleFocusedMark();
    controller.setSelectedTrackIndex(1);
    controller.toggleVisualSelection();
    controller.moveTrackSelection(1);
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId, secondId, thirdId});

    controller.cancelVisualSelection();
    CHECK_FALSE(controller.isVisualSelectionActive());
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId});

    auto const& published = fixture.runtime().views().trackListState(controller.activeViewId()).selection;
    CHECK(published == std::vector<TrackId>{firstId});
  }

  TEST_CASE("LibraryController - toggling a mark commits the running visual range first")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstId = fixture.addTrack("First");
    auto const secondId = fixture.addTrack("Second");
    auto const thirdId = fixture.addTrack("Third");
    auto controller = fixture.makeController();

    controller.toggleVisualSelection();
    controller.moveTrackSelection(2);
    controller.toggleFocusedMark();

    CHECK_FALSE(controller.isVisualSelectionActive());
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId, secondId});
    CHECK_FALSE(controller.markedIds().contains(thirdId));

    // With the range committed, a later move no longer re-derives it.
    controller.moveTrackSelection(-2);
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId, secondId});
  }

  TEST_CASE("LibraryController - a visual selection crossing its anchor derives the range on the other side")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstId = fixture.addTrack("First");
    auto const secondId = fixture.addTrack("Second");
    auto const thirdId = fixture.addTrack("Third");
    auto controller = fixture.makeController();

    controller.moveTrackSelection(1);
    controller.toggleVisualSelection();
    controller.moveTrackSelection(1);
    REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{secondId, thirdId});

    // Crossing back over the anchor drops the rows on the far side instead of
    // keeping everything the focus ever passed.
    controller.moveTrackSelection(-2);
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId, secondId});
    CHECK_FALSE(controller.markedIds().contains(thirdId));
  }

  TEST_CASE("LibraryController - marking all or clearing ends a running visual selection")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstId = fixture.addTrack("First");
    auto const secondId = fixture.addTrack("Second");
    fixture.addTrack("Third");

    SECTION("marking all takes over the whole view")
    {
      auto controller = fixture.makeController();
      controller.toggleVisualSelection();
      controller.markAllTracks();

      CHECK_FALSE(controller.isVisualSelectionActive());
      CHECK(controller.markedIds().size() == controller.tracks().size());

      controller.moveTrackSelection(1);
      CHECK(controller.markedIds().size() == controller.tracks().size());
    }

    SECTION("clearing drops the range instead of leaving it running")
    {
      auto controller = fixture.makeController();
      controller.toggleVisualSelection();
      controller.moveTrackSelection(1);
      REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{firstId, secondId});

      controller.clearMarks();
      CHECK_FALSE(controller.isVisualSelectionActive());
      CHECK(controller.markedIds().empty());

      controller.moveTrackSelection(1);
      CHECK(controller.markedIds().empty());
    }
  }

  TEST_CASE("LibraryController - a running visual selection derives its range again in a new row order")
  {
    auto fixture = LibraryControllerFixture{};
    auto const alphaId = fixture.addTrack(library::test::TrackSpec{
      .title = "Alpha",
      .artist = "Same Artist",
      .album = "Alpha Album",
      .uri = "alpha.flac",
      .year = 2000,
    });
    auto const bravoId = fixture.addTrack(library::test::TrackSpec{
      .title = "Bravo",
      .artist = "Same Artist",
      .album = "Bravo Album",
      .uri = "bravo.flac",
      .year = 2020,
    });
    auto const charlieId = fixture.addTrack(library::test::TrackSpec{
      .title = "Charlie",
      .artist = "Same Artist",
      .album = "Charlie Album",
      .uri = "charlie.flac",
      .year = 2010,
    });
    auto controller = fixture.makeController();
    REQUIRE(controller.tracks().size() == 3);
    REQUIRE(controller.tracks()[0].id == alphaId);
    REQUIRE(controller.tracks()[1].id == bravoId);
    REQUIRE(controller.tracks()[2].id == charlieId);

    controller.toggleVisualSelection();
    controller.moveTrackSelection(1);
    REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, bravoId});

    CHECK(controller.setPresentation(rt::BuiltinPreset::Artists) == "View: artists");
    REQUIRE(controller.tracks()[0].id == alphaId);
    REQUIRE(controller.tracks()[1].id == charlieId);
    REQUIRE(controller.tracks()[2].id == bravoId);

    // The range is a span of rows, so the row that moved between the anchor and
    // the focus joins it instead of leaving a gap until the next motion.
    CHECK(controller.isVisualSelectionActive());
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, charlieId, bravoId});

    controller.moveTrackSelection(-1);
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, charlieId});
  }

  TEST_CASE("LibraryController - a no-op filter keeps the selection running and follows the focused track")
  {
    auto fixture = LibraryControllerFixture{};
    auto const alphaId = fixture.addTrack(library::test::TrackSpec{
      .title = "Alpha",
      .artist = "Same Artist",
      .album = "Alpha Album",
      .uri = "alpha.flac",
      .year = 2000,
    });
    auto const bravoId = fixture.addTrack(library::test::TrackSpec{
      .title = "Bravo",
      .artist = "Same Artist",
      .album = "Bravo Album",
      .uri = "bravo.flac",
      .year = 2020,
    });
    auto const charlieId = fixture.addTrack(library::test::TrackSpec{
      .title = "Charlie",
      .artist = "Same Artist",
      .album = "Charlie Album",
      .uri = "charlie.flac",
      .year = 2010,
    });
    auto controller = fixture.makeController();
    REQUIRE(controller.tracks()[1].id == bravoId);

    controller.toggleVisualSelection();
    controller.moveTrackSelection(1);
    REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, bravoId});

    // Another shell can reorder the rows under the same filter expression, so
    // the kept focus has to follow its track rather than its row index.
    REQUIRE(fixture.runtime().workspace().setActivePresentation(rt::BuiltinPreset::Artists));
    REQUIRE(controller.applyFilter());

    REQUIRE(controller.tracks()[2].id == bravoId);
    REQUIRE(controller.selectedTrackRow() != nullptr);
    CHECK(controller.selectedTrackRow()->id == bravoId);
    CHECK(controller.isVisualSelectionActive());
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, charlieId, bravoId});
  }

  TEST_CASE("LibraryController - a visual selection survives view work that keeps the view and ends work that does not")
  {
    auto fixture = LibraryControllerFixture{};
    auto const alphaId = fixture.addTrack(library::test::TrackSpec{
      .title = "Alpha",
      .artist = "Same Artist",
      .album = "Alpha Album",
      .uri = "alpha.flac",
      .year = 2000,
    });
    auto const bravoId = fixture.addTrack(library::test::TrackSpec{
      .title = "Bravo",
      .artist = "Same Artist",
      .album = "Bravo Album",
      .uri = "bravo.flac",
      .year = 2020,
    });
    auto const charlieId = fixture.addTrack(library::test::TrackSpec{
      .title = "Charlie",
      .artist = "Same Artist",
      .album = "Charlie Album",
      .uri = "charlie.flac",
      .year = 2010,
    });

    SECTION("a rejected filter leaves the running selection exactly as it was")
    {
      auto controller = fixture.makeController();
      auto const activeViewId = controller.activeViewId();
      controller.toggleVisualSelection();
      controller.moveTrackSelection(1);
      REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, bravoId});

      controller.setFilterDraft({.text = "Alpha"});
      REQUIRE(fixture.runtime().workspace().closeView(activeViewId));
      CHECK_FALSE(controller.applyFilter());

      CHECK(controller.isVisualSelectionActive());
      CHECK(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, bravoId});
    }

    SECTION("a new filter expression ends the selection with the marks it cleared")
    {
      auto controller = fixture.makeController();
      controller.toggleVisualSelection();
      controller.moveTrackSelection(1);
      REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, bravoId});

      controller.setFilterDraft({.text = "Alpha"});
      REQUIRE(controller.applyFilter());

      CHECK_FALSE(controller.isVisualSelectionActive());
      CHECK(controller.markedIds().empty());
    }

    SECTION("reattaching the open view keeps the selection running")
    {
      auto controller = fixture.makeController();
      controller.toggleVisualSelection();
      controller.moveTrackSelection(1);
      REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, bravoId});

      REQUIRE(controller.openList(controller.navigation().cursor()));

      CHECK(controller.isVisualSelectionActive());
      CHECK(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, bravoId});

      controller.moveTrackSelection(1);
      CHECK(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, bravoId, charlieId});
    }

    SECTION("a reorder keeps the marks the selection started from")
    {
      auto controller = fixture.makeController();
      controller.moveTrackSelection(1);
      controller.toggleFocusedMark();
      controller.moveTrackSelection(-1);
      controller.toggleVisualSelection();
      REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, bravoId});

      CHECK(controller.setPresentation(rt::BuiltinPreset::Artists) == "View: artists");
      REQUIRE(controller.tracks()[1].id == charlieId);

      // The starting set is carried through the new row order untouched, and the
      // range is only the anchor row until the focus moves again.
      CHECK(controller.isVisualSelectionActive());
      CHECK(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, bravoId});

      controller.moveTrackSelection(1);
      CHECK(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, charlieId, bravoId});
    }
  }

  TEST_CASE("LibraryController - a reload derives the visual range from the restored focus")
  {
    auto fixture = LibraryControllerFixture{};
    auto const alphaId = fixture.addTrack("Alpha");
    auto const bravoId = fixture.addTrack("Bravo");
    auto const charlieId = fixture.addTrack("Charlie");
    auto const deltaId = fixture.addTrack("Delta");
    auto controller = fixture.makeController();
    REQUIRE(controller.tracks().size() == 4);

    controller.toggleVisualSelection();
    controller.moveTrackSelection(2);
    REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, bravoId, charlieId});

    REQUIRE(rt::test::runRuntimeTask(
      fixture.runtime(), fixture.runtimeOwnerPtr->libraryCommands().deleteTrackAsync(bravoId)));
    rt::test::settleRuntimeCallbacks(fixture.runtime());

    // The library observer already reloaded the view, so this is the state a
    // single reload leaves behind.
    REQUIRE(controller.tracks().size() == 3);

    // Dropping a row above the focus moves that row up, so the range has to
    // follow the restored focus instead of the index it used to hold.
    REQUIRE(controller.selectedTrackRow() != nullptr);
    CHECK(controller.selectedTrackRow()->id == charlieId);
    CHECK(controller.isVisualSelectionActive());
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{alphaId, charlieId});
    CHECK_FALSE(controller.markedIds().contains(deltaId));
  }

  TEST_CASE("LibraryController - reloading a visual range reconciles its base and anchor")
  {
    auto fixture = LibraryControllerFixture{};
    auto const baseId = fixture.addTrack("Alpha");
    auto const anchorId = fixture.addTrack("Bravo");
    auto const focusId = fixture.addTrack("Charlie");
    fixture.addTrack("Delta");
    auto controller = fixture.makeController();
    auto const viewId = controller.activeViewId();
    auto const selectRange = [&]
    {
      controller.moveTrackSelection(1);
      controller.toggleVisualSelection();
      controller.moveTrackSelection(1);
      REQUIRE(controller.isVisualSelectionActive());
    };

    auto const removeTrack = [&](TrackId id)
    {
      REQUIRE(
        rt::test::runRuntimeTask(fixture.runtime(), fixture.runtimeOwnerPtr->libraryCommands().deleteTrackAsync(id)));
      rt::test::settleRuntimeCallbacks(fixture.runtime());
      REQUIRE(controller.tracks().size() == 3);
    };

    SECTION("losing the anchor leaves the focused row explicitly marked")
    {
      selectRange();
      REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{anchorId, focusId});
      removeTrack(anchorId);
      CHECK_FALSE(controller.isVisualSelectionActive());
      CHECK(controller.markedIds() == std::unordered_set<TrackId>{focusId});
      CHECK(fixture.runtime().views().trackListState(viewId).selection == std::vector<TrackId>{focusId});
    }

    SECTION("losing the anchor keeps both the base and the reached rows")
    {
      controller.toggleFocusedMark();
      selectRange();
      REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{baseId, anchorId, focusId});
      removeTrack(anchorId);
      CHECK_FALSE(controller.isVisualSelectionActive());
      CHECK(controller.markedIds() == std::unordered_set<TrackId>{baseId, focusId});
      CHECK(fixture.runtime().views().trackListState(viewId).selection == std::vector<TrackId>{baseId, focusId});
    }

    SECTION("cancelling a surviving range cannot restore a deleted base mark")
    {
      controller.toggleFocusedMark();
      selectRange();
      REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{baseId, anchorId, focusId});
      removeTrack(baseId);
      REQUIRE(controller.isVisualSelectionActive());
      CHECK(controller.markedIds() == std::unordered_set<TrackId>{anchorId, focusId});
      CHECK(fixture.runtime().views().trackListState(viewId).selection == std::vector<TrackId>{anchorId, focusId});

      controller.cancelVisualSelection();
      CHECK(controller.markedIds().empty());
      CHECK(fixture.runtime().views().trackListState(viewId).selection == std::vector<TrackId>{focusId});
    }
  }

  TEST_CASE("LibraryController - removing the last row ends the visual range and clears selection")
  {
    auto fixture = LibraryControllerFixture{};
    auto const id = fixture.addTrack("Only");
    auto controller = fixture.makeController();
    auto const viewId = controller.activeViewId();
    controller.toggleVisualSelection();
    REQUIRE(controller.isVisualSelectionActive());

    REQUIRE(
      rt::test::runRuntimeTask(fixture.runtime(), fixture.runtimeOwnerPtr->libraryCommands().deleteTrackAsync(id)));
    rt::test::settleRuntimeCallbacks(fixture.runtime());

    CHECK(controller.tracks().empty());
    CHECK_FALSE(controller.isVisualSelectionActive());
    CHECK(controller.markedIds().empty());
    CHECK(controller.selectedTrackRow() == nullptr);
    CHECK(fixture.runtime().views().trackListState(viewId).selection.empty());
  }

  TEST_CASE("LibraryController - select all marks every materialized row and clear restores focus selection")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstId = fixture.addTrack("First");
    fixture.addTrack("Second");
    fixture.addTrack("Third");
    auto controller = fixture.makeController();

    controller.markAllTracks();
    CHECK(controller.markedIds().size() == 3);
    CHECK(controller.selectedTrackIds().size() == 3);

    controller.clearMarks();
    CHECK(controller.markedIds().empty());
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId});
  }

  TEST_CASE("LibraryController - successful filter change clears marks; a no-op filter keeps them")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstId = fixture.addTrack("Alpha");
    fixture.addTrack("Beta");
    auto controller = fixture.makeController();

    controller.toggleFocusedMark();
    controller.setFilterDraft({.text = "Alpha"});
    REQUIRE(controller.applyFilter());
    REQUIRE(controller.tracks().size() == 1);
    CHECK(controller.markedIds().empty());
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId});

    controller.toggleFocusedMark();
    controller.setFilterDraft({.text = "Alpha"});
    REQUIRE(controller.applyFilter());
    REQUIRE(controller.tracks().size() == 1);
    CHECK(controller.markedIds().contains(firstId));
  }

  TEST_CASE("LibraryController - presentation change keeps marks in the new row order")
  {
    auto fixture = LibraryControllerFixture{};
    auto const olderId = fixture.addTrack(library::test::TrackSpec{
      .title = "Older",
      .artist = "Same Artist",
      .album = "Z Album",
      .uri = "older.flac",
      .year = 2000,
    });
    auto const newerId = fixture.addTrack(library::test::TrackSpec{
      .title = "Newer",
      .artist = "Same Artist",
      .album = "A Album",
      .uri = "newer.flac",
      .year = 2025,
    });
    auto controller = fixture.makeController();
    REQUIRE(controller.tracks().size() == 2);
    REQUIRE(controller.tracks()[0].id == newerId);
    REQUIRE(controller.tracks()[1].id == olderId);

    controller.toggleFocusedMark();
    controller.moveTrackSelection(1);
    controller.toggleFocusedMark();
    REQUIRE(controller.selectedTrack() == 1);
    REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{newerId, olderId});

    CHECK(controller.setPresentation(rt::BuiltinPreset::Artists) == "View: artists");
    REQUIRE(controller.selectedTrackRow() != nullptr);
    CHECK(controller.selectedTrackRow()->id == olderId);
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{olderId, newerId});
    CHECK(fixture.runtime().views().trackListState(controller.activeViewId()).selection ==
          std::vector<TrackId>{olderId, newerId});
  }

  TEST_CASE("LibraryController - same-view reload reconciles vanished marks")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstId = fixture.addTrack("First");
    auto const secondId = fixture.addTrack("Second");
    auto controller = fixture.makeController();

    controller.toggleFocusedMark();
    controller.moveTrackSelection(1);
    controller.toggleFocusedMark();
    REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{firstId, secondId});

    SECTION("deleting a marked track drops that mark")
    {
      REQUIRE(rt::test::runRuntimeTask(
        fixture.runtime(), fixture.runtimeOwnerPtr->libraryCommands().deleteTrackAsync(secondId)));
      rt::test::settleRuntimeCallbacks(fixture.runtime());
      controller.reloadActiveList();
      REQUIRE(controller.tracks().size() == 1);
      CHECK(controller.tracks().front().id == firstId);
      CHECK(controller.markedIds() == std::unordered_set<TrackId>{firstId});
      CHECK(controller.selectedTrackIds() == std::vector<TrackId>{firstId});
      CHECK(fixture.runtime().views().trackListState(controller.activeViewId()).selection ==
            std::vector<TrackId>{firstId});
    }

    SECTION("deleting another marked track keeps the remaining mark")
    {
      REQUIRE(rt::test::runRuntimeTask(
        fixture.runtime(), fixture.runtimeOwnerPtr->libraryCommands().deleteTrackAsync(firstId)));
      rt::test::settleRuntimeCallbacks(fixture.runtime());
      controller.reloadActiveList();
      REQUIRE(controller.tracks().size() == 1);
      CHECK(controller.tracks().front().id == secondId);
      CHECK(controller.markedIds() == std::unordered_set<TrackId>{secondId});
      CHECK(controller.selectedTrackIds() == std::vector<TrackId>{secondId});
      CHECK(fixture.runtime().views().trackListState(controller.activeViewId()).selection ==
            std::vector<TrackId>{secondId});
    }
  }

  TEST_CASE("LibraryController - list navigation clears marks; same-view reload keeps live ids")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstId = fixture.addTrack("Keep");
    fixture.addTrack("Other");
    auto const listId = fixture.addList("Side");
    auto controller = fixture.makeController();

    controller.toggleFocusedMark();
    controller.reloadActiveList();
    REQUIRE(controller.tracks().size() == 2);
    CHECK(controller.markedIds().contains(firstId));

    controller.navigation().reveal(listId);
    REQUIRE(controller.openList(controller.navigation().cursor()));
    CHECK(controller.markedIds().empty());
  }

  TEST_CASE("LibraryController - reopening the current list keeps marks, focus, and published selection")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstId = fixture.addTrack("First");
    auto const secondId = fixture.addTrack("Second");
    auto controller = fixture.makeController();

    controller.setFilterDraft({.text = "$title?"});
    REQUIRE(controller.applyFilter());
    controller.toggleFocusedMark();
    controller.moveTrackSelection(1);
    controller.toggleFocusedMark();
    auto const viewId = controller.activeViewId();
    auto const marked = controller.selectedTrackIds();
    REQUIRE(viewId != rt::kInvalidViewId);
    REQUIRE(marked == std::vector<TrackId>{firstId, secondId});

    auto const workspaceBefore = fixture.runtime().workspace().snapshot();
    auto const openedRes = controller.openList(controller.currentListId());
    REQUIRE(openedRes);
    CHECK_FALSE(*openedRes);
    CHECK(fixture.runtime().workspace().snapshot() == workspaceBefore);
    CHECK(controller.filterDraft() == "$title?");

    CHECK(controller.activeViewId() == viewId);
    CHECK(controller.markedIds().contains(firstId));
    CHECK(controller.markedIds().contains(secondId));
    CHECK(controller.selectedTrackIds() == marked);
    CHECK(fixture.runtime().views().trackListState(viewId).selection == marked);
    CHECK(controller.selectedTrack() == 1);
    REQUIRE(controller.selectedTrackRow() != nullptr);
    CHECK(controller.selectedTrackRow()->id == secondId);
  }

  TEST_CASE("LibraryController - focus, marks and a visual range survive a library change by track identity")
  {
    auto fixture = LibraryControllerFixture{};
    auto const alpha = fixture.addTrack("Alpha");
    auto const bravo = fixture.addTrack("Bravo");
    auto const charlie = fixture.addTrack("Charlie");
    auto controller = fixture.makeController();
    REQUIRE(controller.sortByColumn("title"));
    REQUIRE(controller.tracks().idAt(0) == alpha);
    controller.setSelectedTrackIndex(1);
    controller.toggleVisualSelection();
    controller.moveTrackSelection(1);
    REQUIRE(controller.selectedTrackIds() == std::vector<TrackId>{bravo, charlie});

    // Renaming the anchor moves it to the front; focus follows its track and
    // the range is derived again from the anchor in the new order.
    rt::test::updateRuntimeTrack(
      *fixture.runtimeOwnerPtr, bravo, [](library::test::TrackSpec& spec) { spec.title = "Aardvark"; });

    REQUIRE(controller.tracks().idAt(0) == bravo);
    CHECK(controller.tracks().idAt(static_cast<std::size_t>(controller.selectedTrack())) == charlie);
    CHECK(controller.isVisualSelectionActive());
    CHECK(controller.selectedTrackIds() == std::vector<TrackId>{bravo, alpha, charlie});
  }
} // namespace ao::tui::test
