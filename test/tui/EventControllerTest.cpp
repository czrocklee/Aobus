// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/EventController.h"

#include "test/MessageCatalogTestSupport.h"
#include "test/TestFixtureSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/media/wav/TestWav.h"
#include "test/runtime/AppRuntimeTestSupport.h"
#include "test/runtime/AsyncTestSupport.h"
#include "test/runtime/ExecutorTestSupport.h"
#include "test/runtime/PlaybackTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include "test/tui/EventControllerTestSupport.h"
#include "test/tui/KeymapTestSupport.h"
#include "test/tui/RenderTestSupport.h"
#include "tui/AnchoredOverlay.h"
#include "tui/CommandCompletion.h"
#include "tui/CommandCompletionResult.h"
#include "tui/CommandPalettePanel.h"
#include "tui/HitRegions.h"
#include "tui/Keymap.h"
#include "tui/LibraryController.h"
#include "tui/LibraryScanController.h"
#include "tui/ListAuthoringController.h"
#include "tui/MouseBindings.h"
#include "tui/NavigationPanel.h"
#include "tui/NotificationCenterPanel.h"
#include "tui/OutputDeviceController.h"
#include "tui/OutputDevicePanel.h"
#include "tui/PlaybackPanel.h"
#include "tui/Preferences.h"
#include "tui/PresentationPanel.h"
#include "tui/QualityPanel.h"
#include "tui/SettingsEditor.h"
#include "tui/ShellInputDraft.h"
#include "tui/ShellInteractionModel.h"
#include "tui/SmartListEditor.h"
#include "tui/StatusBar.h"
#include "tui/TerminalTrackColumnLayout.h"
#include "tui/TerminalTrackColumnProjection.h"
#include "tui/TextCell.h"
#include "tui/TrackEditController.h"
#include "tui/TrackPresentationNavigation.h"
#include "tui/TrackPropertiesEditor.h"
#include "tui/TrackSection.h"
#include "tui/TrackTable.h"
#include <ao/CoreIds.h>
#include <ao/async/Runtime.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/BackendProvider.h>
#include <ao/audio/Device.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/audio/Quality.h>
#include <ao/audio/QualityAnalyzer.h>
#include <ao/audio/Transport.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/PlaybackMode.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/CompletionStatus.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackEvents.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/presentation/TrackPresentationCatalog.h>
#include <ao/uimodel/library/track/TrackFilter.h>
#include <ao/uimodel/playback/command/PlaybackActions.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>
#include <ao/uimodel/playback/output/OutputDeviceViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    constexpr auto kTitleResizeHandle = TrackColumnResizeHandle{
      .field = rt::TrackField::Title,
      .box = ftxui::Box{.x_min = 8, .x_max = 20, .y_min = 2, .y_max = 2},
      .columns = 20,
      .availableColumns = 100,
    };

    RenderedElement renderNotifications(EventControllerFixture& fixture, EventController& controller)
    {
      auto panelPtr = controller.notificationCenter().render(
        ao::test::englishMessageCatalog(), fixture.activityStatusViewModel.viewState(), 64);
      return renderElement(mousePanel(std::move(panelPtr), fixture.hitRegions.overlayPanel), 64, 12);
    }

    rt::PlaybackSnapshot currentPlayback(EventControllerFixture& fixture)
    {
      return fixture.runtime.playback().snapshot();
    }

    std::int32_t presentationIndex(LibraryController const& library, rt::TrackPresetId const& presentationId)
    {
      auto const& entries = library.presentationEntries();
      auto const it = std::ranges::find(entries, presentationId, &TrackPresentationNavEntry::id);
      return it == entries.end() ? -1 : static_cast<std::int32_t>(it - entries.begin());
    }

    void highlightPresentation(EventController& controller,
                               LibraryController const& library,
                               rt::TrackPresetId const& presentationId)
    {
      auto const target = presentationIndex(library, presentationId);
      REQUIRE(target >= 0);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Home));

      for (std::int32_t index = 0; index < target; ++index)
      {
        REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      }

      REQUIRE(library.selectedPresentation() == target);
    }

    void openList(LibraryController& library, ListId const listId)
    {
      REQUIRE(library.openList(listId));
      REQUIRE(library.currentListId() == listId);
    }

    void prepareSeekablePlayback(EventControllerFixture& fixture, LibraryController const& library)
    {
      REQUIRE_FALSE(library.tracks().empty());
      fixture.addReadyAudioProvider();
      auto const startTrackId = library.tracks()[0].id;
      auto& playback = fixture.runtime.playback();
      REQUIRE(playback.commands().startFromView(library.activeViewId(), startTrackId));
      REQUIRE(fixture.tryWaitForPlayback(startTrackId));
      REQUIRE(playback.snapshot().transport.duration > std::chrono::milliseconds{0});
    }

    void typeCommand(EventController& controller, std::string_view text)
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Character(":")));

      for (char const ch : text)
      {
        CHECK(controller.tryHandleEvent(ftxui::Event::Character(std::string{ch})));
      }
    }

    void enterCommand(EventController& controller, std::string_view text)
    {
      typeCommand(controller, text);
      CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    }

    std::vector<std::string> trackTitles(LibraryController const& library)
    {
      auto titles = std::vector<std::string>{};

      for (std::size_t index = 0; index < library.tracks().size(); ++index)
      {
        titles.push_back(library.tracks()[index].title);
      }

      return titles;
    }

    void enterQuickFilter(EventController& controller, std::string_view text)
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));

      for (char const ch : text)
      {
        CHECK(controller.tryHandleEvent(ftxui::Event::Character(std::string{ch})));
      }

      CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    }

    void typeFilter(EventController& controller, ShellInputMode mode, std::string const& text)
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(mode == ShellInputMode::Command ? ":" : "/")));
      auto const draft = mode == ShellInputMode::Command ? "filter " + text : text;
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(draft)));
    }

    std::string renderQuickFilter(EventController& controller,
                                  ShellInteractionModel const& shell,
                                  LibraryController const& library,
                                  std::int32_t columns = 48)
    {
      controller.prepareCompletionFrame();
      return renderText(
        quickFilterCompletionPanel(
          library.textCatalog(), shell, defaultKeymapPlan(), controller.quickFilterPanelState(), columns),
        columns);
    }

    RenderedElement renderPalette(EventControllerFixture& fixture, LibraryController const& library)
    {
      auto& hit = fixture.hitRegions;
      return renderElement(
        mousePanel(commandPalettePanel(library.textCatalog(), fixture.shell, defaultKeymapPlan(), 60, &hit.completion),
                   hit.inputPanel),
        60,
        15);
    }

    void prepareReadyCompletion(EventController& controller)
    {
      REQUIRE(controller.tryMarkCompletionReady());
      controller.prepareCompletionFrame();
    }

    rt::CompletionItem quickSuggestion(std::string const& text)
    {
      return {.displayText = text, .insertText = "\"" + text + "\""};
    }

    struct StagedFilterQuery final
    {
      std::vector<rt::CompletionItem> items{};
      rt::CompletionStatus status = rt::CompletionStatus::pending();
      std::size_t calls = 0;
      std::string lastText{};
      std::size_t lastCursor = 0;

      rt::CompletionResponse operator()(std::string_view text,
                                        std::size_t cursor,
                                        std::size_t /*limit*/,
                                        uimodel::TrackFilterSyntax /*syntax*/)
      {
        ++calls;

        if (text.empty())
        {
          return {};
        }

        lastText = text;
        lastCursor = cursor;
        auto response = rt::CompletionResponse{.optResult = std::nullopt, .status = status};

        if (!items.empty())
        {
          response.optResult = rt::CompletionResult{.replaceEnd = text.size(), .items = items};
        }

        return response;
      }
    };

    rt::CompletionResponse completeYuduo(std::string_view const draft,
                                         std::size_t /*cursor*/,
                                         std::size_t /*limit*/,
                                         uimodel::TrackFilterSyntax /*syntax*/)
    {
      if (draft != "yuduo")
      {
        return {};
      }

      return {.optResult = rt::CompletionResult{.replaceEnd = draft.size(), .items = {quickSuggestion("宇多田光")}}};
    }

    std::string lastNotification(EventControllerFixture const& fixture)
    {
      auto const feed = fixture.runtime.notifications().feed();
      REQUIRE_FALSE(feed.entries.empty());
      return std::get<std::string>(feed.entries.back().message);
    }

    std::size_t notificationCount(EventControllerFixture const& fixture)
    {
      return fixture.runtime.notifications().feed().entries.size();
    }

    /// Prepares a manual-membership saved List with the library's tracks in
    /// the flat unsorted Manual Order presentation, opened as the active view.
    void openManualOrderList(EventControllerFixture& fixture, LibraryController& library)
    {
      auto const listId =
        ao::test::requireValue(rt::test::runRuntimeTask(fixture.runtime,
                                                        fixture.runtimeOwnerPtr->libraryCommands().createListAsync(
                                                          rt::ListDraft{.name = "Manual", .expression = "#manual"})));
      auto const trackIds = std::vector<TrackId>{library.tracks().ids().begin(), library.tracks().ids().end()};

      auto targetsRes = fixture.runtime.library().bindTrackTargets(trackIds);
      REQUIRE(targetsRes);
      REQUIRE(rt::test::runRuntimeTask(
        fixture.runtime,
        fixture.runtimeOwnerPtr->libraryCommands().addTracksToListAsync(listId, std::move(*targetsRes))));
      fixture.executor->drain();

      openList(library, listId);
      REQUIRE(library.trySetSelectedPresentation(presentationIndex(library, rt::BuiltinPreset::ListOrder)));
      REQUIRE(library.selectSelectedPresentation());
      REQUIRE(library.activePresentation().isPreset(rt::BuiltinPreset::ListOrder));

      // The projection replacement the presentation switch schedules is queued
      // on the callback executor; settle it before the test drives the shell.
      fixture.executor->drain();
    }
  } // namespace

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

  TEST_CASE("EventController - order keys and commands move the focused selection of a manual-order list")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const firstId = library.tracks()[0].id;
    auto const secondId = library.tracks()[1].id;

    openManualOrderList(fixture, library);
    auto const listId = library.currentListId();
    REQUIRE(library.tracks().size() == 2);

    CHECK(controller.tryHandleEvent(ftxui::Event::Special("\x1b[1;3B")));
    REQUIRE(fixture.executor->tryDrainUntil([&fixture] { return notificationCount(fixture) == 1; }));

    CHECK(lastNotification(fixture) == "Moved 1 track in Manual Order.");
    CHECK(fixture.runtime.library().snapshot().listOrderTrackIds(listId) == std::vector{secondId, firstId});

    REQUIRE(library.tracks().size() == 2);
    CHECK(library.tracks()[library.selectedTrack()].id == firstId);

    enterCommand(controller, "order up");
    REQUIRE(fixture.executor->tryDrainUntil([&fixture] { return notificationCount(fixture) == 2; }));

    CHECK(lastNotification(fixture) == "Moved 1 track in Manual Order.");
    CHECK(fixture.runtime.library().snapshot().listOrderTrackIds(listId) == std::vector{firstId, secondId});
  }

  TEST_CASE("EventController - an order key on a virtual source reports the blocking reason")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(library.currentListId() == rt::kAllTracksListId);

    CHECK(controller.tryHandleEvent(ftxui::Event::Special("\x1b[1;3A")));
    REQUIRE(fixture.executor->tryDrainUntil([&fixture] { return notificationCount(fixture) == 1; }));

    CHECK(lastNotification(fixture) == "Manual ordering is available for saved Lists only.");
  }

  TEST_CASE("EventController - an open overlay does not admit order keys")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    openManualOrderList(fixture, library);
    auto const listId = library.currentListId();

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("?")));
    REQUIRE(fixture.shell.overlay() == Overlay::Help);

    // A modal overlay answers every key, so the order chord reaches nothing.
    CHECK(controller.tryHandleEvent(ftxui::Event::Special("\x1b[1;3B")));
    fixture.executor->drain();

    CHECK(notificationCount(fixture) == 0);
    CHECK(fixture.runtime.library().snapshot().listOrderTrackIds(listId).empty());
  }

  TEST_CASE("EventController - select commands mark and clear tracks")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(library.tracks().size() >= 2);

    enterCommand(controller, "select toggle");
    CHECK(library.markedIds().size() == 1);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("m")));
    CHECK(library.markedIds().empty());

    enterCommand(controller, "select all");
    CHECK(library.markedIds().size() == library.tracks().size());

    enterCommand(controller, "select clear");
    CHECK(library.markedIds().empty());
  }

  TEST_CASE("EventController - Escape cancels a visual selection unless a modal overlay holds the keys")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(library.tracks().size() >= 2);

    SECTION("with no overlay open the selection is cancelled and the marks it started from return")
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Character("v")));
      CHECK(controller.tryHandleEvent(ftxui::Event::Character("j")));
      REQUIRE(library.isVisualSelectionActive());
      REQUIRE(library.selectedTrack() == 1);
      REQUIRE(library.markedIds().size() == 2);

      CHECK(controller.tryHandleEvent(ftxui::Event::Character("k")));
      CHECK(library.selectedTrack() == 0);
      CHECK(library.markedIds().size() == 1);

      CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
      CHECK_FALSE(library.isVisualSelectionActive());
      CHECK(library.markedIds().empty());
      CHECK(fixture.shell.overlay() == Overlay::None);
    }

    SECTION("the detail panel leaves the keys to the workspace, so the selection is cancelled first")
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Character("d")));
      REQUIRE(fixture.shell.isDetailVisible());
      CHECK(controller.tryHandleEvent(ftxui::Event::Character("v")));
      CHECK(controller.tryHandleEvent(ftxui::Event::Character("j")));
      REQUIRE(library.isVisualSelectionActive());

      CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
      CHECK_FALSE(library.isVisualSelectionActive());
      CHECK(library.markedIds().empty());
      CHECK(fixture.shell.isDetailVisible());

      controller.tryHandleEvent(ftxui::Event::Escape);
      CHECK(fixture.shell.overlay() == Overlay::None);
    }

    SECTION("a modal overlay took those keys, so it closes first and the selection survives")
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Character("v")));
      CHECK(controller.tryHandleEvent(ftxui::Event::Character("j")));
      REQUIRE(library.isVisualSelectionActive());
      CHECK(controller.tryHandleEvent(ftxui::Event::Character("l")));
      REQUIRE(fixture.shell.overlay() == Overlay::ListChooser);

      CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
      CHECK(fixture.shell.overlay() == Overlay::None);
      CHECK(library.isVisualSelectionActive());
      CHECK(library.markedIds().size() == 2);

      CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
      CHECK_FALSE(library.isVisualSelectionActive());
      CHECK(library.markedIds().empty());
    }
  }

  TEST_CASE("EventController - the edit command opens one editor over the whole selection")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(library.tracks().size() >= 2);

    enterCommand(controller, "select all");
    enterCommand(controller, "edit");

    REQUIRE(fixture.trackEditPtr->isActive());
    CHECK(fixture.trackEditPtr->activeEditor()->targetCount() == library.tracks().size());
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(library.markedIds().size() == library.tracks().size());
  }

  TEST_CASE("EventController - opening the editor ends the visual range it captured")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(library.tracks().size() >= 2);

    controller.tryHandleEvent(ftxui::Event::Character("v"));
    controller.tryHandleEvent(ftxui::Event::Character("j"));
    REQUIRE(library.isVisualSelectionActive());
    auto const captured = library.selectedTrackIds();
    REQUIRE(captured.size() == 2);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("e")));
    REQUIRE(fixture.trackEditPtr->isActive());

    // The rows the range reached are what the editor is writing to, so they
    // stay marked; only the anchor that would keep reshaping them goes.
    CHECK(library.selectedTrackIds() == captured);
    CHECK_FALSE(library.isVisualSelectionActive());

    // A motion key after the modal closes moves the focus, and no longer
    // rewrites the mark set the user left behind.
    fixture.trackEditPtr->tryHandleEvent(ftxui::Event::Escape);
    REQUIRE_FALSE(fixture.trackEditPtr->isActive());
    controller.tryHandleEvent(ftxui::Event::Character("j"));
    CHECK(library.selectedTrackIds() == captured);
  }

  TEST_CASE("EventController - the edit shortcut opens the focused track alone")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("e")));

    REQUIRE(fixture.trackEditPtr->isActive());
    CHECK(fixture.trackEditPtr->activeEditor()->targetCount() == 1);
  }

  TEST_CASE("EventController - disabled mouse input protects an open track editor")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("e")));
    REQUIRE(fixture.trackEditPtr->isActive());
    auto const* editor = fixture.trackEditPtr->activeEditor();
    auto const rendered = renderElement(editor->renderModal(80, 24), 80, 24);
    auto const optBox = findTextCells(rendered.screen, "Tags");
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
    CHECK(editor->tab() == TrackEditorTab::Metadata);
    CHECK_FALSE(editor->isDirty());
    fixture.preferences.mouseEnabled = true;
    REQUIRE(controller.tryHandleEvent(click));
    CHECK(editor->tab() == TrackEditorTab::Tags);
    CHECK_FALSE(editor->isDirty());
  }

  TEST_CASE("EventController - an open editor answers for every remaining key")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const overlayBefore = fixture.shell.overlay();

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("e")));
    REQUIRE(fixture.trackEditPtr->isActive());

    // A workspace shortcut behind the editor never reaches the workspace.
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("m")));
    CHECK(library.markedIds().empty());
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("d")));
    CHECK(fixture.shell.overlay() == overlayBefore);

    // Escape asks to discard because typed characters edited the focused field;
    // Return confirms the discard and closes the editor.
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.trackEditPtr->isActive());
    CHECK(fixture.shell.overlay() == overlayBefore);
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

  TEST_CASE("EventController - the list new command opens the authoring modal over the active list")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    std::ignore = fixture.addList("Roadsongs");

    enterCommand(controller, "list new");

    REQUIRE(fixture.listAuthoringPtr->isActive());
    auto const* const editor = fixture.listAuthoringPtr->activeEditor();
    REQUIRE(editor != nullptr);
    CHECK(editor->mode() == ListEditorMode::New);
    CHECK(editor->parentListId() == kInvalidListId);
    CHECK_FALSE(fixture.shell.isInputActive());

    // The open editor owns every event, so the workspace behind it cannot act.
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("m")));
    CHECK(library.markedIds().empty());

    // The consumed key edited the draft, so Escape asks before it closes.
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(fixture.listAuthoringPtr->activeEditor()->isConfirmingDiscard());
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("m")));
    CHECK(library.markedIds().size() == 1);
  }

  TEST_CASE("EventController - list edit drafts the Lists cursor while Lists owns focus")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    [[maybe_unused]] auto const firstId = fixture.addList("First");
    auto const secondId = fixture.addList("Second");
    library.navigation().reveal(secondId);
    fixture.shell.focusNavigation();

    enterCommand(controller, "list edit");

    REQUIRE(fixture.listAuthoringPtr->isActive());
    auto const* const editor = fixture.listAuthoringPtr->activeEditor();
    REQUIRE(editor != nullptr);
    CHECK(editor->mode() == ListEditorMode::Edit);
    CHECK(editor->editListId() == secondId);
    CHECK(editor->draft().name == "Second");
  }

  TEST_CASE("EventController - list edit without Lists focus drafts the active list")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const listId = fixture.addList("Roadsongs");
    REQUIRE(library.openList(listId));

    enterCommand(controller, "list edit");

    REQUIRE(fixture.listAuthoringPtr->isActive());
    CHECK(fixture.listAuthoringPtr->activeEditor()->editListId() == listId);
  }

  TEST_CASE("EventController - a list save behind an in-flight order write keeps its draft for retry", "[concurrency]")
  {
    // The preview debounce must not queue an unrelated callback while the two
    // submissions wait below; its controlled sleeper is never fired.
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const firstId = library.tracks()[0].id;
    auto const secondId = library.tracks()[1].id;
    openManualOrderList(fixture, library);
    auto const listId = library.currentListId();

    REQUIRE(fixture.executor->queuedCount() == 0);
    // Queue the order's initial callback before starting the save. Draining
    // that callback admits the order write before the save can reach the lane.
    CHECK(controller.tryHandleEvent(ftxui::Event::Special("\x1b[1;3B")));
    REQUIRE(fixture.executor->tryWaitUntilQueuedCount(1));
    REQUIRE(fixture.executor->queuedCount() == 1);
    enterCommand(controller, "list edit");
    REQUIRE(fixture.listAuthoringPtr->activeEditor() != nullptr);
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(fixture.listAuthoringPtr->hasPendingSubmission());
    // The save's initial callback must already be queued before any draining:
    // FIFO then puts it before the order's publication can release the lane.
    REQUIRE(fixture.executor->tryWaitUntilQueuedCount(2));
    REQUIRE(fixture.executor->queuedCount() == 2);

    REQUIRE(fixture.executor->tryDrainUntil(
      [&] { return !fixture.listAuthoringPtr->hasPendingSubmission() && notificationCount(fixture) == 1; }));

    // The order landed; the library refused the overlapping save, and the
    // editor keeps the draft with the runtime's reason instead of losing it.
    CHECK(lastNotification(fixture) == "Moved 1 track in Manual Order.");
    CHECK(fixture.runtime.library().snapshot().listOrderTrackIds(listId) == std::vector{secondId, firstId});
    auto const* const editor = fixture.listAuthoringPtr->activeEditor();
    REQUIRE(editor != nullptr);
    CHECK(editor->status() == ListEditorStatus::Ready);
    CHECK(editor->diagnostic().ends_with(" is busy"));
    CHECK(editor->draft().name == "Manualx");
    CHECK(fixture.runtime.library().snapshot().listNode(listId)->name == "Manual");

    // The ordinary Save key retries it once the library is free.
    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !fixture.listAuthoringPtr->hasPendingSubmission(); }));
    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    CHECK(fixture.runtime.library().snapshot().listNode(listId)->name == "Manualx");
    CHECK(fixture.runtime.library().snapshot().listOrderTrackIds(listId) == std::vector{secondId, firstId});
  }

  TEST_CASE("EventController - list authoring refuses the virtual All Tracks target")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    enterCommand(controller, "list edit");

    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    CHECK(std::get<std::string>(feed.entries.back().message) == "All Tracks cannot be edited or deleted");
  }

  TEST_CASE("EventController - the list delete question holds the shell from the command on")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const listId = fixture.addList("Roadsongs");
    REQUIRE(library.openList(listId));

    // A running visual range commits at entry, exactly as the definition
    // editors' entry does; the marks it reached survive the flow.
    controller.tryHandleEvent(ftxui::Event::Character("v"));
    controller.tryHandleEvent(ftxui::Event::Character("j"));
    REQUIRE(library.isVisualSelectionActive());
    auto const committed = library.selectedTrackIds();

    enterCommand(controller, "list delete");

    CHECK_FALSE(library.isVisualSelectionActive());
    CHECK(library.selectedTrackIds() == committed);

    // The question is on screen while the preview runs, so nothing typed in
    // that window reaches the workspace: no mark, no visual range, no
    // Settings, no palette, no playback, and no manual-order write.
    REQUIRE(fixture.listAuthoringPtr->isActive());
    auto const markedBefore = library.markedIds();
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("m")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("v")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character(",")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character(":")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Special("\x1b[1;3A")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(library.markedIds() == markedBefore);
    CHECK_FALSE(library.isVisualSelectionActive());
    CHECK_FALSE(fixture.settingsPtr->isActive());
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK_FALSE(fixture.listAuthoringPtr->hasPendingSubmission());

    REQUIRE(fixture.executor->tryDrainUntil(
      [&]
      {
        auto const* const pending = fixture.listAuthoringPtr->activeDeleteConfirmation();
        return pending == nullptr || pending->previewReady;
      }));
    auto const* const confirmation = fixture.listAuthoringPtr->activeDeleteConfirmation();
    REQUIRE(confirmation != nullptr);
    CHECK(confirmation->listId == listId);

    // The confirmation owns every event until it is answered.
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    CHECK(fixture.runtime.library().snapshot().listNode(listId).has_value());
  }

  TEST_CASE("EventController - the Lists pane edits and deletes the List under its cursor")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    [[maybe_unused]] auto const firstId = fixture.addList("First");
    auto const secondId = fixture.addList("Second");
    library.navigation().reveal(secondId);
    fixture.shell.focusNavigation();

    // The workspace's Edit key keeps its verb and follows focus to the List.
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("e")));
    REQUIRE(fixture.listAuthoringPtr->activeEditor() != nullptr);
    CHECK(fixture.listAuthoringPtr->activeEditor()->editListId() == secondId);
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE_FALSE(fixture.listAuthoringPtr->isActive());

    fixture.shell.focusNavigation();
    CHECK(controller.tryHandleEvent(ftxui::Event::Delete));
    REQUIRE(fixture.listAuthoringPtr->activeDeleteConfirmation() != nullptr);
    CHECK(fixture.listAuthoringPtr->activeDeleteConfirmation()->listId == secondId);
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(fixture.runtime.library().snapshot().listNode(secondId).has_value());
  }

  TEST_CASE("EventController - deleting the open List falls back to a live view")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const listId = fixture.addList("Roadsongs");
    REQUIRE(library.openList(listId));
    REQUIRE(library.currentListId() == listId);

    enterCommand(controller, "list delete");
    REQUIRE(fixture.executor->tryDrainUntil(
      [&]
      {
        auto const* const pending = fixture.listAuthoringPtr->activeDeleteConfirmation();
        return pending == nullptr || pending->previewReady;
      }));
    REQUIRE(fixture.listAuthoringPtr->activeDeleteConfirmation() != nullptr);
    std::ignore = renderElement(fixture.listAuthoringPtr->activeModal(80, 24), 80, 24);
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !fixture.listAuthoringPtr->hasPendingSubmission(); }));

    // The workspace closed the deleted List's view, and the track surface
    // followed it to a live view instead of keeping a dangling one.
    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    CHECK_FALSE(fixture.runtime.library().snapshot().listNode(listId).has_value());
    CHECK(library.currentListId() != listId);
    CHECK(library.currentListId() != kInvalidListId);
    CHECK(library.emptyStateText().empty());

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("m")));
    CHECK(library.markedIds().size() == 1);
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

  TEST_CASE("EventController - only Return clears an active filter from an untouched fresh draft")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    enterCommand(controller, "filter First");
    REQUIRE(trackTitles(library) == std::vector<std::string>{"First"});
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("/")));
    REQUIRE(fixture.shell.inputMode() == ShellInputMode::QuickFilter);
    CHECK(fixture.shell.inputDraft().empty());
    CHECK_FALSE(fixture.shell.isInputTouched());
    CHECK(library.filterDraft() == "First");

    SECTION("Escape preserves the filter")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
      CHECK(library.filterDraft() == "First");
      CHECK(trackTitles(library) == std::vector<std::string>{"First"});
    }

    SECTION("Return clears the filter")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.filterDraft().empty());
      CHECK(library.tracks().size() == 2);
    }

    CHECK_FALSE(fixture.shell.isInputActive());
  }

  TEST_CASE("EventController - an empty prefill is not a fresh Quick Filter")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const revision = library.trackRowsRevision();
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("F")));
    REQUIRE(fixture.shell.inputMode() == ShellInputMode::QuickFilter);
    CHECK(fixture.shell.inputDraft().empty());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(library.trackRowsRevision() == revision);
  }

  TEST_CASE("EventController - editing the current filter leaves an untouched prefill and its marks alone")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto query = StagedFilterQuery{.items = {quickSuggestion("First")}, .status = {}};
    auto controller = fixture.makeFilterEvents(library, std::ref(query));
    enterCommand(controller, "filter Fi");
    REQUIRE(trackTitles(library) == std::vector<std::string>{"First"});
    library.toggleFocusedMark();
    auto const revision = library.trackRowsRevision();

    SECTION("the shortcut opens with the caret at the end")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("F")));
      REQUIRE(fixture.shell.inputField().cursor() == 2);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowLeft));
    }

    SECTION("bare filter opens the same editor")
    {
      enterCommand(controller, "filter");
    }

    SECTION("clicking the alias completes the command and opens the editor")
    {
      typeCommand(controller, "fil");
      auto const palette = renderPalette(fixture, library);
      auto const optEdit = findTextCells(
        palette.screen, i18n::requiredText(library.textCatalog(), i18n::MessageId::TuiShellDetailEditQuickFilter));
      REQUIRE(optEdit);
      REQUIRE(controller.tryHandleEvent(clickBox(*optEdit)));
    }

    REQUIRE(fixture.shell.inputMode() == ShellInputMode::QuickFilter);
    CHECK(fixture.shell.inputDraft() == "Fi");
    CHECK_FALSE(fixture.shell.isInputTouched());
    REQUIRE(fixture.shell.commandCompletion());
    auto const footer = i18n::requiredFormat(library.textCatalog(),
                                             i18n::MessageId::TuiQuickFilterUnchangedFooter,
                                             {{"acceptKey", "Enter"}, {"keepKey", "Esc"}});
    CHECK(renderQuickFilter(controller, fixture.shell, library).contains(footer));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(library.filterDraft() == "Fi");
    CHECK(library.trackRowsRevision() == revision);
    CHECK(library.markedIds().size() == 1);
  }

  TEST_CASE("EventController - editing a prefilled Quick Filter distinguishes literal text and chosen suggestions")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto query = StagedFilterQuery{.items = {quickSuggestion("First"), quickSuggestion("Second")}, .status = {}};
    auto controller = fixture.makeFilterEvents(library, std::ref(query));
    enterCommand(controller, "filter F");
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("F")));
    REQUIRE(fixture.shell.inputDraft() == "F");

    SECTION("Escape keeps the literal edit")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("i")));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
      CHECK(library.filterDraft() == "Fi");
    }

    SECTION("erasing the prefill makes Escape clear the filter")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlU));
      auto const footer = i18n::requiredFormat(library.textCatalog(),
                                               i18n::MessageId::TuiQuickFilterClearedFooter,
                                               {{"acceptKey", "Enter"}, {"keepKey", "Esc"}});
      CHECK(renderQuickFilter(controller, fixture.shell, library).contains(footer));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
      CHECK(library.filterDraft().empty());
      CHECK(library.tracks().size() == 2);
    }

    SECTION("Return accepts an explicit choice even without typing")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.filterDraft() == "\"Second\"");
      CHECK(trackTitles(library) == std::vector<std::string>{"Second"});
    }

    SECTION("a later external change survives closing the untouched editor")
    {
      auto& views = fixture.runtime.views();
      REQUIRE(views.setFilter(library.activeViewId(), "$artist ="));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("F")));
      CHECK(fixture.shell.inputDraft() == "$artist =");
      CHECK(library.filterDraft() == "$artist =");
      auto const optError = views.trackListState(library.activeViewId()).optFilterError;
      REQUIRE(optError);
      auto const error = i18n::requiredFormat(
        library.textCatalog(), i18n::MessageId::TrackFilterError, {{"diagnostic", optError->message}});
      CHECK(renderQuickFilter(controller, fixture.shell, library, 120).contains(error));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Backspace));
      CHECK_FALSE(renderQuickFilter(controller, fixture.shell, library, 120).contains(error));
    }
  }

  TEST_CASE("EventController - editing a restored predicate preserves its syntax through completion and history")
  {
    using ftxui::Event;
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& views = fixture.runtime.views();
    auto const viewId = library.activeViewId();
    REQUIRE(views.setFilter(viewId, R"(true and $title = "First")"));
    library.reloadActiveList();
    REQUIRE(trackTitles(library) == std::vector<std::string>{"First"});
    auto completer = uimodel::TrackFilterCompleter{fixture.runtime.completion()};
    auto controller =
      fixture.makeFilterEvents(library, std::bind_front(&uimodel::TrackFilterCompleter::query, &completer));
    REQUIRE(controller.tryHandleEvent(Event::Character("F")));
    REQUIRE(fixture.shell.commandCompletionSource() == CommandCompletionSource::Expression);
    REQUIRE(fixture.shell.tryMoveInputCursor(cellWidth("true and $ti")));
    REQUIRE(controller.tryHandleEvent(Event::CtrlK));
    REQUIRE(controller.tryHandleEvent(Event::Tab));
    REQUIRE(fixture.shell.inputDraft() == "true and $title");
    REQUIRE(controller.tryHandleEvent(Event::Character(R"( = "Second")")));
    REQUIRE(controller.tryHandleEvent(Event::Escape));
    CHECK(views.trackListState(viewId).filterExpression == R"(true and $title = "Second")");
    CHECK(trackTitles(library) == std::vector<std::string>{"Second"});

    enterCommand(controller, "filter true");
    CHECK(library.tracks().empty());
    REQUIRE(controller.tryHandleEvent(Event::Character("/")));
    REQUIRE(controller.tryHandleEvent(Event::Character("First")));
    REQUIRE(controller.tryHandleEvent(Event::CtrlP));
    CHECK(fixture.shell.commandCompletionSource() == CommandCompletionSource::Expression);
    REQUIRE(controller.tryHandleEvent(Event::CtrlN));
    CHECK(fixture.shell.commandCompletionSource() == CommandCompletionSource::Quick);
    CHECK(fixture.shell.inputDraft() == "First");
    REQUIRE(controller.tryHandleEvent(Event::CtrlP));
    REQUIRE(controller.tryHandleEvent(Event::Escape));
    CHECK(views.trackListState(viewId).filterExpression == R"(true and $title = "Second")");
    CHECK(trackTitles(library) == std::vector<std::string>{"Second"});

    enterCommand(controller, "filter");
    REQUIRE(controller.tryHandleEvent(Event::CtrlU));
    REQUIRE(controller.tryHandleEvent(Event::Character("First")));
    REQUIRE(controller.tryHandleEvent(Event::Escape));
    CHECK(trackTitles(library) == std::vector<std::string>{"First"});
  }

  TEST_CASE("EventController - identical filter history text can be an expression or a keyword")
  {
    using ftxui::Event;
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(fixture.runtime.views().setFilter(library.activeViewId(), "true "));
    REQUIRE(controller.tryHandleEvent(Event::Character("F")));
    REQUIRE(controller.tryHandleEvent(Event::Backspace));
    REQUIRE(controller.tryHandleEvent(Event::Escape));
    REQUIRE(library.filterDraft() == "true");
    REQUIRE(library.tracks().size() == 2);
    enterQuickFilter(controller, "true");
    REQUIRE(library.tracks().empty());
    auto const expressionTitle =
      i18n::requiredText(library.textCatalog(), i18n::MessageId::TuiShellQuickFilterExpressionTitle);
    REQUIRE(controller.tryHandleEvent(Event::Character("/")));
    REQUIRE(controller.tryHandleEvent(Event::CtrlP));
    REQUIRE(fixture.shell.inputDraft() == "true");
    CHECK_FALSE(renderQuickFilter(controller, fixture.shell, library).contains(expressionTitle));
    REQUIRE(controller.tryHandleEvent(Event::CtrlP));
    REQUIRE(fixture.shell.inputDraft() == "true");
    CHECK(renderQuickFilter(controller, fixture.shell, library).contains(expressionTitle));
    REQUIRE(controller.tryHandleEvent(Event::Escape));
    CHECK(library.filterDraft() == "true");
    CHECK(library.tracks().size() == 2);

    REQUIRE(controller.tryHandleEvent(Event::Character("F")));
    REQUIRE(controller.tryHandleEvent(Event::Character(" and false")));
    REQUIRE(controller.tryHandleEvent(Event::CtrlP));
    REQUIRE(controller.tryHandleEvent(Event::CtrlN));
    REQUIRE(controller.tryHandleEvent(Event::Escape));
    CHECK(fixture.runtime.views().trackListState(library.activeViewId()).filterExpression == "true and false");
  }

  TEST_CASE("EventController - debounce preserves an expression when its first token changes", "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    enterCommand(controller, R"(filter $title = "First")");
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("F")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Home));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("true and ")));
    REQUIRE(fixture.sleeperPtr->tryFireNext());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return library.filterDraft() == R"(true and $title = "First")"; }));
    CHECK(fixture.runtime.views().trackListState(library.activeViewId()).filterExpression ==
          R"(true and $title = "First")");
    CHECK(trackTitles(library) == std::vector<std::string>{"First"});
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(trackTitles(library) == std::vector<std::string>{"First"});
  }

  TEST_CASE("EventController - choosing the filter argument prefix keeps the palette open for text")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeFilterEvents(library, {});
    typeCommand(controller, "filter");
    REQUIRE(fixture.shell.commandCompletion());
    auto const& items = fixture.shell.commandCompletion()->items;
    REQUIRE(items.size() >= 2);
    REQUIRE(items[0].completion.insertText == "filter");
    REQUIRE(items[1].completion.insertText == "filter ");

    SECTION("keyboard selection")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    }

    SECTION("clicking the prefix row")
    {
      std::ignore = renderPalette(fixture, library);
      auto const& rows = fixture.hitRegions.completion.rows;
      REQUIRE(rows.size() >= 2);
      REQUIRE(controller.tryHandleEvent(clickBox(rows[1])));
    }

    CHECK(fixture.shell.inputMode() == ShellInputMode::Command);
    REQUIRE(fixture.shell.inputDraft() == "filter ");
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("Second")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(trackTitles(library) == std::vector<std::string>{"Second"});
  }

  TEST_CASE("EventController - returning to the original view cannot revive an edited filter", "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    auto const other = fixture.addList("Other");
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    enterCommand(controller, "filter First");
    auto const original = library.activeViewId();
    fixture.executor->drain();
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("F")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" draft")));
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
    REQUIRE(fixture.executor->queuedCount() == 0);
    REQUIRE(fixture.sleeperPtr->tryFire(0));
    REQUIRE(fixture.executor->tryWaitUntilQueued());
    openList(library, other);
    REQUIRE(library.navigateHistory(false));
    REQUIRE(library.activeViewId() == original);
    fixture.executor->drain();
    CHECK(library.filterDraft() == "First");
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(trackTitles(library) == std::vector<std::string>{"First"});
  }

  TEST_CASE("EventController - Quick Filter applies edited text after the debounce interval", "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("Second")));
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
    CHECK(fixture.sleeperPtr->call(0).delay == std::chrono::milliseconds{200});
    CHECK(library.filterDraft().empty());
    CHECK(fixture.refreshRequestCount == 0);

    REQUIRE(fixture.sleeperPtr->tryFire(0));
    REQUIRE(fixture.executor->tryDrainUntil([&library] { return library.filterDraft() == "Second"; }));
    REQUIRE(library.tracks().size() == 1);
    REQUIRE(library.selectedTrackRow() != nullptr);
    CHECK(library.selectedTrackRow()->title == "Second");
    CHECK(fixture.shell.isInputActive());
    CHECK(fixture.refreshRequestCount == 1);
  }

  TEST_CASE("EventController - a queued Quick Filter debounce cannot change the next view", "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    auto const other = fixture.addList("Other");
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.executor->drain();
    typeFilter(controller, ShellInputMode::QuickFilter, "First");
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
    REQUIRE(fixture.executor->queuedCount() == 0);
    REQUIRE(fixture.sleeperPtr->tryFire(0));
    REQUIRE(fixture.executor->tryWaitUntilQueued());

    openList(library, other);
    REQUIRE(library.filterDraft().empty());
    fixture.executor->drain();
    REQUIRE(fixture.shell.inputDraft() == "First");
    REQUIRE(library.filterDraft().empty());
    CHECK(fixture.refreshRequestCount == 0);
    REQUIRE(fixture.shell.isInputTouched());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(library.filterDraft().empty());
  }

  TEST_CASE("EventController - only a new Quick Filter edit can replace the next view's filter")
  {
    auto fixture = EventControllerFixture{true};
    auto const other = fixture.addList("Other");
    auto library = fixture.makeLibrary();
    auto query = StagedFilterQuery{};
    auto controller = fixture.makeFilterEvents(library, std::ref(query));
    openList(library, other);
    typeFilter(controller, ShellInputMode::QuickFilter, "Fi");
    REQUIRE(fixture.shell.isCommandCompletionPending());
    openList(library, rt::kAllTracksListId);
    library.setFilterDraft({.text = "Second"});
    REQUIRE(library.applyFilter());
    REQUIRE(trackTitles(library) == std::vector<std::string>{"Second"});
    auto expectedDraft = std::string_view{"Second"};
    auto expectedTitle = std::string_view{"Second"};

    SECTION("caret movement before Return does not retarget the draft")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowLeft));
      REQUIRE(fixture.shell.inputField().cursor() == 1);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    }

    SECTION("an outside press discards the stale draft")
    {
      fixture.hitRegions.inputPanel.box = {.x_min = 20, .x_max = 60, .y_min = 5, .y_max = 15};
      REQUIRE(controller.tryHandleEvent(
        ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 5, .y = 2})));
    }

    SECTION("typing in the new view makes the edited draft eligible for submission")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("r")));
      REQUIRE(fixture.shell.inputDraft() == "Fir");
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      expectedDraft = "Fir";
      expectedTitle = "First";
    }

    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(library.filterDraft() == expectedDraft);
    REQUIRE(library.tracks().size() == 1);
    CHECK(library.tracks()[0].title == expectedTitle);
  }

  TEST_CASE("EventController - Quick Filter hints follow the draft across workspace focus changes")
  {
    auto fixture = EventControllerFixture{true};
    auto const other = fixture.addList("Other");
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const render = [&](std::int32_t columns = 48)
    { return renderQuickFilter(controller, fixture.shell, library, columns); };
    auto const checkStalePanel = [&]
    {
      auto const panel = render();
      CHECK_FALSE(panel.contains("Enter"));
      CHECK_FALSE(panel.contains("Esc"));
      CHECK_FALSE(panel.contains("Tab"));
    };
    auto const switchAwayAndBack = [&](std::string filter)
    {
      auto const originalView = library.activeViewId();
      openList(library, other);
      REQUIRE(library.navigateHistory(false));
      REQUIRE(library.activeViewId() == originalView);
      library.setFilterDraft({.text = std::move(filter)});
      REQUIRE(library.applyFilter());
    };

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("/")));

    SECTION("an untouched draft can no longer clear the filter")
    {
      CHECK(render().contains("Enter clear filter"));
      switchAwayAndBack("Second");
      checkStalePanel();
      CHECK(render(80).contains("Ctrl+P/N history"));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.filterDraft() == "Second");
    }

    SECTION("the current view's error does not belong to an identical stale draft")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("$artist =")));
      switchAwayAndBack("$artist =");
      REQUIRE(library.filterError().contains("Filter error:"));
      CHECK_FALSE(render().contains("Filter error:"));
    }

    SECTION("only editing the text restores the apply hint without completion")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("Fr")));
      CHECK(render().contains("Enter apply text"));
      switchAwayAndBack("Second");
      checkStalePanel();
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowLeft));
      REQUIRE(fixture.shell.inputField().cursor() == 1);
      checkStalePanel();

      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("i")));
      REQUIRE(fixture.shell.inputDraft() == "Fir");
      CHECK(render().contains("Enter apply text"));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.filterDraft() == "Fir");
    }
  }

  TEST_CASE("EventController - backspacing Quick Filter to empty restores all tracks after debounce", "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("F")));
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
    REQUIRE(fixture.sleeperPtr->tryFire(0));
    REQUIRE(fixture.executor->tryDrainUntil([&library] { return library.filterDraft() == "F"; }));
    REQUIRE(library.tracks().size() == 1);
    REQUIRE(library.selectedTrackRow() != nullptr);
    CHECK(library.selectedTrackRow()->title == "First");
    CHECK(fixture.refreshRequestCount == 1);

    CHECK(controller.tryHandleEvent(ftxui::Event::Backspace));
    CHECK(fixture.shell.inputDraft().empty());
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(2));
    CHECK(fixture.refreshRequestCount == 1);
    REQUIRE(fixture.sleeperPtr->tryFire(1));
    REQUIRE(fixture.executor->tryDrainUntil([&library] { return library.filterDraft().empty(); }));

    CHECK(library.tracks().size() == 2);
    CHECK(fixture.shell.isInputActive());
    CHECK(fixture.refreshRequestCount == 2);
  }

  TEST_CASE("EventController - Quick Filter Enter accepts completion and cancels pending debounce", "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    fixture.addTrack(library::test::TrackSpec{.title = "First Love", .artist = "宇多田光"});
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library, defaultKeymapPlan(), {}, completeYuduo);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("yuduo")));
    REQUIRE(fixture.shell.commandCompletion());
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));

    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(library.filterDraft() == "\"宇多田光\"");
    REQUIRE(library.tracks().size() == 1);
    REQUIRE(library.selectedTrackRow() != nullptr);
    CHECK(library.selectedTrackRow()->artist == "宇多田光");
    CHECK(fixture.sleeperPtr->tryWaitForCancellation(0));
    CHECK_FALSE(fixture.sleeperPtr->tryFire(0));
  }

  TEST_CASE("EventController - Quick Filter Escape applies literal text instead of the selected completion",
            "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library, defaultKeymapPlan(), {}, completeYuduo);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("yuduo")));
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));

    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(library.filterDraft() == "yuduo");
    CHECK(fixture.sleeperPtr->tryWaitForCancellation(0));
  }

  TEST_CASE("EventController - Quick Filter Tab accepts completion and stays live", "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    fixture.addTrack(library::test::TrackSpec{.title = "First Love", .artist = "宇多田光"});
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library, defaultKeymapPlan(), {}, completeYuduo);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("yuduo")));
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));

    CHECK(controller.tryHandleEvent(ftxui::Event::Tab));
    CHECK(fixture.shell.isInputActive());
    CHECK(fixture.shell.inputDraft() == "\"宇多田光\"");
    REQUIRE(fixture.sleeperPtr->tryWaitForCancellation(0));
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(2));
    CHECK(fixture.refreshRequestCount == 0);

    REQUIRE(fixture.sleeperPtr->tryFire(1));
    REQUIRE(fixture.executor->tryDrainUntil([&library] { return library.filterDraft() == "\"宇多田光\""; }));
    REQUIRE(library.tracks().size() == 1);
    REQUIRE(library.selectedTrackRow() != nullptr);
    CHECK(library.selectedTrackRow()->artist == "宇多田光");
    CHECK(fixture.shell.isInputActive());
    CHECK(fixture.refreshRequestCount == 1);
  }

  TEST_CASE("EventController - pending filter input stays editable and submits according to its mode")
  {
    auto const mode = GENERATE(ShellInputMode::QuickFilter, ShellInputMode::Command);
    CAPTURE(mode);
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();
    auto query = StagedFilterQuery{};
    auto controller = fixture.makeFilterEvents(library, std::ref(query));
    typeFilter(controller, mode, "Fi");
    REQUIRE(fixture.shell.isCommandCompletionPending());
    REQUIRE_FALSE(fixture.shell.commandCompletion());
    CHECK(fixture.shell.commandCompletionSource() == CommandCompletionSource::Quick);
    auto const draft = fixture.shell.inputDraft();
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Tab));
    CHECK(fixture.shell.inputDraft() == draft);
    CHECK(fixture.shell.isCommandCompletionPending());

    SECTION("a closed draft ignores readiness and invalidation")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
      CHECK(library.filterDraft() == (mode == ShellInputMode::Command ? "" : "Fi"));
    }

    SECTION("Return after readiness but before paint submits the literal draft")
    {
      query.items = {quickSuggestion("First")};
      query.status = {};
      auto const calls = query.calls;
      REQUIRE(controller.tryMarkCompletionReady());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      controller.prepareCompletionFrame();
      CHECK(query.calls == calls);
      CHECK(library.filterDraft() == "Fi");
    }

    SECTION("automatic selection completes slash but does not override a complete filter command")
    {
      query.items = {quickSuggestion("First")};
      query.status = {};
      prepareReadyCompletion(controller);
      REQUIRE(fixture.shell.commandCompletion());
      CHECK_FALSE(fixture.shell.isCompletionNavigated());
      CHECK_FALSE(fixture.shell.isCommandCompletionPending());
      CHECK(fixture.shell.inputDraft() == draft);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.filterDraft() == (mode == ShellInputMode::Command ? "Fi" : "\"First\""));
    }

    SECTION("an explicit choice survives a reordered page and is submitted in either mode")
    {
      query.items = {quickSuggestion("Fifth"), quickSuggestion("First")};
      auto const calls = query.calls;
      REQUIRE(controller.tryMarkCompletionReady());
      CHECK_FALSE(controller.tryMarkCompletionReady());
      CHECK(query.calls == calls);
      controller.prepareCompletionFrame();
      controller.prepareCompletionFrame();
      CHECK(query.calls == calls + 1);
      REQUIRE(fixture.shell.isCommandCompletionPending());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      REQUIRE(fixture.shell.commandCompletionSelection() == 1);
      std::ranges::reverse(query.items);
      query.status = {};
      prepareReadyCompletion(controller);
      CHECK(fixture.shell.commandCompletionSelection() == 0);
      CHECK(fixture.shell.isCompletionNavigated());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.filterDraft() == "\"First\"");
    }

    auto const calls = query.calls;
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK_FALSE(controller.tryMarkCompletionReady());
    CHECK_FALSE(controller.tryInvalidateCompletion());
    CHECK(query.calls == calls);
    CHECK_FALSE(fixture.shell.commandCompletion());
    CHECK_FALSE(fixture.shell.isCommandCompletionPending());
  }

  TEST_CASE("EventController - queued Quick Filter edits cannot submit an unseen suggestion")
  {
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();
    auto query = StagedFilterQuery{};
    auto controller = fixture.makeFilterEvents(library, std::ref(query));
    typeFilter(controller, ShellInputMode::QuickFilter, "Fi");
    controller.prepareCompletionFrame();
    REQUIRE(fixture.shell.isCommandCompletionPending());
    REQUIRE_FALSE(fixture.shell.commandCompletion());
    REQUIRE(fixture.shell.inputField().cursor() == 2);
    query.items = {quickSuggestion("First")};
    query.status = {};
    REQUIRE(controller.tryMarkCompletionReady());
    REQUIRE_FALSE(fixture.shell.commandCompletion());
    auto const calls = query.calls;
    auto expectedDraft = std::string_view{"Fi"};

    SECTION("a caret round trip before paint keeps the literal draft")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowLeft));
      REQUIRE(fixture.shell.inputField().cursor() == 1);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowRight));
      REQUIRE(fixture.shell.inputField().cursor() == 2);
      REQUIRE(fixture.shell.inputDraft() == "Fi");
    }

    SECTION("another character changes the request before paint")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("r")));
      REQUIRE(fixture.shell.inputDraft() == "Fir");
      CHECK(query.calls == calls);

      SECTION("Return before paint submits only the edited text")
      {
        expectedDraft = "Fir";
      }

      SECTION("the next frame makes the suggestion for the current edit available")
      {
        controller.prepareCompletionFrame();
        CHECK(query.calls == calls + 1);
        CHECK(query.lastText == "Fir");
        CHECK(query.lastCursor == 3);
        REQUIRE_FALSE(fixture.shell.isCommandCompletionPending());
        REQUIRE(fixture.shell.commandCompletion());
        CHECK(fixture.shell.inputDraft() == "Fir");
        CHECK(library.filterDraft().empty());
        expectedDraft = "\"First\"";
      }
    }

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(library.filterDraft() == expectedDraft);
  }

  TEST_CASE("EventController - invalidation skips an empty Quick Filter but refreshes a literal miss")
  {
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();
    auto query = StagedFilterQuery{.status = {}};
    auto controller = fixture.makeFilterEvents(library, std::ref(query));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("/")));
    REQUIRE(fixture.shell.isCommandCompletionDefinitive());
    auto const calls = query.calls;
    CHECK_FALSE(controller.tryInvalidateCompletion());
    CHECK(query.calls == calls);
    CHECK(fixture.shell.isCommandCompletionDefinitive());

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("Fire")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Home));
    REQUIRE(fixture.shell.inputField().cursor() == 0);
    auto const callsAtHome = query.calls;
    CHECK_FALSE(controller.tryInvalidateCompletion());
    CHECK(query.calls == callsAtHome);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::End));
    REQUIRE(fixture.shell.isCommandCompletionDefinitive());
    REQUIRE_FALSE(fixture.shell.commandCompletion());
    query.items = {quickSuggestion("Firefly")};
    REQUIRE(controller.tryInvalidateCompletion());
    REQUIRE(fixture.shell.commandCompletion());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Tab));
    CHECK(fixture.shell.inputDraft() == "\"Firefly\"");
  }

  TEST_CASE("EventController - invalidation retires a final filter page without losing an explicit choice")
  {
    auto const navigate = GENERATE(false, true);
    CAPTURE(navigate);
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto query = StagedFilterQuery{
      .items = {quickSuggestion("Zhou Amber"), quickSuggestion("周杰倫")},
      .status = {},
    };
    auto controller = fixture.makeFilterEvents(library, std::ref(query));
    typeFilter(controller, ShellInputMode::Command, "zhou");
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(fixture.shell.isCompletionNavigated());
    CHECK_FALSE(controller.tryMarkCompletionReady());
    query.items.clear();
    query.status = rt::CompletionStatus::pending();
    REQUIRE(controller.tryInvalidateCompletion());
    REQUIRE_FALSE(fixture.shell.commandCompletion());
    REQUIRE(fixture.shell.isCommandCompletionPending());
    query.items = {quickSuggestion("Zhou Amber"), quickSuggestion("Zhou Violet")};
    prepareReadyCompletion(controller);
    REQUIRE(fixture.shell.commandCompletion());
    CHECK_FALSE(fixture.shell.isCompletionNavigated());
    CHECK(fixture.shell.inputDraft() == "filter zhou");

    if (navigate)
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    }

    query.items.push_back(quickSuggestion("周杰倫"));
    query.status = {};
    prepareReadyCompletion(controller);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(library.filterDraft() == (navigate ? "\"Zhou Violet\"" : "\"周杰倫\""));
  }

  TEST_CASE("EventController - readiness re-queries only the current filter command and focus")
  {
    auto fixture = EventControllerFixture{};
    auto const other = fixture.addList("Other");
    auto library = fixture.makeLibrary();
    auto query = StagedFilterQuery{};
    auto controller = fixture.makeFilterEvents(library, std::ref(query));
    typeFilter(controller, ShellInputMode::Command, "Fi");
    REQUIRE(fixture.shell.isCommandCompletionPending());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("r")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowLeft));
    auto expectedDraft = std::string_view{"filter Fir"};
    auto const calls = query.calls;
    query.items = {quickSuggestion("First")};
    query.status = {};

    SECTION("a notification from the earlier edit uses the new text and caret")
    {
      prepareReadyCompletion(controller);
      CHECK(query.calls == calls + 1);
      CHECK(query.lastText == "Fir");
      CHECK(query.lastCursor == 2);
      REQUIRE(fixture.shell.commandCompletion());
      CHECK_FALSE(controller.tryMarkCompletionReady());
      CHECK(query.calls == calls + 1);
    }

    SECTION("Tab after a queued edit accepts the new suggestion only after paint")
    {
      REQUIRE(controller.tryMarkCompletionReady());
      query.items = {quickSuggestion("Fiery")};
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("e")));
      REQUIRE(fixture.shell.inputDraft() == "filter Fier");
      CHECK(query.calls == calls);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Tab));
      REQUIRE(fixture.shell.inputDraft() == "filter Fier");
      CHECK(query.calls == calls);

      controller.prepareCompletionFrame();
      CHECK(query.calls == calls + 1);
      CHECK(query.lastText == "Fier");
      CHECK(query.lastCursor == 3);
      REQUIRE(fixture.shell.inputDraft() == "filter Fier");
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Tab));
      expectedDraft = "filter \"Fiery\"";
    }

    SECTION("switching to an expression is immediate but switching back still waits for paint")
    {
      REQUIRE(controller.tryMarkCompletionReady());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowLeft));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowLeft));
      CHECK(query.calls == calls);
      query.items = {rt::CompletionItem{.displayText = "$artist", .insertText = "$artist"}};
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("$")));
      REQUIRE(fixture.shell.commandCompletionSource() == CommandCompletionSource::Expression);
      REQUIRE(fixture.shell.commandCompletion());
      CHECK(query.calls == calls + 1);
      CHECK(query.lastText == "$Fir");
      CHECK(query.lastCursor == 1);

      query.items = {quickSuggestion("First")};
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Backspace));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowRight));
      REQUIRE(fixture.shell.isCommandCompletionPending());
      CHECK_FALSE(fixture.shell.commandCompletion());
      CHECK(query.calls == calls + 1);
      controller.prepareCompletionFrame();
      CHECK(query.calls == calls + 2);
      CHECK(query.lastText == "Fir");
      CHECK(query.lastCursor == 1);
      CHECK(fixture.shell.commandCompletion());
    }

    SECTION("a newer, already final edit ignores readiness from the pending edit")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::End));
      REQUIRE_FALSE(fixture.shell.isCommandCompletionPending());
      REQUIRE(fixture.shell.commandCompletion());
      query.items.clear();
      CHECK_FALSE(controller.tryMarkCompletionReady());
      controller.prepareCompletionFrame();
      CHECK(query.calls == calls + 1);
      CHECK(fixture.shell.commandCompletion());
    }

    SECTION("leaving and returning to the same list retires the request")
    {
      REQUIRE(controller.tryMarkCompletionReady());
      auto const generation = fixture.runtime.workspace().focusGeneration();
      openList(library, other);
      openList(library, rt::kAllTracksListId);
      REQUIRE(fixture.runtime.workspace().focusGeneration() != generation);
      controller.prepareCompletionFrame();
      CHECK_FALSE(controller.tryInvalidateCompletion());
      CHECK(query.calls == calls);
      CHECK_FALSE(fixture.shell.commandCompletion());
    }

    CHECK_FALSE(fixture.shell.isCommandCompletionPending());
    CHECK(fixture.shell.inputDraft() == expectedDraft);
  }

  TEST_CASE("EventController - stale filter readiness cannot replace a new command")
  {
    auto const readyBeforeSwitch = GENERATE(false, true);
    CAPTURE(readyBeforeSwitch);
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto query = StagedFilterQuery{};
    auto controller = fixture.makeFilterEvents(library, std::ref(query));
    typeFilter(controller, ShellInputMode::Command, "Fi");
    REQUIRE(fixture.shell.isCommandCompletionPending());

    if (readyBeforeSwitch)
    {
      REQUIRE(controller.tryMarkCompletionReady());
    }

    auto const calls = query.calls;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlU));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("detail")));
    REQUIRE(fixture.shell.commandCompletionSource() == CommandCompletionSource::Command);
    REQUIRE(fixture.shell.commandCompletion());
    CHECK_FALSE(controller.tryMarkCompletionReady());
    CHECK_FALSE(controller.tryInvalidateCompletion());
    controller.prepareCompletionFrame();
    CHECK(query.calls == calls);
    REQUIRE(fixture.shell.commandCompletion());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.shell.isDetailVisible());
  }

  TEST_CASE("EventController - library invalidation dismisses expressions without synchronous lookup")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto query = StagedFilterQuery{
      .items = {rt::CompletionItem{.displayText = "$artist", .insertText = "$artist"}},
      .status = {},
    };
    auto controller = fixture.makeFilterEvents(library, std::ref(query));
    typeFilter(controller, ShellInputMode::Command, "$ar");
    REQUIRE(fixture.shell.commandCompletion());
    REQUIRE(fixture.shell.commandCompletionSource() == CommandCompletionSource::Expression);
    auto const calls = query.calls;
    REQUIRE(controller.tryInvalidateCompletion());
    CHECK_FALSE(fixture.shell.commandCompletion());
    CHECK(fixture.shell.commandCompletionSource() == CommandCompletionSource::Inactive);
    CHECK_FALSE(controller.tryMarkCompletionReady());
    CHECK(query.calls == calls);
    CHECK(fixture.shell.inputDraft() == "filter $ar");
  }

  TEST_CASE("EventController - prepared Quick Filter pages refresh without restarting debounce", "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    auto& service = fixture.runtime.completion();
    service.enableQuickPreparation(std::unique_ptr<rt::CompletionAliasPolicy>{});
    auto completer = uimodel::TrackFilterCompleter{service};
    auto library = fixture.makeLibrary();
    auto controller =
      fixture.makeFilterEvents(library, std::bind_front(&uimodel::TrackFilterCompleter::query, &completer));
    bool frameRequested = false;
    auto const readySub = service.onQuickReady(
      [&]
      {
        if (controller.tryMarkCompletionReady())
        {
          frameRequested = true;
        }
      });
    auto const invalidatedSub =
      service.onQuickInvalidated([&controller] { std::ignore = controller.tryInvalidateCompletion(); });
    typeFilter(controller, ShellInputMode::QuickFilter, "Fir");
    REQUIRE(fixture.shell.isCommandCompletionPending());
    REQUIRE_FALSE(fixture.shell.commandCompletion());
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return frameRequested; }));
    REQUIRE_FALSE(fixture.shell.commandCompletion());
    controller.prepareCompletionFrame();
    REQUIRE_FALSE(fixture.shell.isCommandCompletionPending());
    REQUIRE(fixture.shell.commandCompletion());
    REQUIRE(fixture.shell.commandCompletion()->items.size() == 1);
    CHECK(fixture.shell.commandCompletion()->items.front().completion.insertText == "\"First\"");

    frameRequested = false;
    fixture.addTrack(library::test::TrackSpec{.title = "Firefly"});
    REQUIRE(fixture.executor->tryDrainUntil(
      [&]
      {
        if (std::exchange(frameRequested, false))
        {
          controller.prepareCompletionFrame();
        }

        auto const& result = fixture.shell.commandCompletion();
        return !fixture.shell.isCommandCompletionPending() && result && result->items.size() == 2;
      }));
    CHECK(std::ranges::is_permutation(fixture.shell.commandCompletion()->items,
                                      std::to_array<std::string_view>({"\"First\"", "\"Firefly\""}),
                                      {},
                                      [](CommandCompletionItem const& item) -> std::string_view
                                      { return item.completion.insertText; }));
    CHECK(fixture.shell.inputDraft() == "Fir");
    CHECK(library.filterDraft().empty());
    CHECK(fixture.sleeperPtr->callCount() == 1);
    REQUIRE(fixture.sleeperPtr->tryFire(0));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return library.filterDraft() == "Fir"; }));
    CHECK(std::ranges::is_permutation(trackTitles(library), std::to_array<std::string_view>({"First", "Firefly"})));
  }

  TEST_CASE("EventController - Quick Filter shows transient expression errors without posting notifications",
            "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("$artist =")));
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
    REQUIRE(fixture.sleeperPtr->tryFire(0));
    REQUIRE(fixture.executor->tryDrainUntil([&library] { return library.filterDraft() == "$artist ="; }));

    CHECK(fixture.shell.isInputActive());
    CHECK(library.filterError().contains("Filter error:"));
    CHECK(fixture.refreshRequestCount == 1);
    CHECK(fixture.runtime.notifications().feed().entries.empty());

    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.shell.isInputActive());

    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE(feed.entries.size() == 1);
    CHECK(feed.entries.back().severity == rt::NotificationSeverity::Warning);
    CHECK(std::get<std::string>(feed.entries.back().message).contains("Filter error:"));
  }

  TEST_CASE("EventController - teardown cancellation retires a pending Quick Filter debounce", "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("First")));
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));

    controller.cancelTransientInteractions();

    CHECK(fixture.sleeperPtr->tryWaitForCancellation(0));
    CHECK(library.filterDraft().empty());
  }

  TEST_CASE("EventController - destruction cancels a pending Quick Filter debounce", "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();

    {
      auto controller = fixture.makeEvents(library);
      CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
      CHECK(controller.tryHandleEvent(ftxui::Event::Character("First")));
      REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
    }

    CHECK(fixture.sleeperPtr->tryWaitForCancellation(0));
    CHECK(library.filterDraft().empty());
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
                                  i18n::MessageId const closedMessage)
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
                   i18n::MessageId::TuiPipelineClosed);
    }

    SECTION("output devices")
    {
      verifyToggle(ftxui::Event::Character("o"),
                   ftxui::Event::Character("o"),
                   Overlay::OutputDevices,
                   i18n::MessageId::TuiOutputClosed);
    }

    SECTION("presentations")
    {
      verifyToggle(ftxui::Event::Character("p"),
                   ftxui::Event::Character("p"),
                   Overlay::PresentationPanel,
                   i18n::MessageId::TuiViewsClosed);
    }

    SECTION("notification center")
    {
      fixture.runtime.notifications().post(
        rt::NotificationSeverity::Warning, "Partial import", rt::NotificationLifetime::pinned());
      verifyToggle(ftxui::Event::Character("n"),
                   ftxui::Event::Character("n"),
                   Overlay::Notifications,
                   i18n::MessageId::TuiNotificationsClosed);
    }

    SECTION("help closed with Escape")
    {
      verifyToggle(
        ftxui::Event::Character("?"), ftxui::Event::Escape, Overlay::Help, i18n::MessageId::TuiOverlayClosed);
    }

    SECTION("help closed with question mark")
    {
      verifyToggle(
        ftxui::Event::Character("?"), ftxui::Event::Character("?"), Overlay::Help, i18n::MessageId::TuiOverlayClosed);
    }

    SECTION("help closed with F1")
    {
      verifyToggle(ftxui::Event::F1, ftxui::Event::F1, Overlay::Help, i18n::MessageId::TuiOverlayClosed);
    }
  }

  TEST_CASE("EventController - output shortcut toggles the output overlay")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("o")));
    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("o")));
    CHECK(fixture.shell.overlay() == Overlay::None);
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

  TEST_CASE("EventController - notification x remains protocol-owned when there is nothing to dismiss")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto keymap = uimodel::KeymapModel{defaultKeymap()};
    keymap.applyOverrides({{"tui.shell.toggleNotifications", {"X"}}});
    auto const keymapPlan = KeymapPlan{keymap};
    auto controller = fixture.makeEvents(library, keymapPlan);
    fixture.shell.openOverlay(Overlay::Notifications);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(fixture.shell.overlay() == Overlay::Notifications);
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

  TEST_CASE("EventController - presentation shortcut toggles the views overlay closed")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("p")));
    CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("p")));
    CHECK(fixture.shell.overlay() == Overlay::None);
  }

  TEST_CASE("EventController - presentation shortcut selects track views")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("p")));
    CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);

    auto const albumsIndex = presentationIndex(library, rt::BuiltinPreset::Albums);
    REQUIRE(albumsIndex >= 0);
    CHECK(controller.tryHandleEvent(ftxui::Event::Home));

    for (std::int32_t index = 0; index < albumsIndex; ++index)
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    }

    CHECK(library.selectedPresentation() == albumsIndex);

    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(
      fixture.runtime.views().trackListState(library.activeViewId()).presentation.isPreset(rt::BuiltinPreset::Albums));
  }

  TEST_CASE("EventController - a custom view named Auto requires accepting its key")
  {
    auto fixture = EventControllerFixture{};
    auto& workspace = fixture.runtime.workspace();
    auto const id = rt::CustomPresetId{0xab};
    REQUIRE(workspace.addCustomPreset({.label = "Auto", .spec = {.presetId = id}}));
    auto library = fixture.makeLibrary();
    auto const complete = [&library, &workspace](std::string_view draft, std::size_t cursor, bool /*deferQuick*/)
    {
      return completeCommandDraft(
        library.textCatalog(), draft, cursor, {.customPresentations = workspace.customPresets()});
    };
    auto controller = fixture.makeEvents(library, defaultKeymapPlan(), complete);
    auto const pin = rt::TrackPresetId{rt::BuiltinPreset::Songs};
    fixture.listPresentations.setPresentationIdForList(rt::kAllTracksListId, pin);
    typeCommand(controller, "view auto");
    REQUIRE(fixture.shell.commandCompletion());

    SECTION("Return alone does not interpret the label as a preset key")
    {
      auto const before = library.activePresentation().presetId;
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.activePresentation().isPreset(before));
      CHECK(fixture.listPresentations.presentationIdForList(rt::kAllTracksListId) == pin);
      CHECK(lastNotification(fixture) == "Unknown view auto");
    }

    SECTION("Tab inserts the canonical key before Return pins the preset")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Tab));
      CHECK(fixture.shell.inputDraft() == "view 00000000000000ab");
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.activePresentation().isPreset(id));
      CHECK(fixture.listPresentations.presentationIdForList(rt::kAllTracksListId) == rt::TrackPresetId{id});
    }
  }

  TEST_CASE("EventController - rejected presentation choices preserve the All Tracks view and pin")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto const textCatalog = ao::test::messageCatalog("zh-Hans");
    fixture.presentationCatalog.setTextCatalog(textCatalog);
    fixture.activityStatusViewModel.setTextCatalog(textCatalog);
    library.setTextCatalog(textCatalog);
    auto controller = fixture.makeEvents(library);
    REQUIRE(library.currentListId() == rt::kAllTracksListId);

    // Replaying back leaves an exact active view different from its pin, and
    // exposes any rejected choice that accidentally truncates forward history.
    auto& workspace = fixture.runtime.workspace();
    fixture.listPresentations.setPresentationIdForList(rt::kAllTracksListId, rt::BuiltinPreset::Songs);
    auto const forwardPresentation = ao::test::requireValue(workspace.setActivePresentation(rt::BuiltinPreset::Songs));
    REQUIRE(library.navigateHistory(false));
    fixture.executor->drain();
    REQUIRE(library.activePresentation().isPreset(rt::BuiltinPreset::Albums));
    REQUIRE_FALSE(workspace.canGoBack());
    REQUIRE(workspace.canGoForward());
    auto const workspaceBefore = workspace.snapshot();
    auto const presentationBefore = library.activePresentation();
    auto const reason =
      i18n::requiredText(textCatalog, i18n::MessageId::TrackPresentationAllTracksManualOrderUnavailable);
    auto expectedMessage = std::string{reason};
    auto const renderPicker = [&]
    {
      constexpr std::int32_t kPanelColumns = 120;
      auto& hitRegions = fixture.hitRegions;
      return renderText(mousePanel(presentationPanel(textCatalog,
                                                     library.presentationEntries(),
                                                     library.activePresentation().presetId,
                                                     library.selectedPresentation(),
                                                     defaultKeymapPlan(),
                                                     &hitRegions.presentationRows,
                                                     kPanelColumns,
                                                     &fixture.shell.listSearch(),
                                                     &hitRegions.overlayPanel.navigationBox),
                                   hitRegions.overlayPanel),
                        kPanelColumns);
    };

    SECTION("the command reports the reason in activity status")
    {
      enterCommand(controller, "view list-order");
      CHECK_FALSE(fixture.shell.isInputActive());
    }

    SECTION("the keyboard picker shows the reason and stays open on confirmation")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("p")));
      REQUIRE(fixture.shell.overlay() == Overlay::PresentationPanel);
      highlightPresentation(controller, library, rt::BuiltinPreset::ListOrder);
      auto const selectedIndex = library.selectedPresentation();
      CHECK(renderPicker().contains(reason));

      CHECK(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);
      CHECK(library.selectedPresentation() == selectedIndex);
    }

    SECTION("clicking the rendered unavailable row leaves the picker open")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("p")));
      REQUIRE(fixture.shell.overlay() == Overlay::PresentationPanel);
      std::ignore = renderPicker();
      auto const& rows = fixture.hitRegions.presentationRows;
      auto const row = std::ranges::find(
        rows, rt::TrackPresetId{rt::BuiltinPreset::ListOrder}, &PresentationRowHitRegion::presentationId);
      REQUIRE(row != rows.end());

      CHECK(controller.tryHandleEvent(clickBox(row->box)));
      CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);
    }

    SECTION("the command rejects a malformed presentation key")
    {
      enterCommand(controller, "view missing-presentation");
      expectedMessage =
        i18n::requiredFormat(textCatalog, i18n::MessageId::TuiLibraryUnknownView, {{"id", "missing-presentation"}});
    }

    SECTION("the command reports an unregistered custom preset")
    {
      enterCommand(controller, "view fedcba9876543210");
      expectedMessage =
        i18n::requiredFormat(textCatalog, i18n::MessageId::TuiLibraryUnknownView, {{"id", "fedcba9876543210"}});
    }

    CHECK(fixture.activityStatusViewModel.viewState().compact.text == expectedMessage);
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    CHECK(feed.entries.back().severity == rt::NotificationSeverity::Info);
    CHECK(feed.entries.back().lifetime.kind() == rt::NotificationLifetimeKind::Transient);

    CHECK(library.activeViewId() == workspaceBefore.activeViewId);
    CHECK(library.activePresentation() == presentationBefore);
    CHECK(workspace.snapshot() == workspaceBefore);
    CHECK(fixture.listPresentations.presentationIdForList(rt::kAllTracksListId) ==
          rt::TrackPresetId{rt::BuiltinPreset::Songs});
    CHECK_FALSE(workspace.canGoBack());
    REQUIRE(workspace.canGoForward());
    REQUIRE(library.navigateHistory(true));
    CHECK(library.activePresentation() == forwardPresentation);
  }

  TEST_CASE("EventController - a presentation command for a closed view reports how to recover")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto& workspace = fixture.runtime.workspace();
    REQUIRE(workspace.closeView(library.activeViewId()));
    auto const closed = workspace.snapshot();
    REQUIRE(closed.openViews.empty());

    enterCommand(controller, "view list-order");

    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    auto const& warning = feed.entries.back();
    CHECK(warning.severity == rt::NotificationSeverity::Warning);
    CHECK(warning.lifetime.kind() == rt::NotificationLifetimeKind::History);
    CHECK(std::get<std::string>(warning.message) ==
          i18n::requiredText(library.textCatalog(), i18n::MessageId::TuiLibraryPresentationViewChanged));
    CHECK(workspace.snapshot() == closed);
    CHECK_FALSE(fixture.listPresentations.presentationIdForList(rt::kAllTracksListId));
  }

  TEST_CASE("EventController - a saved List can select and pin Manual Order")
  {
    auto fixture = EventControllerFixture{};
    auto const listId = fixture.addList("Saved");
    auto library = fixture.makeLibrary();
    auto const checkManualOrderEnabled = [&library](bool const enabled)
    {
      auto const& entries = library.presentationEntries();
      auto const entry =
        std::ranges::find(entries, rt::TrackPresetId{rt::BuiltinPreset::ListOrder}, &TrackPresentationNavEntry::id);
      REQUIRE(entry != entries.end());
      CHECK(entry->enabled == enabled);
    };
    REQUIRE(library.currentListId() == rt::kAllTracksListId);
    checkManualOrderEnabled(false);
    openList(library, listId);
    checkManualOrderEnabled(true);
    auto controller = fixture.makeEvents(library);
    REQUIRE_FALSE(library.activePresentation().isPreset(rt::BuiltinPreset::ListOrder));
    REQUIRE_FALSE(fixture.listPresentations.presentationIdForList(listId));

    SECTION("by command")
    {
      enterCommand(controller, "preset list-order");
      CHECK_FALSE(fixture.shell.isInputActive());
    }

    SECTION("by keyboard picker")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("p")));
      REQUIRE(fixture.shell.overlay() == Overlay::PresentationPanel);
      highlightPresentation(controller, library, rt::BuiltinPreset::ListOrder);
      CHECK(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(fixture.shell.overlay() == Overlay::None);
    }

    CHECK(library.currentListId() == listId);
    CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::ListOrder));
    CHECK(fixture.listPresentations.presentationIdForList(listId) == rt::TrackPresetId{rt::BuiltinPreset::ListOrder});
  }

  TEST_CASE("EventController - presentation navigation keys move within views")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("p")));
    CHECK(controller.tryHandleEvent(ftxui::Event::End));
    CHECK(library.selectedPresentation() == static_cast<std::int32_t>(library.presentationEntries().size()) - 1);

    CHECK(controller.tryHandleEvent(ftxui::Event::Home));
    CHECK(library.selectedPresentation() == 0);

    CHECK(controller.tryHandleEvent(ftxui::Event::PageDown));
    CHECK(library.selectedPresentation() == 10);

    CHECK(controller.tryHandleEvent(ftxui::Event::PageUp));
    CHECK(library.selectedPresentation() == 0);

    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowUp));
    CHECK(library.selectedPresentation() == 0);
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

  TEST_CASE("EventController - named playback commands route to transport actions")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    enterCommand(controller, "play");
    REQUIRE(fixture.tryWaitForPlayback(library.tracks()[library.selectedTrack()].id));
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == library.tracks()[library.selectedTrack()].id);

    REQUIRE(currentPlayback(fixture).transport.transport == audio::Transport::Playing);
    enterCommand(controller, "toggle");
    auto const paused = currentPlayback(fixture).transport;
    CHECK(paused.nowPlaying.trackId == library.tracks()[library.selectedTrack()].id);
    REQUIRE(paused.transport == audio::Transport::Paused);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(library.selectedTrackRow() != nullptr);
    auto const cursorTrack = library.selectedTrackRow()->id;
    REQUIRE(cursorTrack != paused.nowPlaying.trackId);
    fixture.observedPositionRevision = paused.positionRevision;
    enterCommand(controller, "play");
    REQUIRE(fixture.tryWaitForPlayback(cursorTrack));
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Playing);

    enterCommand(controller, "stop");
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == kInvalidTrackId);
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Idle);
  }

  TEST_CASE("EventController - output commands and mouse clicks select devices")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto& outputDevices = fixture.outputDevices;
    outputDevices.refresh();
    REQUIRE(outputDevices.viewState().rows.size() > 1);
    auto const outputRow = outputDevices.viewState().rows[1];
    auto& hitRegions = fixture.hitRegions;
    hitRegions.outputDeviceButtonBox = ftxui::Box{.x_min = 4, .x_max = 9, .y_min = 0, .y_max = 0};
    hitRegions.outputDeviceRows = {
      OutputDeviceRowHitRegion{
        .rowIndex = 1,
        .kind = outputRow.kind,
        .backendId = outputRow.backendId,
        .deviceId = outputRow.deviceId,
        .profileId = outputRow.profileId,
        .box = ftxui::Box{.x_min = 2, .x_max = 30, .y_min = 3, .y_max = 3},
      },
    };
    auto controller = fixture.makeEvents(library);

    auto const clickBadge = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 6, .y = 0};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickBadge)));
    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);

    auto const clickOrigin =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 0, .y = 0};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", clickOrigin)));
    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);

    auto const clickRow = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 3};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickRow)));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(currentPlayback(fixture).transport.output.selectedDevice.backendId == audio::BackendId{"test_backend"});

    enterCommand(controller, "output");
    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);

    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(currentPlayback(fixture).transport.output.selectedDevice.backendId == audio::BackendId{"test_backend"});
  }

  TEST_CASE("EventController - stale output row clicks keep the picker open")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto& outputDevices = fixture.outputDevices;
    outputDevices.refresh();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.outputDeviceRows = {
      OutputDeviceRowHitRegion{
        .rowIndex = 1,
        .kind = uimodel::OutputDeviceRow::Kind::DeviceProfile,
        .backendId = audio::BackendId{"stale_backend"},
        .deviceId = audio::DeviceId{"stale_device"},
        .profileId = audio::kProfileShared,
        .box = ftxui::Box{.x_min = 2, .x_max = 30, .y_min = 3, .y_max = 3},
      },
    };
    auto controller = fixture.makeEvents(library);

    fixture.shell.openOverlay(Overlay::OutputDevices);

    auto const clickRow = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 3};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickRow)));

    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);
    CHECK(currentPlayback(fixture).transport.output.selectedDevice.backendId == audio::BackendId{"test_backend"});
  }

  TEST_CASE("EventController - output selector handles page and boundary navigation keys")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider(rt::test::makePipeWireOutputStatus());
    auto library = fixture.makeLibrary();
    auto const& outputDevices = fixture.outputDevices;
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("o")));
    REQUIRE(fixture.shell.overlay() == Overlay::OutputDevices);
    REQUIRE(outputDevices.selectedRow() == 2);
    CHECK(outputDevices.viewState().rows[2].isActive);
    fixture.hitRegions.overlayPanel.navigationBox = {.x_min = 2, .x_max = 38, .y_min = 3, .y_max = 5};

    CHECK(controller.tryHandleEvent(ftxui::Event::PageDown));
    CHECK(outputDevices.selectedRow() == 3);
    CHECK(controller.tryHandleEvent(ftxui::Event::PageUp));
    CHECK(outputDevices.selectedRow() < 3);
    CHECK(controller.tryHandleEvent(ftxui::Event::End));
    CHECK(outputDevices.selectedRow() == 3);
    CHECK(controller.tryHandleEvent(ftxui::Event::Home));
    CHECK(outputDevices.selectedRow() == 0);
    CHECK(fixture.recordedOutputSelections.empty());
  }

  TEST_CASE("EventController - Enter leaves an unavailable output request unchanged until navigation")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto const available = currentPlayback(fixture).transport.output.selectedDevice;
    auto const* const missingId = GENERATE("node:missing", "");
    CAPTURE(missingId);
    auto const missing = audio::OutputDeviceSelection{
      .backendId = audio::kBackendPipeWire,
      .deviceId = audio::DeviceId{missingId},
      .profileId = audio::kProfileShared,
    };
    fixture.runtime.playback().commands().setOutputDevice(missing);
    fixture.executor->drain();
    REQUIRE(currentPlayback(fixture).transport.output.optPendingOutputSelection == missing);
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("o")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    fixture.executor->drain();

    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);
    CHECK(fixture.recordedOutputSelections.empty());
    CHECK(currentPlayback(fixture).transport.output.optPendingOutputSelection == missing);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    fixture.executor->drain();

    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(fixture.recordedOutputSelections == std::vector{available});
    CHECK_FALSE(currentPlayback(fixture).transport.output.optPendingOutputSelection);
  }

  TEST_CASE("EventController - output routing consent is explicit and stale picker actions do not write")
  {
    using RowKind = uimodel::OutputDeviceRow::Kind;
    auto fixture = EventControllerFixture{};
    auto status = rt::test::makePipeWireOutputStatus();
    status.devices.insert(
      status.devices.begin(), audio::Device{.isDefault = true, .backendId = audio::kBackendPipeWire});
    fixture.addReadyAudioProvider(std::move(status));
    auto const fixed = audio::OutputDeviceSelection{
      .backendId = audio::kBackendPipeWire,
      .deviceId = audio::DeviceId{"node:device1"},
      .profileId = audio::kProfileShared,
    };
    auto allowed = fixed;
    allowed.routingPolicy = audio::OutputRoutingPolicy::AllowSystemReroute;
    auto const systemDefault =
      audio::OutputDeviceSelection{.backendId = audio::kBackendPipeWire, .profileId = audio::kProfileShared};
    auto& commands = fixture.runtime.playback().commands();
    commands.setOutputDevice(fixed);
    fixture.executor->drain();
    REQUIRE(currentPlayback(fixture).transport.output.selectedDevice == fixed);

    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("o")));
    auto& picker = fixture.outputDevices;
    auto& hitRegions = fixture.hitRegions;
    auto const renderPicker = [&]
    {
      return renderText(outputDevicePanel(ao::test::englishMessageCatalog(),
                                          picker.viewState(),
                                          picker.selectedRow(),
                                          defaultKeymapPlan(),
                                          &hitRegions.outputDeviceRows,
                                          40,
                                          &hitRegions.overlayPanel.navigationBox),
                        40);
    };

    REQUIRE(renderPicker().contains("[ ] Let system use other outputs"));
    auto const policyHit =
      std::ranges::find(hitRegions.outputDeviceRows, RowKind::RoutingPolicy, &OutputDeviceRowHitRegion::kind);
    REQUIRE(policyHit != hitRegions.outputDeviceRows.end());
    auto const staleClick = clickBox(policyHit->box);

    SECTION("keyboard toggles the checkbox after navigating to it")
    {
      REQUIRE(picker.selectedRow() > policyHit->rowIndex);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Home));
      REQUIRE(picker.selectedRow() == policyHit->rowIndex);
      CHECK(fixture.recordedOutputSelections.empty());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    }

    SECTION("click toggles only the checkbox")
    {
      REQUIRE(controller.tryHandleEvent(staleClick));
    }

    fixture.executor->drain();
    REQUIRE(fixture.recordedOutputSelections == std::vector{allowed});
    CHECK(currentPlayback(fixture).transport.output.selectedDevice == allowed);
    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);

    // Replay the old unchecked mouse hit before another frame, even though the row index and tuple are unchanged.
    REQUIRE(controller.tryHandleEvent(staleClick));
    CHECK(fixture.recordedOutputSelections == std::vector{allowed});
    REQUIRE(renderPicker().contains("[x] Let system use other outputs"));

    commands.setOutputDevice(systemDefault);
    fixture.executor->drain();
    CHECK(std::ranges::none_of(
      picker.viewState().rows, [](auto const& row) { return row.kind == RowKind::RoutingPolicy; }));
    REQUIRE(controller.tryHandleEvent(staleClick));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.recordedOutputSelections == std::vector{allowed});
    CHECK(currentPlayback(fixture).transport.output.selectedDevice == systemDefault);
    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);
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

  TEST_CASE("EventController - clicking the soul button toggles playback")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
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

    REQUIRE(hitRegions.soulButtonBox.x_min < hitRegions.soulButtonBox.x_max);

    auto const clickSoulButton = ftxui::Mouse{
      .button = ftxui::Mouse::Left,
      .motion = ftxui::Mouse::Pressed,
      .x = hitRegions.soulButtonBox.x_min,
      .y = hitRegions.soulButtonBox.y_min,
    };
    REQUIRE(library.selectedTrack() == 0);
    REQUIRE(library.selectedTrackRow() != nullptr);
    auto const initialTrack = library.selectedTrackRow()->id;
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickSoulButton)));
    REQUIRE(fixture.tryWaitForPlayback(initialTrack));
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Playing);
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == initialTrack);

    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickSoulButton)));
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Paused);

    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickSoulButton)));
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Playing);
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == initialTrack);
  }

  TEST_CASE("EventController - playback is unavailable while the filter leaves no track cursor")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE_FALSE(library.tracks().empty());

    auto& actions = controller.playbackActions();
    REQUIRE(actions.isEnabled(uimodel::PlaybackCommand::PlayPause));
    library.setFilterDraft({.text = "No such track"});
    REQUIRE(library.applyFilter());
    REQUIRE(library.tracks().empty());
    CHECK_FALSE(actions.isEnabled(uimodel::PlaybackCommand::PlayPause));
    CHECK_FALSE(actions.isCapable(uimodel::PlaybackCommand::Play));
    auto const notificationsBeforePlay = notificationCount(fixture);
    CHECK_FALSE(actions.tryExecute(uimodel::PlaybackCommand::Play));
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == kInvalidTrackId);
    CHECK(notificationCount(fixture) == notificationsBeforePlay);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == kInvalidTrackId);
    CHECK(notificationCount(fixture) == notificationsBeforePlay + 1);
    CHECK(lastNotification(fixture) == "Playback control unavailable");

    library.setFilterDraft({});
    REQUIRE(library.applyFilter());
    REQUIRE(actions.isEnabled(uimodel::PlaybackCommand::PlayPause));
    auto const* selectedTrack = library.selectedTrackRow();
    REQUIRE(selectedTrack != nullptr);
    auto const trackId = selectedTrack->id;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
    REQUIRE(fixture.tryWaitForPlayback(trackId));
  }

  TEST_CASE("EventController - transport starts the track cursor rather than marks or a group boundary")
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
    REQUIRE(library.sections().size() == 2);
    auto const pairIt = std::ranges::find(library.sections(), std::size_t{2}, &TrackSection::rowCount);
    REQUIRE(pairIt != library.sections().end());
    library.setSelectedTrackIndex(static_cast<std::int32_t>(pairIt->rowBegin));
    REQUIRE(library.selectedTrackRow() != nullptr);
    auto const markedTrack = library.selectedTrackRow()->id;
    library.toggleFocusedMark();
    auto controller = fixture.makeEvents(library);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(library.selectedTrackRow() != nullptr);
    auto const cursorTrack = library.selectedTrackRow()->id;
    REQUIRE(cursorTrack != markedTrack);
    REQUIRE(cursorTrack != library.tracks().front().id);
    REQUIRE(library.selectedTrackIds() == std::vector{markedTrack});

    SECTION("Space starts the cursor")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
    }

    SECTION("Play starts the cursor directly")
    {
      auto& actions = controller.playbackActions();
      REQUIRE(actions.isCapable(uimodel::PlaybackCommand::Play));
      REQUIRE(actions.tryExecute(uimodel::PlaybackCommand::Play));
    }

    REQUIRE(fixture.tryWaitForPlayback(cursorTrack));
    CHECK(currentPlayback(fixture).transport.nowPlaying.sourceListId == library.currentListId());
  }

  TEST_CASE("EventController - primary play resumes its subject and offset while browsing another list")
  {
    auto fixture = EventControllerFixture{};
    auto const browsingList = fixture.addList("Other list");
    auto library = fixture.makeLibrary();
    auto const sourceList = library.currentListId();
    REQUIRE(browsingList != sourceList);
    prepareSeekablePlayback(fixture, library);
    auto controller = fixture.makeEvents(library);
    auto& playback = fixture.runtime.playback();
    auto const subject = playback.snapshot().transport.nowPlaying.trackId;
    auto const offset = playback.snapshot().transport.duration / 2;
    playback.commands().pause();
    playback.commands().seek(offset);
    REQUIRE(playback.snapshot().transport.elapsed == offset);
    REQUIRE(library.openList(browsingList));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(library.selectedTrackRow() != nullptr);
    auto const browsedTrack = library.selectedTrackRow()->id;
    REQUIRE(browsedTrack != subject);

    SECTION("Paused")
    {
      REQUIRE(playback.snapshot().transport.transport == audio::Transport::Paused);
    }

    SECTION("Restored")
    {
      REQUIRE(fixture.runtime.savePlaybackSession());
      playback.commands().stop();
      auto const restoredRes = fixture.runtime.restorePlaybackSession();
      REQUIRE(restoredRes);
      REQUIRE(restoredRes->restored);
      REQUIRE(playback.snapshot().transport.transport == audio::Transport::Idle);
    }

    REQUIRE(library.currentListId() == browsingList);
    REQUIRE(playback.snapshot().transport.nowPlaying.sourceListId == sourceList);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
    REQUIRE(fixture.executor->tryDrainUntil(
      [&] { return playback.snapshot().transport.transport == audio::Transport::Playing; }, std::chrono::seconds{10}));
    CHECK(playback.snapshot().transport.nowPlaying.trackId == subject);
    CHECK(playback.snapshot().transport.nowPlaying.sourceListId == sourceList);
    CHECK(playback.snapshot().transport.elapsed == offset);
    CHECK(library.currentListId() == browsingList);
    REQUIRE(library.selectedTrackRow() != nullptr);
    CHECK(library.selectedTrackRow()->id == browsedTrack);
  }

  TEST_CASE("EventController - unavailable transport command is gated and reported")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character(" ")));

    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Idle);
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    CHECK(feed.entries.back().severity == rt::NotificationSeverity::Warning);
    CHECK(std::get<std::string>(feed.entries.back().message) == "Playback control unavailable");
  }

  TEST_CASE("EventController - Space reports only start failure when the runtime filter excludes the cursor")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    // Commit the filter in the runtime, then press Space before the TUI sees the projection change.
    auto& views = fixture.runtime.views();
    auto const viewId = library.activeViewId();
    REQUIRE(views.setFilter(viewId, R"($title = "Second")"));
    auto const projectionPtr = ao::test::requireValue(views.findTrackListProjection(viewId));
    REQUIRE(projectionPtr->size() == 1);
    auto const* cursor = library.selectedTrackRow();
    REQUIRE(cursor != nullptr);
    REQUIRE_FALSE(projectionPtr->indexOf(cursor->id));
    REQUIRE(controller.playbackActions().isEnabled(uimodel::PlaybackCommand::PlayPause));
    auto const notificationsBefore = notificationCount(fixture);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));

    auto const transport = currentPlayback(fixture).transport;
    CHECK(transport.transport == audio::Transport::Idle);
    CHECK(transport.nowPlaying.trackId == kInvalidTrackId);
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE(feed.entries.size() == notificationsBefore + 1);
    auto const& warning = feed.entries.back();
    CHECK(warning.severity == rt::NotificationSeverity::Warning);
    CHECK(std::get<std::string>(warning.message) ==
          i18n::requiredText(library.textCatalog(), i18n::MessageId::TuiPlaybackStartFailed));
  }

  TEST_CASE("EventController - idle stop is a silent no-op")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("s")));

    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Idle);
    CHECK(fixture.runtime.notifications().feed().entries.empty());
  }

  TEST_CASE("EventController - space reports playback unavailable while the interrupted track waits for its output")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    REQUIRE_FALSE(library.tracks().empty());
    auto& playback = fixture.runtime.playback();
    auto& commands = playback.commands();
    auto const trackId = library.tracks()[0].id;
    REQUIRE(commands.startFromView(library.activeViewId(), trackId));
    REQUIRE(fixture.tryWaitForPlayback(trackId));
    auto controller = fixture.makeEvents(library);
    auto const selected = playback.snapshot().transport.output.selectedDevice;

    commands.setOutputDevice(selected.backendId, audio::DeviceId{"pending-device"}, selected.profileId);

    auto transport = playback.snapshot().transport;
    REQUIRE_FALSE(transport.ready);
    REQUIRE(transport.transport == audio::Transport::Paused);
    auto const notificationCount = fixture.runtime.notifications().feed().entries.size();

    CHECK(controller.tryHandleEvent(ftxui::Event::Character(" ")));

    transport = playback.snapshot().transport;
    CHECK(transport.transport == audio::Transport::Paused);
    CHECK(transport.nowPlaying.trackId == trackId);
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE(feed.entries.size() == notificationCount + 1);
    CHECK(std::get<std::string>(feed.entries.back().message) == "Playback control unavailable");
  }

  TEST_CASE("EventController - presentation mouse clicks open and select views")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    auto const albumsIndex = presentationIndex(library, rt::BuiltinPreset::Albums);
    REQUIRE(albumsIndex >= 0);
    hitRegions.presentationButtonBox = ftxui::Box{.x_min = 20, .x_max = 29, .y_min = 23, .y_max = 23};
    hitRegions.presentationRows = {
      PresentationRowHitRegion{
        .rowIndex = albumsIndex,
        .box = ftxui::Box{.x_min = 2, .x_max = 40, .y_min = 12, .y_max = 12},
        .presentationId = rt::BuiltinPreset::Albums,
      },
    };
    auto controller = fixture.makeEvents(library);

    auto const clickView =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 24, .y = 23};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickView)));
    CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);

    auto const clickRow = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 12};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickRow)));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(
      fixture.runtime.views().trackListState(library.activeViewId()).presentation.isPreset(rt::BuiltinPreset::Albums));
  }

  TEST_CASE("EventController - a stale presentation click does not select a replacement with the same label")
  {
    auto fixture = EventControllerFixture{};
    auto& workspace = fixture.runtime.workspace();
    auto const removedId = rt::CustomPresetId{1};
    auto const remainingId = rt::CustomPresetId{2};
    REQUIRE(workspace.addCustomPreset({.label = "Custom", .spec = {.presetId = removedId}}));
    REQUIRE(workspace.addCustomPreset({.label = "Custom", .spec = {.presetId = remainingId}}));
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("p")));
    REQUIRE(fixture.shell.overlay() == Overlay::PresentationPanel);

    auto const rowIndex = presentationIndex(library, removedId);
    REQUIRE(rowIndex >= 0);
    auto const box = ftxui::Box{.x_min = 2, .x_max = 40, .y_min = 12, .y_max = 12};
    fixture.hitRegions.presentationRows = {{.rowIndex = rowIndex, .box = box, .presentationId = removedId}};

    REQUIRE(workspace.removeCustomPreset(removedId));
    fixture.executor->drain();
    REQUIRE(presentationIndex(library, remainingId) == rowIndex);
    auto const before = library.activePresentation();
    auto const selectedIndex = library.selectedPresentation();

    CHECK(controller.tryHandleEvent(clickBox(box)));
    CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);
    CHECK(library.selectedPresentation() == selectedIndex);
    CHECK(library.activePresentation() == before);
    CHECK_FALSE(fixture.listPresentations.presentationIdForList(library.currentListId()));
  }

  TEST_CASE("EventController - notification shortcut opens available activity details")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto const& activityStatusViewModel = fixture.activityStatusViewModel;
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("n")));
    CHECK(fixture.shell.overlay() == Overlay::None);

    fixture.runtime.notifications().post(
      rt::NotificationSeverity::Warning, "Partial import", rt::NotificationLifetime::pinned());

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("n")));
    CHECK(fixture.shell.overlay() == Overlay::Notifications);
    REQUIRE(activityStatusViewModel.viewState().compact.dismissible);
    renderNotifications(fixture, controller);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(activityStatusViewModel.viewState().compact.kind == uimodel::ActivityStatusKind::Idle);
    CHECK(fixture.shell.overlay() == Overlay::Notifications);
    auto const pinned = renderNotifications(fixture, controller);
    CHECK_FALSE(pinned.text.contains("x hide"));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(activityStatusViewModel.viewState().detail.items.size() == 1);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("n")));
    CHECK(fixture.shell.overlay() == Overlay::None);
  }

  TEST_CASE("NotificationCenterPanel - unchanged summary text cannot dismiss a replacement before repaint")
  {
    auto executor = rt::test::InlineExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto notifications = rt::NotificationService{runtime, rt::NotificationFeedLimits{.maxEntries = 2}};
    auto const& catalog = ao::test::englishMessageCatalog();
    auto model = uimodel::ActivityStatusViewModel{notifications, catalog, [](auto const&) {}};
    auto panel = NotificationCenterPanel{};
    auto const post = [&](std::string message)
    { notifications.post(rt::NotificationSeverity::Warning, std::move(message), rt::NotificationLifetime::history()); };
    auto const paint = [&] { return renderElement(panel.render(catalog, model.viewState(), 64), 64, 12); };

    post("A");
    post("B");
    REQUIRE(paint().text.contains("2 warnings"));

    post("C");
    auto const& current = model.viewState();
    REQUIRE(current.detail.items.size() == 2);
    CHECK(current.detail.items[0].message == "C");
    CHECK(current.detail.items[1].message == "B");
    REQUIRE(current.compact.text == "2 warnings");

    panel.dismissFocused(model);
    CHECK(current.compact.text == "2 warnings");

    REQUIRE(paint().text.contains("2 warnings"));
    panel.dismissFocused(model);
    CHECK(current.compact.kind == uimodel::ActivityStatusKind::Idle);
    REQUIRE(current.detail.items.size() == 2);
    CHECK(current.detail.items[0].message == "C");
    CHECK(current.detail.items[1].message == "B");
  }

  TEST_CASE("EventController - notification focus follows the selected ID through insertions and skips pinned rows")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto& notifications = fixture.runtime.notifications();
    auto const& view = fixture.activityStatusViewModel.viewState();
    notifications.post(rt::NotificationSeverity::Warning, "First", rt::NotificationLifetime::history());
    notifications.post(rt::NotificationSeverity::Warning, "Pinned", rt::NotificationLifetime::pinned());
    notifications.post(rt::NotificationSeverity::Warning, "Second", rt::NotificationLifetime::history());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("n")));
    renderNotifications(fixture, controller);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("j")));
    renderNotifications(fixture, controller);
    notifications.post(rt::NotificationSeverity::Error, "New", rt::NotificationLifetime::history());
    renderNotifications(fixture, controller);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    REQUIRE(view.detail.items.size() == 3);
    CHECK(view.detail.items[0].message == "New");
    CHECK(view.detail.items[1].message == "Second");
    CHECK(view.detail.items[2].message == "Pinned");
    CHECK(view.compact.text == "New");

    auto const painted = renderNotifications(fixture, controller);
    auto const optNeighbor = findTextCells(painted.screen, "Second");
    REQUIRE(optNeighbor);
    checkInteractiveSurface(painted.screen.PixelAt(optNeighbor->x_min, optNeighbor->y_min));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("k")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowUp));
    renderNotifications(fixture, controller);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(view.compact.kind == uimodel::ActivityStatusKind::Idle);
    CHECK(view.detail.items.size() == 3);
    renderNotifications(fixture, controller);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    REQUIRE(view.detail.items.size() == 2);
    CHECK(view.detail.items.front().message == "Second");
    CHECK(notifications.feed().entries.size() == 4);
  }

  TEST_CASE("EventController - scrolling notifications preserves focus and only permits visible dismissal")
  {
    auto fixture = EventControllerFixture{};
    fixture.preferences.wheelStep = 1;
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const& view = fixture.activityStatusViewModel.viewState();

    for (std::int32_t index = 1; index <= 16; ++index)
    {
      fixture.runtime.notifications().post(
        rt::NotificationSeverity::Warning, std::format("Notice {}", index), rt::NotificationLifetime::history());
    }

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("n")));
    auto const initial = renderNotifications(fixture, controller);
    REQUIRE(initial.text.contains("x hide summary"));
    REQUIRE(view.compact.text == "16 warnings");
    REQUIRE(view.detail.items.size() == 16);

    SECTION("x waits until the newly focused notification is highlighted")
    {
      REQUIRE(initial.text.contains("Notice 16"));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("j")));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
      CHECK(view.compact.text == "16 warnings");
      REQUIRE(view.detail.items.size() == 16);

      auto const focused = renderNotifications(fixture, controller);
      auto const optRow = findTextCells(focused.screen, "Notice 16");
      REQUIRE(optRow);
      checkInteractiveSurface(focused.screen.PixelAt(optRow->x_min, optRow->y_min));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
      REQUIRE(view.detail.items.size() == 15);
      CHECK(view.detail.items.front().message == "Notice 15");
    }

    SECTION("PageDown disables dismissal until Home reveals the focused compact status")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::PageDown));
      auto const scrolled = renderNotifications(fixture, controller);
      CHECK_FALSE(scrolled.text.contains("Notice 16"));
      CHECK(scrolled.text.contains("j/k"));
      CHECK_FALSE(scrolled.text.contains("x hide"));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
      CHECK(view.compact.text == "16 warnings");
      CHECK(view.detail.items.size() == 16);

      REQUIRE(controller.tryHandleEvent(ftxui::Event::Home));
      auto const restored = renderNotifications(fixture, controller);
      CHECK(restored.text.contains("x hide summary"));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
      CHECK(view.compact.kind == uimodel::ActivityStatusKind::Idle);
      CHECK(view.detail.items.size() == 16);
    }

    SECTION("one wheel step moves the focused detail on screen without changing the dismissal target")
    {
      for (std::int32_t step = 0; step < 4; ++step)
      {
        REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("j")));
      }

      auto const focused = renderNotifications(fixture, controller);
      auto const optBefore = findTextCells(focused.screen, "Notice 13");
      REQUIRE(optBefore);
      auto const wheel = ftxui::Mouse{
        .button = ftxui::Mouse::WheelDown,
        .motion = ftxui::Mouse::Pressed,
        .x = optBefore->x_min,
        .y = optBefore->y_min,
      };
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", wheel)));
      auto const scrolled = renderNotifications(fixture, controller);
      auto const optAfter = findTextCells(scrolled.screen, "Notice 13");
      REQUIRE(optAfter);
      CHECK(optAfter->y_min == optBefore->y_min - 1);
      CHECK(scrolled.text.contains("x hide row"));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
      REQUIRE(view.detail.items.size() == 15);
      CHECK(view.detail.items[2].message == "Notice 14");
      CHECK(view.detail.items[3].message == "Notice 12");
      CHECK(view.compact.text == "15 warnings");
    }
  }

  TEST_CASE("EventController - notification dismissal cannot hide an unpainted update to the same report")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto& notifications = fixture.runtime.notifications();
    auto const& view = fixture.activityStatusViewModel.viewState();
    auto const report = rt::NotificationReportKey{"playback.skipped"};
    auto request = rt::NotificationRequest{
      .severity = rt::NotificationSeverity::Warning,
      .message = "Skipped one track",
      .lifetime = rt::NotificationLifetime::history(),
    };
    notifications.createOrUpdate(report, request);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("n")));
    renderNotifications(fixture, controller);
    notifications.post(rt::NotificationSeverity::Info, "Unrelated", rt::NotificationLifetime::history());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    REQUIRE(view.compact.kind == uimodel::ActivityStatusKind::Idle);
    auto const painted = renderNotifications(fixture, controller);
    auto const optRow = findTextCells(painted.screen, "Skipped one track");
    REQUIRE(optRow);

    request.message = "Skipped two tracks";
    notifications.createOrUpdate(report, request);
    REQUIRE(controller.tryHandleEvent(clickBox(*optRow)));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    REQUIRE(view.detail.items.size() == 1);
    CHECK(view.detail.items.front().message == "Skipped two tracks");
    renderNotifications(fixture, controller);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(view.detail.items.empty());
  }

  TEST_CASE("EventController - notification dismissal waits for a replacement compact status to be displayed")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto& notifications = fixture.runtime.notifications();
    auto const& view = fixture.activityStatusViewModel.viewState();
    notifications.post(rt::NotificationSeverity::Info, "Ready", rt::NotificationLifetime::history());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("n")));
    renderNotifications(fixture, controller);
    notifications.post(rt::NotificationSeverity::Info, "Ready", rt::NotificationLifetime::history());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(view.compact.text == "Ready");
    auto const painted = renderNotifications(fixture, controller);
    auto const optCompact = findTextCells(painted.screen, "Ready");
    REQUIRE(optCompact);
    REQUIRE(controller.tryHandleEvent(clickBox(*optCompact)));
    CHECK(view.compact.kind == uimodel::ActivityStatusKind::Idle);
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

  TEST_CASE("EventController - notification mouse targets hide only activity presentation")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto const& activityStatusViewModel = fixture.activityStatusViewModel;
    auto& notifications = fixture.runtime.notifications();
    notifications.post(rt::NotificationSeverity::Warning, "Other warning", rt::NotificationLifetime::history());
    notifications.post(rt::NotificationSeverity::Warning,
                       "Partial import: " + std::string(48, 'a') + " missing file",
                       rt::NotificationLifetime::history());
    auto const original = notifications.feed().entries;
    auto& hitRegions = fixture.hitRegions;
    hitRegions.activityStatusBox = ftxui::Box{.x_min = 0, .x_max = 24, .y_min = 23, .y_max = 23};
    auto controller = fixture.makeEvents(library);

    auto const clickActivity =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 8, .y = 23};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickActivity)));
    CHECK(fixture.shell.overlay() == Overlay::Notifications);

    auto const painted = renderNotifications(fixture, controller);
    auto const optContinuation = findTextCells(painted.screen, "missing file");
    REQUIRE(optContinuation);
    CHECK(controller.tryHandleEvent(clickBox(*optContinuation)));
    auto const& remaining = activityStatusViewModel.viewState().detail.items;
    REQUIRE(remaining.size() == 1);
    CHECK(remaining.front().message == "Other warning");
    CHECK(notifications.feed().entries == original);
  }

  TEST_CASE("EventController - Return resolves sort arguments against eligible completions")
  {
    using enum rt::TrackField;
    auto fixture = EventControllerFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Third", .year = 1990});
    auto library = fixture.makeLibrary();
    auto const presetId = rt::CustomPresetId{1};
    REQUIRE(fixture.runtime.workspace().addCustomPreset({
      .label = "Sort columns",
      .spec = {.presetId = presetId,
               .sortBy = {{.field = rt::TrackSortField::Title}},
               .visibleFields = {MovementNumber, Movement, Title, Year}},
    }));
    REQUIRE(library.setPresentation(presetId));
    auto const complete = [&library](std::string_view const draft, std::size_t const cursor, bool /*deferQuick*/)
    {
      auto const columns = library.sortableTrackColumns();
      return completeCommandDraft(library.textCatalog(), draft, cursor, {.sortableColumns = columns});
    };
    auto controller = fixture.makeEvents(library, defaultKeymapPlan(), complete);
    REQUIRE(trackTitles(library) == std::vector<std::string>{"First", "Second", "Third"});

    SECTION("an incomplete ID uses the highlighted eligible column")
    {
      typeCommand(controller, "sort yea");
      REQUIRE(fixture.shell.commandCompletion());
      REQUIRE(fixture.shell.commandCompletion()->items.front().completion.insertText == "year");
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK_FALSE(fixture.shell.isInputActive());
      CHECK(library.activePresentation().optColumnSort == rt::TrackColumnSort{.column = Year});
      CHECK(trackTitles(library) == std::vector<std::string>{"Third", "First", "Second"});
    }

    SECTION("an exact ID wins over a different implicit candidate")
    {
      typeCommand(controller, "sort MOVEMENT");
      REQUIRE(fixture.shell.commandCompletion());
      REQUIRE(fixture.shell.commandCompletion()->items.front().completion.insertText == "movement-number");
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.activePresentation().optColumnSort == rt::TrackColumnSort{.column = Movement});
    }

    SECTION("explicit navigation can override the exact typed ID")
    {
      typeCommand(controller, "sort MOVEMENT");
      REQUIRE(fixture.shell.commandCompletion());
      REQUIRE(fixture.shell.commandCompletion()->items.front().completion.insertText == "movement-number");
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowUp));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.activePresentation().optColumnSort == rt::TrackColumnSort{.column = MovementNumber});
    }

    SECTION("a nonexistent column without candidates still warns")
    {
      auto const before = notificationCount(fixture);
      typeCommand(controller, "sort nonexistent");
      REQUIRE_FALSE(fixture.shell.commandCompletion());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK_FALSE(fixture.shell.isInputActive());
      CHECK_FALSE(library.activePresentation().optColumnSort);
      REQUIRE(notificationCount(fixture) == before + 1);
      auto const warning = i18n::requiredFormat(
        library.textCatalog(), i18n::MessageId::TrackSortColumnUnavailable, {{"column", "nonexistent"}});
      CHECK(lastNotification(fixture) == warning);
    }

    SECTION("bare sort opens argument choices without sorting")
    {
      enterCommand(controller, "sort");
      CHECK(fixture.shell.isInputActive());
      CHECK(fixture.shell.inputDraft() == "sort ");
      REQUIRE(fixture.shell.commandCompletion());
      CHECK(fixture.shell.commandCompletion()->items.front().completion.insertText == "movement-number");
      CHECK_FALSE(library.activePresentation().optColumnSort);
    }
  }

  TEST_CASE("EventController - the sort command and a header click reverse the same column sort")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    REQUIRE(library.setPresentation(rt::BuiltinPreset::Songs));
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackTableBox = ftxui::Box{.x_min = 0, .x_max = 90, .y_min = 2, .y_max = 18};
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto controller = fixture.makeEvents(library);

    enterCommand(controller, "sort TITLE");
    CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::Songs));
    CHECK(library.activePresentation().optColumnSort == rt::TrackColumnSort{.column = rt::TrackField::Title});
    REQUIRE(library.tracks().size() == 2);
    CHECK(library.tracks().front().title == "First");
    CHECK(library.tracks().back().title == "Second");

    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 2};
    // Rows did not change, but this hit target still represents a header without the arrow.
    REQUIRE(hitRegions.trackTableRevision == library.trackRowsRevision());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    REQUIRE(library.tracks().front().title == "First");
    std::ignore = renderElement(trackTableView(library.textCatalog(),
                                               library.tracks(),
                                               library.selectedTrack(),
                                               kInvalidTrackId,
                                               library.activePresentation(),
                                               {
                                                 .resizeHandles = &hitRegions.trackColumnResizeHandles,
                                                 .tableBox = &hitRegions.trackTableBox,
                                                 .availableColumns = 90,
                                               }),
                                90,
                                8);
    auto const title =
      std::ranges::find(hitRegions.trackColumnResizeHandles, rt::TrackField::Title, &TrackColumnResizeHandle::field);
    REQUIRE(title != hitRegions.trackColumnResizeHandles.end());
    REQUIRE(controller.tryHandleEvent(clickBox(title->box)));
    REQUIRE(library.tracks().size() == 2);
    CHECK(library.tracks().front().title == "Second");
    CHECK(library.tracks().back().title == "First");
    CHECK(fixture.trackColumnResizePreview.layout.empty());

    auto const picker = renderText(presentationPanel(library.textCatalog(),
                                                     library.presentationEntries(),
                                                     library.activePresentation().presetId,
                                                     library.selectedPresentation(),
                                                     defaultKeymapPlan()),
                                   80);
    CHECK(lineIndexContaining(picker, "Songs") == 0);
    CHECK(picker.contains("* Songs"));
  }

  TEST_CASE("EventController - columns with the same sort key keep independent header directions")
  {
    using enum rt::TrackField;
    auto const columns =
      GENERATE((std::array{Movement, MovementNumber}), (std::array{TrackNumber, DisplayTrackNumber}));
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto const presetId = rt::CustomPresetId{1};
    REQUIRE(fixture.runtime.workspace().addCustomPreset({
      .label = "Paired columns",
      .spec = {.presetId = presetId, .visibleFields = {columns[0], columns[1]}},
    }));
    REQUIRE(library.setPresentation(presetId));
    auto& hitRegions = fixture.hitRegions;
    auto controller = fixture.makeEvents(library);

    auto const headerBox = [&hitRegions](rt::TrackField const field)
    {
      auto const it = std::ranges::find(hitRegions.trackColumnResizeHandles, field, &TrackColumnResizeHandle::field);
      REQUIRE(it != hitRegions.trackColumnResizeHandles.end());
      return it->box;
    };
    auto const renderTable = [&]
    {
      hitRegions.trackTableRevision = library.trackRowsRevision();
      return renderElement(trackTableView(library.textCatalog(),
                                          library.tracks(),
                                          library.selectedTrack(),
                                          kInvalidTrackId,
                                          library.activePresentation(),
                                          {
                                            .resizeHandles = &hitRegions.trackColumnResizeHandles,
                                            .tableBox = &hitRegions.trackTableBox,
                                            .availableColumns = 80,
                                          }),
                           80,
                           8);
    };
    auto const checkSort = [&](rt::TrackField const column, bool const ascending)
    {
      CHECK(library.activePresentation().optColumnSort ==
            rt::TrackColumnSort{.column = column, .ascending = ascending});
      auto const rendered = renderTable();
      auto const arrow = std::string_view{ascending ? "↑" : "↓"};
      auto const optArrow = findTextCells(rendered.screen, arrow);
      REQUIRE(optArrow);
      CHECK(headerBox(column).Contain(optArrow->x_min, optArrow->y_min));
      CHECK(rendered.text.find(arrow) == rendered.text.rfind(arrow));
      CHECK_FALSE(rendered.text.contains(ascending ? "↓" : "↑"));
    };

    CHECK_FALSE(renderTable().text.contains("↑"));
    REQUIRE(controller.tryHandleEvent(clickBox(headerBox(columns[1]))));
    checkSort(columns[1], true);
    REQUIRE(controller.tryHandleEvent(clickBox(headerBox(columns[1]))));
    checkSort(columns[1], false);

    enterCommand(controller, columns[0] == Movement ? "sort movement" : "sort track-number");
    checkSort(columns[0], true);
    REQUIRE(controller.tryHandleEvent(clickBox(headerBox(columns[1]))));
    checkSort(columns[1], true);
  }

  TEST_CASE("EventController - the painted Japanese Year header sorts on click and resizes on drag")
  {
    using ftxui::Mouse;
    auto fixture = EventControllerFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Third", .year = 1990});
    auto library = fixture.makeLibrary();
    auto const presetId = rt::CustomPresetId{1};
    REQUIRE(fixture.runtime.workspace().addCustomPreset({
      .label = "Year and Title",
      .spec = {.presetId = presetId,
               .sortBy = {{.field = rt::TrackSortField::Title}},
               .visibleFields = {rt::TrackField::Year, rt::TrackField::Title}},
    }));
    REQUIRE(library.setPresentation(presetId));
    auto controller = fixture.makeEvents(library);
    auto& hit = fixture.hitRegions;
    auto const catalog = ao::test::messageCatalog("ja");
    auto const renderTable = [&]
    {
      auto const layout = projectTerminalTrackColumnLayout(
        library.activePresentation(), fixture.trackColumnLayouts.layoutForList(library.currentListId()), 80);
      hit.trackTableRevision = library.trackRowsRevision();
      return renderElement(
        trackTableView(
          catalog,
          library.tracks(),
          library.selectedTrack(),
          kInvalidTrackId,
          library.activePresentation(),
          {.columnLayout = &layout, .resizeHandles = &hit.trackColumnResizeHandles, .tableBox = &hit.trackTableBox}),
        80,
        8);
    };
    auto const rendered = renderTable();
    auto const optLabel = findTextCells(rendered.screen, "年");
    auto const optRule = findTextCells(rendered.screen, "|");
    REQUIRE(optLabel);
    REQUIRE(optRule);
    REQUIRE_FALSE(hit.trackColumnResizeHandles.empty());
    auto const yearHeader = hit.trackColumnResizeHandles.front();
    REQUIRE(yearHeader.field == rt::TrackField::Year);
    CHECK(optLabel->x_min + 1 == yearHeader.box.x_max);
    CHECK(optRule->y_min == optLabel->y_min);
    auto const pointer = [&](Mouse::Motion const motion, std::int32_t const x)
    {
      return controller.tryHandleEvent(
        ftxui::Event::Mouse("", {.button = Mouse::Left, .motion = motion, .x = x, .y = optLabel->y_min}));
    };

    SECTION("either cell of the wide glyph accepts a stationary sort click")
    {
      auto const x = optLabel->x_min + GENERATE(0, 1);
      REQUIRE(pointer(Mouse::Pressed, x));
      CHECK_FALSE(library.activePresentation().optColumnSort);
      REQUIRE(pointer(Mouse::Released, x));
      CHECK(library.activePresentation().optColumnSort == rt::TrackColumnSort{.column = rt::TrackField::Year});
      CHECK(trackTitles(library) == std::vector<std::string>{"Third", "First", "Second"});
      CHECK(fixture.trackColumnLayouts.snapshot().empty());
    }

    SECTION("both the label and separator can start a resize without sorting")
    {
      auto const fromRule = GENERATE(false, true);
      auto const x = fromRule ? optRule->x_min : optLabel->x_min;

      if (fromRule)
      {
        REQUIRE(pointer(Mouse::Pressed, x));
        REQUIRE(pointer(Mouse::Released, x));
        CHECK_FALSE(library.activePresentation().optColumnSort);
        CHECK(fixture.trackColumnLayouts.snapshot().empty());
      }

      REQUIRE(pointer(Mouse::Pressed, x));
      REQUIRE(pointer(Mouse::Moved, x + 5));
      CHECK_FALSE(fixture.trackColumnResizePreview.layout.empty());
      CHECK(fixture.trackColumnLayouts.snapshot().empty());
      REQUIRE(pointer(Mouse::Released, x + 5));
      CHECK(fixture.trackColumnResizePreview.layout.empty());
      CHECK_FALSE(library.activePresentation().optColumnSort);
      CHECK(trackTitles(library) == std::vector<std::string>{"First", "Second", "Third"});
      renderTable();
      REQUIRE_FALSE(hit.trackColumnResizeHandles.empty());
      CHECK(hit.trackColumnResizeHandles.front().columns == yearHeader.columns + 5);
    }

    SECTION("returning to the label after dragging does not sort")
    {
      auto const x = optLabel->x_min + 1;
      REQUIRE(pointer(Mouse::Pressed, x));
      REQUIRE(pointer(Mouse::Moved, x + 5));
      REQUIRE(pointer(Mouse::Released, x));
      CHECK_FALSE(library.activePresentation().optColumnSort);
      CHECK(fixture.trackColumnLayouts.snapshot().empty());
    }
  }

  TEST_CASE("EventController - column resize previews then commits once on release")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto& columnLayouts = fixture.trackColumnLayouts;
    auto& resizePreview = fixture.trackColumnResizePreview;
    auto changedLists = std::vector<ListId>{};
    auto const changedSub =
      columnLayouts.signalChanged().connect([&](ListId const listId) noexcept { changedLists.push_back(listId); });
    auto controller = fixture.makeEvents(library);

    auto const pressEdge = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", pressEdge)));

    auto const moveRight = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 25, .y = 2};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", moveRight)));
    CHECK(resizePreview.target.listId == rt::kAllTracksListId);
    REQUIRE_FALSE(resizePreview.layout.empty());
    CHECK(columnLayouts.snapshot().empty());
    CHECK(changedLists.empty());

    auto const release = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 25, .y = 2};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));
    CHECK(resizePreview.layout.empty());
    REQUIRE(columnLayouts.snapshot().contains(rt::kAllTracksListId));
    REQUIRE(changedLists.size() == 1);
    CHECK(changedLists[0] == rt::kAllTracksListId);
    auto const committed = projectTerminalTrackColumnLayout(
      library.activePresentation(), columnLayouts.layoutForList(rt::kAllTracksListId), 100);
    auto const title = std::ranges::find(committed.columns, rt::TrackField::Title, &TerminalTrackColumn::field);
    REQUIRE(title != committed.columns.end());
    CHECK(title->columns == 25);

    auto const moveAfterRelease =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 30, .y = 2};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", moveAfterRelease)));
    CHECK(changedLists.size() == 1);
  }

  TEST_CASE("EventController - a same-list refresh hides the old column preview before more input")
  {
    using ftxui::Mouse;
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto const listId = library.currentListId();
    auto const rowsRevision = library.trackRowsRevision();
    auto const displayedLayout = [&]
    {
      auto const& layout = fixture.trackColumnResizePreview.layoutFor(library, fixture.trackColumnLayouts);
      return projectTerminalTrackColumnLayout(
        library.activePresentation(), layout, kTitleResizeHandle.availableColumns);
    };
    auto const original = displayedLayout();

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = Mouse::Left, .motion = Mouse::Pressed, .x = 20, .y = 2})));
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = Mouse::Left, .motion = Mouse::Moved, .x = 25, .y = 2})));
    REQUIRE(displayedLayout() != original);

    library.setFilterDraft({.text = "First"});
    REQUIRE(library.applyFilter());
    REQUIRE(library.currentListId() == listId);
    REQUIRE(library.trackRowsRevision() != rowsRevision);
    CHECK(displayedLayout() == original);

    CHECK_FALSE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = Mouse::Left, .motion = Mouse::Released, .x = 25, .y = 2})));
    CHECK(fixture.trackColumnLayouts.snapshot().empty());
  }

  TEST_CASE("EventController - column resize follows a terminal resize during the drag")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto const& columnLayouts = fixture.trackColumnLayouts;
    auto& resizePreview = fixture.trackColumnResizePreview;
    auto controller = fixture.makeEvents(library);

    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));

    hitRegions.trackColumnResizeHandles = {
      TrackColumnResizeHandle{
        .field = rt::TrackField::Title,
        .box = ftxui::Box{.x_min = 8, .x_max = 26, .y_min = 2, .y_max = 2},
        .columns = 26,
        .availableColumns = 130,
      },
    };
    auto const move = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 25, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", move)));
    auto const preview = projectTerminalTrackColumnLayout(
      library.activePresentation(), resizePreview.layout, hitRegions.trackColumnResizeHandles.front().availableColumns);
    auto const previewTitle = std::ranges::find(preview.columns, rt::TrackField::Title, &TerminalTrackColumn::field);
    REQUIRE(previewTitle != preview.columns.end());
    CHECK(previewTitle->columns == 25);

    auto const release = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 25, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));
    auto const committed = projectTerminalTrackColumnLayout(
      library.activePresentation(), columnLayouts.layoutForList(rt::kAllTracksListId), 130);
    auto const committedTitle =
      std::ranges::find(committed.columns, rt::TrackField::Title, &TerminalTrackColumn::field);
    REQUIRE(committedTitle != committed.columns.end());
    CHECK(committedTitle->columns == 25);
  }

  TEST_CASE("EventController - interrupted column drag does not swallow the next press")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto const& columnLayouts = fixture.trackColumnLayouts;
    auto const& resizePreview = fixture.trackColumnResizePreview;
    auto controller = fixture.makeEvents(library);

    auto const pressEdge = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", pressEdge)));
    auto const firstMove = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 30, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", firstMove)));
    REQUIRE_FALSE(resizePreview.layout.empty());

    auto const secondPress =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 2, .y = 8};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", secondPress)));
    CHECK(resizePreview.layout.empty());

    auto const staleMove = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 40, .y = 2};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", staleMove)));
    CHECK(columnLayouts.snapshot().empty());
  }

  TEST_CASE("EventController - list navigation rolls back an in-flight column preview")
  {
    auto fixture = EventControllerFixture{};
    auto const otherListId = fixture.addList("Other");
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto const& columnLayouts = fixture.trackColumnLayouts;
    auto const& resizePreview = fixture.trackColumnResizePreview;
    auto controller = fixture.makeEvents(library);
    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
    auto const move = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 28, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", move)));
    REQUIRE_FALSE(resizePreview.layout.empty());

    openList(library, otherListId);
    auto const release = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 28, .y = 2};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));

    CHECK(resizePreview.layout.empty());
    CHECK(columnLayouts.snapshot().empty());
  }

  TEST_CASE("EventController - committed column layouts remain scoped to their list")
  {
    auto fixture = EventControllerFixture{};
    auto const otherListId = fixture.addList("Other");
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto const& columnLayouts = fixture.trackColumnLayouts;
    auto controller = fixture.makeEvents(library);
    auto const resizeCurrentList = [&](std::int32_t const releaseX)
    {
      hitRegions.trackTableRevision = library.trackRowsRevision();
      auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
      auto const release =
        ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = releaseX, .y = 2};
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));
    };

    auto const allTracksPresentation = library.activePresentation();
    resizeCurrentList(25);
    openList(library, otherListId);
    CHECK(columnLayouts.layoutForList(otherListId).empty());
    resizeCurrentList(30);

    REQUIRE(columnLayouts.snapshot().size() == 2);
    auto const allTracks =
      projectTerminalTrackColumnLayout(allTracksPresentation, columnLayouts.layoutForList(rt::kAllTracksListId), 100);
    auto const other =
      projectTerminalTrackColumnLayout(library.activePresentation(), columnLayouts.layoutForList(otherListId), 100);
    auto const allTracksTitle =
      std::ranges::find(allTracks.columns, rt::TrackField::Title, &TerminalTrackColumn::field);
    auto const otherTitle = std::ranges::find(other.columns, rt::TrackField::Title, &TerminalTrackColumn::field);
    REQUIRE(allTracksTitle != allTracks.columns.end());
    REQUIRE(otherTitle != other.columns.end());
    CHECK(allTracksTitle->columns == 25);
    CHECK(otherTitle->columns == 30);
  }

  TEST_CASE("EventController - teardown rolls back an in-flight column preview")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto const& columnLayouts = fixture.trackColumnLayouts;
    auto const& resizePreview = fixture.trackColumnResizePreview;
    auto controller = fixture.makeEvents(library);
    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
    auto const move = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 28, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", move)));
    REQUIRE_FALSE(resizePreview.layout.empty());

    controller.cancelTransientInteractions();

    CHECK(resizePreview.layout.empty());
    CHECK(columnLayouts.snapshot().empty());
  }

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

  TEST_CASE("EventController - refreshed presentation rejects stale column resize gestures")
  {
    for (bool const refreshBeforePress : {true, false})
    {
      auto fixture = EventControllerFixture{};
      auto library = fixture.makeLibrary();
      auto controller = fixture.makeEvents(library);
      fixture.hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};

      if (refreshBeforePress)
      {
        REQUIRE(library.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
      }

      controller.tryHandleEvent(
        ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2}));

      if (!refreshBeforePress)
      {
        REQUIRE(library.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
      }

      controller.tryHandleEvent(
        ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 30, .y = 2}));
      CHECK(fixture.trackColumnLayouts.snapshot().empty());
      CHECK(fixture.trackColumnResizePreview.target.listId == kInvalidListId);
    }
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

  TEST_CASE("EventController - playback shortcuts update controls")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto controller = fixture.makeEvents(library);
    auto& playback = fixture.runtime.playback();
    auto& commands = playback.commands();
    auto const before = playback.snapshot().transport;

    commands.setVolume(0.50F);
    commands.setMuted(true);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("[")));
    CHECK(playback.snapshot().transport.elapsed == std::chrono::milliseconds{0});
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("]")));
    auto transport = playback.snapshot().transport;
    CHECK(transport.transport == audio::Transport::Playing);
    CHECK(transport.occurrenceId != before.occurrenceId);
    CHECK(transport.nowPlaying.trackId != before.nowPlaying.trackId);
    CHECK(transport.elapsed == std::chrono::milliseconds{0});

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("-")));
    transport = playback.snapshot().transport;
    CHECK(transport.volume.level < 0.50F);
    CHECK(transport.volume.muted);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("+")));
    transport = playback.snapshot().transport;
    CHECK(transport.volume.level > 0.49F);
    CHECK_FALSE(transport.volume.muted);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("s")));
    CHECK(playback.snapshot().transport.nowPlaying.trackId == kInvalidTrackId);
  }

  TEST_CASE("EventController - relative seek is inert without a known duration")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto& playback = fixture.runtime.playback();
    auto snapshots = std::vector<rt::PlaybackSnapshot>{};
    auto const snapshotSub = playback.events().onSnapshot([&snapshots](rt::PlaybackSnapshot const& snapshot) noexcept
                                                          { snapshots.push_back(snapshot); });

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("[")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("]")));

    CHECK(snapshots.empty());
    CHECK(playback.snapshot().transport.duration == std::chrono::milliseconds{0});
  }

  TEST_CASE("EventController - mouse click on seek rail previews then commits the target position")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& playback = fixture.runtime.playback();
    auto const duration = playback.snapshot().transport.duration;

    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto snapshots = std::vector<rt::PlaybackSnapshot>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto const snapshotSub = playback.events().onSnapshot([&snapshots](rt::PlaybackSnapshot const& snapshot) noexcept
                                                          { snapshots.push_back(snapshot); });
    auto controller = fixture.makeEvents(library);

    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 1};
    auto const release = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 20, .y = 1};

    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));

    REQUIRE(seekPreviews.size() == 1);
    CHECK(seekPreviews[0] == duration / 2);
    REQUIRE(snapshots.size() == 1);
    CHECK(snapshots[0].transport.elapsed == duration / 2);
  }

  TEST_CASE("EventController - mouse drag on seek rail clamps release outside the rail")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& playback = fixture.runtime.playback();
    auto const before = playback.snapshot().transport;
    auto const duration = before.duration;

    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto snapshots = std::vector<rt::PlaybackSnapshot>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto const snapshotSub = playback.events().onSnapshot([&snapshots](rt::PlaybackSnapshot const& snapshot) noexcept
                                                          { snapshots.push_back(snapshot); });
    auto controller = fixture.makeEvents(library);

    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 1};
    auto const dragOutside = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 99, .y = 1};
    auto const releaseOutside =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 99, .y = 1};

    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", dragOutside)));
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", releaseOutside)));

    REQUIRE(seekPreviews.size() == 2);
    CHECK(seekPreviews[0] == std::chrono::milliseconds{0});
    CHECK(seekPreviews[1] == duration);
    REQUIRE(snapshots.size() == 1);
    // Releasing at the clamped end completes the occurrence and advances the
    // view, rather than parking its decoder at the floored duration.
    CHECK(snapshots[0].transport.transport == audio::Transport::Playing);
    CHECK(snapshots[0].transport.occurrenceId != before.occurrenceId);
    CHECK(snapshots[0].transport.nowPlaying.trackId != before.nowPlaying.trackId);
    CHECK(snapshots[0].transport.elapsed == std::chrono::milliseconds{0});
    CHECK(snapshots[0].transport.duration == duration);
  }

  TEST_CASE("EventController - interrupting a seek drag ends its preview before handling the new press")
  {
    using ftxui::Mouse;
    auto const button = GENERATE(Mouse::Left, Mouse::WheelDown);
    auto fixture = EventControllerFixture{};
    fixture.preferences.wheelStep = 1;
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& playback = fixture.runtime.playback();
    playback.commands().pause();
    auto const before = playback.snapshot().transport;
    REQUIRE(library.tracks().size() == 2);
    auto& hit = fixture.hitRegions;
    hit.seekRailBox = {.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    hit.trackTableBox = {.x_min = 0, .x_max = 79, .y_min = 2, .y_max = 22};
    hit.trackRows = {
      {.id = library.tracks()[1].id, .rowIndex = 1, .box = {.x_min = 3, .x_max = 40, .y_min = 5, .y_max = 5}},
    };
    auto controller = fixture.makeEvents(library);
    REQUIRE(library.selectedTrack() == 0);

    auto previews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = playback.events().onSeekPreview([&](std::chrono::milliseconds const elapsed) noexcept
                                                            { previews.push_back(elapsed); });
    auto endedPreviews = std::vector<std::pair<rt::PlaybackOccurrenceId, std::int32_t>>{};
    auto const endedSub =
      playback.events().onSeekPreviewEnded([&](rt::PlaybackOccurrenceId const occurrenceId) noexcept
                                           { endedPreviews.emplace_back(occurrenceId, library.selectedTrack()); });

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = Mouse::Left, .motion = Mouse::Pressed, .x = 30, .y = 1})));
    REQUIRE(previews == std::vector{before.duration});
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = button, .motion = Mouse::Pressed, .x = 10, .y = 5})));
    REQUIRE(endedPreviews.size() == 1);
    CHECK(endedPreviews.front().first == before.occurrenceId);
    CHECK(endedPreviews.front().second == 0);
    CHECK(library.selectedTrack() == 1);

    CHECK_FALSE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = Mouse::Left, .motion = Mouse::Released, .x = 25, .y = 1})));
    CHECK(playback.snapshot().transport.finalSeekRevision == before.finalSeekRevision);
    CHECK(playback.snapshot().transport.elapsed == before.elapsed);
  }

  TEST_CASE("EventController - replacement makes a held seek inert until a fresh gesture")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& playback = fixture.runtime.playback();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto previews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&previews](std::chrono::milliseconds const elapsed) noexcept { previews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);
    auto const trackId = playback.snapshot().transport.nowPlaying.trackId;
    auto const firstOccurrenceId = playback.snapshot().transport.occurrenceId;

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 1})));
    REQUIRE(previews.size() == 1);
    REQUIRE(playback.commands().startFromView(library.activeViewId(), trackId));
    REQUIRE(fixture.tryWaitForPlayback(trackId));
    auto const replacement = playback.snapshot().transport;
    REQUIRE(replacement.occurrenceId != firstOccurrenceId);

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 30, .y = 1})));
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 30, .y = 1})));
    CHECK(previews.size() == 1);
    CHECK(playback.snapshot().transport.finalSeekRevision == replacement.finalSeekRevision);

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 1})));
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 20, .y = 1})));
    REQUIRE(previews.size() == 2);
    CHECK(playback.snapshot().transport.finalSeekRevision.value == replacement.finalSeekRevision.value + 1);
  }

  TEST_CASE("EventController - seek drag releases over the docked Lists pane")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& playback = fixture.runtime.playback();
    playback.commands().pause();
    auto const before = playback.snapshot().transport;
    fixture.hitRegions.navigationLayout = navigationGeometry(120, 0, true);
    fixture.hitRegions.navigation.panel.box = {.x_min = 0, .x_max = 25, .y_min = 2, .y_max = 15};
    fixture.hitRegions.seekRailBox = {.x_min = 30, .x_max = 50, .y_min = 18, .y_max = 18};
    auto previews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&previews](std::chrono::milliseconds const elapsed) noexcept { previews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 50, .y = 18})));
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 5, .y = 5})));
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 5, .y = 5})));

    CHECK(previews.size() == 2);
    CHECK(previews.back() == std::chrono::milliseconds{0});
    auto const released = playback.snapshot().transport;
    CHECK(released.finalSeekRevision.value == before.finalSeekRevision.value + 1);
    CHECK(released.elapsed == std::chrono::milliseconds{0});
    CHECK_FALSE(fixture.shell.isNavigationFocused());
    controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 50, .y = 18}));
    CHECK(previews.size() == 2);
    CHECK(playback.snapshot().transport.finalSeekRevision == released.finalSeekRevision);
  }

  TEST_CASE("EventController - teardown cancellation stabilizes an active seek drag")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& playback = fixture.runtime.playback();
    playback.commands().pause();
    auto const before = playback.snapshot().transport;
    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);
    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 30, .y = 1};
    auto const release = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 30, .y = 1};

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    REQUIRE(seekPreviews.size() == 1);
    CHECK(seekPreviews[0] == before.duration);
    CHECK(playback.snapshot().transport.finalSeekRevision == before.finalSeekRevision);

    controller.cancelTransientInteractions();

    auto const stabilized = playback.snapshot().transport;
    CHECK(stabilized.elapsed == before.elapsed);
    CHECK(stabilized.finalSeekRevision.value == before.finalSeekRevision.value + 1);
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));
    CHECK(playback.snapshot().transport.finalSeekRevision == stabilized.finalSeekRevision);
  }

  TEST_CASE("EventController - a stale seek target cannot seek a current track of unknown duration")
  {
    auto fixture = EventControllerFixture{};
    // A one-frame whole file has a zero-millisecond duration.
    auto const bytes = ao::test::wav::makeWav(ao::test::wav::Spec{
      .sampleRate = 44100,
      .audioData = std::vector<std::uint8_t>(2, 0x21),
    });
    auto const file = ao::test::TempFile{bytes, ".wav"};
    std::filesystem::copy_file(file.path, fixture.runtime.musicRoot() / "unknown.wav");
    auto const trackId = fixture.addTrack(library::test::TrackSpec{.title = "Unknown duration", .uri = "unknown.wav"});
    auto library = fixture.makeLibrary();
    fixture.addReadyAudioProvider();
    auto& playback = fixture.runtime.playback();
    REQUIRE(playback.commands().startFromView(library.activeViewId(), trackId));
    REQUIRE(fixture.tryWaitForPlayback(trackId));
    auto const before = playback.snapshot().transport;
    REQUIRE(before.occurrenceId.value != 0);
    REQUIRE(before.duration == std::chrono::milliseconds::zero());

    fixture.hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);

    CHECK_FALSE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 1})));
    CHECK_FALSE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 25, .y = 1})));
    CHECK(seekPreviews.empty());
    CHECK(playback.snapshot().transport.finalSeekRevision == before.finalSeekRevision);
  }

  TEST_CASE("EventController - modal overlays block seek rail mouse clicks")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = fixture.runtime.playback().events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);

    fixture.shell.openOverlay(Overlay::Help);
    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 1};

    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    CHECK(seekPreviews.empty());
  }

  TEST_CASE("EventController - text input blocks seek rail mouse clicks")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = fixture.runtime.playback().events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 1};

    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    CHECK(seekPreviews.empty());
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

  TEST_CASE("EventController - modal overlays cancel active seek rail drags")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto& playback = fixture.runtime.playback();
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);

    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 1};
    auto const drag = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 30, .y = 1};
    auto const release = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 30, .y = 1};

    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    REQUIRE(seekPreviews.size() == 1);
    CHECK(seekPreviews[0] == std::chrono::milliseconds{0});

    fixture.shell.openOverlay(Overlay::Help);
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", drag)));
    CHECK(seekPreviews.size() == 1);
    CHECK(playback.snapshot().transport.elapsed == std::chrono::milliseconds{0});

    fixture.shell.closeOverlay();
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));
    CHECK(seekPreviews.size() == 1);
  }

  TEST_CASE("EventController - current track shortcut reveals playback selection")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    REQUIRE(library.selectedTrack() == 0);
    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(library.selectedTrack() == 1);
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.tryWaitForPlayback(library.tracks()[1].id));
    REQUIRE(currentPlayback(fixture).transport.nowPlaying.trackId == library.tracks()[1].id);

    CHECK(controller.tryHandleEvent(ftxui::Event::Home));
    REQUIRE(library.selectedTrack() == 0);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("c")));
    fixture.executor->drain();
    CHECK(library.selectedTrack() == 1);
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
    CHECK(rendered.text.contains(i18n::requiredText(textCatalog, i18n::MessageId::SettingsTitle)));
    REQUIRE(controller.tryHandleEvent(clickBox(fixture.hitRegions.completion.rows.front())));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(fixture.settingsPtr->isActive());
  }

  TEST_CASE("EventController - Quick Filter clicks accept only the current painted suggestion")
  {
    auto fixture = EventControllerFixture{true};
    auto const other = fixture.addList("Other");
    auto library = fixture.makeLibrary();
    auto query = StagedFilterQuery{.items = {quickSuggestion("older")}};
    auto controller = fixture.makeFilterEvents(library, std::ref(query));
    typeFilter(controller, ShellInputMode::QuickFilter, "old");
    REQUIRE(fixture.shell.isCommandCompletionPending());
    auto const rendered = renderElement(mousePanel(quickFilterCompletionPanel(ao::test::englishMessageCatalog(),
                                                                              fixture.shell,
                                                                              defaultKeymapPlan(),
                                                                              controller.quickFilterPanelState(),
                                                                              60,
                                                                              &fixture.hitRegions.completion),
                                                   fixture.hitRegions.inputPanel),
                                        60,
                                        15);
    auto const optBox = findTextCells(rendered.screen, "older");
    REQUIRE(optBox);

    auto expectedDraft = std::string_view{"old"};

    SECTION("a matching partial row is usable before preparation finishes")
    {
      query.items.clear();
      query.status = {};
      expectedDraft = "\"older\"";
    }

    SECTION("only the draft changed, with the same live row, range and caret")
    {
      query.status = {};
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Backspace));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("e")));
      expectedDraft = "ole";
      REQUIRE(fixture.shell.commandCompletion());
      REQUIRE(fixture.shell.commandCompletion()->items.front().completion.insertText == "\"older\"");
    }

    SECTION("only the insertion at the painted row changed")
    {
      query.items.front().insertText = "\"oldest\"";
      query.status = {};
      prepareReadyCompletion(controller);
      REQUIRE(fixture.shell.commandCompletion());
      REQUIRE(fixture.shell.commandCompletion()->items.front().completion.insertText == "\"oldest\"");
    }

    SECTION("focus changed without a readiness notification or repaint")
    {
      openList(library, other);
      REQUIRE(fixture.shell.commandCompletion());
    }

    SECTION("Tab cannot activate a final row after focus changes either")
    {
      query.status = {};
      prepareReadyCompletion(controller);
      openList(library, other);
      REQUIRE(fixture.shell.commandCompletion());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Tab));
      CHECK_FALSE(fixture.shell.commandCompletion());
      CHECK(fixture.shell.inputDraft() == expectedDraft);
    }

    REQUIRE(controller.tryHandleEvent(clickBox(*optBox)));
    CHECK(fixture.shell.isInputActive());
    CHECK(fixture.shell.inputDraft() == expectedDraft);
    CHECK_FALSE(fixture.shell.isCommandCompletionPending());
    CHECK(library.filterDraft().empty());
  }

  TEST_CASE("EventController - one stable mode button cycles every playback preset")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto controller = fixture.makeEvents(library);
    auto mouse = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed};
    auto const expected = std::array{
      PlaybackModeChoice{.repeat = rt::RepeatMode::All},
      PlaybackModeChoice{.shuffle = rt::ShuffleMode::On},
      PlaybackModeChoice{.shuffle = rt::ShuffleMode::On, .repeat = rt::RepeatMode::All},
      PlaybackModeChoice{.repeat = rt::RepeatMode::One},
      PlaybackModeChoice{},
    };

    for (std::size_t index = 0; index < expected.size(); ++index)
    {
      auto const choice = expected[index];
      auto const state = currentPlayback(fixture).succession;
      auto const rendered = renderElement(
        playbackBar(
          library.textCatalog(),
          {.succession = &state, .playbackModeBox = &fixture.hitRegions.playbackModeBox, .terminalColumns = 80}),
        80,
        1);
      REQUIRE_FALSE(rendered.text.empty());
      auto const& box = fixture.hitRegions.playbackModeBox;
      REQUIRE(box.x_max - box.x_min + 1 == 6);

      if (index == 0)
      {
        mouse.x = box.x_max;
        mouse.y = box.y_min;
      }

      CHECK(box.Contain(mouse.x, mouse.y));
      mouse.motion = ftxui::Mouse::Moved;
      controller.tryHandleEvent(ftxui::Event::Mouse("", mouse));
      CHECK(controller.hoveredButton() == HoveredButton::PlaybackMode);
      mouse.motion = ftxui::Mouse::Pressed;
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
      fixture.executor->drain();
      CHECK(currentPlayback(fixture).succession.shuffle == choice.shuffle);
      CHECK(currentPlayback(fixture).succession.repeat == choice.repeat);
      CHECK(library.selectedTrack() == 0);
    }

    fixture.runtime.playback().commands().setShuffleMode(rt::ShuffleMode::On);
    fixture.runtime.playback().commands().setRepeatMode(rt::RepeatMode::One);
    fixture.executor->drain();
    auto const state = currentPlayback(fixture).succession;
    auto const rendered = renderElement(
      playbackBar(
        library.textCatalog(),
        {.succession = &state, .playbackModeBox = &fixture.hitRegions.playbackModeBox, .terminalColumns = 80}),
      80,
      1);
    REQUIRE(rendered.text.contains("SHF1"));
    auto const& box = fixture.hitRegions.playbackModeBox;
    REQUIRE(box.x_max - box.x_min + 1 == 6);
    REQUIRE(box.Contain(mouse.x, mouse.y));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    fixture.executor->drain();
    CHECK(currentPlayback(fixture).succession.shuffle == rt::ShuffleMode::Off);
    CHECK(currentPlayback(fixture).succession.repeat == rt::RepeatMode::Off);
  }

  TEST_CASE("EventController - mode clicks respect mouse preferences and foreground ownership")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto controller = fixture.makeEvents(library);
    fixture.hitRegions.playbackModeBox = {.x_min = 40, .x_max = 43, .y_min = 0, .y_max = 0};

    auto const checkModesUnchanged = [&fixture]
    {
      fixture.executor->drain();
      CHECK(currentPlayback(fixture).succession.shuffle == rt::ShuffleMode::Off);
      CHECK(currentPlayback(fixture).succession.repeat == rt::RepeatMode::Off);
    };

    for (auto const column : {40, 42})
    {
      auto mouse = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = column, .y = 0};
      fixture.preferences.mouseEnabled = false;
      controller.tryHandleEvent(ftxui::Event::Mouse("", mouse));
      checkModesUnchanged();
      fixture.preferences.mouseEnabled = true;
      mouse.button = ftxui::Mouse::Right;
      controller.tryHandleEvent(ftxui::Event::Mouse("", mouse));
      checkModesUnchanged();
      mouse.button = ftxui::Mouse::Left;
      mouse.motion = ftxui::Mouse::Released;
      controller.tryHandleEvent(ftxui::Event::Mouse("", mouse));
      checkModesUnchanged();
      mouse.motion = ftxui::Mouse::Moved;
      controller.tryHandleEvent(ftxui::Event::Mouse("", mouse));
      checkModesUnchanged();
      mouse.motion = ftxui::Mouse::Pressed;

      fixture.shell.toggleDetail();
      fixture.hitRegions.detailPanel.box = {.x_min = 0, .x_max = 79, .y_min = 0, .y_max = 10};
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
      checkModesUnchanged();
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("d")));
      fixture.shell.openOverlay(Overlay::Help);
      fixture.hitRegions.overlayPanel.box = {.x_min = 10, .x_max = 60, .y_min = 2, .y_max = 10};
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
      CHECK(fixture.shell.overlay() == Overlay::None);
      checkModesUnchanged();
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(":")));
      fixture.hitRegions.inputPanel.box = {.x_min = 10, .x_max = 60, .y_min = 2, .y_max = 10};
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
      CHECK_FALSE(fixture.shell.isInputActive());
      checkModesUnchanged();
    }
  }

  TEST_CASE("EventController - unavailable mode click preserves modes and reports the playback warning")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.hitRegions.playbackModeBox = {.x_min = 40, .x_max = 44, .y_min = 0, .y_max = 0};
    auto const beforeNotifications = fixture.runtime.notifications().feed().entries.size();

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 42, .y = 0})));
    fixture.executor->drain();

    auto const& playback = fixture.runtime.playback().snapshot();
    CHECK(playback.succession.shuffle == rt::ShuffleMode::Off);
    CHECK(playback.succession.repeat == rt::RepeatMode::Off);
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE(feed.entries.size() == beforeNotifications + 1);
    CHECK(feed.entries.back().severity == rt::NotificationSeverity::Warning);
    auto const* message = std::get_if<std::string>(&feed.entries.back().message);
    REQUIRE(message != nullptr);
    CHECK(*message == i18n::requiredText(library.textCatalog(), i18n::MessageId::TuiPlaybackControlUnavailable));
  }

  TEST_CASE("EventController - stale mode targets do not normalize an unrecognized mode")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    fixture.addReadyAudioProvider();
    fixture.executor->drain();
    auto controller = fixture.makeEvents(library);
    fixture.hitRegions.playbackModeBox = {.x_min = 40, .x_max = 44, .y_min = 0, .y_max = 0};
    auto& playback = fixture.runtime.playback();
    REQUIRE(playback.snapshot().transport.ready);

    for (auto const choice : {
           PlaybackModeChoice{.shuffle = static_cast<rt::ShuffleMode>(2)},
           PlaybackModeChoice{.repeat = static_cast<rt::RepeatMode>(3)},
         })
    {
      playback.commands().setPlaybackMode(choice.shuffle, choice.repeat);
      auto const before = playback.snapshot();
      REQUIRE(before.succession.shuffle == choice.shuffle);
      REQUIRE(before.succession.repeat == choice.repeat);

      REQUIRE(controller.tryHandleEvent(
        ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 42, .y = 0})));
      fixture.executor->drain();

      CHECK(playback.snapshot() == before);
    }
  }

  TEST_CASE("EventController - the mute command and shortcut preserve the volume level")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    fixture.addReadyAudioProvider();
    auto controller = fixture.makeEvents(library);
    auto& playback = fixture.runtime.playback();
    auto const level = GENERATE(0.5F, 1.0F);
    playback.commands().setVolume(level);
    REQUIRE_FALSE(playback.snapshot().transport.volume.muted);

    enterCommand(controller, "mute");
    CHECK(playback.snapshot().transport.volume.muted);
    CHECK(playback.snapshot().transport.volume.level == level);

    fixture.shell.openOverlay(Overlay::Help);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("M")));
    CHECK(fixture.shell.overlay() == Overlay::Help);
    CHECK_FALSE(playback.snapshot().transport.volume.muted);
    CHECK(playback.snapshot().transport.volume.level == level);
  }

  TEST_CASE("EventController - wheel and keyboard share the configured volume step across mute")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    fixture.preferences.volumePercent = 10;
    auto controller = fixture.makeEvents(library);
    auto& playback = fixture.runtime.playback();
    playback.commands().setVolume(1.0F);
    fixture.hitRegions.volumeBox = {.x_min = 70, .x_max = 79, .y_min = 0, .y_max = 0};
    auto mouse = ftxui::Mouse{.button = ftxui::Mouse::WheelDown, .motion = ftxui::Mouse::Pressed, .x = 75, .y = 0};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(playback.snapshot().transport.volume.level == 0.9F);

    mouse.button = ftxui::Mouse::Left;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(playback.snapshot().transport.volume.muted);
    CHECK(playback.snapshot().transport.volume.level == 0.9F);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("+")));
    CHECK_FALSE(playback.snapshot().transport.volume.muted);
    CHECK(playback.snapshot().transport.volume.level == 1.0F);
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

  TEST_CASE("EventController - moving the filter caret refreshes completion without rescheduling work", "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();
    auto query = StagedFilterQuery{.status = {}};
    auto controller = fixture.makeFilterEvents(library, std::ref(query));
    typeFilter(controller, ShellInputMode::QuickFilter, "First");
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowLeft));
    CHECK(query.lastCursor == 4);
    CHECK(fixture.sleeperPtr->callCount() == 1);
    REQUIRE(fixture.sleeperPtr->tryFire(0));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return library.filterDraft() == "First"; }));
    CHECK(fixture.shell.inputDraft() == "First");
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

  TEST_CASE("EventController - Quick Filter outside clicks keep literal text and cancel pending completion",
            "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library, defaultKeymapPlan(), {}, completeYuduo);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("/")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("yuduo")));
    REQUIRE(fixture.shell.commandCompletion());
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
    fixture.hitRegions.inputPanel.box = {.x_min = 20, .x_max = 60, .y_min = 5, .y_max = 15};
    fixture.hitRegions.completion.inputBox = {.x_min = 0, .x_max = 79, .y_min = 23, .y_max = 23};
    auto mouse = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 0, .y = 23};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(fixture.shell.isInputActive());
    mouse.y = 0;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(library.filterDraft() == "yuduo");
    CHECK(fixture.sleeperPtr->tryWaitForCancellation(0));
    CHECK_FALSE(fixture.sleeperPtr->tryFire(0));
  }

  TEST_CASE("EventController - outside clicks on untouched filter input preserve the applied filter")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    library.setFilterDraft({.text = "First"});
    REQUIRE(library.applyFilter());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("/")));
    fixture.hitRegions.inputPanel.box = {.x_min = 20, .x_max = 60, .y_min = 5, .y_max = 15};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse(
      "", ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 0, .y = 0})));
    CHECK_FALSE(fixture.shell.isInputActive());
    CHECK(library.filterDraft() == "First");
    REQUIRE(library.tracks().size() == 1);
    REQUIRE(library.selectedTrackRow() != nullptr);
    CHECK(library.selectedTrackRow()->title == "First");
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

  TEST_CASE("EventController - selection footer cancels a range while retaining the detail pane")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    library.toggleFocusedMark();
    auto const originalMarks = library.markedIds();
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("v")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    fixture.shell.toggleDetail();
    fixture.hitRegions.cancelSelectionBox = {.x_min = 20, .x_max = 40, .y_min = 23, .y_max = 23};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse(
      "", ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 25, .y = 23})));
    CHECK_FALSE(library.isVisualSelectionActive());
    CHECK(library.markedIds() == originalMarks);
    CHECK(fixture.shell.isDetailVisible());
  }

  TEST_CASE("EventController - browse overlays admit transport while retaining navigation and activation")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    prepareSeekablePlayback(fixture, library);
    auto const track = currentPlayback(fixture).transport.nowPlaying.trackId;

    for (auto const overlay : {
           Overlay::QualityPanel,
           Overlay::Help,
           Overlay::OutputDevices,
           Overlay::PresentationPanel,
           Overlay::Notifications,
         })
    {
      fixture.shell.openOverlay(overlay);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
      fixture.executor->drain();
      CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Paused);
      CHECK(fixture.shell.overlay() == overlay);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
      fixture.executor->drain();
      CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Playing);
      CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == track);
    }

    fixture.shell.openOverlay(Overlay::Help);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::F1));
    CHECK(fixture.shell.overlay() == Overlay::None);
  }

  TEST_CASE("EventController - text entry and editors own playback letters and space")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    prepareSeekablePlayback(fixture, library);
    fixture.shell.focusNavigation();
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("/")));

    for (auto const* value : {" ", "S", "r", ">"})
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(value)));
    }

    fixture.executor->drain();
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Playing);
    CHECK(currentPlayback(fixture).succession.shuffle == rt::ShuffleMode::Off);
    CHECK(currentPlayback(fixture).succession.repeat == rt::RepeatMode::Off);
    CHECK(library.navigation().search().matches(" Sr>"));
    CHECK_FALSE(library.navigation().search().matches("Other"));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("e")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("r")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
    fixture.executor->drain();
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Playing);
    CHECK(currentPlayback(fixture).succession.repeat == rt::RepeatMode::Off);
  }

  TEST_CASE("EventController - transport keys change the playback sequence without moving library focus")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const first = library.tracks()[0].id;
    auto const second = library.tracks()[1].id;
    prepareSeekablePlayback(fixture, library);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(">")));
    REQUIRE(fixture.tryWaitForPlayback(second));
    CHECK(library.selectedTrack() == 0);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowLeftCtrl));
    REQUIRE(fixture.tryWaitForPlayback(first));
    CHECK(library.selectedTrack() == 0);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("S")));
    fixture.executor->drain();
    CHECK(currentPlayback(fixture).succession.shuffle == rt::ShuffleMode::On);

    for (auto const repeat : {rt::RepeatMode::All, rt::RepeatMode::One, rt::RepeatMode::Off})
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("r")));
      fixture.executor->drain();
      CHECK(currentPlayback(fixture).succession.repeat == repeat);
    }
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

  TEST_CASE("EventController - quick tag key captures marks while go-to and input retain t")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    controller.tryHandleEvent(ftxui::Event::Character('g'));
    controller.tryHandleEvent(ftxui::Event::Character('t'));
    CHECK_FALSE(fixture.trackEditPtr->isActive());
    controller.tryHandleEvent(ftxui::Event::Escape);
    enterCommand(controller, "select all");
    controller.tryHandleEvent(ftxui::Event::Character('t'));
    REQUIRE(fixture.trackEditPtr->isActive());
    CHECK(fixture.trackEditPtr->activeEditor()->mode() == TrackEditorMode::Tags);
    CHECK(fixture.trackEditPtr->activeEditor()->targetCount() == library.tracks().size());
    controller.tryHandleEvent(ftxui::Event::Escape);
    CHECK_FALSE(fixture.trackEditPtr->isActive());
    enterCommand(controller, "select clear");
    enterCommand(controller, "tags");
    REQUIRE(fixture.trackEditPtr->isActive());
    CHECK(fixture.trackEditPtr->activeEditor()->targetCount() == 1);
    controller.tryHandleEvent(ftxui::Event::Escape);
    controller.tryHandleEvent(ftxui::Event::Character('/'));
    controller.tryHandleEvent(ftxui::Event::Character('t'));
    CHECK_FALSE(fixture.trackEditPtr->isActive());
  }
} // namespace ao::tui::test
