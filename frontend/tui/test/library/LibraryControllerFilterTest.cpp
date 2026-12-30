// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "runtime/testing/AppRuntimeTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/library/LibraryController.h"
#include "tui/list/ListNavigationModel.h"
#include "tui/test/support/LibraryControllerTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <string>
#include <tuple>
#include <unordered_set>
#include <variant>

namespace ao::tui::test
{
  TEST_CASE("LibraryController - an expression filter limits the visible tracks")
  {
    auto fixture = LibraryControllerFixture{};
    auto const trackId = fixture.addTrack("Needle");
    fixture.addTrack("Other");

    auto controller = fixture.makeController();
    controller.setFilterDraft({.text = "$title ~ \"Needle\""});

    REQUIRE(controller.applyFilter());
    REQUIRE(controller.tracks().size() == 1);
    CHECK(controller.tracks()[0].id == trackId);
  }

  TEST_CASE("LibraryController - expression errors follow the displayed filter")
  {
    auto fixture = LibraryControllerFixture{};
    auto const trackId = fixture.addTrack("Needle");

    auto controller = fixture.makeController();
    controller.setFilterDraft({.text = "$artist ="});

    REQUIRE(controller.applyFilter());
    auto const optError = fixture.runtime().views().trackListState(controller.activeViewId()).optFilterError;
    REQUIRE(optError);
    auto const expressionError = i18n::requiredFormat(
      controller.textCatalog(), i18n::SharedMessageId::TrackFilterError, {{"diagnostic", optError->message}});
    REQUIRE(controller.filterError() == expressionError);
    CHECK(controller.filterErrorFor("$artist =", uimodel::TrackFilterSyntax::Auto) == expressionError);

    controller.setFilterDraft({.text = "Needle"});
    CHECK(controller.filterError().empty());
    controller.reloadActiveList();
    CHECK(controller.filterDraft() == "Needle");
    CHECK(controller.filterError().empty());

    SECTION("editing the accepted expression restores its diagnostic")
    {
      CHECK(ao::test::requireValue(controller.beginFilterEdit()).text == "$artist =");
      CHECK(controller.filterError() == expressionError);
    }

    SECTION("applying the replacement restores the matching rows without the diagnostic")
    {
      REQUIRE(controller.applyFilter());
      CHECK(controller.filterError().empty());
      REQUIRE(controller.tracks().size() == 1);
      CHECK(controller.tracks().front().id == trackId);
    }
  }

  TEST_CASE("LibraryController - an expression diagnostic does not apply to the same words in a Quick search")
  {
    auto fixture = LibraryControllerFixture{};
    auto controller = fixture.makeController();
    controller.setFilterDraft({.text = "true and", .syntax = uimodel::TrackFilterSyntax::Expression});
    REQUIRE(controller.applyFilter());
    REQUIRE_FALSE(controller.filterError().empty());
    CHECK(controller.filterErrorFor("true and", uimodel::TrackFilterSyntax::Expression) == controller.filterError());
    CHECK(controller.filterErrorFor("true and", uimodel::TrackFilterSyntax::Auto).empty());
  }

  TEST_CASE("LibraryController - a presentation refresh keeps the rejected filter draft and its error")
  {
    auto fixture = LibraryControllerFixture{};
    auto const listId = fixture.addList("Temporary");
    auto controller = fixture.makeController();
    REQUIRE(controller.openList(listId));
    controller.setFilterDraft({.text = "Needle"});

    auto const projectionPtr =
      ao::test::requireValue(fixture.runtime().views().findTrackListProjection(controller.activeViewId()));
    REQUIRE(projectionPtr);
    auto filterRes = Result<>{};
    auto refreshedDraft = std::string{};
    auto refreshedError = std::string{};

    // The source is gone before the workspace closes the view, so a new filter cannot acquire it.
    auto const sub = projectionPtr->subscribe(
      [&](rt::TrackListProjectionDeltaBatch const& batch)
      {
        if (!std::holds_alternative<rt::ProjectionSourceInvalidated>(batch.deltas.front()))
        {
          return;
        }

        filterRes = controller.applyFilter();

        if (controller.setPresentation(rt::BuiltinPreset::Albums))
        {
          refreshedDraft = controller.filterDraft();
          refreshedError = controller.filterError();
        }
      });

    REQUIRE(
      rt::test::runRuntimeTask(fixture.runtime(), fixture.runtimeOwnerPtr->libraryCommands().deleteListAsync(listId)));

    REQUIRE_FALSE(filterRes);
    CHECK(filterRes.error().code == Error::Code::NotFound);
    CHECK(refreshedDraft == "Needle");
    CHECK(refreshedError == i18n::requiredFormat(controller.textCatalog(),
                                                 i18n::SharedMessageId::TrackFilterError,
                                                 {{"diagnostic", filterRes.error().message}}));
    CHECK(controller.currentListId() == rt::kAllTracksListId);
    CHECK(controller.filterDraft().empty());
    CHECK(controller.filterError().empty());
  }

