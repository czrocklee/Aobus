// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "CompletionItem.h"
#include <ao/Error.h>
#include <ao/compat/MoveOnlyFunction.h>

#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

namespace ao::rt
{
  inline constexpr std::size_t kCompletionResultLimit = 64;

  struct CompletionResult final
  {
    std::size_t replaceBegin = 0;
    std::size_t replaceEnd = 0;
    std::vector<CompletionItem> items;
  };

  struct CompletionResponse final
  {
    std::optional<CompletionResult> optResult;
    bool isFinal = true;
    /// If present, only literal matches are available; absence of an alias is not a definitive miss.
    std::optional<Error::Code> optAliasError{};
  };

  using CompletionProvider =
    compat::MoveOnlyFunction<std::optional<CompletionResult>(std::string_view text, std::size_t cursor)>;
} // namespace ao::rt
