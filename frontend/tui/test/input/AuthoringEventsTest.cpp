// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/command/Command.h"
#include "tui/common/ListSearch.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/library/LibraryController.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/list/ListNavigationModel.h"
#include "tui/list/SmartListEditor.h"
#include "tui/preference/Preferences.h"
#include "tui/preference/SettingsEditor.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/edit/TrackEditController.h"
#include "tui/track/edit/TrackPropertiesEditor.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <cstddef>
#include <span>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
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

  TEST_CASE("EventController - order keys and commands move tracks and reset manual order")
  {
    auto fixture = EventControllerFixture{true};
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

    SECTION("order up moves the focused track or the marks when present")
    {
      auto const moveMark = GENERATE(false, true);
      CAPTURE(moveMark);

      if (moveMark)
      {
        enterCommand(controller, "select toggle");
        library.moveTrackSelection(-1);
        REQUIRE(library.tracks()[library.selectedTrack()].id == secondId);
        REQUIRE(library.markedIds() == std::unordered_set{firstId});
      }

      enterCommand(controller, "order up");
      REQUIRE(fixture.executor->tryDrainUntil([&fixture] { return notificationCount(fixture) == 2; }));

      CHECK(lastNotification(fixture) == "Moved 1 track in Manual Order.");
      CHECK(fixture.runtime.library().snapshot().listOrderTrackIds(listId) == std::vector{firstId, secondId});
    }

    SECTION("order reset forgets every position without changing marks")
    {
      auto const markCount = GENERATE(0, 1, 2);
      CAPTURE(markCount);
      auto marks = std::unordered_set<TrackId>{};

      if (markCount == 1)
      {
        enterCommand(controller, "select toggle");
        marks = {firstId};
      }
      else if (markCount == 2)
      {
        enterCommand(controller, "select all");
        marks = {firstId, secondId};
      }

      REQUIRE(library.markedIds() == marks);
      enterCommand(controller, "order reset");
      REQUIRE(fixture.executor->tryDrainUntil([&fixture] { return notificationCount(fixture) == 2; }));

      CHECK(lastNotification(fixture) == "Reset Manual Order and forgot 2 saved positions.");
      CHECK(fixture.runtime.library().snapshot().listOrderTrackIds(listId).empty());
      CHECK(library.markedIds() == marks);
    }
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
    REQUIRE(library.selectedTrack() == 1);
    controller.tryHandleEvent(ftxui::Event::Character("k"));
    CHECK(library.selectedTrack() == 0);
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

  TEST_CASE("EventController - a filtered All Tracks preview waits for membership to catch up with metadata")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    enterCommand(controller, R"(filter $title = "First")");
    REQUIRE(library.tracks().size() == 1);
    auto const edited = library.tracks()[0].id;
    auto const bindingRes = fixture.runtime.library().bindTrackTargets(std::span{&edited, std::size_t{1}});
    REQUIRE(bindingRes);
    rt::test::inspectBeforePublication(fixture.runtime,
                                       *fixture.executor,
                                       fixture.runtimeOwnerPtr->libraryCommands().updateMetadataAsync(
                                         *bindingRes, rt::MetadataPatch{.optTitle = "Edited"}),
                                       [&]
                                       {
                                         enterCommand(controller, "list from-filter");
                                         auto const* editor = fixture.listAuthoringPtr->activeEditor();
                                         REQUIRE(editor != nullptr);
                                         REQUIRE(editor->parentListId() == kInvalidListId);
                                         REQUIRE(editor->draft().expression == R"($title = "First")");
                                         REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("A")));
                                         CHECK(editor->previewTracks().empty());
                                         CHECK(editor->viewState().errorText.contains(i18n::requiredText(
                                           library.textCatalog(), i18n::SharedMessageId::LibraryBusyTryAgain)));
                                         CHECK_FALSE(editor->canSubmit());
                                         CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
                                         CHECK_FALSE(fixture.listAuthoringPtr->hasPendingSubmission());
                                       });

    auto const* editor = fixture.listAuthoringPtr->activeEditor();
    REQUIRE(editor != nullptr);
    CHECK_FALSE(editor->viewState().errorVisible);
    CHECK(editor->viewState().matchCount == 0);
    CHECK(editor->canSubmit());
    CHECK_FALSE(fixture.listAuthoringPtr->hasPendingSubmission());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !fixture.listAuthoringPtr->hasPendingSubmission(); }));
    auto const saved = fixture.runtime.library().snapshot().lists();
    REQUIRE(saved.size() == 1);
    CHECK(saved.front().expression == R"($title = "First")");
  }

  TEST_CASE("EventController - list from-filter saves the committed predicate rather than its Quick Filter spelling")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeFilterEvents(library, {});
    enterCommand(controller, "filter First");
    REQUIRE(library.filterDraft() == "First");
    auto const expression = fixture.runtime.views().trackListState(library.activeViewId()).filterExpression;
    REQUIRE_FALSE(expression.empty());
    REQUIRE(expression != "First");
    typeCommand(controller, "list from-filter");
    CHECK(controller.commandHint().empty());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    auto const* const editor = fixture.listAuthoringPtr->activeEditor();
    REQUIRE(editor != nullptr);
    CHECK(editor->mode() == ListEditorMode::New);
    CHECK_FALSE(editor->isDirty());
    CHECK(editor->parentListId() == kInvalidListId);
    CHECK(editor->draft().expression == expression);
    CHECK(editor->viewState().matchCount == 1);
    CHECK_FALSE(editor->canSubmit());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("A")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !fixture.listAuthoringPtr->hasPendingSubmission(); }));
    auto const saved = fixture.runtime.library().snapshot().lists();
    REQUIRE(saved.size() == 1);
    CHECK(saved.front().name == "A");
    CHECK(saved.front().expression == expression);
    CHECK(saved.front().parentId == kInvalidListId);
  }

  TEST_CASE("EventController - list from-filter explains why a missing, invalid or pending filter is unavailable")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeFilterEvents(library, {});

    auto message = i18n::requiredText(library.textCatalog(), i18n::TuiMessageId::ListFilterRequired);

    SECTION("no Quick Filter")
    {
      REQUIRE(library.filterDraft().empty());
    }

    SECTION("invalid expression")
    {
      enterCommand(controller, "filter $artist =");
      REQUIRE_FALSE(library.filterError().empty());
      message = library.filterError();
    }

    SECTION("a draft over an otherwise usable filter")
    {
      enterCommand(controller, "filter First");
      REQUIRE(library.filterForNewList());
      library.setFilterDraft({.text = "Second"});
    }

    typeCommand(controller, "list ");
    CHECK(controller.commandHint().empty());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    CHECK(controller.commandHint() == message);
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    CHECK(lastNotification(fixture) == message);
    CHECK(fixture.runtime.library().snapshot().lists().empty());
  }

  TEST_CASE("EventController - a rejected filter shortcut leaves the chooser open")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    enterCommand(controller, "lists");
    REQUIRE(fixture.shell.overlay() == Overlay::ListChooser);
    CHECK(controller.tryHandleEvent(ftxui::Event::Character('f')));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character('f')));
    CHECK(fixture.shell.overlay() == Overlay::ListChooser);
    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE(feed.entries.size() == 1);
    CHECK(feed.entries.front().lifetime.kind() == rt::NotificationLifetimeKind::Transient);
    CHECK(fixture.activityStatusViewModel.viewState().compact.text ==
          i18n::requiredText(library.textCatalog(), i18n::TuiMessageId::ListFilterRequired));
  }

  TEST_CASE("EventController - List creation distinguishes the highlighted row from the active filtered source")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const active = fixture.addList("Active");
    auto const other = fixture.addList("Other");
    openList(library, active);
    enterCommand(controller, R"(filter $title = "absent")");
    REQUIRE(library.tracks().empty());
    auto const chooser = GENERATE(false, true);
    CAPTURE(chooser);

    if (chooser)
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Character('l')));
      REQUIRE(fixture.shell.overlay() == Overlay::ListChooser);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    }
    else
    {
      fixture.shell.focusNavigation();
      library.navigation().reveal(other);
    }

    SECTION("blank draft follows the highlighted row")
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Character('N')));
      auto const* const editor = fixture.listAuthoringPtr->activeEditor();
      REQUIRE(editor != nullptr);
      CHECK(editor->parentListId() == other);
      CHECK(editor->draft().expression.empty());
    }

    SECTION("a Playlist follows the highlighted row without copying the active filter")
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Character('P')));
      auto const* const editor = fixture.listAuthoringPtr->activeEditor();
      REQUIRE(editor != nullptr);
      CHECK(editor->mode() == ListEditorMode::NewPlaylist);
      CHECK(editor->parentListId() == other);
      CHECK(editor->draft().expression.empty());
    }

    SECTION("the active filter belongs to its source even when no tracks match")
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Character('f')));
      auto const* const editor = fixture.listAuthoringPtr->activeEditor();
      REQUIRE(editor != nullptr);
      CHECK(editor->parentListId() == active);
      CHECK(editor->draft().expression == R"($title = "absent")");
      CHECK(editor->viewState().matchCount == 0);
      CHECK(editor->viewState().expressionValid);
    }

    SECTION("a List search owns all creation keys")
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Character('/')));
      CHECK(controller.tryHandleEvent(ftxui::Event::Character('N')));
      CHECK(controller.tryHandleEvent(ftxui::Event::Character('f')));
      CHECK(controller.tryHandleEvent(ftxui::Event::Character('P')));
      auto const& search = chooser ? fixture.shell.listSearch() : library.navigation().search();
      CHECK(search.query() == "NfP");
      CHECK_FALSE(fixture.listAuthoringPtr->isActive());
      return;
    }

    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    CHECK(library.currentListId() == active);
    CHECK(library.filterDraft() == R"($title = "absent")");
  }

  TEST_CASE("EventController - Lists does not advertise or steal custom bindings for creation keys")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto keymap = uimodel::KeymapModel{defaultKeymap()};
    auto const [bound, chord, remaining] = GENERATE(Catch::Generators::table<char, std::string, std::string>({
      {'N', "Shift+N", "f From filter  P Playlist"},
      {'f', "F", "N New  P Playlist"},
      {'P', "Shift+P", "N New  f From filter"},
    }));
    auto const all = GENERATE(false, true);
    CAPTURE(bound, all);
    auto const keys = all ? std::vector<std::string>{"Shift+N", "F", "Shift+P"} : std::vector{chord};
    keymap.applyOverrides({{"tui.shell.toggleListChooser", keys}});
    auto const plan = KeymapPlan{keymap};
    auto controller = fixture.makeEvents(library, plan);
    auto const hint = listCreationHint(library.textCatalog(), plan);
    enterCommand(controller, "filter First");
    enterCommand(controller, "lists");
    REQUIRE(fixture.shell.overlay() == Overlay::ListChooser);
    CHECK(controller.tryHandleEvent(ftxui::Event::Character(bound)));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK_FALSE(fixture.listAuthoringPtr->isActive());

    if (all)
    {
      CHECK(hint.empty());
      return;
    }

    CHECK(hint == remaining);
    enterCommand(controller, "lists");
    REQUIRE(fixture.shell.overlay() == Overlay::ListChooser);
    CHECK(controller.tryHandleEvent(ftxui::Event::Character(bound == 'N' ? 'f' : 'N')));
    CHECK(fixture.listAuthoringPtr->isActive());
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
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("v")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("j")));
    REQUIRE(library.isVisualSelectionActive());
    auto const captured = library.selectedTrackIds();
    REQUIRE(captured.size() == 2);

    enterCommand(controller, "list edit");

    REQUIRE(fixture.listAuthoringPtr->isActive());
    CHECK(fixture.listAuthoringPtr->activeEditor()->editListId() == listId);
    CHECK_FALSE(library.isVisualSelectionActive());
    CHECK(library.selectedTrackIds() == captured);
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
    auto const playlist = GENERATE(false, true);
    CAPTURE(playlist);
    auto const originalPins = fixture.listPresentations.snapshot();
    auto pinChanges = std::vector<ListId>{};
    auto const sub = fixture.listPresentations.signalChanged().connect([&](ListId id) { pinChanges.push_back(id); });

    REQUIRE(fixture.executor->queuedCount() == 0);
    // Queue the order's initial callback before starting the save. Draining
    // that callback admits the order write before the save can reach the lane.
    CHECK(controller.tryHandleEvent(ftxui::Event::Special("\x1b[1;3B")));
    REQUIRE(fixture.executor->tryWaitUntilQueuedCount(1));
    REQUIRE(fixture.executor->queuedCount() == 1);
    enterCommand(controller, playlist ? "playlist new" : "list edit");
    REQUIRE(fixture.listAuthoringPtr->activeEditor() != nullptr);
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("x")));

    if (playlist)
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlU));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("tour")));
    }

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
    CHECK(editor->draft().name == (playlist ? "x" : "Manualx"));
    CHECK(fixture.listPresentations.snapshot() == originalPins);
    CHECK(pinChanges.empty());
    CHECK(library.currentListId() == listId);
    CHECK(fixture.runtime.library().snapshot().lists().size() == 1);
    CHECK(fixture.runtime.library().snapshot().listNode(listId)->name == "Manual");

    if (playlist)
    {
      CHECK(editor->draft().expression == "#tour");
    }

    // The ordinary Save key retries it once the library is free.
    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !fixture.listAuthoringPtr->hasPendingSubmission(); }));
    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    CHECK(fixture.runtime.library().snapshot().listNode(listId)->name == (playlist ? "Manual" : "Manualx"));
    CHECK(fixture.runtime.library().snapshot().listOrderTrackIds(listId) == std::vector{secondId, firstId});

    if (playlist)
    {
      auto const lists = fixture.runtime.library().snapshot().lists();
      REQUIRE(lists.size() == 2);
      auto const& created = lists.back();
      CHECK(created.parentId == listId);
      CHECK(created.expression == "#tour");
      CHECK(pinChanges == std::vector{created.id});
      CHECK(library.currentListId() == created.id);
      auto const optPin = fixture.listPresentations.presentationIdForList(created.id);
      REQUIRE(optPin);
      CHECK(*optPin == rt::TrackPresetId{rt::BuiltinPreset::ListOrder});
    }
  }

  TEST_CASE("EventController - list authoring refuses the virtual All Tracks target")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("v")));
    enterCommand(controller, "list edit");

    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    CHECK(std::get<std::string>(feed.entries.back().message) == "All Tracks cannot be edited or deleted");

    CHECK(library.isVisualSelectionActive());
    controller.tryHandleEvent(ftxui::Event::Character("j"));
    CHECK(library.markedIds().size() == 2);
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