  TEST_CASE("LibraryController - opening another list clears the previous view filter error")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack("Needle");
    auto const cleanListId = fixture.addList("Clean");

    auto controller = fixture.makeController();
    controller.setFilterDraft({.text = "$artist ="});
    REQUIRE(controller.applyFilter());
    REQUIRE(controller.filterError().contains("Filter error:"));

    controller.navigation().reveal(cleanListId);

    auto const openedRes = controller.openList(controller.navigation().cursor());

    REQUIRE(openedRes);
    CHECK(controller.currentListId() == cleanListId);
    CHECK(controller.filterDraft().empty());
    CHECK(controller.filterError().empty());
  }

  TEST_CASE("LibraryController - filter error preserves visible controller state")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstTrackId = fixture.addTrack("Needle");
    fixture.addTrack("Other");

    auto controller = fixture.makeController();
    auto const activeViewId = controller.activeViewId();
    auto const sectionCount = controller.sections().size();
    controller.toggleFocusedMark();
    controller.moveTrackSelection(1);
    auto const selectedTrack = controller.selectedTrack();
    REQUIRE(selectedTrack == 1);
    REQUIRE(controller.markedIds().contains(firstTrackId));
    controller.setFilterDraft({.text = "Needle"});
    REQUIRE(fixture.runtime().workspace().closeView(activeViewId));

    auto res = controller.applyFilter();

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::NotFound);
    CHECK(controller.filterError().contains("Filter error:"));
    CHECK(controller.filterDraft() == "Needle");
    CHECK(controller.activeViewId() == activeViewId);
    CHECK(controller.selectedTrack() == selectedTrack);
    CHECK(controller.sections().size() == sectionCount);
    REQUIRE(controller.tracks().size() == 2);
    CHECK(controller.tracks().front().id == firstTrackId);
    CHECK(controller.activePresentation() == rt::defaultTrackPresentationSpec());
    CHECK(controller.markedIds() == std::unordered_set<TrackId>{firstTrackId});
  }

  TEST_CASE("LibraryController - editing reads the accepted filter rather than an unfinished or superseded draft")
  {
    auto fixture = LibraryControllerFixture{};
    auto controller = fixture.makeController();
    controller.setFilterDraft({.text = "Bach"});
    REQUIRE(controller.applyFilter());

    SECTION("replacing the projection invalidates the List seed until the active view refreshes")
    {
      REQUIRE(controller.filterForNewList());
      REQUIRE(fixture.runtime().views().setFilter(controller.activeViewId(), "$album?"));
      CHECK_FALSE(controller.filterForNewList());
      controller.reloadActiveList();
      CHECK(ao::test::requireValue(controller.filterForNewList()) == "$album?");
    }

    SECTION("an unfinished draft survives refresh but is not the active filter")
    {
      controller.setFilterDraft({.text = "unsubmitted"});
      controller.reloadActiveList();
      CHECK(controller.filterDraft() == "unsubmitted");
      CHECK(ao::test::requireValue(controller.beginFilterEdit()).text == "Bach");
      CHECK(controller.filterDraft() == "Bach");
    }

    SECTION("a replacement on the same view updates both the filter and its error")
    {
      REQUIRE(fixture.runtime().views().setFilter(controller.activeViewId(), "$artist ="));
      controller.reloadActiveList();
      CHECK(controller.filterDraft() == "$artist =");
      CHECK_FALSE(controller.filterError().empty());
      CHECK(ao::test::requireValue(controller.beginFilterEdit()).text == "$artist =");
    }

    SECTION("a selection observer replaces the filter during reattachment")
    {
      auto& views = fixture.runtime().views();
      auto const viewId = controller.activeViewId();
      REQUIRE(views.setFilter(viewId, "$artist ="));
      auto const sub = views.onSelectionChanged([&](rt::ViewService::SelectionChanged const&)
                                                { std::ignore = views.setFilter(viewId, "$album?"); });
      CHECK_FALSE(controller.beginFilterEdit());
      CHECK(views.trackListState(viewId).filterExpression == "$album?");
    }

    SECTION("workspace focus moved away from a still-open view")
    {
      auto& workspace = fixture.runtime().workspace();
      REQUIRE(workspace.navigate({.target = fixture.addList("Other")}));
      REQUIRE(workspace.snapshot().activeViewId != controller.activeViewId());
      REQUIRE(fixture.runtime().views().findTrackListProjection(controller.activeViewId()));
      CHECK_FALSE(controller.filterForNewList());

      auto const editRes = controller.beginFilterEdit();
      REQUIRE_FALSE(editRes);
      CHECK(editRes.error().message ==
            i18n::requiredText(controller.textCatalog(), i18n::SharedMessageId::EditorOpenUnavailable));
    }

    SECTION("a closed view cannot provide its old filter")
    {
      REQUIRE(fixture.runtime().workspace().closeView(controller.activeViewId()));
      CHECK_FALSE(controller.beginFilterEdit());
    }
  }

  TEST_CASE("LibraryController - empty Quick Filter terms leave no displayed filter on the live view")
  {
    auto const* const draft = GENERATE("   ", "''", "\"\"");
    CAPTURE(draft);
    auto fixture = LibraryControllerFixture{};
    auto const trackId = fixture.addTrack({.title = "Prelude", .artist = "Bach"});
    auto controller = fixture.makeController();
    auto const home = controller.activeViewId();
    controller.toggleFocusedMark();
    controller.setFilterDraft({.text = draft});

    REQUIRE(controller.applyFilter());
    CHECK(fixture.runtime().views().trackListState(home).filterExpression.empty());
    CHECK(controller.filterDraft().empty());
    CHECK(controller.markedIds() == std::unordered_set{trackId});

    REQUIRE(controller.navigateToArtist("Bach"));
    REQUIRE(controller.activeViewId() != home);
    CHECK(controller.markedIds().empty());
    REQUIRE(controller.navigateHistory(false));
    REQUIRE(controller.activeViewId() == home);
    CHECK(controller.filterDraft().empty());
    CHECK(controller.markedIds().empty());
  }

  TEST_CASE("LibraryController - Quick Filter spelling follows the live view through Back and Forward")
  {
    auto fixture = LibraryControllerFixture{};
    auto controller = fixture.makeController();
    auto& views = fixture.runtime().views();
    auto const home = controller.activeViewId();
    controller.setFilterDraft({.text = "Bach"});
    REQUIRE(controller.applyFilter());
    auto const expression = views.trackListState(home).filterExpression;
    REQUIRE_FALSE(expression.empty());
    REQUIRE(expression != "Bach");

    REQUIRE(controller.navigateToArtist("Another artist"));
    REQUIRE(controller.navigateHistory(false));
    REQUIRE(controller.activeViewId() == home);
    CHECK(controller.filterDraft() == "Bach");
    REQUIRE(controller.navigateHistory(false));
    REQUIRE(controller.activeViewId() != home);
    CHECK(controller.filterDraft().empty());

    SECTION("Forward reuses the original filtered view")
    {
      REQUIRE(controller.navigateHistory(true));
      REQUIRE(controller.activeViewId() == home);
      CHECK(controller.filterDraft() == "Bach");
    }

    SECTION("replacing and restoring the expression while away retires its spelling")
    {
      REQUIRE(views.setFilter(home, "$album?"));
      REQUIRE(views.setFilter(home, expression));
      REQUIRE(controller.navigateHistory(true));
      REQUIRE(controller.activeViewId() == home);
      CHECK(controller.filterDraft() == expression);
    }

    SECTION("a recreated view with the same expression has no input spelling")
    {
      REQUIRE(fixture.runtime().workspace().closeView(home));
      REQUIRE(controller.navigateHistory(true));
      REQUIRE(controller.activeViewId() != home);
      CHECK(controller.filterDraft() == expression);
    }
  }

  TEST_CASE("LibraryController - empty library guidance uses the available scan command")
  {
    auto fixture = LibraryControllerFixture{};
    auto controller = fixture.makeController();
    REQUIRE(controller.tracks().empty());
    CHECK(controller.emptyStateText() == "No indexed tracks. Run :scan to scan this library.");
    controller.setFilterDraft({.text = "not applied yet"});
    CHECK(controller.emptyStateText().contains(":scan"));
  }

  TEST_CASE("LibraryController - empty-state guidance recovers from unmatched and invalid filters")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack("Alpha");
    auto controller = fixture.makeController();
    controller.setFilterDraft({.text = "missing"});
    REQUIRE(controller.applyFilter());
    REQUIRE(controller.tracks().empty());
    CHECK(controller.emptyStateText() == "No tracks match this filter. Change or clear the filter.");
    controller.setFilterDraft({.text = "$artist ="});
    REQUIRE(controller.applyFilter());
    REQUIRE_FALSE(controller.filterError().empty());
    CHECK(controller.emptyStateText() == "The filter could not be applied. Edit or clear it.");
    controller.setFilterDraft({});
    REQUIRE(controller.applyFilter());
    REQUIRE(controller.tracks().size() == 1);
    CHECK(controller.tracks().front().title == "Alpha");
  }

  TEST_CASE("LibraryController - empty-state guidance identifies an empty saved List")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack("Alpha");
    auto const emptyList = ao::test::requireValue(
      rt::test::runRuntimeTask(fixture.runtime(),
                               fixture.runtimeOwnerPtr->libraryCommands().createListAsync(
                                 rt::ListDraft{.name = "Empty", .expression = "$title ~ \"Missing\""})));
    auto listController = fixture.makeController();

    REQUIRE(listController.openList(emptyList));
    REQUIRE(listController.currentListId() == emptyList);
    REQUIRE(listController.tracks().empty());
    CHECK(listController.emptyStateText() == "This List has no tracks. Choose another List to browse.");
  }
} // namespace ao::tui::test
