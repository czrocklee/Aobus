// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/input/EventController.h"

#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/command/CommandCompletion.h"
#include "tui/command/CommandCompletionResult.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/library/LibraryController.h"
#include "tui/library/LibraryScanController.h"
#include "tui/preference/SettingsEditor.h"
#include "tui/shell/ShellInputDraft.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/status/StatusBar.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <cstddef>
#include <string>
#include <string_view>

namespace ao::tui::test
{
  TEST_CASE("EventController - text input is modal for navigation keys")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    REQUIRE(library.selectedTrack() == 0);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowDown));

    CHECK(fixture.shell.isInputActive());
    CHECK(library.selectedTrack() == 0);
  }

  TEST_CASE("EventController - Ctrl-C requests exit without stopping playback from text input")
  {
    auto const requireExitHandlingFromInput = [](std::string const& opener)
    {
      auto fixture = EventControllerFixture{};
      auto library = fixture.makeLibrary();
      prepareSeekablePlayback(fixture, library);
      auto controller = fixture.makeEvents(library);
      auto const trackId = currentPlayback(fixture).transport.nowPlaying.trackId;

      REQUIRE(trackId != kInvalidTrackId);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(opener)));
      REQUIRE(fixture.shell.isInputActive());

      CHECK(controller.tryHandleEvent(ftxui::Event::CtrlC));
      CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == trackId);
    };

    SECTION("Quick Filter")
    {
      requireExitHandlingFromInput("/");
    }

    SECTION("Command Palette")
    {
      requireExitHandlingFromInput(":");
    }
  }

  TEST_CASE("EventController - quit defers playback stop to the composition root")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto controller = fixture.makeEvents(library);
    auto const trackId = currentPlayback(fixture).transport.nowPlaying.trackId;
    REQUIRE(trackId != kInvalidTrackId);

    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Character("q")));
    CHECK(fixture.exitRequestCount == 0);
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("Q")));

    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == trackId);
    CHECK(fixture.exitRequestCount == 1);
  }

  TEST_CASE("EventController - Ctrl-C and quit request the shared exit callback")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Character("q")));
    CHECK(fixture.exitRequestCount == 0);
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("Q")));
    CHECK(fixture.exitRequestCount == 1);

    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlC));
    CHECK(fixture.exitRequestCount == 2);
    enterCommand(controller, "quit");
    CHECK(fixture.exitRequestCount == 3);
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Custom));
  }

  TEST_CASE("EventController - scan commands start and cancel the library scan", "[concurrency]")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    enterCommand(controller, "scan");
    CHECK(fixture.libraryScanPtr->phase() == LibraryScanController::Phase::Running);

    enterCommand(controller, "scan cancel");
    CHECK(fixture.libraryScanPtr->phase() == LibraryScanController::Phase::Cancelling);
    fixture.executor->drain();
  }

  TEST_CASE("EventController - waiting for a submitted write consumes ordinary input")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.exitWaiting = true;

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("m")));
    CHECK(library.markedIds().empty());
    CHECK(controller.tryHandleEvent(ftxui::Event::Character(":")));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(fixture.exitRequestCount == 0);

    // Ctrl-C is still the way out, which is what the footer advertises.
    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlC));
    CHECK(fixture.exitRequestCount == 1);
  }

  TEST_CASE("EventController - Enter on bare select remains an unknown command")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    enterCommand(controller, "select");
    CHECK(fixture.shell.isInputActive());
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    auto const& message = std::get<std::string>(feed.entries.back().message);
    CHECK(message.contains("select"));
  }

  TEST_CASE("EventController - completion keys distinguish acceptance from submission")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto const complete = [](std::string_view draft, std::size_t, bool) -> CommandCompletionResponse
    {
      if (draft != "de")
      {
        return {};
      }

      return {
        .optResult =
          CommandCompletionResult{
            .replaceEnd = 2,
            .items =
              {
                {.completion = {.displayText = ":detail", .insertText = "detail"}},
                {.completion = {.displayText = ":devices", .insertText = "devices"}},
              },
          },
      };
    };
    auto controller = fixture.makeEvents(library, defaultKeymapPlan(), complete);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character(":")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("d")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("e")));
    REQUIRE(fixture.shell.commandCompletion());

    SECTION("Tab accepts the selection and keeps the Command Palette active")
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Tab));
      CHECK(fixture.shell.isInputActive());
      CHECK(fixture.shell.inputDraft() == "detail");
      CHECK_FALSE(fixture.shell.commandCompletion());

      CHECK(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK_FALSE(fixture.shell.isInputActive());
      CHECK(fixture.shell.isDetailVisible());
    }

    SECTION("Return activates the selected action for an incomplete command")
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK_FALSE(fixture.shell.isInputActive());
      CHECK(library.filterDraft().empty());
      CHECK(fixture.shell.isDetailVisible());
    }

    SECTION("Page keys move by the bounded list page")
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::PageDown));
      CHECK(fixture.shell.commandCompletionSelection() == 1);
      CHECK(controller.tryHandleEvent(ftxui::Event::PageDown));
      CHECK(fixture.shell.commandCompletionSelection() == 1);
      CHECK(controller.tryHandleEvent(ftxui::Event::PageUp));
      CHECK(fixture.shell.commandCompletionSelection() == 0);
      CHECK(fixture.shell.isInputActive());
    }

    SECTION("Arrow keys cycle through completion items")
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      CHECK(fixture.shell.commandCompletionSelection() == 1);
      CHECK(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      CHECK(fixture.shell.commandCompletionSelection() == 0);
      CHECK(controller.tryHandleEvent(ftxui::Event::ArrowUp));
      CHECK(fixture.shell.commandCompletionSelection() == 1);
      CHECK(fixture.shell.isInputActive());
    }
  }

  TEST_CASE("EventController - command input escape cancels the draft")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character(":")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("h")));
    CHECK(fixture.shell.isInputActive());
    CHECK(fixture.shell.inputDraft() == "h");

    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(fixture.shell.inputDraft().empty());
  }

  TEST_CASE("EventController - effective plan replaces old root keys instead of adding bypasses")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto keymap = uimodel::KeymapModel{defaultKeymap()};
    keymap.applyOverrides({
      {"tui.shell.toggleListChooser", {}},
      {"tui.shell.toggleTrackDetail", {"F2"}},
    });
    auto const keymapPlan = KeymapPlan{keymap};
    auto controller = fixture.makeEvents(library, keymapPlan);

    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Character("l")));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Character("d")));
    CHECK_FALSE(fixture.shell.isDetailVisible());

    CHECK(controller.tryHandleEvent(ftxui::Event::F2));
    CHECK(fixture.shell.isDetailVisible());
    CHECK(controller.tryHandleEvent(ftxui::Event::F2));
    CHECK_FALSE(fixture.shell.isDetailVisible());

    enterCommand(controller, "lists");
    CHECK(fixture.shell.overlay() == Overlay::ListChooser);
  }

  TEST_CASE("EventController - scoped protocol wins over conflicting root bindings")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto keymap = uimodel::KeymapModel{defaultKeymap()};
    keymap.applyOverrides({
      {"tui.shell.toggleListChooser", {"Enter"}},
      {"tui.shell.toggleTrackDetail", {"Down", "Q"}},
      {"tui.shell.quit", {"Escape"}},
    });
    auto const keymapPlan = KeymapPlan{keymap};
    auto controller = fixture.makeEvents(library, keymapPlan);

    REQUIRE(library.selectedTrack() == 0);
    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    CHECK(library.selectedTrack() == 1);
    CHECK(fixture.shell.overlay() == Overlay::None);

    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.shell.overlay() == Overlay::ListChooser);
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.shell.overlay() == Overlay::None);

    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.shell.overlay() == Overlay::ListChooser);
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(fixture.shell.overlay() == Overlay::None);

    fixture.shell.beginInput(ShellInputMode::QuickFilter);
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("q")));
    CHECK(fixture.shell.inputDraft() == "q");
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(fixture.shell.overlay() == Overlay::None);
  }

  TEST_CASE("EventController - navigation shortcuts move the focused selection")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    REQUIRE(library.tracks().size() == 2);
    CHECK(library.selectedTrack() == 0);

    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    CHECK(library.selectedTrack() == 1);

    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowUp));
    CHECK(library.selectedTrack() == 0);

    CHECK(controller.tryHandleEvent(ftxui::Event::End));
    CHECK(library.selectedTrack() == 1);

    CHECK(controller.tryHandleEvent(ftxui::Event::Home));
    CHECK(library.selectedTrack() == 0);

    fixture.shell.focusNavigation();
    CHECK(controller.tryHandleEvent(ftxui::Event::PageDown));
    CHECK(library.navigation().selectedIndex() == 0);
    CHECK(controller.tryHandleEvent(ftxui::Event::PageUp));
    CHECK(library.navigation().selectedIndex() == 0);
  }

  TEST_CASE("EventController - commands apply filters and clear them")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    enterQuickFilter(controller, "First");
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(library.filterDraft() == "First");
    CHECK(library.tracks().size() == 1);
    REQUIRE(library.selectedTrackRow() != nullptr);
    CHECK(library.selectedTrackRow()->title == "First");

    enterCommand(controller, "clear");
    CHECK(library.filterDraft().empty());
    CHECK(library.tracks().size() == 2);
  }

  TEST_CASE("EventController - filter errors preserve rows and enter the notification feed")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto const activeViewId = library.activeViewId();
    REQUIRE(fixture.runtime.workspace().closeView(activeViewId));
    auto controller = fixture.makeEvents(library);

    enterQuickFilter(controller, "First");

    CHECK(library.filterDraft() == "First");
    CHECK(library.activeViewId() == activeViewId);
    CHECK(library.tracks().size() == 2);
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    CHECK(feed.entries.back().severity == rt::NotificationSeverity::Error);
    auto const& message = std::get<std::string>(feed.entries.back().message);
    CHECK(message.starts_with("Filter failed: View "));
    CHECK(message.ends_with(" does not exist"));
  }

  TEST_CASE("EventController - named UI commands route to shell surfaces")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    enterCommand(controller, "lists");
    CHECK(fixture.shell.overlay() == Overlay::ListChooser);
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));

    enterCommand(controller, "detail");
    CHECK(fixture.shell.isDetailVisible());
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(fixture.shell.isDetailVisible());
    CHECK(fixture.shell.overlay() == Overlay::None);

    enterCommand(controller, "quality");
    CHECK(fixture.shell.overlay() == Overlay::QualityPanel);
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));

    enterCommand(controller, "views");
    CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));

    enterCommand(controller, "close");
    CHECK(fixture.shell.overlay() == Overlay::None);

    enterCommand(controller, "help");
    CHECK(fixture.shell.overlay() == Overlay::Help);
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
  }

  TEST_CASE("EventController - named library commands route to library actions")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    enterCommand(controller, "current");
    CHECK(library.selectedTrack() == 0);

    enterCommand(controller, "view albums");
    CHECK(
      fixture.runtime.views().trackListState(library.activeViewId()).presentation.isPreset(rt::BuiltinPreset::Albums));

    enterCommand(controller, "reload");
    CHECK(library.tracks().size() == 2);
  }

  TEST_CASE("EventController - root Escape is a silent no-op without an overlay")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    REQUIRE(fixture.shell.overlay() == Overlay::None);
    REQUIRE(fixture.runtime.notifications().feed().entries.empty());

    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));

    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(fixture.runtime.notifications().feed().entries.empty());
  }

  TEST_CASE("EventController - visible status shortcuts open their matching surface")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const rendered = renderElement(statusBar(ao::test::englishMessageCatalog(),
                                                  StatusBarViewState{
                                                    .terminalColumns = 120,
                                                    .shell = &fixture.shell,
                                                    .actionHitRegions = &fixture.hitRegions.statusActions,
                                                  },
                                                  defaultKeymapPlan()),
                                        120,
                                        1);
    auto const optBox = findTextCells(rendered.screen, "lists");
    REQUIRE(optBox);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse(
      "",
      ftxui::Mouse{
        .button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = optBox->x_min, .y = optBox->y_min})));
    CHECK(fixture.shell.overlay() == Overlay::ListChooser);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    auto const optHelp = findTextCells(rendered.screen, "help");
    REQUIRE(optHelp);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse(
      "",
      ftxui::Mouse{
        .button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = optHelp->x_min, .y = optHelp->y_min})));
    CHECK(fixture.shell.overlay() == Overlay::Help);
  }

  TEST_CASE("EventController - command candidate clicks execute through the command protocol")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto const& textCatalog = library.textCatalog();
    auto const complete = [&textCatalog](std::string_view const draft, std::size_t const cursor, bool /*deferQuick*/)
    { return completeCommandDraft(textCatalog, draft, cursor, {}, 1); };
    auto controller = fixture.makeEvents(library, defaultKeymapPlan(), complete);
    typeCommand(controller, "set");
    auto const rendered = renderPalette(fixture, library);
    REQUIRE(fixture.hitRegions.completion.rows.size() == 1);
    CHECK(rendered.text.contains(i18n::requiredText(textCatalog, i18n::SharedMessageId::SettingsTitle)));
    REQUIRE(controller.tryHandleEvent(clickBox(fixture.hitRegions.completion.rows.front())));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(fixture.settingsPtr->isActive());
  }

  TEST_CASE("EventController - exact commands win until the user navigates candidates")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto const complete = [](std::string_view draft, std::size_t, bool) -> CommandCompletionResponse
    {
      return {
        .optResult =
          CommandCompletionResult{
            .replaceEnd = draft.size(),
            .items =
              {
                {.completion = {.displayText = "output", .insertText = "output"}},
                {.completion = {.displayText = "detail", .insertText = "detail"}},
              },
          },
      };
    };
    auto controller = fixture.makeEvents(library, defaultKeymapPlan(), complete);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(":")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("detail")));

    SECTION("A literal alias is authoritative")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(fixture.shell.isDetailVisible());
    }

    SECTION("Deliberate candidate navigation activates the candidate")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowUp));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(fixture.shell.overlay() == Overlay::OutputDevices);
    }
  }

  TEST_CASE("EventController - outside clicks cancel command input and preserve the underlying inspector")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.shell.toggleDetail();
    fixture.shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "settings"});
    fixture.hitRegions.inputPanel.box = {.x_min = 20, .x_max = 60, .y_min = 5, .y_max = 15};
    fixture.hitRegions.settingsButtonBox = {.x_min = 0, .x_max = 10, .y_min = 0, .y_max = 0};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse(
      "", ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 5, .y = 0})));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK_FALSE(fixture.settingsPtr->isActive());
    CHECK(fixture.shell.isDetailVisible());
  }
} // namespace ao::tui::test
