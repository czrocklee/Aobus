// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "audio/testing/AudioFixtureSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/library/LibraryController.h"
#include "tui/list/ListNavigationModel.h"
#include "tui/test/support/LibraryControllerTestSupport.h"
#include "tui/track/TrackPresentationNavigation.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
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

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_set>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("LibraryController - sorting displayed track numbers keeps discs, grouping, filter and marked tracks")
  {
    auto fixture = LibraryControllerFixture{};
    auto const secondDisc = fixture.addTrack({.title = "Keep A", .discNumber = 2, .trackNumber = 1});
    auto const thirdTrack = fixture.addTrack({.title = "Keep B", .discNumber = 1, .trackNumber = 3});
    auto const secondTrack = fixture.addTrack({.title = "Keep C", .discNumber = 1, .trackNumber = 2});
    fixture.addTrack("Omit");
    fixture.listPresentations.setPresentationIdForList(rt::kAllTracksListId, rt::BuiltinPreset::Albums);
    auto controller = fixture.makeController();
    auto const viewId = controller.activeViewId();
    auto const& views = fixture.runtime().views();
    controller.setFilterDraft({.text = "Keep"});
    REQUIRE(controller.applyFilter());
    auto const before = views.trackListState(viewId);
    REQUIRE(controller.tracks().size() == 3);
    controller.toggleVisualSelection();
    controller.moveTrackSelection(1);
    REQUIRE(controller.selectedTrackRow() != nullptr);
    REQUIRE(controller.selectedTrackRow()->id == thirdTrack);

    REQUIRE(controller.sortByColumn("display-track-number"));
    CHECK(controller.tracks()[0].id == secondTrack);
    CHECK(controller.tracks()[1].id == thirdTrack);
    CHECK(controller.tracks()[2].id == secondDisc);
    REQUIRE(controller.sortByColumn("display-track-number"));
    auto const after = views.trackListState(viewId);
    CHECK(after.presentation.isPreset(rt::BuiltinPreset::Albums));
    CHECK(after.presentation.optColumnSort ==
          rt::TrackColumnSort{.column = rt::TrackField::DisplayTrackNumber, .ascending = false});
    CHECK(controller.tracks()[0].id == secondDisc);
    CHECK(controller.tracks()[1].id == thirdTrack);
    CHECK(controller.tracks()[2].id == secondTrack);
    CHECK(after.presentation.groupBy == before.presentation.groupBy);
    CHECK(after.presentation.visibleFields == before.presentation.visibleFields);
    CHECK(after.filterExpression == before.filterExpression);
    CHECK(controller.filterDraft() == "Keep");
    REQUIRE(controller.selectedTrackRow() != nullptr);
    CHECK(controller.selectedTrackRow()->id == thirdTrack);
    CHECK(controller.markedIds() == std::unordered_set<TrackId>{secondTrack, thirdTrack});
    CHECK_FALSE(controller.isVisualSelectionActive());
    CHECK(fixture.listPresentations.presentationIdForList(rt::kAllTracksListId) ==
          rt::TrackPresetId{rt::BuiltinPreset::Albums});
  }

  TEST_CASE("LibraryController - changing sort columns replaces the override and reselecting Songs clears it")
  {
    auto fixture = LibraryControllerFixture{};
    auto const alpha = fixture.addTrack({.title = "Alpha", .artist = "Middle"});
    auto const bravo = fixture.addTrack({
      .title = "Bravo",
      .artist = "Middle",
      .uri = audio::test::requireAudioFixture("vbr_no_seek_table.mp3").string(),
    });
    auto const charlie = fixture.addTrack({.title = "Charlie", .artist = "Early"});
    fixture.listPresentations.setPresentationIdForList(rt::kAllTracksListId, rt::BuiltinPreset::Songs);
    auto controller = fixture.makeController();
    auto const viewId = controller.activeViewId();
    auto const preset = controller.activePresentation();
    auto const selectedPreset = controller.selectedPresentation();
    REQUIRE(preset.isPreset(rt::BuiltinPreset::Songs));
    REQUIRE_FALSE(preset.optColumnSort);
    auto const trackIds = [&controller]
    { return std::vector<TrackId>{controller.tracks().ids().begin(), controller.tracks().ids().end()}; };
    REQUIRE(trackIds() == std::vector{alpha, bravo, charlie});

    REQUIRE(controller.sortByColumn("duration"));
    CHECK(trackIds() == std::vector{alpha, charlie, bravo});
    REQUIRE(controller.sortByColumn("duration"));
    CHECK(trackIds() == std::vector{bravo, alpha, charlie});
    REQUIRE(controller.sortByColumn("artist"));
    // The tied artists follow preset title order, not the previous duration order.
    CHECK(trackIds() == std::vector{charlie, alpha, bravo});
    CHECK(controller.activePresentation().optColumnSort == rt::TrackColumnSort{.column = rt::TrackField::Artist});
    CHECK(controller.activePresentation().sortBy == preset.sortBy);
    CHECK(controller.activePresentation().isPreset(rt::BuiltinPreset::Songs));
    CHECK(controller.selectedPresentation() == selectedPreset);

    REQUIRE(controller.selectSelectedPresentation());
    CHECK(controller.activeViewId() == viewId);
    CHECK(controller.activePresentation() == preset);
    CHECK(trackIds() == std::vector{alpha, bravo, charlie});
  }

  TEST_CASE("LibraryController - equivalent column sort preserves an active visual range")
  {
    auto fixture = LibraryControllerFixture{};
    auto const first = fixture.addTrack("Alpha");
    auto const second = fixture.addTrack("Bravo");
    auto const third = fixture.addTrack("Charlie");
    fixture.listPresentations.setPresentationIdForList(rt::kAllTracksListId, rt::BuiltinPreset::Songs);
    auto controller = fixture.makeController();
    REQUIRE(controller.tracks().size() == 3);
    REQUIRE_FALSE(controller.activePresentation().optColumnSort);
    REQUIRE(controller.tracks()[0].id == first);
    REQUIRE(controller.tracks()[1].id == second);
    REQUIRE(controller.tracks()[2].id == third);
    controller.toggleFocusedMark();
    controller.setSelectedTrackIndex(1);
    controller.toggleVisualSelection();
    controller.moveTrackSelection(1);
    REQUIRE(controller.markedIds() == std::unordered_set<TrackId>{first, second, third});
    auto const revision = controller.trackRowsRevision();

    REQUIRE(controller.sortByColumn("title"));

    CHECK(controller.activePresentation().optColumnSort == rt::TrackColumnSort{.column = rt::TrackField::Title});
    CHECK(controller.isVisualSelectionActive());
    REQUIRE(controller.selectedTrackRow() != nullptr);
    CHECK(controller.selectedTrackRow()->id == third);
    CHECK(controller.markedIds() == std::unordered_set<TrackId>{first, second, third});
    CHECK(controller.trackRowsRevision() == revision);
    controller.cancelVisualSelection();
    CHECK_FALSE(controller.isVisualSelectionActive());
    CHECK(controller.markedIds() == std::unordered_set<TrackId>{first});
  }

  TEST_CASE("LibraryController - Back and Forward preserve a column sort without a separate history stop")
  {
    auto fixture = LibraryControllerFixture{};
    auto const listId = fixture.addList("Saved");
    auto controller = fixture.makeController();
    auto const allTracksViewId = controller.activeViewId();
    REQUIRE(controller.openList(listId));
    auto const savedViewId = controller.activeViewId();
    auto const savedPresentation = controller.activePresentation();
    REQUIRE(controller.navigateHistory(false));
    REQUIRE(controller.activeViewId() == allTracksViewId);

    REQUIRE(controller.sortByColumn("title"));
    auto const sorted = controller.activePresentation();
    REQUIRE(sorted.optColumnSort == rt::TrackColumnSort{.column = rt::TrackField::Title});
    CHECK_FALSE(controller.canNavigateBack());
    REQUIRE(controller.canNavigateForward());
    REQUIRE(controller.navigateHistory(true));
    CHECK(controller.activeViewId() == savedViewId);
    CHECK(controller.activePresentation() == savedPresentation);
    REQUIRE(controller.navigateHistory(false));
    CHECK(controller.activeViewId() == allTracksViewId);
    CHECK(controller.activePresentation() == sorted);
    CHECK_FALSE(controller.canNavigateBack());
  }

  TEST_CASE("LibraryController - fallback navigation uses the shared presentation recommendation")
  {
    auto const fixture = LibraryControllerFixture{};
    auto catalog = uimodel::TrackPresentationCatalog{fixture.runtime().workspace(), ao::test::englishMessageCatalog()};
    auto presentations = uimodel::ListPresentations{catalog, fixture.runtime().library().changes()};

    auto const controller = LibraryController{fixture.runtime().library(),
                                              fixture.runtime().views(),
                                              fixture.runtime().workspace(),
                                              ao::test::englishMessageCatalog(),
                                              presentations,
                                              fixture.columnLayouts};

    CHECK(controller.activePresentation().isPreset(rt::BuiltinPreset::Albums));
    CHECK(presentations.snapshot().empty());
  }

  TEST_CASE("LibraryController - new list navigation uses the persisted presentation preference")
  {
    auto const fixture = LibraryControllerFixture{};
    auto const listId = fixture.addList("Albums");
    auto catalog = uimodel::TrackPresentationCatalog{fixture.runtime().workspace(), ao::test::englishMessageCatalog()};
    auto presentations = uimodel::ListPresentations{catalog, fixture.runtime().library().changes()};
    presentations.setPresentationIdForList(rt::kAllTracksListId, rt::BuiltinPreset::Artists);
    presentations.setPresentationIdForList(listId, rt::BuiltinPreset::Albums);

    auto controller = LibraryController{fixture.runtime().library(),
                                        fixture.runtime().views(),
                                        fixture.runtime().workspace(),
                                        ao::test::englishMessageCatalog(),
                                        presentations,
                                        fixture.columnLayouts};

    CHECK(controller.activePresentation().isPreset(rt::BuiltinPreset::Artists));
    controller.navigation().reveal(listId);
    REQUIRE(controller.openList(controller.navigation().cursor()));
    CHECK(controller.currentListId() == listId);
    CHECK(controller.activePresentation().isPreset(rt::BuiltinPreset::Albums));
  }

  TEST_CASE("LibraryController - successful presentation selection records the list preference")
  {
    auto const fixture = LibraryControllerFixture{};
    auto catalog = uimodel::TrackPresentationCatalog{fixture.runtime().workspace(), ao::test::englishMessageCatalog()};
    auto presentations = uimodel::ListPresentations{catalog, fixture.runtime().library().changes()};
    auto controller = LibraryController{fixture.runtime().library(),
                                        fixture.runtime().views(),
                                        fixture.runtime().workspace(),
                                        ao::test::englishMessageCatalog(),
                                        presentations,
                                        fixture.columnLayouts};

    CHECK(controller.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");

    REQUIRE(presentations.snapshot().contains(rt::kAllTracksListId));
    CHECK(presentations.snapshot().at(rt::kAllTracksListId) == rt::TrackPresetId{rt::BuiltinPreset::Albums});
  }

  TEST_CASE("LibraryController - Auto unpins a filtered playlist without changing membership or manual order")
  {
    auto fixture = LibraryControllerFixture{};
    auto const first = fixture.addTrack({.title = "Keep A", .tags = {"session"}});
    auto const second = fixture.addTrack({.title = "Keep B", .tags = {"session"}});
    auto const hidden = fixture.addTrack({.title = "Omit", .tags = {"session"}});
    fixture.addTrack("Keep C");
    auto& runtime = fixture.runtime();
    auto& commands = fixture.runtimeOwnerPtr->libraryCommands();
    auto const listId = ao::test::requireValue(rt::test::runRuntimeTask(
      runtime, commands.createListAsync(rt::ListDraft{.name = "Session", .expression = "#session"})));
    fixture.listPresentations.setPresentationIdForList(rt::kAllTracksListId, rt::BuiltinPreset::Songs);
    fixture.listPresentations.setPresentationIdForList(listId, rt::BuiltinPreset::ListOrder);
    auto controller = fixture.makeController();
    REQUIRE(controller.openList(listId));
    auto const viewId = controller.activeViewId();
    auto const members = ao::test::requireValue(runtime.views().listSourceTrackIds(viewId));
    auto const binding = ao::test::requireValue(runtime.library().bindListOrder(listId, members));
    REQUIRE(rt::test::runRuntimeTask(runtime, commands.moveListOrderAsync(binding, {second}, first)));
    rt::test::settleRuntimeCallbacks(runtime);
    auto const ranked = std::vector{second, first, hidden};
    REQUIRE(runtime.library().snapshot().listOrderTrackIds(listId) == ranked);
    controller.setFilterDraft({.text = "Keep"});
    REQUIRE(controller.applyFilter());
    auto const filter = runtime.views().trackListState(viewId).filterExpression;
    REQUIRE(controller.tracks().size() == 2);
    REQUIRE(controller.focusedTrackId() == second);
    controller.toggleFocusedMark();
    controller.moveTrackSelection(1);
    REQUIRE(controller.focusedTrackId() == first);
    auto changes = std::vector<rt::TrackPresetId>{};
    auto const sub = fixture.listPresentations.signalChanged().connect(
      [&](ListId /*listId*/) { changes.push_back(controller.activePresentation().presetId); });

    REQUIRE(controller.setPresentationKey("auto") == "View: Auto");

    CHECK(controller.activeViewId() == viewId);
    CHECK(controller.currentListId() == listId);
    CHECK(controller.activePresentation().isPreset(rt::BuiltinPreset::Tagging));
    CHECK(changes == std::vector<rt::TrackPresetId>{rt::BuiltinPreset::Tagging});
    CHECK_FALSE(fixture.listPresentations.presentationIdForList(listId));
    CHECK(fixture.listPresentations.presentationIdForList(rt::kAllTracksListId) ==
          rt::TrackPresetId{rt::BuiltinPreset::Songs});
    CHECK(runtime.views().trackListState(viewId).filterExpression == filter);
    CHECK(controller.filterDraft() == "Keep");
    REQUIRE(controller.tracks().size() == 2);
    CHECK(controller.selectedTrack() == 0);
    CHECK(controller.focusedTrackId() == first);
    CHECK(controller.markedIds() == std::unordered_set{second});
    CHECK(runtime.views().trackListState(viewId).selection == std::vector{second});
    CHECK(ao::test::requireValue(runtime.views().listSourceTrackIds(viewId)) == ranked);
    CHECK(runtime.library().snapshot().listOrderTrackIds(listId) == ranked);
  }

  TEST_CASE("LibraryController - failed presentation selection does not change the list preference")
  {
    auto const fixture = LibraryControllerFixture{};
    auto catalog = uimodel::TrackPresentationCatalog{fixture.runtime().workspace(), ao::test::englishMessageCatalog()};
    auto presentations = uimodel::ListPresentations{catalog, fixture.runtime().library().changes()};
    presentations.setPresentationIdForList(rt::kAllTracksListId, rt::BuiltinPreset::Albums);
    auto controller = LibraryController{fixture.runtime().library(),
                                        fixture.runtime().views(),
                                        fixture.runtime().workspace(),
                                        ao::test::englishMessageCatalog(),
                                        presentations,
                                        fixture.columnLayouts};
    auto const activeBefore = controller.activePresentation().presetId;

    auto const missingRes = controller.setPresentation(rt::CustomPresetId{77});
    REQUIRE_FALSE(missingRes);
    CHECK(missingRes.error().message == "Unknown view 000000000000004d");

    CHECK(controller.activePresentation().presetId == activeBefore);
    CHECK(presentations.snapshot().at(rt::kAllTracksListId) == rt::TrackPresetId{rt::BuiltinPreset::Albums});
  }

  TEST_CASE("LibraryController - a stale presentation choice cannot change either view or pin")
  {
    auto fixture = LibraryControllerFixture{};
    auto const listId = fixture.addList("Saved");
    fixture.listPresentations.setPresentationIdForList(rt::kAllTracksListId, rt::BuiltinPreset::Artists);
    fixture.listPresentations.setPresentationIdForList(listId, rt::BuiltinPreset::Songs);
    auto controller = fixture.makeController();
    auto const textCatalog = ao::test::messageCatalog("zh-Hans");
    controller.setTextCatalog(textCatalog);
    auto& workspace = fixture.runtime().workspace();
    auto const& views = fixture.runtime().views();
    auto const allTracksViewId = controller.activeViewId();
    REQUIRE(controller.openList(listId));
    auto const savedViewId = controller.activeViewId();

    // Another workspace owner replayed All Tracks without reattaching the TUI.
    REQUIRE(workspace.goBack());
    auto const workspaceBefore = workspace.snapshot();
    REQUIRE(workspaceBefore.activeViewId == allTracksViewId);
    REQUIRE(controller.activeViewId() == savedViewId);
    REQUIRE(controller.currentListId() == listId);
    REQUIRE(workspace.canGoForward());
    auto const allTracksBefore = views.trackListState(allTracksViewId).presentation;
    auto const savedBefore = views.trackListState(savedViewId).presentation;
    auto const pinsBefore = fixture.listPresentations.snapshot();

    auto const staleRes = controller.setPresentation(rt::BuiltinPreset::ListOrder);
    REQUIRE_FALSE(staleRes);
    CHECK(staleRes.error().severity == rt::NotificationSeverity::Warning);
    CHECK(staleRes.error().message ==
          i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryPresentationViewChanged));
    auto const staleAutoRes = controller.setPresentationKey("auto");
    REQUIRE_FALSE(staleAutoRes);
    CHECK(staleAutoRes.error().message == staleRes.error().message);

    CHECK(controller.activeViewId() == savedViewId);
    CHECK(controller.currentListId() == listId);
    CHECK(views.trackListState(allTracksViewId).presentation == allTracksBefore);
    CHECK(views.trackListState(savedViewId).presentation == savedBefore);
    CHECK(fixture.listPresentations.snapshot() == pinsBefore);
    CHECK(workspace.snapshot() == workspaceBefore);
    REQUIRE(workspace.goForward());
    CHECK(workspace.snapshot().activeViewId == savedViewId);
    CHECK(views.trackListState(savedViewId).presentation == savedBefore);
    REQUIRE(workspace.goBack());

    auto const reopenedRes = controller.openList(listId);
    REQUIRE(reopenedRes);
    REQUIRE(*reopenedRes);
    CHECK(workspace.snapshot().activeViewId == savedViewId);
    REQUIRE(controller.setPresentation(rt::BuiltinPreset::ListOrder));
    CHECK(views.trackListState(savedViewId).presentation.isPreset(rt::BuiltinPreset::ListOrder));
    CHECK(fixture.listPresentations.presentationIdForList(listId) == rt::TrackPresetId{rt::BuiltinPreset::ListOrder});
    CHECK(views.trackListState(allTracksViewId).presentation == allTracksBefore);
    CHECK(fixture.listPresentations.presentationIdForList(rt::kAllTracksListId) ==
          rt::TrackPresetId{rt::BuiltinPreset::Artists});
  }

  TEST_CASE("LibraryController - persisted preference does not replace an exact restored active view")
  {
    auto const fixture = LibraryControllerFixture{};
    auto const& albums = rt::builtinTrackPresentationPreset(rt::BuiltinPreset::Albums);
    auto const activeViewId = ao::test::requireValue(fixture.runtime().workspace().navigate({
      .target = rt::GlobalViewKind::AllTracks,
      .optPresentation =
        rt::NavigationPresentation{
          .mode = rt::NavigationPresentationMode::Override,
          .spec = albums.spec,
        },
    }));
    auto const workspaceBefore = fixture.runtime().workspace().snapshot();
    auto catalog = uimodel::TrackPresentationCatalog{fixture.runtime().workspace(), ao::test::englishMessageCatalog()};
    auto presentations = uimodel::ListPresentations{catalog, fixture.runtime().library().changes()};
    presentations.setPresentationIdForList(rt::kAllTracksListId, rt::BuiltinPreset::Artists);

    auto const controller = LibraryController{fixture.runtime().library(),
                                              fixture.runtime().views(),
                                              fixture.runtime().workspace(),
                                              ao::test::englishMessageCatalog(),
                                              presentations,
                                              fixture.columnLayouts};

    CHECK(controller.activeViewId() == activeViewId);
    CHECK(controller.activePresentation().isPreset(rt::BuiltinPreset::Albums));
    CHECK(fixture.runtime().workspace().snapshot() == workspaceBefore);
  }

  TEST_CASE("LibraryController - setPresentation applies active workspace presentation")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack("First");

    auto controller = fixture.makeController();

    CHECK(controller.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
    CHECK(fixture.runtime()
            .views()
            .trackListState(controller.activeViewId())
            .presentation.isPreset(rt::BuiltinPreset::Albums));
    auto const missingRes = controller.setPresentationKey("missing-preset");
    REQUIRE_FALSE(missingRes);
    CHECK(missingRes.error().message == "Unknown view missing-preset");
    CHECK(fixture.runtime()
            .views()
            .trackListState(controller.activeViewId())
            .presentation.isPreset(rt::BuiltinPreset::Albums));
  }

  TEST_CASE("LibraryController - construction reads custom presets already restored in workspace")
  {
    auto const tempDir = ao::test::TempDir{};
    auto customSpec = rt::defaultTrackPresentationSpec();
    customSpec.presetId = rt::CustomPresetId{0xb};

    {
      auto runtimeOwnerPtr = rt::test::makeStateOnlyRuntime(tempDir);
      auto& runtime = runtimeOwnerPtr->runtime();
      REQUIRE(runtime.workspace().addCustomPreset(rt::CustomTrackPresentationPreset{
        .label = "Restored Custom",
        .optBasePresetId = rt::BuiltinPreset::Songs,
        .spec = customSpec,
      }));
      runtime.workspace().saveSession(runtime.workspaceConfigStore());
    }

    auto runtimeOwnerPtr = rt::test::makeStateOnlyRuntime(tempDir);
    auto& runtime = runtimeOwnerPtr->runtime();
    REQUIRE(runtime.workspace().restoreSession(runtime.workspaceConfigStore()));
    rt::test::settleRuntimeCallbacks(runtime);

    auto presentationCatalog =
      uimodel::TrackPresentationCatalog{runtime.workspace(), ao::test::englishMessageCatalog()};
    auto listPresentations = uimodel::ListPresentations{presentationCatalog, runtime.library().changes()};
    auto const columnLayouts = uimodel::TrackColumnLayouts{runtime.library().changes()};
    auto const controller = LibraryController{runtime.library(),
                                              runtime.views(),
                                              runtime.workspace(),
                                              ao::test::englishMessageCatalog(),
                                              listPresentations,
                                              columnLayouts};

    auto const entryIt = std::ranges::find(
      controller.presentationEntries(), rt::TrackPresetId{rt::CustomPresetId{0xb}}, &TrackPresentationNavEntry::id);
    REQUIRE(entryIt != controller.presentationEntries().end());
    CHECK(entryIt->label == "Restored Custom");
  }

  TEST_CASE("LibraryController - presentation list follows custom preset changes")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack("First");

    auto controller = fixture.makeController();
    auto const customId = rt::CustomPresetId{0x8000'0000'0000'000c};
    auto customSpec = rt::defaultTrackPresentationSpec();
    customSpec.presetId = customId;
    auto const beforePreset = controller.activePresentation().presetId;
    auto const initialCount = controller.presentationEntries().size();
    REQUIRE(fixture.runtime().workspace().addCustomPreset(rt::CustomTrackPresentationPreset{
      .label = "Custom Songs",
      .optBasePresetId = rt::BuiltinPreset::Songs,
      .spec = customSpec,
    }));
    rt::test::settleRuntimeCallbacks(fixture.runtime());

    REQUIRE(controller.presentationEntries().size() == initialCount + 1);
    CHECK(controller.presentationEntries().back().id == rt::TrackPresetId{customId});
    REQUIRE(controller.selectedPresentation() >= 0);
    CHECK(controller.presentationEntries()[static_cast<std::size_t>(controller.selectedPresentation())].id ==
          beforePreset);

    CHECK_FALSE(controller.trySetSelectedPresentation(-1));
    CHECK_FALSE(
      controller.trySetSelectedPresentation(static_cast<std::int32_t>(controller.presentationEntries().size())));
    REQUIRE(
      controller.trySetSelectedPresentation(static_cast<std::int32_t>(controller.presentationEntries().size()) - 1));

    CHECK(controller.selectSelectedPresentation() == "View: 800000000000000c");
    CHECK(fixture.runtime().views().trackListState(controller.activeViewId()).presentation.isPreset(customId));
    CHECK(fixture.listPresentations.presentationIdForList(rt::kAllTracksListId) == rt::TrackPresetId{customId});
    CHECK(controller.selectedPresentation() == static_cast<std::int32_t>(controller.presentationEntries().size()) - 1);
  }

  TEST_CASE("LibraryController - setPresentation preserves selected track identity")
  {
    auto fixture = LibraryControllerFixture{};
    auto const olderId = fixture.addTrack(library::test::TrackSpec{
      .title = "Older",
      .artist = "Same Artist",
      .album = "Z Album",
      .uri = "older.flac",
      .year = 2000,
    });
    fixture.addTrack(library::test::TrackSpec{
      .title = "Newer",
      .artist = "Same Artist",
      .album = "A Album",
      .uri = "newer.flac",
      .year = 2025,
    });

    auto controller = fixture.makeController();
    REQUIRE(controller.tracks().size() == 2);
    REQUIRE(controller.tracks()[1].id == olderId);

    controller.moveTrackSelection(1);
    REQUIRE(controller.selectedTrackRow() != nullptr);
    REQUIRE(controller.selectedTrackRow()->id == olderId);

    CHECK(controller.setPresentation(rt::BuiltinPreset::Artists) == "View: artists");
    REQUIRE(controller.selectedTrackRow() != nullptr);
    CHECK(controller.selectedTrackRow()->id == olderId);
    CHECK(controller.selectedTrack() == 0);
  }

  TEST_CASE("LibraryController - album presentation exposes projection sections")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack(library::test::TrackSpec{
      .title = "A One",
      .artist = "Artist",
      .album = "Album A",
      .albumArtist = "Artist",
      .year = 2020,
    });
    fixture.addTrack(library::test::TrackSpec{
      .title = "A Two",
      .artist = "Artist",
      .album = "Album A",
      .albumArtist = "Artist",
      .year = 2020,
    });
    fixture.addTrack(library::test::TrackSpec{
      .title = "B One",
      .artist = "Artist",
      .album = "Album B",
      .albumArtist = "Artist",
      .year = 2021,
    });

    auto controller = fixture.makeController();

    CHECK(controller.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
    REQUIRE(controller.sections().size() == 2);
    CHECK(controller.sections()[0].primaryText == "Album A");
    CHECK(controller.sections()[0].secondaryText == "Artist");
    CHECK(controller.sections()[0].tertiaryText == "2020");
    CHECK(controller.sections()[0].rowBegin == 0);
    CHECK(controller.sections()[0].rowCount == 2);
    CHECK(controller.sections()[1].primaryText == "Album B");
    CHECK(controller.sections()[1].rowBegin == 2);
    CHECK(controller.sections()[1].rowCount == 1);
  }
} // namespace ao::tui::test
