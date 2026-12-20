// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionStatus.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ao::rt
{
  struct CompletionResponse;
}

namespace ao::uimodel
{
  enum class TrackFilterSyntax : std::uint8_t;
}

namespace ao::tui
{
  class EventController;
  enum class ShellInputMode : std::uint8_t;

  namespace test
  {
    void typeFilter(EventController& controller, ShellInputMode mode, std::string const& text);

    rt::CompletionItem quickSuggestion(std::string const& text);

    struct StagedFilterQuery final
    {
      std::vector<rt::CompletionItem> items{};
      rt::CompletionStatus status = rt::CompletionStatus::pending();
      std::size_t calls = 0;
      std::string lastText{};
      std::size_t lastCursor = 0;

      rt::CompletionResponse operator()(std::string_view text,
                                        std::size_t cursor,
                                        std::size_t limit,
                                        uimodel::TrackFilterSyntax syntax);
    };
  } // namespace test
} // namespace ao::tui
