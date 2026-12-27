// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "tui/common/AnchoredOverlay.h"
#include "tui/common/MouseBindings.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/library/LibraryController.h"
#include "tui/playback/PlaybackPanel.h"
#include "tui/playback/QualityPanel.h"
#include "tui/preference/Preferences.h"
#include "tui/preference/SettingsEditor.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/status/StatusBar.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/TrackTableHitRegions.h"
#include "tui/track/edit/TrackEditController.h"
#include <ao/CoreIds.h>
#include <ao/audio/Quality.h>
#include <ao/audio/QualityAnalyzer.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/screen.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("EventController - overlay shortcuts update visible shell state")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("l")));
    CHECK(fixture.shell.overlay() == Overlay::ListChooser);

    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(fixture.shell.overlay() == Overlay::None);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("?")));
    CHECK(fixture.shell.overlay() == Overlay::Help);

    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(fixture.shell.overlay() == Overlay::None);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("a")));
    CHECK(fixture.shell.overlay() == Overlay::QualityPanel);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("a")));
    CHECK(fixture.shell.overlay() == Overlay::None);
  }

  TEST_CASE("EventController - scrolling an open quality panel follows its resized layout")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const& catalog = library.textCatalog();
    auto const& keymap = defaultKeymapPlan();
    auto const state = rt::PlaybackTransportSnapshot{
      .quality =
        {
          .overall = audio::Quality::LinearIntervention,
          .assessments =
            {
              {
                .findings =
                  {
                    {
                      .kind = audio::QualityFindingKind::MixedSources,
                      .quality = audio::Quality::LinearIntervention,
                      .sharedApps = {"Studio Monitor Recorder"},
                    },
                  },
              },
            },
        },
    };
    auto& regions = fixture.hitRegions;
    auto const renderFrame = [&](std::int32_t const columns)
    {
      constexpr std::int32_t kRows = 8;
      auto barPtr = playbackBar(
        catalog, {.playbackState = &state, .soulButtonBox = &regions.soulButtonBox, .terminalColumns = columns});
      auto panel = qualityPanel(catalog, state, keymap, columns);
      auto overlayPtr = followingAnchoredOverlay(
        mousePanel(std::move(panel.elementPtr), regions.overlayPanel, fixture.shell.overlayScroll()),
        regions.soulButtonBox,
        AnchoredOverlayPlacement::Below,
        {.columns = panel.columns},
        {.columns = columns, .rows = kRows},
        {.overlayLayerTopRows = playbackBarRows(kRows)});
      return renderElement(ftxui::vbox({std::move(barPtr), std::move(overlayPtr) | ftxui::flex}), columns, kRows);
    };

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("a")));
    constexpr std::int32_t kNarrowColumns = 33;
    std::int32_t previousEnd = 0;

    for (std::int32_t const columns : {80, kNarrowColumns, 80})
    {
      CAPTURE(columns);
      REQUIRE(fixture.shell.overlay() == Overlay::QualityPanel);
      auto const frame = renderFrame(columns);
      CHECK(fixture.shell.overlayScroll() == previousEnd);
      auto const box = regions.overlayPanel.box;
      REQUIRE_FALSE(box.IsEmpty());
      // Measure the whole decorated panel at the width left by the halo, independently of the scroll frame.
      auto const width = box.x_max - box.x_min + 1;
      auto const full = renderElementFit(qualityPanel(catalog, state, keymap, width).elementPtr, width);
      INFO(full.text);
      auto const lastRow = full.screen.dimy() - 1;
      REQUIRE(lastRow > box.y_max - box.y_min);
      REQUIRE(findTextCells(full.screen, "Mixed with"));
      CHECK(findTextCells(full.screen, "Recorder").has_value() == (columns != kNarrowColumns));
      auto const optNoteStart = findTextCells(full.screen, "Channel");
      auto const optNoteEnd = findTextCells(full.screen, "identified");
      REQUIRE(optNoteStart);
      REQUIRE(optNoteEnd);
      CHECK((optNoteStart->y_min < optNoteEnd->y_min) == (columns == kNarrowColumns));

      if (columns == kNarrowColumns)
      {
        // The old wide End is now an interior row. Wheel on the halo first so both events start at the same focus.
        auto const before = fixture.shell.overlayScroll();
        REQUIRE(before > 0);
        REQUIRE(before < lastRow);
        auto const y = (box.y_min + box.y_max) / 2;
        REQUIRE(box.x_max + 1 < columns);
        CHECK(frame.screen.PixelAt(box.x_max, y).character == "│");
        CHECK(frame.screen.PixelAt(box.x_max + 1, y).character == " ");
        auto wheel =
          ftxui::Mouse{.button = ftxui::Mouse::WheelUp, .motion = ftxui::Mouse::Pressed, .x = box.x_max + 1, .y = y};
        controller.tryHandleEvent(ftxui::Event::Mouse("", wheel));
        CHECK(fixture.shell.overlayScroll() == before);
        wheel.x = box.x_max;
        REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", wheel)));
        CHECK(fixture.shell.overlayScroll() < before);
      }
      else if (previousEnd > 0)
      {
        // Widening removed rows. The first Up must move back from the new bottom.
        REQUIRE(previousEnd > lastRow);
        REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowUp));
        CHECK(fixture.shell.overlayScroll() == lastRow - 1);
      }

      REQUIRE(controller.tryHandleEvent(ftxui::Event::End));
      CHECK(fixture.shell.overlayScroll() == lastRow);
      auto const bottom = renderFrame(columns);
      INFO(bottom.text);
      CHECK(findTextCells(bottom.screen, "Esc close"));
      CHECK(bottom.screen.PixelAt(regions.overlayPanel.box.x_max, regions.overlayPanel.box.y_max).character == "╯");
      previousEnd = lastRow;
    }
  }

  TEST_CASE("EventController - opening overlays is silent and closing them reports feedback")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    auto const verifyToggle = [&](ftxui::Event const& openEvent,
                                  ftxui::Event const& closeEvent,
                                  Overlay const overlay,
                                  i18n::TuiMessageId const closedMessage)
    {
      auto const notificationCount = fixture.runtime.notifications().feed().entries.size();

      REQUIRE(controller.tryHandleEvent(openEvent));
      CHECK(fixture.shell.overlay() == overlay);
      CHECK(fixture.runtime.notifications().feed().entries.size() == notificationCount);

      REQUIRE(controller.tryHandleEvent(closeEvent));
      CHECK(fixture.shell.overlay() == Overlay::None);
      auto const feed = fixture.runtime.notifications().feed();
      REQUIRE(feed.entries.size() == notificationCount + 1);
      auto const* message = std::get_if<std::string>(&feed.entries.back().message);
      REQUIRE(message != nullptr);
      CHECK(*message == i18n::requiredText(library.textCatalog(), closedMessage));
    };

    SECTION("audio pipeline")
    {
      verifyToggle(ftxui::Event::Character("a"),
                   ftxui::Event::Character("a"),
                   Overlay::QualityPanel,
                   i18n::TuiMessageId::PipelineClosed);
    }

    SECTION("output devices")
    {
      verifyToggle(ftxui::Event::Character("o"),
                   ftxui::Event::Character("o"),
                   Overlay::OutputDevices,
                   i18n::TuiMessageId::OutputClosed);
    }

    SECTION("presentations")
    {
      verifyToggle(ftxui::Event::Character("p"),
                   ftxui::Event::Character("p"),
                   Overlay::PresentationPanel,
                   i18n::TuiMessageId::ViewsClosed);
    }

    SECTION("notification center")
    {
      fixture.runtime.notifications().post(
        rt::NotificationSeverity::Warning, "Partial import", rt::NotificationLifetime::pinned());
      verifyToggle(ftxui::Event::Character("n"),
                   ftxui::Event::Character("n"),
                   Overlay::Notifications,
                   i18n::TuiMessageId::NotificationsClosed);
    }

    SECTION("help closed with Escape")
    {
      verifyToggle(
        ftxui::Event::Character("?"), ftxui::Event::Escape, Overlay::Help, i18n::TuiMessageId::OverlayClosed);
    }

    SECTION("help closed with question mark")
    {
      verifyToggle(
        ftxui::Event::Character("?"), ftxui::Event::Character("?"), Overlay::Help, i18n::TuiMessageId::OverlayClosed);
    }

    SECTION("help closed with F1")
    {
      verifyToggle(ftxui::Event::F1, ftxui::Event::F1, Overlay::Help, i18n::TuiMessageId::OverlayClosed);
    }
  }

  TEST_CASE("EventController - modal overlays swallow workspace shortcuts")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto keymap = uimodel::KeymapModel{defaultKeymap()};
    keymap.applyOverrides({{"tui.shell.toggleListChooser", {"F2"}}});
    auto const keymapPlan = KeymapPlan{keymap};
    auto controller = fixture.makeEvents(library, keymapPlan);

    REQUIRE(library.selectedTrack() == 0);
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("a")));
    REQUIRE(fixture.shell.overlay() == Overlay::QualityPanel);

    auto const workspaceEvents = std::vector{
      ftxui::Event::PageDown,       ftxui::Event::End,
      ftxui::Event::Return,         ftxui::Event::Character("p"),
      ftxui::Event::Character("v"), ftxui::Event::Character("j"),
      ftxui::Event::Character("k"), ftxui::Event::Character(" "),
      ftxui::Event::Character("s"), ftxui::Event::Character("["),
      ftxui::Event::Character("]"), ftxui::Event::Character("+"),
      ftxui::Event::Character("-"), ftxui::Event::Character("="),
      ftxui::Event::Character("c"), ftxui::Event::Character("r"),
      ftxui::Event::Character("{"), ftxui::Event::Character("}"),
      ftxui::Event::CtrlL,          ftxui::Event::F2,
    };

    for (auto const& event : workspaceEvents)
    {
      CHECK(controller.tryHandleEvent(event));
      CHECK(library.selectedTrack() == 0);
      CHECK(fixture.shell.overlay() == Overlay::QualityPanel);
    }

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("a")));
    CHECK(fixture.shell.overlay() == Overlay::None);
  }

  TEST_CASE("EventController - non-list modal overlays do not page the track table")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    REQUIRE(library.selectedTrack() == 0);

    fixture.shell.openOverlay(Overlay::OutputDevices);
    CHECK(controller.tryHandleEvent(ftxui::Event::PageDown));
    CHECK(controller.tryHandleEvent(ftxui::Event::Home));
    CHECK(controller.tryHandleEvent(ftxui::Event::End));
    CHECK(library.selectedTrack() == 0);

    fixture.shell.openOverlay(Overlay::Help);
    CHECK(controller.tryHandleEvent(ftxui::Event::PageDown));
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(library.selectedTrack() == 0);
  }

  TEST_CASE("EventController - hovering the soul button shows transient quality details")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    auto renderScreen = ftxui::Screen::Create(ftxui::Dimension::Fixed(80), ftxui::Dimension::Fixed(1));
    auto const playbackSnapshot = currentPlayback(fixture);
    ftxui::Render(renderScreen,
                  playbackBar(ao::test::englishMessageCatalog(),
                              PlaybackBarViewState{
                                .playbackState = &playbackSnapshot.transport,
                                .soulButtonBox = &hitRegions.soulButtonBox,
                                .terminalColumns = 80,
                              }));
    auto controller = fixture.makeEvents(library);

    REQUIRE(hitRegions.soulButtonBox.x_min == 0);
    REQUIRE(hitRegions.soulButtonBox.x_max > hitRegions.soulButtonBox.x_min);

    auto const moveOverButton =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 0, .y = 0};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", moveOverButton)));
    CHECK(controller.isQualityHoverVisible());
    CHECK(fixture.shell.overlay() == Overlay::None);

    auto const moveAway = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 20, .y = 0};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", moveAway)));
    CHECK_FALSE(controller.isQualityHoverVisible());

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", moveOverButton)));
    CHECK_FALSE(controller.isQualityHoverVisible());
  }

  TEST_CASE("EventController - comma opens Settings only at workspace scope")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(",")));
    CHECK(fixture.settingsPtr->isActive());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(":")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(",")));
    CHECK(fixture.shell.inputDraft() == ",");
    CHECK_FALSE(fixture.settingsPtr->isActive());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("e")));
    REQUIRE(fixture.trackEditPtr->isActive());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(",")));
    CHECK_FALSE(fixture.settingsPtr->isActive());
  }

  TEST_CASE("EventController - opening Settings commits the active visual range")
  {
    auto fixture = EventControllerFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Third"});
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(library.tracks().size() == 3);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("v")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("j")));
    REQUIRE(library.isVisualSelectionActive());
    auto const captured = library.selectedTrackIds();
    REQUIRE(captured.size() == 2);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(",")));
    REQUIRE(fixture.settingsPtr->isActive());
    CHECK_FALSE(library.isVisualSelectionActive());
    CHECK(library.selectedTrackIds() == captured);
  }

  TEST_CASE("EventController - Settings remains clickable with no keyboard binding")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto keymap = uimodel::KeymapModel{defaultKeymap()};
    keymap.applyOverrides({{"tui.shell.openSettings", {}}});
    auto const plan = KeymapPlan{keymap};
    auto controller = fixture.makeEvents(library, plan);
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(36), ftxui::Dimension::Fixed(1));
    auto& box = fixture.hitRegions.settingsButtonBox;
    ftxui::Render(
      screen,
      statusBar(
        ao::test::englishMessageCatalog(), StatusBarViewState{.terminalColumns = 36, .settingsButtonBox = &box}, plan));
    REQUIRE(hasHitArea(box));
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Character(",")));
    CHECK_FALSE(fixture.settingsPtr->isActive());
    auto mouse =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = box.x_min, .y = box.y_min};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(controller.hoveredButton() == HoveredButton::Settings);
    mouse.motion = ftxui::Mouse::Pressed;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(fixture.settingsPtr->isActive());
  }

  TEST_CASE("EventController - closing Settings does not restore stale hover")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    fixture.hitRegions.soulButtonBox = ftxui::Box{.x_min = 0, .x_max = 2, .y_min = 0, .y_max = 0};
    auto controller = fixture.makeEvents(library);
    auto const hover = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 1, .y = 0};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", hover)));
    REQUIRE(controller.isQualityHoverVisible());

    enterCommand(controller, "settings");

    REQUIRE(fixture.settingsPtr->isActive());
    CHECK_FALSE(controller.isQualityHoverVisible());
    CHECK(controller.hoveredButton() == HoveredButton::None);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(fixture.settingsPtr->isActive());
    CHECK_FALSE(controller.isQualityHoverVisible());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", hover)));
    CHECK(controller.isQualityHoverVisible());
  }

  TEST_CASE("EventController - hovering clickable buttons updates hover target")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.outputDeviceButtonBox = ftxui::Box{.x_min = 4, .x_max = 9, .y_min = 0, .y_max = 0};
    hitRegions.presentationButtonBox = ftxui::Box{.x_min = 15, .x_max = 24, .y_min = 23, .y_max = 23};
    hitRegions.activityStatusBox = ftxui::Box{.x_min = 28, .x_max = 48, .y_min = 23, .y_max = 23};
    auto controller = fixture.makeEvents(library);

    auto const moveOutput = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 5, .y = 0};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", moveOutput)));
    CHECK(controller.hoveredButton() == HoveredButton::OutputDevice);

    auto const moveEmptyFooter =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 3, .y = 23};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", moveEmptyFooter)));
    CHECK(controller.hoveredButton() == HoveredButton::None);

    auto const movePresentation =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 16, .y = 23};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", movePresentation)));
    CHECK(controller.hoveredButton() == HoveredButton::Presentation);

    auto const moveActivity =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 30, .y = 23};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", moveActivity)));
    CHECK(controller.hoveredButton() == HoveredButton::ActivityStatus);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    CHECK(controller.hoveredButton() == HoveredButton::None);
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", moveActivity)));
    CHECK(controller.hoveredButton() == HoveredButton::None);
  }

  TEST_CASE("EventController - disabled mouse input also protects an open Settings editor")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.settingsPtr->open();
    auto const rendered = renderElement(fixture.settingsPtr->renderModal(80, 24), 80, 24);
    auto const optBox = findTextCells(rendered.screen, "Appearance");
    REQUIRE(optBox);
    auto const click = ftxui::Event::Mouse("",
                                           ftxui::Mouse{
                                             .button = ftxui::Mouse::Left,
                                             .motion = ftxui::Mouse::Pressed,
                                             .x = optBox->x_min,
                                             .y = optBox->y_min,
                                           });
    fixture.preferences.mouseEnabled = false;
    REQUIRE(controller.tryHandleEvent(click));
    CHECK(fixture.settingsPtr->page() == SettingsPage::General);
    fixture.preferences.mouseEnabled = true;
    REQUIRE(controller.tryHandleEvent(click));
    CHECK(fixture.settingsPtr->page() == SettingsPage::Appearance);
  }

  TEST_CASE("EventController - read-only panels use viewport paging and boundary navigation")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.shell.openOverlay(Overlay::Help);
    fixture.hitRegions.overlayPanel.box = {.x_max = 30, .y_min = 1, .y_max = 9};
    fixture.hitRegions.overlayPanel.navigationBox = {.x_max = 30, .y_min = 2, .y_max = 6};
    fixture.hitRegions.overlayPanel.contentBox = {.x_max = 30, .y_max = 99};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::PageDown));
    CHECK(fixture.shell.overlayScroll() == 5);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("j")));
    CHECK(fixture.shell.overlayScroll() == 6);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::End));
    CHECK(fixture.shell.overlayScroll() == 99);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::End));
    CHECK(fixture.shell.overlayScroll() == 99);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Home));
    CHECK(fixture.shell.overlayScroll() == 0);
  }

  TEST_CASE("EventController - clicking outside a popover dismisses it without activating the workspace")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.hitRegions.overlayPanel.box = {.x_min = 20, .x_max = 50, .y_min = 5, .y_max = 15};
    fixture.hitRegions.trackTableBox = {.x_min = 0, .x_max = 79, .y_min = 2, .y_max = 20};
    fixture.hitRegions.trackRows = {
      TrackRowHitRegion{
        .id = library.tracks()[1].id,
        .rowIndex = 1,
        .box = {.x_min = 0, .x_max = 19, .y_min = 4, .y_max = 4},
      },
    };
    fixture.hitRegions.soulButtonBox = {.x_min = 0, .x_max = 19, .y_min = 4, .y_max = 4};
    auto const click = ftxui::Event::Mouse(
      "", ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 4});

    for (auto const overlay : {
           Overlay::QualityPanel,
           Overlay::OutputDevices,
           Overlay::PresentationPanel,
           Overlay::Notifications,
           Overlay::Help,
         })
    {
      REQUIRE(controller.tryHandleEvent(
        ftxui::Event::Mouse("", ftxui::Mouse{.motion = ftxui::Mouse::Moved, .x = 10, .y = 4})));
      REQUIRE(controller.isQualityHoverVisible());
      fixture.shell.openOverlay(overlay);
      REQUIRE(controller.tryHandleEvent(click));
      CHECK(fixture.shell.overlay() == Overlay::None);
      CHECK_FALSE(controller.isQualityHoverVisible());
      CHECK(library.selectedTrack() == 0);
      CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == kInvalidTrackId);
    }

    fixture.hitRegions.settingsButtonBox = {.x_min = 0, .x_max = 19, .y_min = 4, .y_max = 4};
    fixture.shell.openOverlay(Overlay::OutputDevices);
    REQUIRE(controller.tryHandleEvent(click));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK_FALSE(fixture.settingsPtr->isActive());
  }

  TEST_CASE("EventController - popovers retain inside clicks and ignore outside wheel or release events")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.shell.openOverlay(Overlay::Help);
    fixture.hitRegions.overlayPanel.box = {.x_min = 20, .x_max = 50, .y_min = 5, .y_max = 15};
    auto mouse = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 30, .y = 10};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(fixture.shell.overlay() == Overlay::Help);
    mouse.x = 0;
    mouse.button = ftxui::Mouse::WheelDown;
    controller.tryHandleEvent(ftxui::Event::Mouse("", mouse));
    CHECK(fixture.shell.overlay() == Overlay::Help);
    mouse.button = ftxui::Mouse::Left;
    mouse.motion = ftxui::Mouse::Released;
    controller.tryHandleEvent(ftxui::Event::Mouse("", mouse));
    CHECK(fixture.shell.overlay() == Overlay::Help);
  }

  TEST_CASE("EventController - outside clicks retain side panels and disabled mouse popovers")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.hitRegions.overlayPanel.box = {.x_min = 20, .x_max = 50, .y_min = 5, .y_max = 15};
    auto const click = ftxui::Event::Mouse(
      "", ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 0, .y = 0});

    fixture.shell.toggleDetail();
    controller.tryHandleEvent(click);
    CHECK(fixture.shell.isDetailVisible());

    fixture.shell.openOverlay(Overlay::OutputDevices);
    fixture.preferences.mouseEnabled = false;
    REQUIRE(controller.tryHandleEvent(click));
    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);
  }
} // namespace ao::tui::test
