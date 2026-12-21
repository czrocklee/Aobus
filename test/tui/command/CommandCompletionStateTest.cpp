// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/CommandCompletionState.h"

#include "tui/command/CommandCompletionResult.h"
#include "tui/common/TextFieldModel.h"
#include <ao/Error.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionStatus.h>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>

namespace ao::tui::test
{
  namespace
  {
    CommandCompletionResult completionResult()
    {
      return CommandCompletionResult{
        .replaceBegin = 5,
        .replaceEnd = 7,
        .items =
          {
            {
              .completion =
                {
                  .displayText = "songs",
                  .insertText = "songs",
                  .detail = rt::CompletionDetail::makeResolvedText("view"),
                },
            },
            {
              .completion =
                {
                  .displayText = "albums",
                  .insertText = "albums",
                  .detail = rt::CompletionDetail::makeResolvedText("view"),
                },
            },
          },
      };
    }

    CommandCompletionResult pageCompletionResult()
    {
      auto result = completionResult();

      while (result.items.size() < 12)
      {
        result.items.push_back({.completion = {.displayText = "item", .insertText = "item"}});
      }

      return result;
    }
  } // namespace

  TEST_CASE("CommandCompletionState - clears empty and missing completion results")
  {
    auto state = CommandCompletionState{};

    CHECK(state.source() == CommandCompletionSource::Inactive);
    CHECK_FALSE(state.isDefinitive());
    state.update({.optResult = completionResult()});
    REQUIRE(state.result());
    REQUIRE(state.tryMoveSelection(1));
    REQUIRE(state.selection() == 1);

    SECTION("missing result")
    {
      state.update({});
    }

    SECTION("empty result")
    {
      state.update({.optResult = CommandCompletionResult{}});
    }

    CHECK_FALSE(state.result());
    CHECK(state.selection() == 0);
    CHECK(state.source() == CommandCompletionSource::Command);
    CHECK(state.isDefinitive());
  }

  TEST_CASE("CommandCompletionState - wraps selection movement and resets on a new command response")
  {
    auto state = CommandCompletionState{};

    state.update({.optResult = completionResult()});
    CHECK(state.tryMoveSelection(-1));
    CHECK(state.selection() == 1);
    CHECK(state.tryMoveSelection(1));
    CHECK(state.selection() == 0);

    REQUIRE(state.tryMoveSelection(1));
    state.update({.optResult = completionResult()});
    CHECK(state.selection() == 0);
    CHECK_FALSE(state.isNavigated());
  }

