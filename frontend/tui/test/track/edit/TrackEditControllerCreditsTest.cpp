// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/test/support/TrackEditControllerTestSupport.h"
#include "tui/track/TrackSelection.h"
#include "tui/track/edit/TrackEditController.h"
#include "tui/track/edit/TrackPropertiesEditor.h"
#include <ao/CoreIds.h>
#include <ao/library/Credits.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/uimodel/library/detail/TrackCredits.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>

#include <array>
#include <bitset>
#include <cstddef>
#include <string>
#include <vector>

namespace ao::tui::test::track_edit
{
  TEST_CASE("TrackEditController credits - invalid scopes do not install an editor or emit notifications")
  {
    using K = library::CreditKind;
    auto fixture = EditFixture{};
    auto const id = fixture.addTrack({.title = "Present", .uri = "present.flac"});
    auto controller = fixture.makeController();
    auto const refreshCount = fixture.refreshCount;
    auto const notificationCount = fixture.runtime.notifications().feed().entries.size();

    for (auto const scope : {
           std::bitset<library::kCreditKindCount>{},
           uimodel::trackCreditScope(K::Conductor) | uimodel::trackCreditScope(K::Soloist),
         })
    {
      CHECK_FALSE(controller.tryOpenCredits({.ids = {id}}, scope));
      CHECK(controller.activeEditor() == nullptr);
      CHECK_FALSE(controller.isActive());
      CHECK_FALSE(controller.hasPendingSubmission());
      CHECK(fixture.refreshCount == refreshCount);
      CHECK(fixture.runtime.notifications().feed().entries.size() == notificationCount);
      CHECK(fixture.trackSpec(id).title == "Present");
    }
  }

  TEST_CASE("TrackEditController credits - no targets preserves the unopened state and existing warning")
  {
    auto fixture = EditFixture{};
    auto controller = fixture.makeController();
    CHECK_FALSE(controller.tryOpenCredits({}, uimodel::allTrackCreditKinds()));
    CHECK(controller.activeEditor() == nullptr);
    CHECK_FALSE(controller.isActive());
    CHECK_FALSE(controller.hasPendingSubmission());
    CHECK(fixture.refreshCount == 0);
    REQUIRE(fixture.runtime.notifications().feed().entries.size() == 1);
    CHECK(fixture.lastMessage() == "No track is selected");
  }

  TEST_CASE("TrackEditController credits - missing target never installs a partial selection")
  {
    auto fixture = EditFixture{};
    auto const id = fixture.addTrack({.title = "Present", .uri = "present.flac"});
    auto controller = fixture.makeController();
    CHECK_FALSE(controller.tryOpenCredits(
      {.ids = {id, TrackId{9999}}, .scope = TrackSelectionScope::Marked}, uimodel::allTrackCreditKinds()));
    CHECK(controller.activeEditor() == nullptr);
    CHECK_FALSE(controller.isActive());
    CHECK_FALSE(controller.hasPendingSubmission());
    CHECK(fixture.refreshCount == 0);
    REQUIRE(fixture.runtime.notifications().feed().entries.size() == 1);
    CHECK(fixture.lastMessage().starts_with("The complete selection could not be opened"));
    CHECK(fixture.trackSpec(id).title == "Present");
  }

  TEST_CASE("TrackEditController credits - refused second open retains captured targets and dirty draft")
  {
    using K = library::CreditKind;
    auto fixture = EditFixture{};
    auto const first = fixture.addTrack({.title = "First", .album = "Old", .uri = "first.flac"});
    auto const second = fixture.addTrack({.title = "Second", .uri = "second.flac"});
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpen({.ids = {first}}));
    replaceField(controller, "Album", "Draft");
    auto const* const editor = controller.activeEditor();
    REQUIRE(editor != nullptr);
    REQUIRE(editor->isDirty());
    auto const refreshCount = fixture.refreshCount;
    auto const notificationCount = fixture.runtime.notifications().feed().entries.size();

    for (auto const scope : {
           uimodel::allTrackCreditKinds(),
           uimodel::trackCreditScope(K::Soloist),
           std::bitset<library::kCreditKindCount>{},
         })
    {
      CHECK_FALSE(controller.tryOpenCredits({.ids = {second}}, scope));
      REQUIRE(controller.activeEditor() == editor);
      REQUIRE(editor->targetCount() == 1);
      CHECK(editor->targets()[0].id == first);
      CHECK(editor->status() == TrackEditorStatus::Ready);
      CHECK(editor->isDirty());
      CHECK_FALSE(editor->isEditingCredits());
      CHECK(editor->buildPatch().metadata.optAlbum == "Draft");
      CHECK_FALSE(controller.hasPendingSubmission());
      CHECK(fixture.refreshCount == refreshCount);
      CHECK(fixture.runtime.notifications().feed().entries.size() == notificationCount);
    }

