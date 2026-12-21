// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "test/tui/support/FilterEventsTestSupport.h"

#include "tui/input/EventController.h"
#include "tui/shell/ShellInteractionModel.h"
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace ao::tui::test
{
  void typeFilter(EventController& controller, ShellInputMode mode, std::string const& text)
  {
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(mode == ShellInputMode::Command ? ":" : "/")));
    auto const draft = mode == ShellInputMode::Command ? "filter " + text : text;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(draft)));
  }

  rt::CompletionItem quickSuggestion(std::string const& text)
  {
    return {.displayText = text, .insertText = "\"" + text + "\""};
  }

  rt::CompletionResponse StagedFilterQuery::operator()(std::string_view text,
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
} // namespace ao::tui::test