  TEST_CASE("CommandCompletionState - a temporary literal page does not replace an explicitly chosen alias")
  {
    auto state = CommandCompletionState{};
    auto draft = TextFieldModel{"filter zhou"};
    auto const full = CommandCompletionResult{
      .replaceBegin = 7,
      .replaceEnd = 11,
      .items =
        {
          {.completion = {.displayText = "Zhou", .insertText = "Zhou"}},
          {.completion = {.displayText = "周杰倫", .insertText = "\"周杰倫\""}},
        },
    };
    state.update({.optResult = full, .source = CommandCompletionSource::Quick});
    REQUIRE(state.tryMoveSelection(1));
    REQUIRE(state.isNavigated());
    state.update({.status = rt::CompletionStatus::pending(), .source = CommandCompletionSource::Quick});
    CHECK(state.isPending());
    CHECK_FALSE(state.isDefinitive());
    CHECK_FALSE(state.result());
    CHECK_FALSE(state.isNavigated());

    auto literals = full;
    literals.items.back().completion = {.displayText = "Zhou Live", .insertText = "\"Zhou Live\""};
    state.update(
      {.optResult = literals, .status = rt::CompletionStatus::pending(), .source = CommandCompletionSource::Quick});
    REQUIRE(state.result());
    CHECK(state.selection() == 0);
    CHECK_FALSE(state.isNavigated());

    auto rebuilt = literals;
    rebuilt.items.push_back({.completion = {.displayText = "Jay Chou", .insertText = "\"周杰倫\"", .rank = 2}});
    auto const final = CommandCompletionResponse{.optResult = rebuilt, .source = CommandCompletionSource::Quick};

    SECTION("The alias returns with a new label and rank")
    {
      state.update(final);
      CHECK(state.selection() == 2);
      CHECK(state.isNavigated());
      REQUIRE(state.tryApplyTo(draft));
      CHECK(draft.value() == "filter \"周杰倫\"");
      CHECK_FALSE(state.isNavigated());
    }

    SECTION("Accepting the highlighted fallback applies the visible insertion and ends the request")
    {
      REQUIRE(state.tryApplyTo(draft));
      CHECK(draft.value() == "filter Zhou");
      CHECK_FALSE(state.isPending());
      CHECK(state.source() == CommandCompletionSource::Inactive);
    }

    SECTION("Page navigation chooses a different insertion")
    {
      REQUIRE(state.tryMoveSelectionByPage(5));
      state.update(final);
      CHECK(state.isNavigated());
      REQUIRE(state.tryApplyTo(draft));
      CHECK(draft.value() == "filter \"Zhou Live\"");
    }

    SECTION("Choosing the already highlighted fallback is explicit")
    {
      REQUIRE(state.tryMoveSelection(0));
      state.update(final);
      CHECK(state.isNavigated());
      REQUIRE(state.tryApplyTo(draft));
      CHECK(draft.value() == "filter Zhou");
    }

    SECTION("An empty page without a replacement span preserves the choice until a definitive answer")
    {
      auto empty =
        CommandCompletionResponse{.optResult = CommandCompletionResult{}, .source = CommandCompletionSource::Quick};

      SECTION("Preparation is pending")
      {
        empty.status = rt::CompletionStatus::pending();
      }

      SECTION("Alias preparation failed")
      {
        empty.status = rt::CompletionStatus::aliasFailed(Error::Code::InitFailed);
      }

      state.update(empty);
      CHECK_FALSE(state.result());
      state.update(final);
      CHECK(state.isNavigated());
      CHECK(state.selection() == 2);
    }

    SECTION("An alias failure is not a definitive miss")
    {
      state.update({
        .optResult = literals,
        .status = rt::CompletionStatus::aliasFailed(Error::Code::InitFailed),
        .source = CommandCompletionSource::Quick,
      });
      CHECK_FALSE(state.isPending());
      CHECK_FALSE(state.isDefinitive());
      CHECK_FALSE(state.isNavigated());
      state.update(final);
      CHECK(state.isNavigated());
      CHECK(state.selection() == 2);
    }

    SECTION("A definitive miss retires the preference")
    {
      SECTION("No matches remain")
      {
        state.update({.optResult = CommandCompletionResult{}, .source = CommandCompletionSource::Quick});
      }

      SECTION("Only literals remain")
      {
        state.update({.optResult = literals, .source = CommandCompletionSource::Quick});
      }

      state.update(final);
      CHECK_FALSE(state.isNavigated());
      CHECK(state.selection() == 0);
    }

    SECTION("A different replacement span cannot inherit the preference")
    {
      rebuilt.replaceBegin = 0;
      state.update({.optResult = rebuilt, .source = CommandCompletionSource::Quick});
      CHECK_FALSE(state.isNavigated());
      CHECK(state.selection() == 0);
    }
  }

  TEST_CASE("CommandCompletionState - applies selected replacement inside a draft")
  {
    auto state = CommandCompletionState{};
    auto draft = TextFieldModel{"view so"};

    state.update({.optResult = completionResult()});
    state.tryMoveSelection(1);

    CHECK(state.tryApplyTo(draft));
    CHECK(draft.value() == "view albums");
    CHECK_FALSE(state.result());
    CHECK(state.selection() == 0);
  }

  TEST_CASE("CommandCompletionState - rejects invalid replacement ranges")
  {
    auto state = CommandCompletionState{};
    auto draft = TextFieldModel{"view so"};
    auto result = completionResult();

    SECTION("reversed range")
    {
      result.replaceBegin = 7;
      result.replaceEnd = 5;
    }

    SECTION("range past the draft")
    {
      result.replaceEnd = draft.value().size() + 1;
    }

    state.update({.optResult = std::move(result)});

    CHECK_FALSE(state.tryApplyTo(draft));
    CHECK(draft.value() == "view so");
    CHECK_FALSE(state.result());
    CHECK(state.selection() == 0);
  }

  TEST_CASE("CommandCompletionState - page movement stops at completion boundaries")
  {
    auto state = CommandCompletionState{};
    state.update({.optResult = pageCompletionResult()});

    CHECK(state.tryMoveSelectionByPage(10));
    CHECK(state.selection() == 10);
    CHECK(state.tryMoveSelectionByPage(10));
    CHECK(state.selection() == 11);
    CHECK(state.tryMoveSelectionByPage(-10));
    CHECK(state.selection() == 1);
    CHECK(state.tryMoveSelectionByPage(-10));
    CHECK(state.selection() == 0);
  }
} // namespace ao::tui::test
