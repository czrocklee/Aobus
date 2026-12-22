// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/library/LibraryController.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/list/ListChooserRows.h"
#include "tui/list/ListNavigationModel.h"
#include "tui/shell/ShellText.h"
#include "tui/test/support/LibraryControllerTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/i18n/IcuTextOrdering.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/presentation/TrackPresentationCatalog.h>
#include <ao/utility/Path.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("LibraryController - live locale change retains focused and marked track identities")
  {
    auto fixture = LibraryControllerFixture{};
    auto const umlaut = fixture.addTrack("ä");
    auto const zed = fixture.addTrack("z");
    fixture.runtime().setTextOrderingPolicy(
      std::shared_ptr<rt::TextOrderingPolicy const>{ao::test::requireValue(i18n::createIcuTextOrderingPolicy("de"))});
    auto controller = fixture.makeController();
    REQUIRE(controller.setPresentation(rt::BuiltinPreset::Songs));
    controller.setSelectedTrackIndex(0);
    REQUIRE(controller.selectedTrackRow() != nullptr);
    REQUIRE(controller.selectedTrackRow()->id == umlaut);
    controller.toggleFocusedMark();
    auto const viewId = controller.activeViewId();
    fixture.runtime().setTextOrderingPolicy(
      std::shared_ptr<rt::TextOrderingPolicy const>{ao::test::requireValue(i18n::createIcuTextOrderingPolicy("sv"))});
    controller.setTextCatalog(ao::test::messageCatalog("zh-Hans"));
    CHECK(controller.activeViewId() == viewId);
    REQUIRE(controller.selectedTrackRow() != nullptr);
    CHECK(controller.selectedTrackRow()->id == umlaut);
    CHECK(controller.markedIds() == std::unordered_set<TrackId>{umlaut});
    REQUIRE(controller.tracks().size() == 2);
    CHECK(controller.tracks().front().id == zed);
    CHECK(controller.currentListTitle() != "All Tracks");
  }

  TEST_CASE("LibraryController - startup publishes an active all-tracks view")
  {
    auto fixture = LibraryControllerFixture{};
    auto const trackId = fixture.addTrack("Needle");

    auto controller = fixture.makeController();

    REQUIRE(controller.activeViewId() != rt::kInvalidViewId);
    auto const workspace = fixture.runtime().workspace().snapshot();
    REQUIRE(workspace.openViews.size() == 1);
    CHECK(workspace.activeViewId == controller.activeViewId());
    CHECK(fixture.runtime().views().trackListState(controller.activeViewId()).listId == rt::kAllTracksListId);
    CHECK_FALSE(fixture.runtime().workspace().canGoBack());
    REQUIRE(controller.tracks().size() == 1);
    CHECK(controller.tracks()[0].id == trackId);

    controller.setFilterDraft({.text = "Needle"});
    REQUIRE(controller.applyFilter());
    REQUIRE(controller.tracks().size() == 1);
    CHECK(controller.tracks()[0].id == trackId);
  }

  TEST_CASE("LibraryController - construction attaches the exact active workspace view")
  {
    auto const tempDir = ao::test::TempDir{};
    auto firstTrackId = kInvalidTrackId;
    auto secondTrackId = kInvalidTrackId;

    {
      auto runtimeOwnerPtr = rt::test::makeStateOnlyRuntime(tempDir);
      auto& runtime = runtimeOwnerPtr->runtime();
      firstTrackId = rt::test::addRuntimeTrack(*runtimeOwnerPtr, library::test::TrackSpec{.title = "First"});
      secondTrackId = rt::test::addRuntimeTrack(*runtimeOwnerPtr, library::test::TrackSpec{.title = "Second"});
      auto const& songs = rt::builtinTrackPresentationPreset(rt::BuiltinPreset::Songs);
      auto const& albums = rt::builtinTrackPresentationPreset(rt::BuiltinPreset::Albums);
      REQUIRE(runtime.workspace().navigate({
        .target =
          rt::FilteredListTarget{
            .listId = rt::kAllTracksListId,
            .filterExpression = "$title ~ \"First\"",
          },
        .optPresentation =
          rt::NavigationPresentation{
            .mode = rt::NavigationPresentationMode::Override,
            .spec = songs.spec,
          },
      }));
      REQUIRE(runtime.workspace().navigate({
        .target =
          rt::FilteredListTarget{
            .listId = rt::kAllTracksListId,
            .filterExpression = "$title ~ \"Second\"",
          },
        .optPresentation =
          rt::NavigationPresentation{
            .mode = rt::NavigationPresentationMode::Override,
            .spec = albums.spec,
          },
      }));
      runtime.workspace().saveSession(runtime.workspaceConfigStore());
    }

    auto runtimeOwnerPtr = rt::test::makeStateOnlyRuntime(tempDir);
    auto& runtime = runtimeOwnerPtr->runtime();
    REQUIRE(runtime.workspace().restoreSession(runtime.workspaceConfigStore()));
    rt::test::settleRuntimeCallbacks(runtime);
    auto const before = runtime.workspace().snapshot();
    REQUIRE(before.openViews.size() == 2);
    auto const columnLayouts = uimodel::TrackColumnLayouts{runtime.library().changes()};
    auto const expectedActiveViewId = before.activeViewId;
    auto const expectedState = runtime.views().trackListState(expectedActiveViewId);
    REQUIRE(expectedState.filterExpression == "$title ~ \"Second\"");

    auto presentationCatalog =
      uimodel::TrackPresentationCatalog{runtime.workspace(), ao::test::englishMessageCatalog()};
    auto listPresentations = uimodel::ListPresentations{presentationCatalog, runtime.library().changes()};
    auto controller = LibraryController{runtime.library(),
                                        runtime.views(),
                                        runtime.workspace(),
                                        ao::test::englishMessageCatalog(),
                                        listPresentations,
                                        columnLayouts};

    CHECK(controller.activeViewId() == expectedActiveViewId);
    CHECK(runtime.workspace().snapshot() == before);
    CHECK(controller.currentListId() == rt::kAllTracksListId);
    CHECK(controller.navigation().cursor() == rt::kAllTracksListId);
    CHECK(controller.filterDraft() == expectedState.filterExpression);
    CHECK(controller.activePresentation().isPreset(rt::BuiltinPreset::Albums));
    REQUIRE(controller.tracks().size() == 1);
    CHECK(controller.tracks()[0].id == secondTrackId);
    CHECK(controller.tracks()[0].id != firstTrackId);
    auto const selection = runtime.views().trackListState(expectedActiveViewId).selection;
    REQUIRE(selection.size() == 1);
    CHECK(selection[0] == secondTrackId);
  }

  TEST_CASE("LibraryController - selecting a preset refreshes visible paths and keeps untitled filenames")
  {
    auto fixture = LibraryControllerFixture{};
    auto const titledId = fixture.addTrack("Tagged title");
    auto const untitledId = fixture.addTrack("");
    auto const optExpectedTitled = fixture.runtime().library().snapshot().trackRow(titledId);
    REQUIRE(optExpectedTitled);
    REQUIRE(optExpectedTitled->optUriPath);
    auto const optExpectedUntitled = fixture.runtime().library().snapshot().trackRow(untitledId);
    REQUIRE(optExpectedUntitled);
    REQUIRE(optExpectedUntitled->title.empty());
    REQUIRE(optExpectedUntitled->optUriPath);
    auto const fileName = utility::pathToUtf8(optExpectedUntitled->optUriPath->filename());
    REQUIRE_FALSE(fileName.empty());

    auto controller = fixture.makeController();
    auto const viewId = controller.activeViewId();
    auto const verifyPaths = [&](bool const filePathVisible)
    {
      auto const optTitledIndex = controller.tracks().indexOf(titledId);
      auto const optUntitledIndex = controller.tracks().indexOf(untitledId);
      REQUIRE(optTitledIndex);
      REQUIRE(optUntitledIndex);
      auto const& titled = controller.tracks()[*optTitledIndex];
      auto const& untitled = controller.tracks()[*optUntitledIndex];
      CHECK(titled.optUriPath == (filePathVisible ? optExpectedTitled->optUriPath : std::nullopt));
      CHECK(untitled.optUriPath == optExpectedUntitled->optUriPath);
      CHECK(trackDisplayTitle(ao::test::englishMessageCatalog(), untitled) == fileName);
    };
    REQUIRE(controller.activePresentation().isPreset(rt::BuiltinPreset::Albums));
    verifyPaths(false);

    auto const pathId = rt::CustomPresetId{1};
    auto pathSpec = rt::defaultTrackPresentationSpec();
    pathSpec.presetId = pathId;
    pathSpec.visibleFields = {rt::TrackField::Title, rt::TrackField::FilePath};
    REQUIRE(fixture.runtime().workspace().addCustomPreset(
      {.label = "With File Path", .optBasePresetId = rt::BuiltinPreset::Songs, .spec = pathSpec}));
    REQUIRE(controller.setPresentation(pathId));
    CHECK(controller.activeViewId() == viewId);
    verifyPaths(true);

    auto const artistId = rt::CustomPresetId{2};
    auto customSpec = rt::defaultTrackPresentationSpec();
    customSpec.presetId = artistId;
    customSpec.visibleFields = {rt::TrackField::Artist};
    REQUIRE(fixture.runtime().workspace().addCustomPreset(
      {.label = "Artist Only", .optBasePresetId = rt::BuiltinPreset::Songs, .spec = customSpec}));
    REQUIRE(controller.setPresentation(artistId));
    CHECK(controller.activePresentation().visibleFields == std::vector{rt::TrackField::Artist});
    verifyPaths(false);
    controller.reloadActiveList();
    REQUIRE(controller.tracks().size() == 2);
    verifyPaths(false);
  }

  TEST_CASE("LibraryController - navigation loads paths according to the destination list's columns")
  {
    auto fixture = LibraryControllerFixture{};
    auto const titledId = fixture.addTrack({.title = "Destination track", .artist = "Matched Artist"});
    auto const untitledId = fixture.addTrack({.title = "", .artist = "Matched Artist"});
    auto const addList = [&](std::string name)
    {
      return ao::test::requireValue(rt::test::runRuntimeTask(fixture.runtime(),
                                                             fixture.runtimeOwnerPtr->libraryCommands().createListAsync(
                                                               {.name = std::move(name), .expression = "$artist?"})));
    };
    auto const hiddenListId = addList("Hidden path");
    auto const visibleListId = addList("Visible path");
    fixture.listPresentations.setPresentationIdForList(hiddenListId, rt::BuiltinPreset::Technical);
    fixture.listPresentations.setPresentationIdForList(visibleListId, rt::BuiltinPreset::Technical);
    fixture.columnLayouts.updateLayout(
      hiddenListId, {{.field = rt::TrackField::FilePath, .visibility = uimodel::TrackColumnVisibility::Hide}});
    fixture.columnLayouts.updateLayout(visibleListId, {{.field = rt::TrackField::FilePath, .weight = 1.0}});

    auto const optExpectedTitled = fixture.runtime().library().snapshot().trackRow(titledId);
    auto const optExpectedUntitled = fixture.runtime().library().snapshot().trackRow(untitledId);
    REQUIRE(optExpectedTitled);
    REQUIRE(optExpectedTitled->optUriPath);
    REQUIRE(optExpectedUntitled);
    REQUIRE(optExpectedUntitled->optUriPath);
    auto controller = fixture.makeController();
    auto const verifyDestination = [&](ListId const listId, bool const filePathVisible)
    {
      CHECK(controller.currentListId() == listId);
      CHECK(controller.activePresentation().isPreset(rt::BuiltinPreset::Technical));
      auto const optTitledIndex = controller.tracks().indexOf(titledId);
      auto const optUntitledIndex = controller.tracks().indexOf(untitledId);
      REQUIRE(optTitledIndex);
      REQUIRE(optUntitledIndex);
      auto const& titled = controller.tracks()[*optTitledIndex];
      auto const& untitled = controller.tracks()[*optUntitledIndex];
      CHECK(titled.optUriPath == (filePathVisible ? optExpectedTitled->optUriPath : std::nullopt));
      CHECK(untitled.optUriPath == optExpectedUntitled->optUriPath);
    };

    REQUIRE(ao::test::requireValue(controller.openList(hiddenListId)));
    verifyDestination(hiddenListId, false);
    controller.reloadActiveList();
    REQUIRE(controller.tracks().size() == 2);
    verifyDestination(hiddenListId, false);

    REQUIRE(ao::test::requireValue(controller.openList(visibleListId)));
    verifyDestination(visibleListId, true);
    REQUIRE(controller.navigateHistory(false));
    verifyDestination(hiddenListId, false);
    REQUIRE(controller.navigateHistory(true));
    verifyDestination(visibleListId, true);
  }

  TEST_CASE("LibraryController - construction keeps a valid empty restored view")
  {
    auto const tempDir = ao::test::TempDir{};

    {
      auto runtimeOwnerPtr = rt::test::makeStateOnlyRuntime(tempDir);
      auto& runtime = runtimeOwnerPtr->runtime();
      REQUIRE(rt::test::addRuntimeTrack(*runtimeOwnerPtr, library::test::TrackSpec{.title = "Present"}) !=
              kInvalidTrackId);
      REQUIRE(runtime.workspace().navigate({
        .target =
          rt::FilteredListTarget{
            .listId = rt::kAllTracksListId,
            .filterExpression = "$title ~ \"Absent\"",
          },
      }));
      runtime.workspace().saveSession(runtime.workspaceConfigStore());
    }

    auto runtimeOwnerPtr = rt::test::makeStateOnlyRuntime(tempDir);
    auto& runtime = runtimeOwnerPtr->runtime();
    REQUIRE(runtime.workspace().restoreSession(runtime.workspaceConfigStore()));
    rt::test::settleRuntimeCallbacks(runtime);
    auto const before = runtime.workspace().snapshot();
    REQUIRE(before.openViews.size() == 1);
    auto const expectedActiveViewId = before.activeViewId;

    auto const columnLayouts = uimodel::TrackColumnLayouts{runtime.library().changes()};
    auto presentationCatalog =
      uimodel::TrackPresentationCatalog{runtime.workspace(), ao::test::englishMessageCatalog()};
    auto listPresentations = uimodel::ListPresentations{presentationCatalog, runtime.library().changes()};
    auto const controller = LibraryController{runtime.library(),
                                              runtime.views(),
                                              runtime.workspace(),
                                              ao::test::englishMessageCatalog(),
                                              listPresentations,
                                              columnLayouts};

    CHECK(controller.activeViewId() == expectedActiveViewId);
    CHECK(runtime.workspace().snapshot() == before);
    CHECK(controller.filterDraft() == "$title ~ \"Absent\"");
    CHECK(controller.tracks().empty());
  }

  TEST_CASE("LibraryController - reload preserves the active view configuration")
  {
    auto fixture = LibraryControllerFixture{};
    auto const matchingTrackId = fixture.addTrack("Needle");
    fixture.addTrack("Other");

    auto controller = fixture.makeController();
    controller.setFilterDraft({.text = "Needle"});
    REQUIRE(controller.applyFilter());
    CHECK(controller.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
    REQUIRE(controller.tracks().size() == 1);
    auto const activeViewId = controller.activeViewId();
    auto const workspaceBefore = fixture.runtime().workspace().snapshot();
    auto const viewBefore = fixture.runtime().views().trackListState(activeViewId);

    controller.reloadActiveList();

    CHECK(controller.activeViewId() == activeViewId);
    CHECK(fixture.runtime().workspace().snapshot() == workspaceBefore);
    CHECK(fixture.runtime().views().trackListState(activeViewId).filterExpression == viewBefore.filterExpression);
    CHECK(fixture.runtime().views().trackListState(activeViewId).presentation == viewBefore.presentation);
    CHECK(controller.filterDraft() == "Needle");
    CHECK(controller.activePresentation().isPreset(rt::BuiltinPreset::Albums));
    REQUIRE(controller.tracks().size() == 1);
    CHECK(controller.tracks()[0].id == matchingTrackId);
  }

  TEST_CASE("LibraryController - track-only reload preserves chooser highlights")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack("Initial");
    auto const otherListId = fixture.addList("Other");
    auto controller = fixture.makeController();
    controller.navigation().reveal(otherListId);
    REQUIRE(controller.presentationEntries().size() > 1);
    auto const activePreset = controller.activePresentation().presetId;
    auto const selectedPresentation = controller.selectedPresentation() == 0 ? 1 : 0;
    REQUIRE(controller.trySetSelectedPresentation(selectedPresentation));

    fixture.addTrack("Added");
    rt::test::settleRuntimeCallbacks(fixture.runtime());

    CHECK(controller.navigation().cursor() == otherListId);
    CHECK(controller.selectedPresentation() == selectedPresentation);
    CHECK(controller.currentListId() == rt::kAllTracksListId);
    CHECK(controller.activePresentation().presetId == activePreset);
    CHECK(controller.tracks().size() == 2);
  }

  TEST_CASE("LibraryController - navigation refresh localizes unnamed Lists for both consumers")
  {
    auto fixture = LibraryControllerFixture{};
    auto const unnamedId = fixture.addList("");

    auto controller = LibraryController{fixture.runtime().library(),
                                        fixture.runtime().views(),
                                        fixture.runtime().workspace(),
                                        ao::test::messageCatalog("de"),
                                        fixture.listPresentations,
                                        fixture.columnLayouts};

    auto const& entries = controller.chooserRows().entries();
    auto const chooserEntry = std::ranges::find(entries, unnamedId, &ListChooserEntry::id);
    REQUIRE(chooserEntry != entries.end());
    CHECK(chooserEntry->label == "[L] <Unbenannte Liste>");

    auto const treeRow = std::ranges::find(controller.navigation().rows(), unnamedId, &ListNavigationRow::id);
    REQUIRE(treeRow != controller.navigation().rows().end());
    CHECK(treeRow->name == "<Unbenannte Liste>");
  }

  TEST_CASE("LibraryController - chooser selection clamps and can reveal the active List")
  {
    auto fixture = LibraryControllerFixture{};
    auto const firstId = fixture.addList("First");
    auto const lastId = fixture.addList("Last");
    auto controller = fixture.makeController();

    controller.selectListRow(-10);
    CHECK(controller.selectedList() == 0);
    CHECK(controller.chooserRows().entries()[controller.selectedList()].id == rt::kAllTracksListId);
    controller.selectListRow(100);
    CHECK(controller.selectedList() == static_cast<std::int32_t>(controller.chooserRows().entries().size()) - 1);
    CHECK(controller.chooserRows().entries()[controller.selectedList()].id == lastId);

    REQUIRE(controller.openList(firstId));
    controller.selectListRow(100);
    controller.revealActiveList();
    CHECK(controller.chooserRows().entries()[controller.selectedList()].id == firstId);
  }

  TEST_CASE("LibraryController - chooser refresh retains the selected List identity when rows shift")
  {
    auto fixture = LibraryControllerFixture{};
    auto const removedId = fixture.addList("Removed before selection");
    auto const selectedId = fixture.addList("Retained selection");
    auto controller = fixture.makeController();
    auto const& entriesBefore = controller.chooserRows().entries();
    auto const selected = std::ranges::find(entriesBefore, selectedId, &ListChooserEntry::id);
    REQUIRE(selected != entriesBefore.end());
    controller.selectListRow(static_cast<std::int32_t>(selected - entriesBefore.begin()));
    REQUIRE(entriesBefore[controller.selectedList()].id == selectedId);

    REQUIRE(rt::test::runRuntimeTask(
      fixture.runtime(), fixture.runtimeOwnerPtr->libraryCommands().deleteListAsync(removedId)));
    rt::test::settleRuntimeCallbacks(fixture.runtime());

    CHECK(controller.chooserRows().entries()[controller.selectedList()].id == selectedId);
    CHECK(controller.selectedList() == 1);
  }

  TEST_CASE("LibraryController - reload falls back when the active view disappeared")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack("Needle");
    fixture.addTrack("Other");
    auto controller = fixture.makeController();
    controller.setFilterDraft({.text = "Needle"});
    REQUIRE(controller.applyFilter());
    auto const closedViewId = controller.activeViewId();
    REQUIRE(fixture.runtime().workspace().closeView(closedViewId));

    controller.reloadActiveList();

    CHECK(controller.activeViewId() != closedViewId);
    CHECK(controller.currentListId() == rt::kAllTracksListId);
    CHECK(controller.filterDraft().empty());
    REQUIRE(controller.tracks().size() == 2);
    CHECK(fixture.runtime().workspace().snapshot().activeViewId == controller.activeViewId());
  }

  TEST_CASE("LibraryController - list deletion recovers without observer-order assumptions")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack("Needle");
    auto const temporaryListId = fixture.addList("Temporary");
    auto catalog = uimodel::TrackPresentationCatalog{fixture.runtime().workspace(), ao::test::englishMessageCatalog()};
    auto presentations = uimodel::ListPresentations{catalog, fixture.runtime().library().changes()};
    presentations.setPresentationIdForList(temporaryListId, rt::BuiltinPreset::Albums);
    fixture.columnLayouts.updateLayout(
      temporaryListId, {uimodel::TrackColumnState{.field = rt::TrackField::Duration, .width = 17, .weight = -1.0}});
    auto controller = LibraryController{fixture.runtime().library(),
                                        fixture.runtime().views(),
                                        fixture.runtime().workspace(),
                                        ao::test::englishMessageCatalog(),
                                        presentations,
                                        fixture.columnLayouts};
    auto const allTracksViewId = controller.activeViewId();
    controller.navigation().reveal(temporaryListId);
    REQUIRE(controller.openList(controller.navigation().cursor()));
    REQUIRE(controller.currentListId() == temporaryListId);
    REQUIRE(fixture.columnLayouts.snapshot().contains(temporaryListId));

    REQUIRE(rt::test::runRuntimeTask(
      fixture.runtime(), fixture.runtimeOwnerPtr->libraryCommands().deleteListAsync(temporaryListId)));
    rt::test::settleRuntimeCallbacks(fixture.runtime());

    CHECK(controller.activeViewId() == allTracksViewId);
    CHECK(controller.currentListId() == rt::kAllTracksListId);
    CHECK(fixture.runtime().workspace().snapshot().activeViewId == allTracksViewId);
    CHECK_FALSE(presentations.snapshot().contains(temporaryListId));
    CHECK_FALSE(fixture.columnLayouts.snapshot().contains(temporaryListId));
    REQUIRE(controller.tracks().size() == 1);
    CHECK(controller.tracks()[0].title == "Needle");
  }

  TEST_CASE("LibraryController - empty track views clear the published selection")
  {
    auto fixture = LibraryControllerFixture{};
    auto const trackId = fixture.addTrack("Needle");

    auto controller = fixture.makeController();
    auto const activeViewId = controller.activeViewId();
    auto const selectionBefore = fixture.runtime().views().trackListState(activeViewId).selection;
    REQUIRE(selectionBefore.size() == 1);
    CHECK(selectionBefore.front() == trackId);
    controller.setFilterDraft({.text = "not-present"});

    REQUIRE(controller.applyFilter());
    CHECK(controller.tracks().empty());
    CHECK(fixture.runtime().views().trackListState(activeViewId).selection.empty());
    CHECK(fixture.runtime().workspace().snapshot().activeViewId == activeViewId);
    CHECK(controller.selectedTrackRow() == nullptr);
  }

  TEST_CASE("LibraryController - missing List fails before changing active view or selection")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack("Retained");
    auto controller = fixture.makeController();
    controller.toggleVisualSelection();
    auto const before = fixture.runtime().workspace().snapshot();
    auto const selected = controller.selectedTrackIds();
    auto const res = controller.openList(ListId{987654});
    REQUIRE_FALSE(res);
    CHECK(fixture.runtime().workspace().snapshot() == before);
    CHECK(controller.activeViewId() == before.activeViewId);
    CHECK(controller.selectedTrackIds() == selected);
    CHECK(controller.isVisualSelectionActive());
  }

  TEST_CASE("LibraryController - installing a view reads row data only for rows that are shown")
  {
    constexpr std::size_t kTrackCount = 24;
    auto fixture = LibraryControllerFixture{};

    for (std::size_t index = 0; index < kTrackCount; ++index)
    {
      fixture.addTrack({.title = std::format("Track {:02d}", index), .album = std::format("Album {}", index % 3)});
    }

    auto controller = fixture.makeController();
    auto const& rows = controller.tracks();
    REQUIRE(rows.size() == kTrackCount);
    CHECK(rows.cachedRowCount() == 0);

    rows.prepareRows(4, 10);
    CHECK(rows.cachedRowCount() == 6);
    auto const snapshot = fixture.runtime().library().snapshot();

    for (std::size_t index = 4; index < 10; ++index)
    {
      auto const optExpected = snapshot.trackRow(rows.idAt(index));
      REQUIRE(optExpected);
      CHECK(rows[index].title == optExpected->title);
      CHECK(rows[index].album == optExpected->album);
    }

    SECTION("an explicit reload reads every row again")
    {
      // A resolved file path can change on disk without a library change.
      controller.reloadActiveList();
      CHECK(controller.tracks().cachedRowCount() == 0);
    }

    SECTION("re-sorting keeps the rows already read")
    {
      REQUIRE(controller.sortByColumn("title"));
      CHECK(controller.tracks().cachedRowCount() == 6);
    }
  }

  TEST_CASE("LibraryController - a track edit reads only the edited track's row again")
  {
    auto fixture = LibraryControllerFixture{};
    auto const first = fixture.addTrack("First");
    auto const edited = fixture.addTrack("Second");
    auto const last = fixture.addTrack("Third");
    auto const controller = fixture.makeController();
    auto const& rows = controller.tracks();
    rows.prepareRows(0, rows.size());
    REQUIRE(rows.cachedRowCount() == 3);
    auto const rowOf = [&rows](TrackId const id)
    {
      auto const optIndex = rows.indexOf(id);
      REQUIRE(optIndex);
      return &rows[*optIndex];
    };
    auto const* const firstRow = rowOf(first);
    auto const* const lastRow = rowOf(last);

    rt::test::updateRuntimeTrack(
      *fixture.runtimeOwnerPtr, edited, [](library::test::TrackSpec& spec) { spec.title = "Second edited"; });

    CHECK(rows.cachedRowCount() == 2);
    CHECK(rowOf(edited)->title == "Second edited");
    CHECK(rows.cachedRowCount() == 3);
    CHECK(rowOf(first) == firstRow);
    CHECK(rowOf(last) == lastRow);
  }
} // namespace ao::tui::test
