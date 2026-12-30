// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/list/ListAuthoringController.h"

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/list/SmartListEditor.h"
#include "tui/test/support/ListAuthoringControllerTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/TrackSelection.h"
#include <ao/CoreIds.h>
#include <ao/async/Subscription.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WritableTagList.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/rt/source/TrackSourceCache.h>
#include <ao/rt/source/TrackSourceDelta.h>
#include <ao/rt/source/TrackSourceLease.h>
#include <ao/uimodel/library/list/SmartListEditing.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    ftxui::Event pressAt(ftxui::Screen const& screen, std::string_view const label)
    {
      auto const optBox = findTextCells(screen, label);
      REQUIRE(optBox);
      return ftxui::Event::Mouse(
        "", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = optBox->x_min, .y = optBox->y_min});
    }

    void typeText(ListAuthoringController& controller, std::string_view const text)
    {
      controller.tryHandleEvent(ftxui::Event::Character(text));
    }

    /// Focuses the editor's field at @p index, counting from the Name row.
    void focusField(ListAuthoringController& controller, std::size_t const index)
    {
      for (std::size_t step = 0; step < 50; ++step)
      {
        controller.tryHandleEvent(ftxui::Event::ArrowUp);
      }

      for (std::size_t step = 0; step < index; ++step)
      {
        controller.tryHandleEvent(ftxui::Event::ArrowDown);
      }
    }

    /// Types @p name over the Name field, which is what makes Submit admissible.
    void draftNamedList(ListAuthoringController& controller, std::string_view const name)
    {
      focusField(controller, 0);

      for (std::size_t step = 0; step < 64; ++step)
      {
        controller.tryHandleEvent(ftxui::Event::Backspace);
      }

      typeText(controller, name);
    }
  } // namespace

  TEST_CASE("ListAuthoringController - opens a new editor parented from the target")
  {
    auto fixture = AuthoringFixture{};
    [[maybe_unused]] auto const trackId = fixture.addTrack({.title = "Roadsongs", .uri = "road.flac"});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenNew(rt::kAllTracksListId));
    REQUIRE(controller.activeEditor() != nullptr);

    auto const* const editor = controller.activeEditor();
    CHECK(editor->mode() == ListEditorMode::New);
    CHECK(editor->parentListId() == kInvalidListId);
    CHECK(editor->editListId() == kInvalidListId);
    CHECK_FALSE(editor->isDirty());
    CHECK(fixture.refreshCount > 0);

    CHECK(editor->viewState().isAllTracks);
    CHECK(editor->viewState().matchCount == 1);
    CHECK(editor->viewState().previewStatusText == "Showing all tracks: 1");
    REQUIRE(editor->previewTracks().size() == 1);
    CHECK(editor->previewTracks().front() == "Roadsongs - Artist (Album)");
  }

  TEST_CASE("ListAuthoringController - an untitled preview sample uses a placeholder instead of the filename")
  {
    auto fixture = AuthoringFixture{};
    fixture.addTrack({.title = "", .artist = "", .uri = "preview-source.flac"});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenNew(rt::kAllTracksListId));
    auto const* editor = controller.activeEditor();
    REQUIRE(editor != nullptr);
    CHECK(editor->previewTracks() == std::vector<std::string>{"(untitled)"});
    auto const rendered = renderElement(controller.activeModal(100, 40), 100, 40);
    CHECK(findTextCells(rendered.screen, "(untitled)"));
  }

  TEST_CASE("ListAuthoringController - a blank expression reports the sample and its source total")
  {
    auto const [matchCount, sampleCount, useSavedParent, expectedStatus] =
      GENERATE(Catch::Generators::table<std::size_t, std::size_t, bool, std::string_view>(
        {{0, 0, false, "No tracks in library"},
         {10, 10, false, "Showing all tracks: 10"},
         {12, 10, false, "Preview: 10 of 12 library tracks"},
         {12, 10, true, "Preview: 10 of 12 source tracks"}}));
    CAPTURE(matchCount, useSavedParent);
    auto fixture = AuthoringFixture{};

    for (std::size_t index = 0; index < matchCount; ++index)
    {
      fixture.addTrack({
        .title = std::format("Sample track {:02}", index),
        .uri = std::format("sample-{}.flac", index),
        .tags = {"preview"},
      });
    }

    auto targetId = rt::kAllTracksListId;

    if (useSavedParent)
    {
      fixture.addTrack({.title = "Outside the source", .uri = "outside.flac"});
      targetId = fixture.addList("Source", "#preview");
    }

    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenNew(targetId));
    auto const* const editor = controller.activeEditor();
    REQUIRE(editor != nullptr);
    CHECK(editor->draft().expression.empty());
    CHECK(editor->viewState().isAllTracks == !useSavedParent);
    CHECK(editor->viewState().matchCount == matchCount);
    REQUIRE(editor->previewTracks().size() == sampleCount);

    auto const rendered = renderElement(controller.activeModal(100, 40), 100, 40);
    CHECK(editor->viewState().previewStatusText == expectedStatus);
    CHECK(findTextCells(rendered.screen, expectedStatus));

    for (auto const& label : editor->previewTracks())
    {
      CHECK(findTextCells(rendered.screen, label));
    }

    // A full bounded sample is not a sample clipped by the viewport.
    CHECK_FALSE(findTextCells(rendered.screen, "\u2026"));
  }

  TEST_CASE("ListAuthoringController - a real target parents the new List and previews its source", "[concurrency]")
  {
    auto fixture = AuthoringFixture{};
    fixture.addTrack({.title = "First", .uri = "first.flac", .tags = {"rock"}});
    fixture.addTrack({.title = "Second", .uri = "second.flac", .tags = {"jazz"}});
    auto const parentId = fixture.addList("Parent");
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenNew(parentId));
    auto const* const editor = controller.activeEditor();
    CHECK(editor->parentListId() == parentId);
    CHECK_FALSE(editor->viewState().isAllTracks);
    CHECK(editor->viewState().matchCount == 2);
    auto const parentStatus = i18n::requiredFormat(ao::test::englishMessageCatalog(),
                                                   i18n::SharedMessageId::SmartListShowingSource,
                                                   {{"source", "source"}, {"count", 2}});
    CHECK(editor->viewState().previewStatusText == parentStatus);
    CHECK(editor->previewTracks().size() == 2);

    focusField(controller, 2);
    typeText(controller, "#roc");
    REQUIRE(fixture.sleeperPtr->tryWaitForPendingDelays({std::chrono::milliseconds{200}}));
    typeText(controller, "k");
    REQUIRE(fixture.sleeperPtr->tryWaitForCancellation(0));
    REQUIRE(fixture.sleeperPtr->tryWaitForPendingDelays({std::chrono::milliseconds{200}}));
    REQUIRE(fixture.sleeperPtr->tryFireNext());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return editor->viewState().matchCount == 1; }));

    CHECK(editor->viewState().previewStatusText == "Showing all matches: 1");
    REQUIRE(editor->previewTracks().size() == 1);
    CHECK(editor->previewTracks().front() == "First - Artist (Album)");
  }

  TEST_CASE("ListAuthoringController - a superseded preview generation never lands", "[concurrency]")
  {
    auto fixture = AuthoringFixture{};
    fixture.addTrack({.title = "First", .uri = "first.flac", .tags = {"rock"}});
    fixture.addTrack({.title = "Second", .uri = "second.flac", .tags = {"jazz"}});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenNew(rt::kAllTracksListId));
    auto const* const editor = controller.activeEditor();

    focusField(controller, 2);
    typeText(controller, "#rock");
    typeText(controller, " and #jazz");

    REQUIRE(fixture.sleeperPtr->tryWaitForPendingDelays({std::chrono::milliseconds{200}}));
    REQUIRE(fixture.sleeperPtr->tryFireNext());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return editor->viewState().matchCount == 0; }));
    CHECK(editor->viewState().previewStatusText == "No matches");
    CHECK(editor->draft().expression == "#rock and #jazz");
  }

  TEST_CASE("ListAuthoringController - edit opens the saved definition exactly once")
  {
    auto fixture = AuthoringFixture{};
    auto const listId = fixture.addList("Roadsongs", "#live");
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenEdit(listId));
    auto const* const editor = controller.activeEditor();
    CHECK(editor->mode() == ListEditorMode::Edit);
    CHECK(editor->editListId() == listId);
    auto const draft = editor->draft();
    CHECK(draft.name == "Roadsongs");
    CHECK(draft.expression == "#live");

    CHECK_FALSE(controller.tryOpenEdit(listId));
    CHECK(controller.activeEditor() == editor);
  }

  TEST_CASE("ListAuthoringController - a nested edit previews the saved filter within its parent source")
  {
    auto fixture = AuthoringFixture{};
    fixture.addTrack({.title = "Live tour", .uri = "live-tour.flac", .tags = {"tour", "live"}});
    fixture.addTrack({.title = "Studio tour", .uri = "studio-tour.flac", .tags = {"tour"}});
    fixture.addTrack({.title = "Local show", .uri = "local-show.flac", .tags = {"live"}});
    auto const parentId = fixture.addList("Tours", "#tour");
    auto const childId = ao::test::requireValue(
      rt::test::runRuntimeTask(fixture.runtime,
                               fixture.runtimeOwnerPtr->libraryCommands().createListAsync(
                                 rt::ListDraft{.parentId = parentId, .name = "Roadsongs", .expression = "#live"})));
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenEdit(childId));
    auto const* const editor = controller.activeEditor();
    REQUIRE(editor != nullptr);
    CHECK(editor->parentListId() == parentId);
    CHECK(editor->draft().expression == "#live");
    CHECK(editor->viewState().matchCount == 1);
    CHECK(editor->previewTracks() == std::vector<std::string>{"Live tour - Artist (Album)"});

    auto const rendered = renderElement(controller.activeModal(80, 24), 80, 24);
    CHECK(findTextCells(rendered.screen, "Inherited"));
    CHECK(findTextCells(rendered.screen, "#tour"));
    CHECK(findTextCells(rendered.screen, "Effective"));
    CHECK(findTextCells(rendered.screen, "(#tour) and (#live)"));
  }

  TEST_CASE("ListAuthoringController - changing the parent previews and saves only the new scope")
  {
    auto fixture = AuthoringFixture{};
    fixture.addTrack({.title = "Live tour", .uri = "tour.flac", .tags = {"live", "tour"}});
    fixture.addTrack({.title = "Local show", .uri = "local.flac", .tags = {"live"}});
    fixture.addTrack({.title = "Studio", .uri = "studio.flac", .tags = {"tour"}});
    auto const live = fixture.addList("Live", "#live");
    auto const child = ao::test::requireValue(rt::test::runRuntimeTask(
      fixture.runtime,
      fixture.runtimeOwnerPtr->libraryCommands().createListAsync(rt::ListDraft{.parentId = live, .name = "Child"})));
    auto const tours = fixture.addList("Tours", "#tour");
    auto const last = fixture.addList("Last");
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenEdit(live));
    auto const* const editor = controller.activeEditor();
    REQUIRE(editor != nullptr);
    REQUIRE(editor->viewState().matchCount == 2);
    focusField(controller, 3);
    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowRight));
    REQUIRE(editor->parentListId() == tours);
    CHECK(editor->isDirty());
    CHECK(editor->viewState().matchCount == 1);
    CHECK(editor->previewTracks() == std::vector<std::string>{"Live tour - Artist (Album)"});
    auto const rendered = renderElement(controller.activeModal(80, 24), 80, 24);
    CHECK(findTextCells(rendered.screen, "Tours"));
    CHECK(findTextCells(rendered.screen, "(#tour) and (#live)"));
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(editor->isConfirmingDiscard());
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowLeft));
    CHECK_FALSE(editor->isDirty());
    CHECK(editor->parentListId() == kInvalidListId);
    CHECK(editor->viewState().matchCount == 2);
    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowLeft));
    CHECK(editor->parentListId() == last);
    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowRight));
    CHECK(editor->parentListId() == kInvalidListId);
    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowRight));
    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    REQUIRE_FALSE(controller.isActive());
    auto const snapshot = fixture.runtime.library().snapshot();
    REQUIRE(snapshot.listNode(live));
    CHECK(snapshot.listNode(live)->parentId == tours);
    CHECK(snapshot.listNode(live)->expression == "#live");
    REQUIRE(snapshot.listNode(child));
    CHECK(snapshot.listNode(child)->parentId == live);
  }

  TEST_CASE("ListAuthoringController - revalidation keeps only the current filtered preview live")
  {
    auto fixture = AuthoringFixture{};
    auto const parent = fixture.addList("Parent");
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenNew(parent, "#live"));
    auto const spec = rt::SourceSpec{.baseListId = parent, .filterExpression = "#live"};
    bool sourceChanged = false;
    auto const sub = ao::test::requireValue(fixture.runtime.sources().acquire(spec))
                       .source()
                       .subscribe([&](rt::TrackSourceDelta const&) { sourceChanged = true; });

    REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE_FALSE(controller.hasPendingSubmission());
    fixture.addTrack({.title = "First", .uri = "first.flac", .tags = {"live"}});
    CHECK(sourceChanged);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlS));
    CHECK(controller.activeEditor()->viewState().matchCount == 1);

    SECTION("changing the parent")
    {
      focusField(controller, 3);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowLeft));
      REQUIRE(controller.activeEditor()->parentListId() == kInvalidListId);
    }

    SECTION("closing the editor")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
      REQUIRE_FALSE(controller.isActive());
    }

    sourceChanged = false;
    fixture.addTrack({.title = "Second", .uri = "second.flac", .tags = {"live"}});
    CHECK_FALSE(sourceChanged);
  }

  TEST_CASE("ListAuthoringController - a deleted track awaiting publication does not occupy a sample slot")
  {
    auto fixture = AuthoringFixture{};
    auto const removed = fixture.addTrack({.title = "Removed", .uri = "removed.flac"});
    auto const limit = uimodel::kSmartListPreviewLimit;

    for (std::size_t index = 0; index < limit; ++index)
    {
      fixture.addTrack({.title = std::format("Track {}", index), .uri = std::format("{}.flac", index)});
    }

    auto controller = fixture.makeController();
    rt::test::inspectBeforePublication(
      fixture.runtime,
      *fixture.executor,
      fixture.runtimeOwnerPtr->libraryCommands().deleteTrackAsync(removed),
      [&]
      {
        REQUIRE(controller.tryOpenNew(rt::kAllTracksListId));
        auto const* editor = controller.activeEditor();
        REQUIRE(editor != nullptr);
        CHECK(editor->viewState().matchCount == limit + 1);
        REQUIRE(editor->previewTracks().size() == limit);

        for (std::size_t index = 0; index < limit; ++index)
        {
          CHECK(editor->previewTracks()[index] == std::format("Track {} - Artist (Album)", index));
        }
      });
  }

  TEST_CASE("ListAuthoringController - an unpublished parent edit cannot mix new scope with old membership",
            "[concurrency]")
  {
    auto fixture = AuthoringFixture{};
    fixture.addTrack({.title = "First", .uri = "first.flac", .tags = {"rock"}});
    fixture.addTrack({.title = "Second", .uri = "second.flac", .tags = {"jazz"}});
    auto const parent = fixture.addList("Parent", "#rock");
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenNew(parent));
    auto const* const editor = controller.activeEditor();
    REQUIRE(editor != nullptr);
    REQUIRE(editor->previewTracks() == std::vector<std::string>{"First - Artist (Album)"});
    typeText(controller, "Child");
    REQUIRE(fixture.sleeperPtr->tryWaitForPendingDelays({std::chrono::milliseconds{200}}));
    focusField(controller, 3);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowLeft));
    REQUIRE(editor->parentListId() == kInvalidListId);
    CHECK(fixture.sleeperPtr->tryWaitForPendingDelays({}));

    rt::test::inspectBeforePublication(
      fixture.runtime,
      *fixture.executor,
      fixture.runtimeOwnerPtr->libraryCommands().updateListAsync(
        rt::ListDraft{.listId = parent, .name = "Parent", .expression = "#jazz"}),
      [&]
      {
        CHECK(controller.tryHandleEvent(ftxui::Event::ArrowRight));
        CHECK(editor->parentListId() == parent);
        CHECK(editor->previewTracks().empty());
        CHECK(editor->viewState().errorVisible);
        CHECK(editor->viewState().errorText.contains(
          i18n::requiredText(ao::test::englishMessageCatalog(), i18n::SharedMessageId::LibraryBusyTryAgain)));
        CHECK_FALSE(editor->canSubmit());
        CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
        CHECK_FALSE(controller.hasPendingSubmission());
      });

    REQUIRE(controller.activeEditor() == editor);
    CHECK_FALSE(editor->viewState().errorVisible);
    CHECK(editor->previewTracks() == std::vector<std::string>{"Second - Artist (Album)"});
    CHECK(editor->canSubmit());
    CHECK_FALSE(controller.hasPendingSubmission());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(controller.hasPendingSubmission());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    REQUIRE(fixture.openedLists.size() == 1);
    auto const optSaved = fixture.listNode(fixture.openedLists.front());
    REQUIRE(optSaved);
    CHECK(optSaved->parentId == parent);
    CHECK(optSaved->name == "Child");
  }

  TEST_CASE("ListAuthoringController - a publication cannot refresh an editor that replaced the busy draft")
  {
    auto fixture = AuthoringFixture{};
    auto const parent = fixture.addList("Parent", "#rock");
    auto controller = fixture.makeController();
    auto refreshes = fixture.refreshCount;
    rt::test::inspectBeforePublication(fixture.runtime,
                                       *fixture.executor,
                                       fixture.runtimeOwnerPtr->libraryCommands().updateListAsync(
                                         rt::ListDraft{.listId = parent, .name = "Parent", .expression = "#jazz"}),
                                       [&]
                                       {
                                         REQUIRE(controller.tryOpenNew(parent));
                                         REQUIRE(controller.activeEditor()->viewState().errorVisible);
                                         REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
                                         REQUIRE(controller.tryOpenNew(rt::kAllTracksListId));
                                         REQUIRE_FALSE(controller.activeEditor()->viewState().errorVisible);
                                         refreshes = fixture.refreshCount;
                                       });

    CHECK(fixture.refreshCount == refreshes);
    CHECK(controller.activeEditor()->parentListId() == kInvalidListId);
  }

  TEST_CASE("ListAuthoringController - a prospective parent moved under the edited List blocks submission")
  {
    auto fixture = AuthoringFixture{};
    auto const edited = fixture.addList("Edited");
    auto const other = fixture.addList("Other");
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenEdit(edited));
    focusField(controller, 3);
    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowRight));
    auto const* const editor = controller.activeEditor();
    REQUIRE(editor != nullptr);
    REQUIRE(editor->parentListId() == other);
    REQUIRE(editor->canSubmit());
    REQUIRE(rt::test::runRuntimeTask(fixture.runtime,
                                     fixture.runtimeOwnerPtr->libraryCommands().updateListAsync(
                                       rt::ListDraft{.parentId = edited, .listId = other, .name = "Renamed"})));
    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    CHECK_FALSE(controller.hasPendingSubmission());
    REQUIRE(controller.activeEditor() == editor);
    CHECK_FALSE(editor->canSubmit());
    CHECK(editor->viewState().errorText.contains(
      i18n::requiredText(ao::test::englishMessageCatalog(), i18n::SharedMessageId::ListParentUnavailable)));
    auto const rendered = renderElement(controller.activeModal(80, 24), 80, 24);
    CHECK(findTextCells(rendered.screen, std::format("[{}] Renamed", other.raw())));
    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowRight));
    CHECK(editor->parentListId() == kInvalidListId);
    CHECK(editor->canSubmit());
  }

  TEST_CASE("ListAuthoringController - virtual targets refuse edit and new keeps the root parent")
  {
    auto fixture = AuthoringFixture{};
    auto controller = fixture.makeController();

    CHECK_FALSE(controller.tryOpenEdit(rt::kAllTracksListId));
    CHECK_FALSE(controller.tryOpenEdit(kInvalidListId));
    CHECK_FALSE(controller.isActive());
    CHECK(fixture.lastMessage() == "All Tracks cannot be edited or deleted");

    // New is the one action a virtual target admits, by parenting at the root.
    REQUIRE(controller.tryOpenNew(kInvalidListId));
    CHECK(controller.activeEditor()->parentListId() == kInvalidListId);
  }

  TEST_CASE("ListAuthoringController - a Playlist previews the selected scope and pins Manual Order on success",
            "[concurrency]")
  {
    auto fixture = AuthoringFixture{};
    fixture.addTrack({.title = "On tour", .uri = "tour.flac", .tags = {"live", "tour"}});
    fixture.addTrack({.title = "Festival", .uri = "festival.flac", .tags = {"live"}});
    fixture.addTrack({.title = "Studio", .uri = "studio.flac", .tags = {"tour"}});
    auto const parent = fixture.addList("Tours", "#tour");
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenNewPlaylist(rt::kAllTracksListId));
    auto const* const editor = controller.activeEditor();
    REQUIRE(editor != nullptr);
    CHECK_FALSE(editor->viewState().previewVisible);
    CHECK_FALSE(editor->canSubmit());
    typeText(controller, "Shows");
    focusField(controller, 2);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlU));
    typeText(controller, "live");
    focusField(controller, 3);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowRight));
    REQUIRE(editor->parentListId() == parent);
    CHECK(editor->viewState().hasDirectMembershipEditing);
    CHECK(editor->viewState().matchCount == 1);
    CHECK(editor->previewTracks() == std::vector<std::string>{"On tour - Artist (Album)"});
    auto const rendered = renderElement(controller.activeModal(80, 24), 80, 24);
    CHECK(findTextCells(rendered.screen, "(#tour) and (#live)"));
    CHECK(rendered.text.contains("with this tag are included automatically"));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowLeft));
    CHECK(editor->viewState().matchCount == 2);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowRight));

    bool pinnedBeforeOpen = false;
    auto const sub = fixture.listPresentations.signalChanged().connect(
      [&](ListId) { pinnedBeforeOpen = fixture.openedLists.empty(); });
    auto const retire = GENERATE(false, true);
    CAPTURE(retire);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(controller.hasPendingSubmission());
    CHECK(fixture.listPresentations.snapshot().empty());

    if (retire)
    {
      controller.retire();
    }

    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK(fixture.settledCount == 1);
    CHECK_FALSE(controller.isActive());
    auto const pins = fixture.listPresentations.snapshot();
    REQUIRE(pins.size() == 1);
    auto const& [id, preset] = *pins.begin();
    CHECK(preset == rt::TrackPresetId{rt::BuiltinPreset::ListOrder});
    CHECK(pinnedBeforeOpen);
    auto const optSaved = fixture.listNode(id);
    REQUIRE(optSaved);
    CHECK(optSaved->parentId == parent);
    CHECK(optSaved->name == "Shows");
    CHECK(optSaved->expression == "#live");
    CHECK(fixture.openedLists == (retire ? std::vector<ListId>{} : std::vector{id}));
  }

  TEST_CASE("ListAuthoringController - buffered Enter moves fields but accepts no popup before paint or after resize")
  {
    auto const playlist = GENERATE(false, true);
    auto const resize = GENERATE(false, true);
    CAPTURE(playlist, resize);
    auto fixture = AuthoringFixture{};
    auto size = ListAuthoringController::TerminalSize{.columns = 80, .rows = 24};
    auto controller = fixture.makeController([&] { return size; });
    REQUIRE(
      (playlist ? controller.tryOpenNewPlaylist(rt::kAllTracksListId) : controller.tryOpenNew(rt::kAllTracksListId)));
    REQUIRE(controller.activeEditor() != nullptr);

    if (resize)
    {
      REQUIRE(renderElement(controller.activeModal(80, 24), 80, 24).text.contains("Name"));
      size.columns = 90;
    }

    typeText(controller, "A");
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    typeText(controller, "B");
    auto const draft = controller.activeEditor()->draft();
    CHECK(draft.name == "A");
    CHECK(draft.description == "B");
    CHECK(draft.expression == (playlist ? "#A" : ""));

    if (!playlist)
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      typeText(controller, "$al");
      REQUIRE(controller.activeEditor()->hasCompletion());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(controller.activeEditor()->draft().expression == "$al");
      REQUIRE(controller.activeEditor()->hasCompletion());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    }

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(controller.activeEditor()->isConfirmingDiscard());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(controller.activeEditor() != nullptr);
    CHECK(controller.activeEditor()->isConfirmingDiscard());
  }

  TEST_CASE("ListAuthoringController - a clipped Playlist choice must expose its tag before a write")
  {
    auto const mouse = GENERATE(false, true);
    auto const narrow = GENERATE(false, true);
    auto const tag = GENERATE(std::string{"👩‍💻"},
                              std::string{"    live"},
                              std::string{"\u200D👩‍💻"},
                              std::string{"\x01live"},
                              std::string{"\u034F   GOOD"});
    CAPTURE(mouse, narrow, tag);
    auto fixture = AuthoringFixture{};
    auto const track = fixture.addTrack({.title = "Song"});
    auto const expression = rt::serializeTagExpression(tag);
    fixture.addList("A", expression);
    auto const size = ListAuthoringController::TerminalSize{.columns = narrow ? 25 : 80, .rows = 24};
    auto controller = fixture.makeController([&] { return size; });
    auto const draw = [&]
    { return renderElement(controller.activeModal(size.columns, size.rows), size.columns, size.rows); };
    REQUIRE(controller.tryOpenMembership(
      uimodel::ListMembershipOperation::Add, rt::kAllTracksListId, TrackSelection{.ids = {track}}));
    auto const chooser = draw();
    REQUIRE(chooser.text.contains("#1 A"));
    REQUIRE(chooser.text.contains(expression) == !narrow);
    REQUIRE(controller.tryHandleEvent(mouse ? pressAt(chooser.screen, "#1 A") : ftxui::Event::Return));

    if (narrow)
    {
      REQUIRE_FALSE(controller.hasPendingSubmission());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      REQUIRE_FALSE(controller.hasPendingSubmission());
      CHECK(fixture.runtime.library().snapshot().selectionTags(std::array{track}).empty());
      auto const prompt = draw();
      REQUIRE(prompt.text.contains(expression));
      CHECK_FALSE(prompt.text.contains("Other Lists"));
      REQUIRE(controller.tryHandleEvent(mouse ? pressAt(prompt.screen, "Enter Add") : ftxui::Event::Return));
    }

    REQUIRE(controller.hasPendingSubmission());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK(fixture.runtime.library().snapshot().selectionTags(std::array{track}) == std::vector{tag});
  }

  TEST_CASE("ListAuthoringController - resizing a centered chooser invalidates clicks and Enter until repaint",
            "[concurrency]")
  {
    auto const mouse = GENERATE(false, true);
    auto const [paintColumns, paintRows, inputColumns] =
      GENERATE(Catch::Generators::table<std::int32_t, std::int32_t, std::int32_t>({
        {80, 24, 100},
        {80, 32, 80},
        {100, 24, 80},
      }));
    CAPTURE(mouse, paintColumns, paintRows, inputColumns);
    auto fixture = AuthoringFixture{};
    auto const track = fixture.addTrack({.title = "Song"});
    fixture.addList("Tour", "#live");
    auto size = ListAuthoringController::TerminalSize{.columns = 80, .rows = 24};
    auto controller = fixture.makeController([&] { return size; });
    auto const draw = [&]
    { return renderElement(controller.activeModal(size.columns, size.rows), size.columns, size.rows); };
    REQUIRE(controller.tryOpenMembership(
      uimodel::ListMembershipOperation::Add, rt::kAllTracksListId, TrackSelection{.ids = {track}}));
    auto const choiceEvent = [&](ftxui::ScreenInteractive& screen)
    {
      ftxui::Render(screen, controller.activeModal(size.columns, size.rows));
      auto event = mouse ? pressAt(screen, "Tour") : ftxui::Event::Return;
      event.screen_ = &screen;
      return event;
    };
    auto painted = ftxui::ScreenInteractive::FixedSize(paintColumns, paintRows);
    auto const activate = choiceEvent(painted);
    size.columns = inputColumns;
    auto const refreshes = fixture.refreshCount;
    REQUIRE(controller.tryHandleEvent(activate));
    CHECK(fixture.refreshCount > refreshes);
    REQUIRE_FALSE(controller.hasPendingSubmission());
    size.columns = 80;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE_FALSE(controller.hasPendingSubmission());
    CHECK(fixture.runtime.library().snapshot().selectionTags(std::array{track}).empty());
    auto repainted = ftxui::ScreenInteractive::FixedSize(size.columns, size.rows);
    REQUIRE(controller.tryHandleEvent(choiceEvent(repainted)));
    REQUIRE(controller.hasPendingSubmission());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK(fixture.runtime.library().snapshot().selectionTags(std::array{track}) == std::vector<std::string>{"live"});
    REQUIRE(draw().text.contains("Open Playlist"));
    size.rows = 40;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character('o')));
    REQUIRE(controller.isActive());
    REQUIRE(draw().text.contains("Open Playlist"));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character('o')));
    CHECK_FALSE(controller.isActive());
  }

  TEST_CASE("ListAuthoringController - create and add requires a fresh editor after resize or shared confirmation")
  {
    auto fixture = AuthoringFixture{};
    auto const track = fixture.addTrack({.title = "Song"});
    fixture.addList("Tour", "#live");
    auto size = ListAuthoringController::TerminalSize{.columns = 80, .rows = 24};
    auto controller = fixture.makeController([&] { return size; });
    auto const draw = [&]
    { return renderElement(controller.activeModal(size.columns, size.rows), size.columns, size.rows); };
    REQUIRE(controller.tryOpenMembership(
      uimodel::ListMembershipOperation::Add, rt::kAllTracksListId, TrackSelection{.ids = {track}}));
    REQUIRE(draw().text.contains("Tour"));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character('N')));
    typeText(controller, "live");
    auto const oldSave = pressAt(draw().screen, "Ctrl-S");
    size.rows = 30;
    REQUIRE(controller.tryHandleEvent(oldSave));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlS));
    auto const editor = draw();
    REQUIRE(editor.text.contains("Membership Tag"));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(draw().text.contains("Other Lists use this tag"));

    SECTION("resize blocks confirmation but not Escape")
    {
      size.rows = 24;
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      REQUIRE_FALSE(controller.hasPendingSubmission());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
      CHECK(draw().text.contains("Membership Tag"));
    }

    SECTION("uncovering the editor does not rearm its previous controls")
    {
      auto const save = pressAt(editor.screen, "Ctrl-S");
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
      REQUIRE(controller.tryHandleEvent(save));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlS));
      REQUIRE(draw().text.contains("Membership Tag"));
      REQUIRE(controller.tryHandleEvent(save));
      CHECK(draw().text.contains("Other Lists use this tag"));
    }

    CHECK(fixture.runtime.library().snapshot().lists().size() == 1);
  }

  TEST_CASE("ListAuthoringController - clearing the Playlist tag cannot save an unfiltered List")
  {
    auto fixture = AuthoringFixture{};
    fixture.addTrack({.title = "On the road", .uri = "road.flac", .tags = {"Road"}});
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenNewPlaylist(rt::kAllTracksListId));
    typeText(controller, "Road");
    REQUIRE(fixture.sleeperPtr->tryWaitForPendingDelays({std::chrono::milliseconds{200}}));
    REQUIRE(fixture.sleeperPtr->tryFireNext());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return controller.activeEditor()->canSubmit(); }));
    REQUIRE(controller.activeEditor()->previewTracks().size() == 1);
    focusField(controller, 2);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlU));
    CHECK_FALSE(controller.activeEditor()->canSubmit());
    focusField(controller, 0);
    typeText(controller, " Trip");
    focusField(controller, 2);
    typeText(controller, GENERATE("  ", "\u3000\u00a0"));
    CHECK_FALSE(controller.activeEditor()->canSubmit());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE_FALSE(controller.hasPendingSubmission());
    CHECK_FALSE(controller.activeEditor()->viewState().canSubmit);
    CHECK(controller.activeEditor()->previewTracks().empty());
    CHECK(renderElement(controller.activeModal(80, 24), 80, 24).text.contains("Choose a visible tag"));
    CHECK(fixture.runtime.library().snapshot().lists().empty());
    CHECK(fixture.listPresentations.snapshot().empty());
  }

  TEST_CASE("ListAuthoringController - a single-tag filter alone does not pin Manual Order")
  {
    auto fixture = AuthoringFixture{};
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenNew(rt::kAllTracksListId, "#live"));
    typeText(controller, "Shows");
    REQUIRE(controller.activeEditor()->viewState().hasDirectMembershipEditing);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    REQUIRE(fixture.openedLists.size() == 1);
    CHECK(fixture.listPresentations.snapshot().empty());
  }

  TEST_CASE("ListAuthoringController - create keeps the presentation preference absent")
  {
    auto fixture = AuthoringFixture{};
    fixture.addTrack({.title = "Roadsongs", .uri = "road.flac", .tags = {"live"}});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenNew(rt::kAllTracksListId));
    draftNamedList(controller, "Queen set");
    focusField(controller, 2);
    typeText(controller, "$albumArtist = 'Queen'");
    REQUIRE(controller.activeEditor()->canSubmit());

    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    CHECK(controller.hasPendingSubmission());
    CHECK(controller.activeEditor()->status() == ListEditorStatus::Submitting);
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));

    CHECK_FALSE(controller.isActive());
    CHECK(fixture.settledCount == 1);

    auto const optNode = fixture.runtime.library().snapshot().lists();
    REQUIRE_FALSE(optNode.empty());

    auto savedIt = std::ranges::find_if(optNode, [](rt::ListNode const& node) { return node.name == "Queen set"; });
    REQUIRE(savedIt != optNode.end());
    CHECK(savedIt->expression == "$albumArtist = 'Queen'");
    CHECK(savedIt->parentId == kInvalidListId);

    REQUIRE_FALSE(fixture.openedLists.empty());
    CHECK(fixture.openedLists.back() == savedIt->id);

    // Only the Playlist template pins Manual Order at creation.
    CHECK_FALSE(fixture.listPresentations.presentationIdForList(savedIt->id));

    // The saved Auto view still opens with a recommendation, asserted against
    // the literal builtin artists preset rather than the recommendation
    // algorithm: an album-artist query recommends the artists presentation.
    auto const recommended = fixture.listPresentations.presentationForList({
      .listId = savedIt->id,
      .sourceKind = uimodel::ListPresentationSourceKind::SavedList,
      .listExpression = "$albumArtist = 'Queen'",
    });
    CHECK(recommended.isPreset(rt::BuiltinPreset::Artists));
  }

  TEST_CASE("ListAuthoringController - update rewrites the definition and keeps the List identity")
  {
    auto fixture = AuthoringFixture{};
    auto const listId = fixture.addList("Roadsongs", "#live");
    auto controller = fixture.makeController();
    std::size_t changeCount = 0;
    auto const changeSubscription =
      fixture.listPresentations.signalChanged().connect([&changeCount](ListId) { ++changeCount; });

    REQUIRE(controller.tryOpenEdit(listId));
    draftNamedList(controller, "Roadsongs 2026");
    focusField(controller, 2);
    typeText(controller, " and #bootleg");

    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK_FALSE(controller.isActive());

    auto const optNode = fixture.listNode(listId);
    REQUIRE(optNode);
    CHECK(optNode->name == "Roadsongs 2026");
    CHECK(optNode->expression == "#live and #bootleg");

    // An edit never rewrites the preference map: an absent preference stays
    // absent instead of the save recording today's recommendation, and the
    // save emits no presentation-change notification.
    CHECK_FALSE(fixture.listPresentations.presentationIdForList(listId));
    CHECK(changeCount == 0);

    CHECK(fixture.runtime.library().snapshot().lists().size() == 1);
  }

  TEST_CASE("ListAuthoringController - an edit never rewrites the stored presentation preference")
  {
    auto fixture = AuthoringFixture{};
    auto const listId = fixture.addList("Roadsongs", "#live");
    fixture.listPresentations.setPresentationIdForList(listId, rt::BuiltinPreset::Albums);
    auto controller = fixture.makeController();

    std::size_t changeCount = 0;
    auto const changeSubscription =
      fixture.listPresentations.signalChanged().connect([&changeCount](ListId) { ++changeCount; });

    REQUIRE(controller.tryOpenEdit(listId));
    draftNamedList(controller, "Roadsongs 2026");

    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK_FALSE(controller.isActive());

    // The stored choice survives the save instead of the Auto recommendation,
    // without a change notification for the untouched preference.
    auto const optPresentationId = fixture.listPresentations.presentationIdForList(listId);
    REQUIRE(optPresentationId);
    CHECK(*optPresentationId == rt::TrackPresetId{rt::BuiltinPreset::Albums});
    CHECK(changeCount == 0);
  }

  TEST_CASE("ListAuthoringController - an edit keeps a dangling stored presentation id untouched")
  {
    auto fixture = AuthoringFixture{};
    auto const listId = fixture.addList("Roadsongs", "#live");
    // The saved id names no live preset, exactly like a preference left over
    // from a deleted custom presentation.
    auto const deletedId = rt::CustomPresetId{17};
    fixture.listPresentations.setPresentationIdForList(listId, deletedId);
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenEdit(listId));
    draftNamedList(controller, "Roadsongs 2026");

    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK_FALSE(controller.isActive());

    // The TUI editor has no picker, so even a dangling opaque id stays exactly
    // as stored instead of being rewritten or dropped.
    auto const optPresentationId = fixture.listPresentations.presentationIdForList(listId);
    REQUIRE(optPresentationId);
    CHECK(*optPresentationId == rt::TrackPresetId{deletedId});
  }

  TEST_CASE("ListAuthoringController - a save failure keeps the draft for retry")
  {
    auto fixture = AuthoringFixture{};
    auto const listId = fixture.addList("Roadsongs");
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenEdit(listId));
    draftNamedList(controller, "Renamed");

    std::ignore = ao::test::requireValue(rt::test::runRuntimeTask(
      fixture.runtime, fixture.runtimeOwnerPtr->libraryCommands().deleteListAsync(listId, rt::DeleteListOptions{})));

    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(controller.hasPendingSubmission());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));

    REQUIRE(controller.activeEditor() != nullptr);
    CHECK(controller.activeEditor()->status() == ListEditorStatus::Ready);
    CHECK_FALSE(controller.activeEditor()->diagnostic().empty());
    CHECK(controller.activeEditor()->isDirty());
    CHECK(fixture.settledCount == 1);
  }

  TEST_CASE("ListAuthoringController - a fast save revalidates the draft the debounce has not seen")
  {
    auto fixture = AuthoringFixture{};
    fixture.addTrack({.title = "First", .uri = "first.flac", .tags = {"rock"}});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenNew(rt::kAllTracksListId));
    auto const* const editor = controller.activeEditor();

    // Land one valid preview, then break the expression and submit before the
    // 200 ms debounce can run.
    focusField(controller, 0);
    typeText(controller, "Named");
    focusField(controller, 2);
    typeText(controller, "#rock");
    REQUIRE(fixture.sleeperPtr->tryWaitForPendingDelays({std::chrono::milliseconds{200}}));
    REQUIRE(fixture.sleeperPtr->tryFireNext());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return editor->viewState().localExpression == "#rock"; }));
    REQUIRE(editor->previewTracks() == std::vector<std::string>{"First - Artist (Album)"});
    REQUIRE(editor->canSubmit());

    typeText(controller, " (");
    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));

    // The submit recomputed the preview from the broken draft: no save left,
    // and the editor shows the draft's own diagnostic instead of the stale
    // validity and preview of the earlier text.
    CHECK_FALSE(controller.hasPendingSubmission());
    REQUIRE(controller.activeEditor() == editor);
    CHECK_FALSE(editor->viewState().expressionValid);
    CHECK(editor->viewState().queryInvalid);
    CHECK_FALSE(editor->viewState().previewVisible);
    CHECK(editor->viewState().errorVisible);
    CHECK_FALSE(editor->viewState().errorText.empty());
    CHECK_FALSE(editor->canSubmit());
    CHECK(editor->previewTracks().empty());
    CHECK(editor->status() == ListEditorStatus::Ready);
  }

  TEST_CASE("ListAuthoringController - a removed parent clears the existing preview and prevents saving")
  {
    auto fixture = AuthoringFixture{};
    fixture.addTrack({.title = "First", .uri = "first.flac", .tags = {"rock"}});
    auto const parentId = fixture.addList("Parent", "#rock");
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenNew(parentId));
    draftNamedList(controller, "Child");
    auto const* const editor = controller.activeEditor();
    REQUIRE(editor != nullptr);
    REQUIRE(editor->previewTracks() == std::vector<std::string>{"First - Artist (Album)"});
    REQUIRE(editor->canSubmit());

    focusField(controller, 2);
    typeText(controller, "#rock");
    std::ignore = ao::test::requireValue(rt::test::runRuntimeTask(
      fixture.runtime, fixture.runtimeOwnerPtr->libraryCommands().deleteListAsync(parentId, rt::DeleteListOptions{})));
    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));

    CHECK_FALSE(controller.hasPendingSubmission());
    REQUIRE(controller.activeEditor() == editor);
    CHECK(editor->draft().name == "Child");
    CHECK(editor->draft().expression == "#rock");
    CHECK_FALSE(editor->canSubmit());
    CHECK(editor->previewTracks().empty());
    auto const& state = editor->viewState();
    CHECK(state.name == "Child");
    CHECK(state.localExpression == "#rock");
    CHECK(state.hasDirectMembershipEditing);
    CHECK_FALSE(state.canSubmit);
    CHECK_FALSE(state.queryInvalid);
    CHECK_FALSE(state.previewVisible);
    CHECK(state.previewStatusText.empty());
    CHECK(state.errorVisible);
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const unavailable =
      i18n::requiredFormat(catalog,
                           i18n::SharedMessageId::SmartListPreviewUnavailable,
                           {{"diagnostic", i18n::requiredText(catalog, i18n::SharedMessageId::ListParentUnavailable)}});
    CHECK(state.errorText == unavailable);
    auto const rendered = renderElement(controller.activeModal(100, 40), 100, 40);
    CHECK(findTextCells(rendered.screen, unavailable));
    CHECK_FALSE(findTextCells(rendered.screen, "First - Artist (Album)"));
    CHECK(fixture.runtime.library().snapshot().lists().empty());

    focusField(controller, 3);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowRight));
    CHECK(editor->parentListId() == kInvalidListId);
    CHECK_FALSE(editor->viewState().errorVisible);
    CHECK(editor->canSubmit());
  }

  TEST_CASE("ListAuthoringController - a submitted save outlives the editor it came from", "[concurrency]")
  {
    auto fixture = AuthoringFixture{};
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenNew(rt::kAllTracksListId));
    draftNamedList(controller, "Outliving");
    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(controller.hasPendingSubmission());

    controller.retire();
    CHECK_FALSE(controller.isActive());
    CHECK(controller.hasPendingSubmission());

    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));

    CHECK(fixture.settledCount == 1);
    // Retirement suppresses late presentation, exactly as it does for scans.
    CHECK_FALSE(fixture.hasNotifications());

    auto const lists = fixture.runtime.library().snapshot().lists();
    REQUIRE(lists.size() == 1);
    CHECK(lists.front().name == "Outliving");
  }

  TEST_CASE("ListAuthoringController - destruction releases the filtered preview before a pending save settles",
            "[concurrency]")
  {
    auto fixture = AuthoringFixture{};
    auto const& changes = fixture.runtime.library().changes();
    auto const revision = changes.appliedRevision();
    auto tokenPtr = std::make_shared<int>(0);
    auto const weakTokenPtr = std::weak_ptr<int>{tokenPtr};
    auto subscription = async::Subscription{};
    auto const playlist = GENERATE(false, true);
    CAPTURE(playlist);
    {
      auto controller = fixture.makeController();
      REQUIRE((playlist ? controller.tryOpenNewPlaylist(rt::kAllTracksListId)
                        : controller.tryOpenNew(rt::kAllTracksListId, "#live")));
      draftNamedList(controller, "live");
      REQUIRE(controller.tryHandleEvent(ftxui::Event::CtrlS));
      REQUIRE(controller.hasPendingSubmission());

      auto const spec = rt::SourceSpec{.baseListId = rt::kAllTracksListId, .filterExpression = "#live"};
      subscription = ao::test::requireValue(fixture.runtime.sources().acquire(spec))
                       .source()
                       .subscribe([tokenPtr = std::move(tokenPtr)](rt::TrackSourceDelta const&) {});
      REQUIRE_FALSE(weakTokenPtr.expired());
    }

    CHECK(weakTokenPtr.expired());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return changes.appliedRevision() > revision; }));
    // Publication wakes the writer, which queues the save continuation on a later turn.
    REQUIRE(fixture.executor->tryWaitUntilQueued());
    fixture.executor->drain();
    CHECK(fixture.listPresentations.snapshot().empty());
    CHECK(fixture.openedLists.empty());
    CHECK(fixture.settledCount == 0);
    auto const lists = fixture.runtime.library().snapshot().lists();
    REQUIRE(lists.size() == 1);
    CHECK(lists.front().expression == "#live");
  }

  TEST_CASE("ListAuthoringController - open is refused after retirement")
  {
    auto fixture = AuthoringFixture{};
    auto controller = fixture.makeController();
    controller.retire();

    CHECK_FALSE(controller.tryOpenNew(rt::kAllTracksListId));
    CHECK_FALSE(controller.tryOpenEdit(fixture.addList("Any")));
    CHECK_FALSE(controller.isActive());
    CHECK_FALSE(fixture.hasNotifications());
  }

  TEST_CASE("ListAuthoringController - an open editor answers for every event")
  {
    auto fixture = AuthoringFixture{};
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenNew(rt::kAllTracksListId));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Home));
    CHECK(controller.isActive());

    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(controller.activeEditor()->isConfirmingDiscard());
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(controller.isActive());
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Escape));
  }

  TEST_CASE("ListAuthoringController - a fast save of a corrected draft is not held back by a stale rejection")
  {
    auto fixture = AuthoringFixture{};
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenNew(rt::kAllTracksListId));
    auto const* const editor = controller.activeEditor();

    draftNamedList(controller, "Corrected");
    focusField(controller, 2);
    typeText(controller, "#rock (");
    REQUIRE(fixture.sleeperPtr->tryWaitForPendingDelays({std::chrono::milliseconds{200}}));
    REQUIRE(fixture.sleeperPtr->tryFireNext());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !editor->viewState().expressionValid; }));
    REQUIRE_FALSE(editor->canSubmit());

    // Repair it and save inside the debounce window: the submit judges the
    // repaired draft, not the rejection that is still on screen.
    controller.tryHandleEvent(ftxui::Event::Backspace);
    controller.tryHandleEvent(ftxui::Event::Backspace);
    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(controller.hasPendingSubmission());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));

    auto const lists = fixture.runtime.library().snapshot().lists();
    REQUIRE(lists.size() == 1);
    CHECK(lists.front().name == "Corrected");
    CHECK(lists.front().expression == "#rock");
  }

  TEST_CASE("ListAuthoringController - a created List is opened and an edited one is not")
  {
    auto fixture = AuthoringFixture{};
    auto const existingId = fixture.addList("Existing");
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpenNew(rt::kAllTracksListId));
    draftNamedList(controller, "Fresh");
    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));

    auto const lists = fixture.runtime.library().snapshot().lists();
    auto const freshIt = std::ranges::find_if(lists, [](rt::ListNode const& node) { return node.name == "Fresh"; });
    REQUIRE(freshIt != lists.end());
    CHECK(fixture.openedLists == std::vector<ListId>{freshIt->id});

    REQUIRE(controller.tryOpenEdit(existingId));
    draftNamedList(controller, "Existing, renamed");
    CHECK(controller.tryHandleEvent(ftxui::Event::CtrlS));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    REQUIRE(fixture.listNode(existingId).has_value());
    CHECK(fixture.listNode(existingId)->name == "Existing, renamed");
    CHECK(fixture.openedLists.size() == 1);
  }
} // namespace ao::tui::test
