// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/library/LibraryController.h"
#include "tui/list/NavigationGeometry.h"
#include "tui/list/NavigationPanel.h"
#include "tui/preference/Preferences.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/audio/Transport.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/box.hpp>

#include <cstdint>
#include <format>

namespace ao::tui::test
{
  TEST_CASE("EventController - detail shortcut toggles the persistent sidebar")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("d")));
    CHECK(fixture.shell.isDetailVisible());

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("d")));
    CHECK_FALSE(fixture.shell.isDetailVisible());
  }

  TEST_CASE("EventController - detail follows the track table while it stays open")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("d")));
    REQUIRE(fixture.shell.isDetailVisible());
    REQUIRE(library.selectedTrack() == 0);

    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    CHECK(library.selectedTrack() == 1);
    CHECK(fixture.shell.isDetailVisible());

    CHECK(controller.tryHandleEvent(ftxui::Event::Home));
    CHECK(library.selectedTrack() == 0);

    CHECK(controller.tryHandleEvent(ftxui::Event::End));
    CHECK(library.selectedTrack() == static_cast<std::int32_t>(library.tracks().size()) - 1);

    CHECK(controller.tryHandleEvent(ftxui::Event::PageUp));
    CHECK(library.selectedTrack() == 0);
    CHECK(fixture.shell.isDetailVisible());
  }

  TEST_CASE("EventController - detail leaves workspace commands to the workspace")
  {
    auto fixture = EventControllerFixture{};
    fixture.addTrack(library::test::TrackSpec{
      .title = "Grouped",
      .artist = "Artist",
      .album = "Grouped Album",
      .albumArtist = "Artist",
    });
    auto library = fixture.makeLibrary();
    REQUIRE(library.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
    REQUIRE(library.sections().size() >= 2);
    auto const secondSection = library.sections()[1];
    auto controller = fixture.makeEvents(library);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("d")));
    REQUIRE(fixture.shell.isDetailVisible());

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("}")));
    CHECK(library.selectedTrack() == static_cast<std::int32_t>(secondSection.rowBegin));
    CHECK(fixture.shell.isDetailVisible());

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("{")));
    CHECK(library.selectedTrack() == 0);

    // Text input is its own mode: it suspends the workspace without closing the
    // inspector, so Escape leaves Detail exactly as it was.
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    CHECK(fixture.shell.isInputActive());
    CHECK(fixture.shell.isDetailVisible());

    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(fixture.shell.isDetailVisible());
  }

  TEST_CASE("EventController - detail leaves transport keys reaching playback")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    REQUIRE_FALSE(library.tracks().empty());
    auto const& playback = fixture.runtime.playback();
    auto const trackId = library.tracks()[0].id;
    auto controller = fixture.makeEvents(library);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("d")));
    REQUIRE(fixture.shell.isDetailVisible());

    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.tryWaitForPlayback(trackId));
    CHECK(playback.snapshot().transport.transport == audio::Transport::Playing);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character(" ")));
    CHECK(playback.snapshot().transport.transport == audio::Transport::Paused);
    CHECK(fixture.shell.isDetailVisible());
  }

  TEST_CASE("EventController - closing detail ends a scrollbar drag it admitted")
  {
    auto fixture = EventControllerFixture{};

    for (std::int32_t index = 0; index < 20; ++index)
    {
      fixture.addTrack(library::test::TrackSpec{.title = std::format("Filler {}", index)});
    }

    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackTableBox = ftxui::Box{.x_min = 0, .x_max = 40, .y_min = 2, .y_max = 12};
    auto controller = fixture.makeEvents(library);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("d")));
    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 40, .y = 4};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    auto const draggedSelection = library.selectedTrack();

    // Hiding the sidebar changes the table geometry and retires its drag.
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("d")));
    REQUIRE_FALSE(fixture.shell.isDetailVisible());

    auto const drag = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 40, .y = 11};
    controller.tryHandleEvent(ftxui::Event::Mouse("", drag));
    CHECK(library.selectedTrack() == draggedSelection);
  }

  TEST_CASE("EventController - a modal overlay ends a column drag detail admitted")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto const& columnLayouts = fixture.trackColumnLayouts;
    auto const& resizePreview = fixture.trackColumnResizePreview;
    auto controller = fixture.makeEvents(library);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("d")));
    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    auto const drag = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 34, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", drag)));
    REQUIRE_FALSE(resizePreview.layout.empty());
    CHECK(columnLayouts.snapshot().empty());

    // Help covers the workspace, so the column resize preview rolls back.
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("?")));
    REQUIRE(fixture.shell.overlay() == Overlay::Help);
    CHECK(resizePreview.layout.empty());
    CHECK(columnLayouts.snapshot().empty());

    controller.tryHandleEvent(ftxui::Event::Mouse("", drag));
    CHECK(columnLayouts.snapshot().empty());
  }

  TEST_CASE("EventController - detail remains visible while popovers open and close")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("d")));
    REQUIRE(fixture.shell.isDetailVisible());
    CHECK(fixture.activityStatusViewModel.viewState().compact.text.empty());
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("?")));
    CHECK(fixture.shell.overlay() == Overlay::Help);
    CHECK(fixture.shell.isDetailVisible());
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(fixture.shell.isDetailVisible());
    controller.tryHandleEvent(ftxui::Event::Escape);
    CHECK(fixture.shell.isDetailVisible());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("d")));
    CHECK_FALSE(fixture.shell.isDetailVisible());
  }

  TEST_CASE("EventController - detail leaves table mouse gestures available")
  {
    auto fixture = EventControllerFixture{};

    for (std::int32_t index = 0; index < 8; ++index)
    {
      fixture.addTrack(library::test::TrackSpec{.title = std::format("Filler {}", index)});
    }

    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackTableBox = ftxui::Box{.x_min = 0, .x_max = 40, .y_min = 2, .y_max = 12};
    auto controller = fixture.makeEvents(library);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("d")));
    REQUIRE(fixture.shell.isDetailVisible());
    REQUIRE(library.selectedTrack() == 0);

    auto const wheel =
      ftxui::Mouse{.button = ftxui::Mouse::WheelDown, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 5};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", wheel)));
    CHECK(library.selectedTrack() > 0);
    CHECK(fixture.shell.isDetailVisible());
  }

  TEST_CASE("EventController - detail visibility changes do not publish activity notifications")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("d")));
    CHECK(fixture.shell.isDetailVisible());
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("d")));
    CHECK_FALSE(fixture.shell.isDetailVisible());
    CHECK(fixture.activityStatusViewModel.viewState().compact.kind == uimodel::ActivityStatusKind::Idle);
    CHECK(fixture.runtime.notifications().feed().entries.empty());
  }

  TEST_CASE("EventController - list chooser return opens the selected list")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    fixture.shell.focusNavigation();

    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(library.currentListTitle() == "All Tracks");
    auto const feed = fixture.runtime.notifications().feed();
    CHECK(feed.entries.empty());
    CHECK_FALSE(fixture.shell.isNavigationFocused());
  }

  TEST_CASE("EventController - rendered Library rows open the matching saved list")
  {
    auto fixture = EventControllerFixture{};
    auto const listId = fixture.addList("Mouse List");
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.shell.focusNavigation();
    fixture.hitRegions.navigationLayout = navigationGeometry(120, 0, true);
    auto const rendered =
      renderElement(navigationPanel(ao::test::englishMessageCatalog(),
                                    library.navigation(),
                                    library.currentListId(),
                                    {.columns = 26, .focused = true, .regions = &fixture.hitRegions.navigation}),
                    26,
                    15);
    auto const optBox = findTextCells(rendered.screen, "Mouse List");
    REQUIRE(optBox);
    auto const click = ftxui::Event::Mouse("",
                                           ftxui::Mouse{
                                             .button = ftxui::Mouse::Left,
                                             .motion = ftxui::Mouse::Pressed,
                                             .x = optBox->x_min,
                                             .y = optBox->y_min,
                                           });
    REQUIRE(controller.tryHandleEvent(click));
    CHECK(library.currentListId() == listId);
    CHECK(fixture.shell.overlay() == Overlay::None);
  }

  TEST_CASE("EventController - foreground detail content scrolls and blocks controls under its painted cells")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto controller = fixture.makeEvents(library);
    fixture.shell.toggleDetail();
    fixture.hitRegions.detailPanel.box = {.x_min = 0, .x_max = 79, .y_min = 0, .y_max = 10};
    fixture.hitRegions.detailPanel.contentBox = {.x_min = 0, .x_max = 79, .y_min = 0, .y_max = 40};
    fixture.hitRegions.detailPanel.navigationBox = {.x_min = 0, .x_max = 79, .y_min = 1, .y_max = 9};
    fixture.hitRegions.detailToggleBox = {.x_min = 78, .x_max = 78, .y_min = 0, .y_max = 0};
    fixture.hitRegions.volumeBox = {.x_min = 70, .x_max = 75, .y_min = 0, .y_max = 0};
    auto mouse = ftxui::Mouse{.button = ftxui::Mouse::WheelDown, .motion = ftxui::Mouse::Pressed, .x = 72, .y = 0};
    auto const volume = currentPlayback(fixture).transport.volume.level;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(fixture.shell.detailScroll() == fixture.preferences.wheelStep);

    for (std::int32_t index = 0; index < 30; ++index)
    {
      controller.tryHandleEvent(ftxui::Event::Mouse("", mouse));
    }

    CHECK(fixture.shell.detailScroll() == 32);
    mouse.button = ftxui::Mouse::WheelUp;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(fixture.shell.detailScroll() == 32 - fixture.preferences.wheelStep);
    CHECK(library.selectedTrack() == 0);
    CHECK(currentPlayback(fixture).transport.volume.level == volume);
    mouse.button = ftxui::Mouse::Left;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    fixture.executor->drain();
    CHECK_FALSE(currentPlayback(fixture).transport.volume.muted);
    mouse.x = 78;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK_FALSE(fixture.shell.isDetailVisible());
  }

  TEST_CASE("EventController - local list search cannot activate a hidden row")
  {
    auto fixture = EventControllerFixture{};
    auto const jazz = fixture.addList("Jazz");
    fixture.addList("Rock");
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("l")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("/")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("missing")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.shell.overlay() == Overlay::ListChooser);
    CHECK(library.currentListId() == rt::kAllTracksListId);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(fixture.shell.overlay() == Overlay::ListChooser);
    CHECK_FALSE(fixture.shell.listSearch().isActive());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("/")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("jazz")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(library.currentListId() == jazz);
    CHECK(fixture.shell.overlay() == Overlay::None);
  }

  TEST_CASE("EventController - Lists focus suspends track selection and keeps search-local bindings")
  {
    auto fixture = EventControllerFixture{};
    auto const target = fixture.addList("Target");
    auto library = fixture.makeLibrary();
    auto keymap = uimodel::KeymapModel{defaultKeymap()};
    keymap.applyOverrides({{"tui.workspace.switchFocus", {"Z"}}});
    auto const plan = KeymapPlan{keymap};
    auto controller = fixture.makeEvents(library, plan);
    fixture.hitRegions.navigationLayout = navigationGeometry(120, 0, true);
    library.toggleVisualSelection();
    library.moveTrackSelection(1);
    auto const marked = library.selectedTrackIds();
    auto const view = library.activeViewId();
    auto const selection = fixture.runtime.views().trackListState(view).selection;
    fixture.shell.focusNavigation();
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("v")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("C")));
    CHECK(library.selectedTrackIds() == marked);
    CHECK(library.isVisualSelectionActive());
    CHECK(library.activeViewId() == view);
    CHECK(fixture.runtime.views().trackListState(view).selection == selection);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("/")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("z")));
    CHECK(library.navigation().search().query() == "z");
    CHECK(fixture.shell.isNavigationFocused());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Tab));
    CHECK_FALSE(fixture.shell.isNavigationFocused());
    CHECK_FALSE(library.navigation().search().isActive());
    CHECK(library.selectedTrackIds() == marked);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("z")));
    CHECK(fixture.shell.isNavigationFocused());
    library.navigation().reveal(target);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(library.currentListId() == target);
    CHECK_FALSE(fixture.shell.isNavigationFocused());
    CHECK(fixture.shell.isNavigationPinned());
  }

  TEST_CASE("EventController - stronger surfaces suspend and restore Lists search")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.shell.focusNavigation();
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("?")));
    CHECK(fixture.shell.overlay() == Overlay::Help);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(fixture.shell.isNavigationFocused());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("/")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("All")));
    fixture.shell.beginInput(ShellInputMode::Command);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(fixture.shell.isNavigationFocused());
    CHECK(library.navigation().search().query() == "All");
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(fixture.shell.isNavigationFocused());
    CHECK_FALSE(library.navigation().search().isActive());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(fixture.shell.isNavigationFocused());
    CHECK(fixture.shell.isNavigationPinned());
  }

  TEST_CASE("EventController - chooser outside press consumes Tracks while docked press operates Tracks")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.shell.openOverlay(Overlay::ListChooser);
    fixture.hitRegions.navigationLayout = navigationGeometry(80, 0, true);
    fixture.hitRegions.overlayPanel.box = {.x_min = 0, .x_max = 25, .y_min = 2, .y_max = 20};
    fixture.hitRegions.trackTableBox = {.x_min = 0, .x_max = 79, .y_min = 2, .y_max = 20};
    fixture.hitRegions.trackRows = {
      {.id = library.tracks()[1].id, .rowIndex = 1, .box = {.x_min = 26, .x_max = 70, .y_min = 5, .y_max = 5}},
    };
    auto const click =
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 40, .y = 5});
    REQUIRE(controller.tryHandleEvent(click));
    CHECK_FALSE(fixture.shell.isNavigationFocused());
    CHECK(fixture.shell.isNavigationPinned());
    CHECK(library.selectedTrack() == 0);
    fixture.shell.focusNavigation();
    fixture.hitRegions.navigationLayout = navigationGeometry(120, 0, true);
    REQUIRE(controller.tryHandleEvent(click));
    CHECK_FALSE(fixture.shell.isNavigationFocused());
    CHECK(library.selectedTrack() == 1);
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == kInvalidTrackId);
  }

  TEST_CASE("EventController - docked List wheel never navigates or steals focus")
  {
    auto fixture = EventControllerFixture{};
    auto const target = fixture.addList("Wheel target");
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.hitRegions.navigationLayout = navigationGeometry(120, 0, true);
    auto const rendered = renderElement(navigationPanel(ao::test::englishMessageCatalog(),
                                                        library.navigation(),
                                                        library.currentListId(),
                                                        {.columns = 26, .regions = &fixture.hitRegions.navigation}),
                                        26,
                                        15);
    auto const view = library.activeViewId();
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::WheelDown, .motion = ftxui::Mouse::Pressed, .x = 5, .y = 4})));
    CHECK_FALSE(fixture.shell.isNavigationFocused());
    CHECK(library.activeViewId() == view);
    CHECK(library.navigation().cursor() == target);
    fixture.preferences.mouseEnabled = false;
    auto const cursor = library.navigation().cursor();
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::WheelUp, .motion = ftxui::Mouse::Pressed, .x = 5, .y = 4})));
    CHECK(library.navigation().cursor() == cursor);
  }

  TEST_CASE("EventController - track scrollbar and resize take focus before starting a gesture")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.hitRegions.navigationLayout = navigationGeometry(120, 0, true);
    fixture.hitRegions.trackTableBox = {.x_min = 26, .x_max = 119, .y_min = 2, .y_max = 20};
    fixture.shell.focusNavigation();
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 119, .y = 20})));
    CHECK_FALSE(fixture.shell.isNavigationFocused());
    CHECK(library.selectedTrack() == 1);
    controller.cancelTransientInteractions();
    fixture.shell.focusNavigation();
    fixture.hitRegions.trackColumnResizeHandles = {
      {.field = rt::TrackField::Title, .box = {.x_min = 26, .x_max = 56, .y_min = 2, .y_max = 2}, .columns = 30},
    };
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 56, .y = 2})));
    CHECK_FALSE(fixture.shell.isNavigationFocused());
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 61, .y = 2})));
    CHECK(fixture.trackColumnResizePreview.target.listId == library.currentListId());
    fixture.hitRegions.navigationLayout = navigationGeometry(80, 0, true);
    controller.syncWorkspaceGeometry();
    CHECK(fixture.trackColumnResizePreview.target.listId == kInvalidListId);
  }

  TEST_CASE("EventController - only explicit List visibility changes request a layout save")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.hitRegions.navigationLayout = navigationGeometry(80, 0, true);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("l")));
    CHECK(fixture.layoutCheckpointCount == 0);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(fixture.layoutCheckpointCount == 0);
    fixture.hitRegions.navigationLayout = navigationGeometry(120, 0, true);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Tab));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::TabReverse));
    CHECK(fixture.layoutCheckpointCount == 0);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("L")));
    CHECK_FALSE(fixture.shell.isNavigationPinned());
    CHECK(fixture.layoutCheckpointCount == 1);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("L")));
    CHECK(fixture.shell.isNavigationPinned());
    CHECK(fixture.layoutCheckpointCount == 2);
  }

  TEST_CASE("EventController - search paging and scrollbar use visible rows with ancestor context")
  {
    auto fixture = EventControllerFixture{};

    for (std::int32_t index = 0; index < 4; ++index)
    {
      auto const parentId = fixture.addList(std::format("Parent {}", index));
      REQUIRE(rt::test::runRuntimeTask(fixture.runtime,
                                       fixture.runtimeOwnerPtr->libraryCommands().createListAsync(
                                         rt::ListDraft{.parentId = parentId, .name = "Needle"})));
    }

    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.shell.focusNavigation();
    fixture.hitRegions.navigationLayout = navigationGeometry(120, 0, true);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("/")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("Needle")));
    auto& model = library.navigation();
    REQUIRE(model.rows().size() == 8);
    model.selectVisibleRow(3);
    fixture.hitRegions.navigation.panel.navigationBox = {.x_min = 0, .x_max = 24, .y_min = 0, .y_max = 1};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::PageDown));
    CHECK(model.selectedIndex() == 5);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::PageUp));
    CHECK(model.selectedIndex() == 3);
    fixture.hitRegions.navigation.revision = model.revision();
    fixture.hitRegions.navigation.panel.box = {.x_min = 0, .x_max = 25, .y_min = 0, .y_max = 8};
    fixture.hitRegions.navigation.panel.navigationBox = {.x_min = 0, .x_max = 24, .y_min = 0, .y_max = 7};
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 24, .y = 5})));
    CHECK(model.selectedIndex() == 5);
    CHECK(library.currentListId() == rt::kAllTracksListId);
  }
} // namespace ao::tui::test
