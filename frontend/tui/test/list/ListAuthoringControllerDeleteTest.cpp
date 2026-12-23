// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/test/support/ListAuthoringControllerTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/library/LibraryCommands.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <chrono>
#include <cstddef>
#include <format>
#include <string>
#include <tuple>

namespace ao::tui::test
{
  namespace
  {
    /// Lands the deletion preview and draws the filled question once, which
    /// is what arms its keys, exactly as the shell's next frame would.
    void showDeleteQuestion(AuthoringFixture const& fixture, ListAuthoringController& controller)
    {
      REQUIRE(fixture.executor->tryDrainUntil(
        [&]
        {
          auto const* const confirmation = controller.activeDeleteConfirmation();
          return confirmation == nullptr || confirmation->previewReady;
        }));
      REQUIRE(controller.activeDeleteConfirmation() != nullptr);
      std::ignore = renderElement(controller.activeModal(80, 24), 80, 24);
    }
  } // namespace

  TEST_CASE("ListAuthoringController - delete previews the target before asking once")
  {
    auto fixture = AuthoringFixture{};
    auto const listId = fixture.addList("Roadsongs", "#live");
    auto controller = fixture.makeController();

    // The confirmation owns input from the command on, while the preview
    // runs, and one flow exists at a time.
    REQUIRE(controller.tryDelete(listId));
    CHECK(controller.isActive());
    REQUIRE(controller.activeDeleteConfirmation() != nullptr);
    CHECK_FALSE(controller.activeDeleteConfirmation()->previewReady);
    CHECK(controller.activeDeleteConfirmation()->title == "Delete List?");
    CHECK_FALSE(controller.tryDelete(listId));
    CHECK_FALSE(controller.tryOpenNew(rt::kAllTracksListId));

    showDeleteQuestion(fixture, controller);

    auto const* const confirmation = controller.activeDeleteConfirmation();
    CHECK(confirmation->listId == listId);
    CHECK_FALSE(confirmation->includeDescendants);
    CHECK(confirmation->question.contains("\"Roadsongs\""));

    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(controller.isActive());
    CHECK(fixture.listNode(listId).has_value());
  }

