// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/library/LibraryController.h"
#include "tui/preference/Preferences.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/TrackSection.h"
#include "tui/track/TrackTable.h"
#include "tui/track/TrackTableHitRegions.h"
#include <ao/CoreIds.h>
#include <ao/audio/Transport.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/box.hpp>

#include <cstdint>
#include <string>

namespace ao::tui::test
{
  TEST_CASE("EventController - mouse preference changes apply to the running controller")
  {
    auto fixture = EventControllerFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Third"});
    fixture.addTrack(library::test::TrackSpec{.title = "Fourth"});
    auto library = fixture.makeLibrary();
    fixture.hitRegions.trackTableBox = ftxui::Box{.x_min = 0, .x_max = 79, .y_min = 1, .y_max = 22};
    auto controller = fixture.makeEvents(library);
    auto const wheel =
      ftxui::Mouse{.button = ftxui::Mouse::WheelDown, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 5};
    fixture.preferences.wheelStep = 2;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", wheel)));
    CHECK(library.selectedTrack() == 2);
    fixture.preferences.mouseEnabled = false;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", wheel)));
    CHECK(library.selectedTrack() == 2);
    fixture.preferences.mouseEnabled = true;
    fixture.preferences.wheelStep = 1;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", wheel)));
    CHECK(library.selectedTrack() == 3);
  }

  TEST_CASE("EventController - mouse wheel scrolls the track table")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackTableBox = ftxui::Box{.x_min = 0, .x_max = 79, .y_min = 1, .y_max = 22};
    auto controller = fixture.makeEvents(library);

    REQUIRE(library.selectedTrack() == 0);

    auto const wheelDown =
      ftxui::Mouse{.button = ftxui::Mouse::WheelDown, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 5};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", wheelDown)));
    CHECK(library.selectedTrack() == 1);

    auto const wheelUp =
      ftxui::Mouse{.button = ftxui::Mouse::WheelUp, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 5};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", wheelUp)));
    CHECK(library.selectedTrack() == 0);

