// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "tui/command/CommandCompletionResult.h"
#include "tui/command/CommandPalettePanel.h"
#include "tui/common/TextCell.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/library/LibraryController.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/FilterEventsTestSupport.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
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
  } // namespace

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
        palette.screen, i18n::requiredText(library.textCatalog(), i18n::TuiMessageId::ShellDetailEditQuickFilter));
      REQUIRE(optEdit);
      REQUIRE(controller.tryHandleEvent(clickBox(*optEdit)));
    }

    REQUIRE(fixture.shell.inputMode() == ShellInputMode::QuickFilter);
    CHECK(fixture.shell.inputDraft() == "Fi");
    CHECK_FALSE(fixture.shell.isInputTouched());
    REQUIRE(fixture.shell.commandCompletion());
    auto const footer = i18n::requiredFormat(library.textCatalog(),
                                             i18n::TuiMessageId::QuickFilterUnchangedFooter,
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
                                               i18n::TuiMessageId::QuickFilterClearedFooter,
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
        library.textCatalog(), i18n::SharedMessageId::TrackFilterError, {{"diagnostic", optError->message}});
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
      i18n::requiredText(library.textCatalog(), i18n::SharedMessageId::ShellQuickFilterExpressionTitle);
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

  TEST_CASE("EventController - destruction cancels a queued Quick Filter debounce", "[concurrency]")
  {
    auto fixture = EventControllerFixture{true};
    auto library = fixture.makeLibrary();

    {
      auto controller = fixture.makeEvents(library);
      fixture.executor->drain();
      typeFilter(controller, ShellInputMode::QuickFilter, "First");
      REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
      REQUIRE(fixture.executor->queuedCount() == 0);
      REQUIRE(fixture.sleeperPtr->tryFire(0));
      REQUIRE(fixture.executor->tryWaitUntilQueued());
    }

    fixture.executor->drain();
    CHECK(library.filterDraft().empty());
    CHECK(fixture.refreshRequestCount == 0);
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
} // namespace ao::tui::test
