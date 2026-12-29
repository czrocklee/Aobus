// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/track/edit/TrackEditController.h"

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/test/support/TrackEditControllerTestSupport.h"
#include "tui/test/support/TrackPropertiesEditorTestSupport.h"
#include "tui/track/TrackSelection.h"
#include "tui/track/edit/TrackPropertiesEditor.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/ordering/TextOrderingPolicy.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>

#include <atomic>
#include <format>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ao::tui::test::track_edit
{
  namespace
  {
    class TagSuggestionOrderingPolicy final : public rt::TextOrderingPolicy
    {
    public:
      explicit TagSuggestionOrderingPolicy(bool const failUnkeyedTag = false)
        : _failUnkeyedTag{failUnkeyedTag}
      {
      }

      Result<> makeSortKeyInto(std::string& output, std::string_view const text) const override
      {
        if (_failUnkeyedTag && text == "Unkeyed")
        {
          output = "zzzz";
          return makeFailure(Error::Code::ResourceExhausted, "Could not derive key");
        }

        if (text == "ä")
        {
          output = "a";
        }
        else if (text == "ＡＢＣ")
        {
          output = "ABC";
        }
        else
        {
          output = text;
        }

        return {};
      }

    private:
      bool _failUnkeyedTag;
    };

    ftxui::Event reloadEvent()
    {
      return ftxui::Event::CtrlR;
    }
  } // namespace

  TEST_CASE("TrackEditController - opens over the whole captured selection")
  {
    auto fixture = EditFixture{};
    auto const firstId = fixture.addTrack({.title = "First", .album = "Blue", .uri = "first.flac"});
    auto const secondId = fixture.addTrack({.title = "Second", .album = "Blue", .uri = "second.flac"});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpen({.ids = {firstId, secondId}, .scope = TrackSelectionScope::Marked}));
    REQUIRE(controller.isActive());

    auto const* const editor = controller.activeEditor();
    REQUIRE(editor != nullptr);
    REQUIRE(editor->targetCount() == 2);
    CHECK(editor->targets()[0].id == firstId);
    CHECK(editor->targets()[0].title == "First");
    CHECK_FALSE(editor->targets()[0].path.empty());
    CHECK(editor->targets()[1].id == secondId);
    CHECK(editor->targets()[1].title == "Second");
    CHECK(editor->status() == TrackEditorStatus::Ready);
    CHECK(fixture.refreshCount > 0);
  }

  TEST_CASE("TrackEditController - opens tags with ranked suggestions outside the selection")
  {
    auto fixture = EditFixture{};
    auto const selectedId = fixture.addTrack({.tags = {"Chosen"}});
    fixture.addTrack({.tags = {"ABC", "ＡＢＣ", "Unkeyed", "ä", "z", "Most frequent"}});
    fixture.addTrack({.tags = {"Most frequent"}});
    auto const checkSuggestions =
      [&](rt::TextOrderingPolicy const* policy, std::initializer_list<std::string_view> const expectedOrder)
    {
      auto controller = fixture.makeController();
      controller.setTextOrderingPolicy(policy);
      REQUIRE(controller.tryOpen({.ids = {selectedId}}, TrackEditorMode::Tags));
      CHECK_FALSE(fixture.hasNotifications());

      auto const* const editor = controller.activeEditor();
      REQUIRE(editor != nullptr);
      auto const text = frame(*editor);
      INFO(text);
      auto previousLine = lineIndexContaining(text, "[x] Chosen");
      REQUIRE(previousLine >= 0);
      CHECK_FALSE(text.contains("[ ] Chosen"));

      for (auto const tag : expectedOrder)
      {
        auto const line = lineIndexContaining(text, std::format("[ ] {}", tag));
        REQUIRE(line > previousLine);
        previousLine = line;
      }
    };

    SECTION("Locale keys break frequency ties, then raw spelling breaks key ties")
    {
      auto const policy = TagSuggestionOrderingPolicy{};
      checkSuggestions(&policy, {"Most frequent", "ABC", "ＡＢＣ", "Unkeyed", "ä", "z"});
    }

    SECTION("Without a policy the snapshot's raw spelling order breaks frequency ties")
    {
      checkSuggestions(nullptr, {"Most frequent", "ABC", "Unkeyed", "z", "ä", "ＡＢＣ"});
    }

    SECTION("A failed key cannot reorder a retained tag by its partial output")
    {
      auto const policy = TagSuggestionOrderingPolicy{true};
      checkSuggestions(&policy, {"Most frequent", "Unkeyed", "ABC", "ＡＢＣ", "ä", "z"});
    }
  }

  TEST_CASE("TrackEditController - refuses to open without targets")
  {
    auto fixture = EditFixture{};
    auto controller = fixture.makeController();

    for (auto const mode : {TrackEditorMode::Properties, TrackEditorMode::Tags})
    {
      CHECK_FALSE(controller.tryOpen({}, mode));
      CHECK_FALSE(controller.isActive());
      CHECK(fixture.lastMessage() == "No track is selected");
    }
  }

  TEST_CASE("TrackEditController - refuses a selection it cannot open completely")
  {
    auto fixture = EditFixture{};
    auto const trackId = fixture.addTrack({.title = "Present", .uri = "present.flac"});
    auto controller = fixture.makeController();

    CHECK_FALSE(controller.tryOpen({.ids = {trackId, TrackId{9999}}, .scope = TrackSelectionScope::Marked}));
    CHECK_FALSE(controller.isActive());
    CHECK(fixture.lastMessage().starts_with("The complete selection could not be opened"));
  }

  TEST_CASE("TrackEditController - refuses a batch without a marked scope")
  {
    auto fixture = EditFixture{};
    auto const first = fixture.addTrack({.title = "First", .uri = "first.flac"});
    auto const second = fixture.addTrack({.title = "Second", .uri = "second.flac"});
    auto controller = fixture.makeController();

    CHECK_FALSE(controller.tryOpen({.ids = {first, second}}));
    CHECK_FALSE(controller.isActive());
    CHECK(fixture.lastMessage() == "The complete selection could not be opened");
    CHECK(controller.tryOpen({.ids = {first, second}, .scope = TrackSelectionScope::Marked}));
  }

  TEST_CASE("TrackEditController - a second open is refused while an editor is active")
  {
    auto fixture = EditFixture{};
    auto const trackId = fixture.addTrack({.title = "Only", .uri = "only.flac"});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpen({.ids = {trackId}}));
    auto const* const editor = controller.activeEditor();

    CHECK_FALSE(controller.tryOpen({.ids = {trackId}}));
    CHECK(controller.activeEditor() == editor);
  }

  TEST_CASE("TrackEditController - open is refused after retirement")
  {
    auto fixture = EditFixture{};
    auto const trackId = fixture.addTrack({.title = "Only", .uri = "only.flac"});
    auto controller = fixture.makeController();

    controller.retire();

    CHECK_FALSE(controller.tryOpen({.ids = {trackId}}));
    CHECK_FALSE(controller.isActive());
    CHECK_FALSE(fixture.hasNotifications());
  }

  TEST_CASE("TrackEditController - Escape closes a clean editor")
  {
    auto fixture = EditFixture{};
    auto const trackId = fixture.addTrack({.title = "Only", .uri = "only.flac"});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpen({.ids = {trackId}}));
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));

    CHECK_FALSE(controller.isActive());
    // The workspace is still hidden behind nothing, so a later key is not ours.
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Escape));
  }

  TEST_CASE("TrackEditController - Apply writes one patch to every captured target")
  {
    auto fixture = EditFixture{};
    auto const firstId = fixture.addTrack({.title = "First", .album = "Old", .uri = "first.flac"});
    auto const secondId = fixture.addTrack({.title = "Second", .album = "Older", .uri = "second.flac"});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpen({.ids = {firstId, secondId}, .scope = TrackSelectionScope::Marked}));
    replaceField(controller, "Album", "Blue");
    REQUIRE(controller.activeEditor()->canApply());

    CHECK(controller.tryHandleEvent(applyEvent()));
    CHECK(controller.activeEditor()->status() == TrackEditorStatus::Submitting);
    CHECK(controller.hasPendingSubmission());

    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));

    CHECK_FALSE(controller.isActive());
    CHECK(fixture.settledCount == 1);
    CHECK(fixture.lastMessage() == "Updated 2 tracks");
    CHECK(fixture.trackSpec(firstId).album == "Blue");
    CHECK(fixture.trackSpec(secondId).album == "Blue");
    CHECK(fixture.trackSpec(firstId).title == "First");
    CHECK(fixture.trackSpec(secondId).title == "Second");
  }

  TEST_CASE("TrackEditController - a later publication does not replace the pending write result", "[concurrency]")
  {
    using enum rt::AuthoringStatus;
    auto const outcome = GENERATE(Applied, NoOp, Busy);
    auto const retireBeforeDelivery = GENERATE(false, true);
    CAPTURE(outcome, retireBeforeDelivery);
    auto fixture = EditFixture<rt::test::ManualExecutor>{};
    auto& queue = *fixture.executor;
    auto const& library = fixture.runtime.library();
    auto const original = std::string{"Caf\u00e9"};
    // The decomposed spelling is a real text edit but normalizes to the stored album.
    auto const draft = outcome == NoOp ? std::string{"Cafe\u0301"} : std::string{"Blue"};
    auto const id = fixture.addTrack({.album = original});
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpen({.ids = {id}}));
    clearField(controller, "Album");
    controller.tryHandleEvent(ftxui::Event::Character(draft));
    REQUIRE(controller.activeEditor()->canApply());
    REQUIRE(controller.activeEditor()->buildPatch().metadata.optAlbum == draft);
    auto const revision = library.authoringAvailability().libraryRevision;
    queue.runUntilIdle();
    controller.tryHandleEvent(applyEvent());
    queue.checkQueued();

    if (outcome != Busy)
    {
      // Let Properties enter the write lane first. Applied publishes; NoOp only returns a result.
      REQUIRE(queue.tryRunOne());

      if (outcome == Applied)
      {
        REQUIRE(queue.tryDrainUntil([&] { return library.authoringAvailability().libraryRevision == revision + 1; }));
      }

      queue.checkQueued();
    }

    auto const queuedBeforeList = queue.queuedCount();
    auto listDonePtr = std::make_shared<std::atomic_bool>(false);
    auto listWrite = fixture.runtime.async().spawn(rt::test::flagCompletionAsync(
      listDonePtr, fixture.runtimeOwnerPtr->libraryCommands().createListAsync(rt::ListDraft{.name = "Other"})));
    REQUIRE(queue.tryWaitUntilQueuedCount(queuedBeforeList + 1));
    auto const listRevision = revision + (outcome == Applied ? 2 : 1);
    REQUIRE(library.snapshot().revision() == listRevision);

    if (outcome == Busy)
    {
      // Enter the save while the list owns the lane, before delivering its publication.
      REQUIRE(queue.tryRunOne());
      REQUIRE(queue.tryWaitUntilQueuedCount(2));
    }

    REQUIRE(queue.tryDrainUntil([&] { return library.authoringAvailability().libraryRevision == listRevision; }));
    REQUIRE(controller.hasPendingSubmission());
    REQUIRE(controller.activeEditor() != nullptr);
    REQUIRE(controller.activeEditor()->status() == TrackEditorStatus::Submitting);

    if (retireBeforeDelivery)
    {
      controller.retire();
    }

    auto const refreshCount = fixture.refreshCount;
    REQUIRE(queue.tryDrainUntil([&] { return !controller.hasPendingSubmission() && listDonePtr->load(); }));
    REQUIRE(listWrite.get());
    CHECK(fixture.settledCount == 1);
    CHECK(fixture.trackSpec(id).album == (outcome == Applied ? draft : original));

    if (retireBeforeDelivery)
    {
      CHECK_FALSE(controller.isActive());
      CHECK_FALSE(fixture.hasNotifications());
      CHECK(fixture.refreshCount == refreshCount);
    }
    else if (outcome == Busy)
    {
      auto const* const editor = controller.activeEditor();
      REQUIRE(editor != nullptr);
      CHECK(editor->status() == TrackEditorStatus::Stale);
      CHECK_FALSE(editor->canApply());
      CHECK(editor->buildPatch().metadata.optAlbum == draft);
      CHECK(editor->diagnostic() == "The library is busy; try again");
      CHECK(frame(*editor).contains("The library changed; reload to edit again"));
      CHECK_FALSE(fixture.hasNotifications());
    }
    else
    {
      CHECK_FALSE(controller.isActive());
      REQUIRE(fixture.runtime.notifications().feed().entries.size() == 1);
      CHECK(fixture.lastMessage() == (outcome == NoOp ? "No changes were needed" : "Updated 1 track"));
    }
  }

  TEST_CASE("TrackEditController - submission starts on the callback executor before writing", "[concurrency]")
  {
    auto fixture = EditFixture{};
    auto const trackId = fixture.addTrack({.title = "Only", .album = "Old", .uri = "only.flac"});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpen({.ids = {trackId}}));
    replaceField(controller, "Album", "Blue");
    fixture.executor->drain();
    controller.tryHandleEvent(applyEvent());
    REQUIRE(fixture.executor->tryWaitUntilQueued());

    // The session must enter its owning executor before a worker can write.
    // Waiting until publication to hop back would already have changed storage.
    CHECK(fixture.trackSpec(trackId).album == "Old");
    CHECK(controller.hasPendingSubmission());
    CHECK(controller.activeEditor()->status() == TrackEditorStatus::Submitting);

    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK(fixture.trackSpec(trackId).album == "Blue");
    CHECK(fixture.settledCount == 1);
    CHECK_FALSE(controller.isActive());
  }

  TEST_CASE("TrackEditController - an invalidated session goes stale and refuses to submit")
  {
    auto fixture = EditFixture{};
    auto const trackId = fixture.addTrack({.title = "Only", .album = "Old", .uri = "only.flac"});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpen({.ids = {trackId}}));
    replaceField(controller, "Album", "Blue");
    fixture.commitUnrelatedChange();

    REQUIRE(controller.activeEditor() != nullptr);
    CHECK(controller.activeEditor()->status() == TrackEditorStatus::Stale);
    CHECK_FALSE(controller.activeEditor()->canApply());

    CHECK(controller.tryHandleEvent(applyEvent()));

    CHECK_FALSE(controller.hasPendingSubmission());
    CHECK(controller.activeEditor()->status() == TrackEditorStatus::Stale);
    CHECK(fixture.trackSpec(trackId).album == "Old");
  }

  TEST_CASE("TrackEditController - Ctrl-D does not stage a batch clear when the stale diagnostic hides its scope")
  {
    auto fixture = EditFixture{};
    auto const firstId = fixture.addTrack({.title = "First", .uri = "first.flac"});
    auto const secondId = fixture.addTrack({.title = "Second", .uri = "second.flac"});
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpen({.ids = {firstId, secondId}, .scope = TrackSelectionScope::Marked}));
    replaceField(controller, "Title", "Draft");

    fixture.commitUnrelatedChange();
    auto const* const editor = controller.activeEditor();
    REQUIRE(editor != nullptr);
    REQUIRE(editor->status() == TrackEditorStatus::Stale);
    CHECK_FALSE(frame(*editor).contains("Ctrl-D"));

    controller.tryHandleEvent(ftxui::Event::CtrlD);

    CHECK(editor->buildPatch().metadata.optTitle == "Draft");
    CHECK_FALSE(controller.hasPendingSubmission());
  }

  TEST_CASE("TrackEditController - reload rebinds a stale editor and resets its draft")
  {
    auto fixture = EditFixture{};
    auto const trackId = fixture.addTrack({.title = "Only", .album = "Old", .uri = "only.flac"});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpen({.ids = {trackId}}));
    replaceField(controller, "Album", "Blue");
    fixture.commitUnrelatedChange();
    REQUIRE(controller.activeEditor()->status() == TrackEditorStatus::Stale);

    controller.tryHandleEvent(reloadEvent());
    REQUIRE(controller.activeEditor()->isConfirmingReload());
    controller.tryHandleEvent(ftxui::Event::Return);

    REQUIRE(controller.activeEditor() != nullptr);
    CHECK(controller.activeEditor()->status() == TrackEditorStatus::Ready);
    CHECK_FALSE(controller.activeEditor()->isDirty());
    CHECK(controller.activeEditor()->targetCount() == 1);

    replaceField(controller, "Album", "Green");
    REQUIRE(controller.activeEditor()->canApply());
    controller.tryHandleEvent(applyEvent());
    REQUIRE(controller.hasPendingSubmission());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));

    CHECK(fixture.trackSpec(trackId).album == "Green");
  }

  TEST_CASE("TrackEditController - a submitted write outlives the editor it came from", "[concurrency]")
  {
    auto fixture = EditFixture{};
    auto const trackId = fixture.addTrack({.title = "Only", .album = "Old", .uri = "only.flac"});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpen({.ids = {trackId}}));
    replaceField(controller, "Album", "Blue");
    REQUIRE(controller.activeEditor()->canApply());
    controller.tryHandleEvent(applyEvent());
    REQUIRE(controller.hasPendingSubmission());

    controller.retire();
    CHECK_FALSE(controller.isActive());
    CHECK(controller.hasPendingSubmission());

    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));

    CHECK(fixture.settledCount == 1);
    CHECK(fixture.trackSpec(trackId).album == "Blue");
    CHECK_FALSE(fixture.hasNotifications());
  }

  TEST_CASE("TrackEditController - unified submission writes metadata and tags, deduplicating changed tracks")
  {
    auto fixture = EditFixture{};
    auto const firstId = fixture.addTrack({.title = "First", .album = "Old", .uri = "first.flac", .tags = {"rock"}});
    auto const secondId = fixture.addTrack({.title = "Second", .album = "Older", .uri = "second.flac"});
    auto controller = fixture.makeController();

    REQUIRE(controller.tryOpen({.ids = {firstId, secondId}, .scope = TrackSelectionScope::Marked}));

    replaceField(controller, "Album", "Blue");

    controller.tryHandleEvent(ftxui::Event::Tab);
    REQUIRE(controller.activeEditor()->tab() == TrackEditorTab::Tags);

    // The tag query is always live, so a new tag is named by typing it
    typeText(controller, "jazz");
    controller.tryHandleEvent(ftxui::Event::Return);

    REQUIRE(controller.activeEditor()->canApply());
    controller.tryHandleEvent(applyEvent());
    REQUIRE(controller.hasPendingSubmission());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));

    CHECK_FALSE(controller.isActive());
    CHECK(fixture.settledCount == 1);
    CHECK(fixture.lastMessage() == "Updated 2 tracks");

    auto const firstSpec = fixture.trackSpec(firstId);
    CHECK(firstSpec.album == "Blue");
    CHECK(firstSpec.tags == std::vector<std::string>{"rock", "jazz"});

    auto const secondSpec = fixture.trackSpec(secondId);
    CHECK(secondSpec.album == "Blue");
    CHECK(secondSpec.tags == std::vector<std::string>{"jazz"});
  }

  TEST_CASE("TrackEditController - quick tags reload preserves mode and writes only captured targets", "[concurrency]")
  {
    auto fixture = EditFixture{};
    auto const firstId = fixture.addTrack({.title = "First", .album = "Old", .uri = "first.flac", .tags = {"rock"}});
    auto const secondId = fixture.addTrack({.title = "Second", .album = "Other", .uri = "second.flac"});
    auto const focusedId = fixture.addTrack({.title = "Focused", .uri = "focused.flac"});
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpen(
      {.ids = {firstId, secondId}, .scope = TrackSelectionScope::MarkedWithoutFocus}, TrackEditorMode::Tags));
    typeText(controller, "discarded");
    fixture.commitUnrelatedChange();
    controller.tryHandleEvent(reloadEvent());
    auto const* const editor = controller.activeEditor();
    REQUIRE(editor != nullptr);
    CHECK(editor->mode() == TrackEditorMode::Tags);
    CHECK(editor->selection().scope == TrackSelectionScope::MarkedWithoutFocus);
    CHECK_FALSE(editor->isDirty());
    auto const text = frame(*editor);
    INFO(text);
    CHECK(text.contains("Focused track excluded"));
    CHECK_FALSE(text.contains("discarded"));
    typeText(controller, "late night");
    controller.tryHandleEvent(ftxui::Event::Return);
    REQUIRE(controller.hasPendingSubmission());
    controller.tryHandleEvent(ftxui::Event::Escape);
    CHECK(controller.isActive());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK_FALSE(controller.isActive());
    CHECK(fixture.trackSpec(firstId).tags == std::vector<std::string>{"rock", "late night"});
    CHECK(fixture.trackSpec(firstId).album == "Old");
    CHECK(fixture.trackSpec(secondId).tags == std::vector<std::string>{"late night"});
    CHECK(fixture.trackSpec(secondId).album == "Other");
    CHECK(fixture.trackSpec(focusedId).tags.empty());
  }
} // namespace ao::tui::test::track_edit