    CHECK(fixture.trackSpec(first).album == "Old");
    CHECK(fixture.trackSpec(second).title == "Second");
  }

  TEST_CASE("TrackEditController credits - refused second open retains the active child draft")
  {
    using K = library::CreditKind;
    auto fixture = EditFixture{};
    auto const first =
      fixture.addTrack({.title = "First", .credits = {{"A", K::Soloist, "Violin"}}, .uri = "first.flac"});
    auto const second = fixture.addTrack({.title = "Second", .uri = "second.flac"});
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenCredits({.ids = {first}}, uimodel::trackCreditScope(K::Soloist)));
    controller.tryHandleEvent(ftxui::Event::End);
    typeText(controller, " draft");
    auto const* const editor = controller.activeEditor();
    auto const refreshCount = fixture.refreshCount;
    CHECK_FALSE(controller.tryOpenCredits({.ids = {second}}, uimodel::allTrackCreditKinds()));
    REQUIRE(controller.activeEditor() == editor);
    CHECK(editor->isEditingCredits());
    CHECK(editor->targets()[0].id == first);
    CHECK(editor->status() == TrackEditorStatus::Ready);
    CHECK_FALSE(editor->canApply());
    CHECK_FALSE(controller.hasPendingSubmission());
    CHECK(fixture.refreshCount == refreshCount);
    CHECK_FALSE(fixture.hasNotifications());
    controller.tryHandleEvent(ftxui::Event::CtrlS);
    REQUIRE_FALSE(editor->isEditingCredits());
    auto const patch = editor->buildPatch();
    REQUIRE(patch.metadata.optCredits);
    CHECK(patch.metadata.optCredits->kinds == uimodel::trackCreditScope(K::Soloist));
    CHECK(patch.metadata.optCredits->entries == std::vector<library::Credit>{{"A draft", K::Soloist, "Violin"}});
    CHECK(fixture.trackSpec(first).credits == std::vector<library::Credit>{{"A", K::Soloist, "Violin"}});
  }

  TEST_CASE("TrackEditController credits - retired controller rejects opening without presentation effects")
  {
    auto fixture = EditFixture{};
    auto const id = fixture.addTrack({.title = "Present", .uri = "present.flac"});
    auto controller = fixture.makeController();
    controller.retire();
    auto const refreshCount = fixture.refreshCount;
    CHECK_FALSE(controller.tryOpenCredits({.ids = {id}}, uimodel::allTrackCreditKinds()));
    CHECK(controller.activeEditor() == nullptr);
    CHECK_FALSE(controller.isActive());
    CHECK_FALSE(controller.hasPendingSubmission());
    CHECK(fixture.refreshCount == refreshCount);
    CHECK_FALSE(fixture.hasNotifications());
  }

  TEST_CASE("TrackEditController credits - full and single-kind scopes open over exactly the supplied targets")
  {
    using K = library::CreditKind;
    auto fixture = EditFixture{};
    auto const first = fixture.addTrack({.title = "First", .uri = "first.flac"});
    auto const second = fixture.addTrack({.title = "Second", .uri = "second.flac"});
    auto const scopes = std::array{
      uimodel::allTrackCreditKinds(),
      uimodel::trackCreditScope(K::Conductor),
      uimodel::trackCreditScope(K::Ensemble),
      uimodel::trackCreditScope(K::Soloist),
      uimodel::trackCreditScope(K::Performer),
    };

    for (auto const scope : scopes)
    {
      auto controller = fixture.makeController();
      REQUIRE(controller.tryOpenCredits({.ids = {first, second}, .scope = TrackSelectionScope::Marked}, scope));
      auto const* const editor = controller.activeEditor();
      REQUIRE(editor != nullptr);
      CHECK(editor->isEditingCredits());
      CHECK_FALSE(editor->canApply());
      CHECK_FALSE(editor->buildPatch().metadata.optCredits);
      REQUIRE(editor->targetCount() == 2);
      CHECK(editor->targets()[0].id == first);
      CHECK(editor->targets()[1].id == second);
      CHECK_FALSE(controller.hasPendingSubmission());
      CHECK_FALSE(fixture.hasNotifications());
      controller.tryHandleEvent(ftxui::Event::Return); // The empty scope starts on Add.
      typeText(controller, "New");
      controller.tryHandleEvent(ftxui::Event::CtrlS);
      REQUIRE_FALSE(editor->isEditingCredits());
      auto const patch = editor->buildPatch();
      REQUIRE(patch.metadata.optCredits);
      CHECK(patch.metadata.optCredits->kinds == scope);
      REQUIRE(patch.metadata.optCredits->entries.size() == 1);
      CHECK(patch.metadata.optCredits->entries[0].name == "New");
      CHECK(scope.test(static_cast<std::size_t>(patch.metadata.optCredits->entries[0].kind)));
      CHECK_FALSE(controller.hasPendingSubmission());
      CHECK(fixture.trackSpec(first).credits.empty());
      CHECK(fixture.trackSpec(second).credits.empty());
    }

    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenCredits({.ids = {first}}, uimodel::allTrackCreditKinds()));
    REQUIRE(controller.activeEditor()->targetCount() == 1);
    CHECK(controller.activeEditor()->targets()[0].id == first);
  }

  TEST_CASE("TrackEditController credits - category preview stages one scope alongside tags and metadata")
  {
    using library::CreditKind;
    auto fixture = EditFixture{};
    auto const firstId = fixture.addTrack({
      .title = "First",
      .album = "Old",
      .credits = {{"A", CreditKind::Conductor, "guest"}, {"X", CreditKind::Performer, "piano"}},
      .uri = "first.flac",
    });
    auto const secondId = fixture.addTrack({
      .title = "Second",
      .album = "Old",
      .credits = {{"A", CreditKind::Conductor, "guest"}, {"Y", CreditKind::Performer, "voice"}},
      .uri = "second.flac",
    });
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpen({.ids = {firstId, secondId}, .scope = TrackSelectionScope::Marked}));
    replaceField(controller, "Album", "New");
    controller.tryHandleEvent(ftxui::Event::Tab);
    typeText(controller, "tag");
    controller.tryHandleEvent(ftxui::Event::Return);
    controller.tryHandleEvent(ftxui::Event::TabReverse);
    focusRowInput(controller, "Conductor");
    controller.tryHandleEvent(ftxui::Event::Return);
    REQUIRE(controller.activeEditor()->isEditingCredits());
    CHECK_FALSE(controller.activeEditor()->canApply());
    CHECK(controller.activeEditor()->buildPatch().tagsToAdd.empty());
    controller.tryHandleEvent(ftxui::Event::End);
    typeText(controller, "B");
    controller.tryHandleEvent(ftxui::Event::CtrlS);
    CHECK_FALSE(controller.hasPendingSubmission());
    REQUIRE_FALSE(controller.activeEditor()->isEditingCredits());
    REQUIRE(controller.activeEditor()->canApply());
    auto const patch = controller.activeEditor()->buildPatch();
    REQUIRE(patch.metadata.optCredits);
    CHECK(patch.metadata.optCredits->kinds == uimodel::trackCreditScope(CreditKind::Conductor));
    CHECK(patch.metadata.optCredits->entries == std::vector<library::Credit>{{"AB", CreditKind::Conductor, "guest"}});
    controller.tryHandleEvent(ftxui::Event::CtrlS);
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK(fixture.trackSpec(firstId).credits ==
          std::vector<library::Credit>{{"AB", CreditKind::Conductor, "guest"}, {"X", CreditKind::Performer, "piano"}});
    CHECK(fixture.trackSpec(secondId).credits ==
          std::vector<library::Credit>{{"AB", CreditKind::Conductor, "guest"}, {"Y", CreditKind::Performer, "voice"}});
    CHECK(fixture.trackSpec(firstId).album == "New");
    CHECK(fixture.trackSpec(secondId).tags == std::vector<std::string>{"tag"});
  }

  TEST_CASE("TrackEditController credits - focused entry retains stale child until confirmed reload")
  {
    using library::CreditKind;
    auto fixture = EditFixture{};
    auto const id =
      fixture.addTrack({.title = "Track", .credits = {{"A", CreditKind::Soloist, "violin"}}, .uri = "track.flac"});
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenCredits({.ids = {id}}, uimodel::allTrackCreditKinds()));
    controller.tryHandleEvent(ftxui::Event::End);
    typeText(controller, " draft");
    fixture.commitUnrelatedChange();
    REQUIRE(controller.activeEditor()->status() == TrackEditorStatus::Stale);
    CHECK(controller.activeEditor()->isEditingCredits());
    controller.tryHandleEvent(ftxui::Event::CtrlR);
    REQUIRE(controller.activeEditor()->isConfirmingReload());
    controller.tryHandleEvent(ftxui::Event::Escape);
    CHECK(controller.activeEditor()->isEditingCredits());
    controller.tryHandleEvent(ftxui::Event::CtrlS);
    REQUIRE_FALSE(controller.activeEditor()->isEditingCredits());
    CHECK_FALSE(controller.activeEditor()->canApply());
    CHECK(controller.activeEditor()->buildPatch().metadata.optCredits->entries[0].name == "A draft");
    controller.tryHandleEvent(ftxui::Event::CtrlR);
    REQUIRE(controller.activeEditor()->isConfirmingReload());
    controller.tryHandleEvent(ftxui::Event::Return);
    REQUIRE(controller.activeEditor()->status() == TrackEditorStatus::Ready);
    CHECK_FALSE(controller.activeEditor()->isDirty());
    CHECK(fixture.trackSpec(id).credits == std::vector<library::Credit>{{"A", CreditKind::Soloist, "violin"}});
  }
} // namespace ao::tui::test::track_edit
