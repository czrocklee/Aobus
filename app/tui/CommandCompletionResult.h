// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>

#include <cstddef>
#include <functional>
#include <optional>
#include <variant>
#include <vector>

namespace ao::tui
{
  struct CommandAliasSpec;
  struct CommandPrefixSpec;

  struct CommandCompletionItem final
  {
    rt::CompletionItem completion;
    // Only command names borrow a canonical spec from the static command tables.
    std::variant<std::monostate,
                 std::reference_wrapper<CommandPrefixSpec const>,
                 std::reference_wrapper<CommandAliasSpec const>>
      command{};
  };

  struct CommandCompletionResult final
  {
    std::size_t replaceBegin = 0;
    std::size_t replaceEnd = 0;
    std::vector<CommandCompletionItem> items{};
  };

  std::optional<CommandCompletionResult> toCommandCompletion(std::optional<rt::CompletionResult> optResult);
} // namespace ao::tui