    auto const wheelOutside =
      ftxui::Mouse{.button = ftxui::Mouse::WheelDown, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 23};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", wheelOutside)));
    CHECK(library.selectedTrack() == 0);
  }

  TEST_CASE("EventController - mouse drag scrolls the track table scrollbar")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackTableBox = ftxui::Box{.x_min = 0, .x_max = 79, .y_min = 1, .y_max = 22};
    auto controller = fixture.makeEvents(library);

    REQUIRE(library.selectedTrack() == 0);

    auto const pressBottom =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 79, .y = 22};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", pressBottom)));
    CHECK(library.selectedTrack() == 1);

    auto const dragTop = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 79, .y = 2};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", dragTop)));
    CHECK(library.selectedTrack() == 0);

    auto const release = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 79, .y = 2};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));
    CHECK(library.selectedTrack() == 0);

    auto const dragAfterRelease =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 79, .y = 22};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", dragAfterRelease)));
    CHECK(library.selectedTrack() == 0);
  }

  TEST_CASE("EventController - scrollbar handles one-row and interrupted drags")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackTableBox = ftxui::Box{.x_min = 0, .x_max = 79, .y_min = 1, .y_max = 2};
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::End));
    REQUIRE(library.selectedTrack() == 1);

    auto const pressOnlyBodyRow =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 79, .y = 2};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", pressOnlyBodyRow)));
    CHECK(library.selectedTrack() == 0);

    auto const secondPress =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 5, .y = 2};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", secondPress)));

    auto const staleDrag = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 79, .y = 2};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", staleDrag)));
    CHECK(library.selectedTrack() == 0);
  }

  TEST_CASE("EventController - scrollbar ignores empty track tables")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    enterQuickFilter(controller, "missing");
    REQUIRE(library.tracks().empty());

    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackTableBox = ftxui::Box{.x_min = 0, .x_max = 79, .y_min = 1, .y_max = 22};
    auto controllerWithTable = fixture.makeEvents(library);

    auto const pressScrollbar =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 79, .y = 22};
    CHECK_FALSE(controllerWithTable.tryHandleEvent(ftxui::Event::Mouse("", pressScrollbar)));
  }

  TEST_CASE("EventController - section shortcuts jump between grouped sections")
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
    auto const expected = library.sections()[1];
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("}")));
    CHECK(library.selectedTrack() == static_cast<std::int32_t>(expected.rowBegin));

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("{")));
    CHECK(library.selectedTrack() == 0);
  }

  TEST_CASE("EventController - section shortcuts do not pass through overlays")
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
    auto controller = fixture.makeEvents(library);

    fixture.shell.focusNavigation();
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("}")));
    CHECK(library.selectedTrack() == 0);
  }

  TEST_CASE("EventController - mouse clicks section headers jump to grouped sections")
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
    auto const expected = library.sections()[1];
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackSectionRows = {
      TrackSectionRowHitRegion{.sectionIndex = 1, .box = ftxui::Box{.x_min = 0, .x_max = 79, .y_min = 6, .y_max = 6}},
    };
    auto controller = fixture.makeEvents(library);

    auto const clickSection =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 6};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickSection)));
    CHECK(library.selectedTrack() == static_cast<std::int32_t>(expected.rowBegin));
  }

  TEST_CASE("EventController - stale section header clicks report unavailable sections")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    REQUIRE(library.setPresentation(rt::BuiltinPreset::Songs) == "View: songs");
    REQUIRE(library.sections().empty());
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackSectionRows = {
      TrackSectionRowHitRegion{.sectionIndex = 1, .box = ftxui::Box{.x_min = 0, .x_max = 79, .y_min = 6, .y_max = 6}},
    };
    auto controller = fixture.makeEvents(library);

    auto const clickSection =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 6};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickSection)));
    CHECK(library.selectedTrack() == 0);
  }

  TEST_CASE("EventController - same-sized regrouping rejects a previously painted section header")
  {
    auto fixture = EventControllerFixture{};
    fixture.addTrack(
      library::test::TrackSpec{.title = "One", .artist = "Zulu", .album = "Alpha", .albumArtist = "Zulu"});
    fixture.addTrack(
      library::test::TrackSpec{.title = "Two", .artist = "Alpha", .album = "Zulu", .albumArtist = "Alpha"});
    auto library = fixture.makeLibrary();
    REQUIRE(library.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
    auto controller = fixture.makeEvents(library);
    auto const count = library.sections().size();
    REQUIRE(count >= 2);
    auto const previousSection = library.sections()[1];
    auto const rendered = renderElement(trackTableView(ao::test::englishMessageCatalog(),
                                                       library.tracks(),
                                                       library.sections(),
                                                       0,
                                                       kInvalidTrackId,
                                                       library.activePresentation(),
                                                       {.sectionRowHitRegions = &fixture.hitRegions.trackSectionRows}),
                                        80,
                                        24);
    auto const& box = fixture.hitRegions.trackSectionRows[1].box;
    REQUIRE_FALSE(box.IsEmpty());
    REQUIRE(library.setPresentation(rt::BuiltinPreset::Artists) == "View: artists");
    REQUIRE(library.sections().size() == count);
    auto const& currentSection = library.sections()[1];
    REQUIRE((currentSection.primaryText != previousSection.primaryText ||
             currentSection.secondaryText != previousSection.secondaryText));
    library.setSelectedTrackIndex(0);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse(
      "", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = box.x_min + 1, .y = box.y_min})));
    CHECK(library.selectedTrack() == 0);
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    CHECK(std::get<std::string>(feed.entries.back().message) == "Section is no longer available");
  }

  TEST_CASE("EventController - text input blocks workspace mouse controls")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    fixture.addTrack(library::test::TrackSpec{
      .title = "Grouped",
      .artist = "Artist",
      .album = "Grouped Album",
      .albumArtist = "Artist",
    });
    auto library = fixture.makeLibrary();
    REQUIRE(library.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
    REQUIRE(library.sections().size() >= 2);
    auto& hitRegions = fixture.hitRegions;
    hitRegions.outputDeviceButtonBox = ftxui::Box{.x_min = 4, .x_max = 9, .y_min = 0, .y_max = 0};
    hitRegions.soulButtonBox = ftxui::Box{.x_min = 0, .x_max = 2, .y_min = 0, .y_max = 0};
    hitRegions.trackTableBox = ftxui::Box{.x_min = 0, .x_max = 79, .y_min = 1, .y_max = 22};
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    hitRegions.trackSectionRows = {
      TrackSectionRowHitRegion{.sectionIndex = 1, .box = ftxui::Box{.x_min = 0, .x_max = 79, .y_min = 6, .y_max = 6}},
    };
    auto const& columnLayouts = fixture.trackColumnLayouts;
    auto const& resizePreview = fixture.trackColumnResizePreview;
    auto controller = fixture.makeEvents(library);

    REQUIRE(library.selectedTrack() == 0);
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    REQUIRE(fixture.shell.isInputActive());

    auto const clickSoul = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 1, .y = 0};
    auto const clickOutput =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 6, .y = 0};
    auto const wheelDown =
      ftxui::Mouse{.button = ftxui::Mouse::WheelDown, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 5};
    auto const pressResize =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
    auto const dragResize = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 30, .y = 2};
    auto const pressScrollbar =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 79, .y = 22};
    auto const clickSection =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 6};

    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", clickSoul)));
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", clickOutput)));
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", wheelDown)));
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", pressResize)));
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", dragResize)));
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", pressScrollbar)));
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", clickSection)));

    CHECK(fixture.shell.isInputActive());
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(library.selectedTrack() == 0);
    CHECK(columnLayouts.snapshot().empty());
    CHECK(resizePreview.layout.empty());
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Idle);
  }

  TEST_CASE("EventController - track mouse selection supports modifiers and rejects stale identities")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const first = library.tracks()[0].id;
    auto const second = library.tracks()[1].id;
    fixture.hitRegions.trackRows = {
      TrackRowHitRegion{.id = first, .rowIndex = 0, .box = {.x_min = 3, .x_max = 40, .y_min = 4, .y_max = 4}},
      TrackRowHitRegion{.id = second, .rowIndex = 1, .box = {.x_min = 3, .x_max = 40, .y_min = 5, .y_max = 5}},
    };
    auto mouse =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .control = true, .x = 10, .y = 5};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(library.selectedTrack() == 1);
    CHECK(library.markedIds().contains(second));
    mouse.control = false;
    mouse.shift = true;
    mouse.y = 4;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(library.markedIds().size() == 2);
    mouse.shift = false;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(library.markedIds().empty());
    CHECK(library.selectedTrack() == 0);
    fixture.hitRegions.trackRows[1].id = kInvalidTrackId;
    mouse.y = 5;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(library.selectedTrack() == 0);
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == kInvalidTrackId);
  }

  TEST_CASE("EventController - a double click plays the clicked track while an intervening key breaks the pair")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const target = library.tracks()[1].id;
    fixture.hitRegions.trackRows = {
      TrackRowHitRegion{.id = target, .rowIndex = 1, .box = {.x_min = 3, .x_max = 40, .y_min = 5, .y_max = 5}},
    };
    auto const click = ftxui::Event::Mouse(
      "", ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 5});
    REQUIRE(controller.tryHandleEvent(click));
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == kInvalidTrackId);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowUp));
    REQUIRE(controller.tryHandleEvent(click));
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == kInvalidTrackId);
    REQUIRE(controller.tryHandleEvent(click));
    REQUIRE(fixture.tryWaitForPlayback(target));
  }
} // namespace ao::tui::test