  TEST_CASE("ListAuthoringController - delete commits after one confirmation")
  {
    auto fixture = AuthoringFixture{};
    auto const listId = fixture.addList("Roadsongs");
    auto controller = fixture.makeController();

    REQUIRE(controller.tryDelete(listId));
    showDeleteQuestion(fixture, controller);

    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(controller.hasPendingSubmission());
    CHECK(controller.activeDeleteConfirmation()->deleting);

    // A confirming surface consumes everything until its write settles.
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));

    CHECK_FALSE(controller.isActive());
    CHECK_FALSE(fixture.listNode(listId).has_value());
    CHECK(fixture.settledCount == 1);
  }

  TEST_CASE("ListAuthoringController - a subtree deletion previews every descendant it will remove")
  {
    auto fixture = AuthoringFixture{};
    auto const parentId = fixture.addList("Tours");
    auto const childDraft = rt::ListDraft{.parentId = parentId, .name = "2026"};
    auto const childId = ao::test::requireValue(rt::test::runRuntimeTask(
      fixture.runtime, fixture.runtimeOwnerPtr->libraryCommands().createListAsync(childDraft)));
    auto controller = fixture.makeController();

    REQUIRE(controller.tryDelete(parentId));
    showDeleteQuestion(fixture, controller);

    auto const* const confirmation = controller.activeDeleteConfirmation();
    REQUIRE(confirmation != nullptr);
    CHECK(confirmation->includeDescendants);
    CHECK(confirmation->title == "Delete List and Descendants?");
    REQUIRE(confirmation->deletedListNames.size() == 2);
    CHECK(confirmation->deletedListNames[0] == "Tours");
    CHECK(confirmation->deletedListNames[1] == "2026");

    auto const rendered = renderElement(controller.activeModal(80, 24), 80, 24);
    CHECK(findTextCells(rendered.screen, "Delete 2 Lists in this derived subtree?"));
    CHECK(findTextCells(rendered.screen, "• Tours"));
    CHECK(findTextCells(rendered.screen, "• 2026"));
    CHECK_FALSE(findTextCells(rendered.screen, "Tours (" + std::to_string(parentId.raw()) + ")"));
    CHECK_FALSE(findTextCells(rendered.screen, "2026 (" + std::to_string(childId.raw()) + ")"));

    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));

    CHECK_FALSE(fixture.listNode(parentId).has_value());
    CHECK_FALSE(fixture.listNode(childId).has_value());
  }

  TEST_CASE("ListAuthoringController - a writable membership tag offers track cleanup on delete")
  {
    auto fixture = AuthoringFixture{};
    auto const trackId = fixture.addTrack({.title = "Roadsongs", .uri = "road.flac", .tags = {"live"}});
    auto const listId = fixture.addList("Roadsongs", "#live");
    auto controller = fixture.makeController();

    REQUIRE(controller.tryDelete(listId));
    showDeleteQuestion(fixture, controller);

    auto const* const confirmation = controller.activeDeleteConfirmation();
    REQUIRE(confirmation != nullptr);
    CHECK_FALSE(confirmation->tagImpactQuestion.empty());
    CHECK(confirmation->tagImpactQuestion.contains("#live"));
    CHECK_FALSE(confirmation->removeWritableTag);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character(" ")));
    REQUIRE(controller.activeDeleteConfirmation()->removeWritableTag);
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));

    CHECK_FALSE(fixture.listNode(listId).has_value());
    auto const spec = rt::test::runtimeTrackSpec(fixture.runtime, trackId);
    CHECK(spec.tags.empty());
  }

  TEST_CASE("ListAuthoringController - a widely referenced tag keeps its warning and footer on screen")
  {
    auto fixture = AuthoringFixture{};
    fixture.addTrack({.title = "Roadsongs", .uri = "road.flac", .tags = {"live"}});
    auto const targetId = fixture.addList("Target", "#live");
    fixture.addList("Alpha", "#live");
    auto const longName = GENERATE(false, true);
    fixture.addList(longName ? "Beta 1234567890123456789 end" : "Beta", "#live");
    fixture.addList("Gamma", "#live");
    fixture.addList("Delta", "#live");
    auto controller = fixture.makeController();

    REQUIRE(controller.tryDelete(targetId));
    showDeleteQuestion(fixture, controller);

    auto const& confirmation = *controller.activeDeleteConfirmation();
    REQUIRE_FALSE(confirmation.tagReferencesWarning.empty());

    // The warning names a bounded window of references and counts the rest
    // instead of wrapping to an unbounded height.
    CHECK(confirmation.tagReferencesWarning.contains(longName ? "Alpha, Beta 123456789012345678…, " : "Alpha, Beta, "));
    CHECK(confirmation.tagReferencesWarning.contains("+2 more Lists"));
    CHECK_FALSE(confirmation.tagReferencesWarning.contains("Gamma"));
    CHECK_FALSE(confirmation.tagReferencesWarning.contains("Delta"));

    // At a constrained terminal the measured warning budget keeps the footer
    // chips on screen next to the bounded warning.
    auto const rendered = renderElement(controller.activeModal(80, 20), 80, 20);

    if (longName)
    {
      auto const optFirst = findTextCells(rendered.screen, "Beta 123456789012345678…, +2 more");
      auto const optNext = findTextCells(rendered.screen, "Lists. Removing it may change those Lists.");
      REQUIRE(optFirst);
      REQUIRE(optNext);
      CHECK(optNext->y_min == optFirst->y_min + 1);
    }
    else
    {
      CHECK(findTextCells(rendered.screen, "+2 more Lists"));
    }

    CHECK(findTextCells(rendered.screen, "Enter Delete"));
    CHECK(findTextCells(rendered.screen, "Esc cancel"));
  }

  TEST_CASE("ListAuthoringController - a large subtree confirmation keeps its footer on screen")
  {
    auto fixture = AuthoringFixture{};
    auto const parentId = fixture.addList("Tours");

    for (std::size_t index = 0; index < 12; ++index)
    {
      auto const childDraft = rt::ListDraft{.parentId = parentId, .name = std::format("Stop {:02d}", index)};
      std::ignore = ao::test::requireValue(rt::test::runRuntimeTask(
        fixture.runtime, fixture.runtimeOwnerPtr->libraryCommands().createListAsync(childDraft)));
    }

    auto controller = fixture.makeController();

    REQUIRE(controller.tryDelete(parentId));
    showDeleteQuestion(fixture, controller);
    REQUIRE(controller.activeDeleteConfirmation()->deletedListNames.size() == 13);

    // A normal terminal shows the bounded leading window plus the count line,
    // never one row per removed List.
    auto const normal = renderElement(controller.activeModal(80, 24), 80, 24);
    CHECK(findTextCells(normal.screen, "Tours"));
    CHECK(findTextCells(normal.screen, "Stop 00"));
    CHECK(findTextCells(normal.screen, "Stop 04"));
    CHECK_FALSE(findTextCells(normal.screen, "Stop 05"));
    CHECK(findTextCells(normal.screen, "+7 more Lists"));

    auto const small = renderElement(controller.activeModal(80, 16), 80, 16);
    CHECK(findTextCells(small.screen, "Tours"));
    CHECK(findTextCells(small.screen, "Stop 03"));
    CHECK_FALSE(findTextCells(small.screen, "Stop 04"));
    CHECK(findTextCells(small.screen, "+8 more Lists"));
    CHECK(findTextCells(small.screen, "Delete All"));
    CHECK(findTextCells(small.screen, "Esc cancel"));
  }

  TEST_CASE("ListAuthoringController - the confirmation footer chips accept mouse clicks")
  {
    auto fixture = AuthoringFixture{};
    auto const listId = fixture.addList("Roadsongs");
    auto controller = fixture.makeController();

    REQUIRE(controller.tryDelete(listId));
    showDeleteQuestion(fixture, controller);

    auto const cancelRendered = renderElement(controller.activeModal(80, 24), 80, 24);
    auto const optCloseChip = findTextCells(cancelRendered.screen, "cancel");
    REQUIRE(optCloseChip);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("",
                                                          ftxui::Mouse{.button = ftxui::Mouse::Left,
                                                                       .motion = ftxui::Mouse::Pressed,
                                                                       .x = optCloseChip->x_min,
                                                                       .y = optCloseChip->y_min})));
    CHECK_FALSE(controller.isActive());
    CHECK(fixture.listNode(listId).has_value());

    REQUIRE(controller.tryDelete(listId));
    showDeleteQuestion(fixture, controller);
    auto const confirmRendered = renderElement(controller.activeModal(80, 24), 80, 24);
    auto const optDeleteChip = findTextCells(confirmRendered.screen, "Enter");
    REQUIRE(optDeleteChip);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("",
                                                          ftxui::Mouse{.button = ftxui::Mouse::Left,
                                                                       .motion = ftxui::Mouse::Pressed,
                                                                       .x = optDeleteChip->x_min,
                                                                       .y = optDeleteChip->y_min})));

    CHECK(controller.activeDeleteConfirmation()->deleting);
    CHECK(controller.hasPendingSubmission());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK_FALSE(fixture.listNode(listId).has_value());
  }

  TEST_CASE("ListAuthoringController - a click drawn for an earlier question cannot answer a new one")
  {
    auto fixture = AuthoringFixture{};
    auto const vanishingId = fixture.addList("Vanishing");
    auto const keptId = fixture.addList("Kept");
    auto controller = fixture.makeController();
    std::ignore = ao::test::requireValue(rt::test::runRuntimeTask(
      fixture.runtime,
      fixture.runtimeOwnerPtr->libraryCommands().deleteListAsync(vanishingId, rt::DeleteListOptions{})));

    // The waiting question is drawn with its cancel chip, then closes on its
    // own when the preview fails, without any event reaching it.
    REQUIRE(controller.tryDelete(vanishingId));
    auto const waiting = renderElement(controller.activeModal(80, 24), 80, 24);
    auto const optCancelChip = findTextCells(waiting.screen, "cancel");
    REQUIRE(optCancelChip);
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.isActive(); }));

    // The next question has not been drawn yet, so the old chip's cells are
    // not its answer.
    REQUIRE(controller.tryDelete(keptId));
    auto const click = ftxui::Event::Mouse("",
                                           ftxui::Mouse{
                                             .button = ftxui::Mouse::Left,
                                             .motion = ftxui::Mouse::Pressed,
                                             .x = optCancelChip->x_min,
                                             .y = optCancelChip->y_min,
                                           });
    CHECK(controller.tryHandleEvent(click));
    REQUIRE(controller.activeDeleteConfirmation() != nullptr);
    CHECK(controller.activeDeleteConfirmation()->listId == keptId);

    std::ignore = renderElement(controller.activeModal(80, 24), 80, 24);
    CHECK(controller.tryHandleEvent(click));
    CHECK_FALSE(controller.isActive());
    CHECK(fixture.listNode(keptId).has_value());
    fixture.executor->drain();
  }

  TEST_CASE("ListAuthoringController - a failed delete preview reports the runtime error")
  {
    auto fixture = AuthoringFixture{};
    auto const listId = fixture.addList("Vanishing");
    auto controller = fixture.makeController();

    std::ignore = ao::test::requireValue(rt::test::runRuntimeTask(
      fixture.runtime, fixture.runtimeOwnerPtr->libraryCommands().deleteListAsync(listId, rt::DeleteListOptions{})));

    REQUIRE(controller.tryDelete(listId));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.isActive(); }));
    REQUIRE(fixture.hasNotifications());
    CHECK(fixture.lastMessage().starts_with("list not found: "));
  }

  TEST_CASE("ListAuthoringController - a key typed before the question was drawn cannot confirm it")
  {
    auto fixture = AuthoringFixture{};
    auto const listId = fixture.addList("Roadsongs");
    auto controller = fixture.makeController();

    // A second Return typed right after the command reaches the waiting
    // confirmation, never the workspace, and cannot answer it.
    REQUIRE(controller.tryDelete(listId));
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(controller.hasPendingSubmission());

    // A preview that landed but was not drawn yet still cannot be confirmed.
    REQUIRE(fixture.executor->tryDrainUntil([&] { return controller.activeDeleteConfirmation()->previewReady; }));
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(controller.hasPendingSubmission());
    CHECK_FALSE(controller.activeDeleteConfirmation()->deleting);

    std::ignore = renderElement(controller.activeModal(80, 24), 80, 24);
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(controller.activeDeleteConfirmation()->deleting);
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK_FALSE(fixture.listNode(listId).has_value());
  }

  TEST_CASE("ListAuthoringController - a question cancelled while it waits ignores its late preview", "[concurrency]")
  {
    auto fixture = AuthoringFixture{};
    auto const firstId = fixture.addList("First");
    auto const secondId = fixture.addList("Second");
    auto controller = fixture.makeController();

    REQUIRE(controller.tryDelete(firstId));
    auto const waiting = renderElement(controller.activeModal(80, 24), 80, 24);
    CHECK(findTextCells(waiting.screen, "Esc cancel"));
    CHECK_FALSE(findTextCells(waiting.screen, "Enter"));
    CHECK(controller.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(controller.isActive());

    // The orphaned preview still lands; it neither reopens the question nor
    // reports anything.
    std::ignore = fixture.executor->tryDrainUntil([] { return false; }, std::chrono::milliseconds{200});
    CHECK_FALSE(controller.isActive());
    CHECK_FALSE(fixture.hasNotifications());
    CHECK(fixture.listNode(firstId).has_value());

    REQUIRE(controller.tryDelete(secondId));
    showDeleteQuestion(fixture, controller);
    CHECK(controller.activeDeleteConfirmation()->listId == secondId);
    CHECK(controller.activeDeleteConfirmation()->question.contains("\"Second\""));
  }

  TEST_CASE("ListAuthoringController - an admitted deletion outlives retirement", "[concurrency]")
  {
    auto fixture = AuthoringFixture{};
    auto const listId = fixture.addList("Outliving");
    auto controller = fixture.makeController();

    REQUIRE(controller.tryDelete(listId));
    showDeleteQuestion(fixture, controller);
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(controller.hasPendingSubmission());

    controller.retire();
    CHECK_FALSE(controller.isActive());
    CHECK(controller.hasPendingSubmission());

    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK(fixture.settledCount == 1);
    CHECK_FALSE(fixture.hasNotifications());
    CHECK_FALSE(fixture.listNode(listId).has_value());
  }

  TEST_CASE("ListAuthoringController - retirement while a preview runs leaves nothing behind", "[concurrency]")
  {
    auto fixture = AuthoringFixture{};
    auto const listId = fixture.addList("Kept");
    auto controller = fixture.makeController();

    REQUIRE(controller.tryDelete(listId));
    controller.retire();
    CHECK_FALSE(controller.isActive());
    CHECK_FALSE(controller.hasPendingSubmission());

    // Give the orphaned preview every chance to land; nothing observable waits for it.
    std::ignore = fixture.executor->tryDrainUntil([] { return false; }, std::chrono::milliseconds{200});
    CHECK_FALSE(controller.isActive());
    CHECK_FALSE(fixture.hasNotifications());
    CHECK(fixture.listNode(listId).has_value());
  }
} // namespace ao::tui::test
