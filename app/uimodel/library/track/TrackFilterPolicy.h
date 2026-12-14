// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ao::uimodel::detail
{
  struct QuickFilterCompletionToken final
  {
    std::size_t replaceBegin = 0;
    std::size_t replaceEnd = 0;
    std::string prefix;
  };

  bool isExplicitTrackFilterExpression(std::string_view text);
  std::vector<std::string> splitQuickFilterTerms(std::string_view text);
  std::optional<QuickFilterCompletionToken> analyzeQuickFilterCompletion(std::string_view text, std::size_t cursor);
} // namespace ao::uimodel::detail
