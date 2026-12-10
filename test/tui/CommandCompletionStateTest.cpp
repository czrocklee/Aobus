// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/CommandCompletionState.h"

#include "tui/CommandCompletionResult.h"
#include "tui/TextFieldModel.h"
#include <ao/rt/completion/CompletionItem.h>

#include <catch2/catch_test_macros.hpp>

#include <optional>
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

    state.set(completionResult());
    REQUIRE(state.result());
    REQUIRE(state.tryMoveSelection(1));
    REQUIRE(state.selection() == 1);

    SECTION("missing result")
    {
      state.set(std::nullopt);
    }

    SECTION("empty result")
    {
      state.set(CommandCompletionResult{});
    }

    CHECK_FALSE(state.result());
    CHECK(state.selection() == 0);
  }

  TEST_CASE("CommandCompletionState - wraps selection movement and resets on set")
  {
    auto state = CommandCompletionState{};

    state.set(completionResult());
    CHECK(state.tryMoveSelection(-1));
    CHECK(state.selection() == 1);
    CHECK(state.tryMoveSelection(1));
    CHECK(state.selection() == 0);

    state.tryMoveSelection(1);
    state.set(completionResult());
    CHECK(state.selection() == 0);
  }

  TEST_CASE("CommandCompletionState - applies selected replacement inside a draft")
  {
    auto state = CommandCompletionState{};
    auto draft = TextFieldModel{"view so"};

    state.set(completionResult());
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

    state.set(std::move(result));

    CHECK_FALSE(state.tryApplyTo(draft));
    CHECK(draft.value() == "view so");
    CHECK_FALSE(state.result());
    CHECK(state.selection() == 0);
  }

  TEST_CASE("CommandCompletionState - page movement stops at completion boundaries")
  {
    auto state = CommandCompletionState{};
    state.set(pageCompletionResult());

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
