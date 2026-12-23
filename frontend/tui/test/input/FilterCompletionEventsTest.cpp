// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "tui/command/CommandCompletionResult.h"
#include "tui/command/CommandPalettePanel.h"
#include "tui/common/MouseBindings.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/library/LibraryController.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/FilterEventsTestSupport.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/rt/AppRuntime.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/CompletionStatus.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>

#include <algorithm>
#include <array>
#include <functional>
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
    void prepareReadyCompletion(EventController& controller)
    {
      REQUIRE(controller.tryMarkCompletionReady());
      controller.prepareCompletionFrame();
    }
  } // namespace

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
} // namespace ao::tui::test
