// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "TrackFilterPolicy.h"
#include <ao/rt/completion/CompletionResult.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <cstddef>
#include <optional>
#include <string_view>
#include <utility>

namespace ao::uimodel
{
  TrackFilterCompleter::TrackFilterCompleter(rt::CompletionService& vocabulary)
    : _quickMatcher{vocabulary}, _expressionCompleter{vocabulary}
  {
  }

  std::optional<rt::CompletionResult> TrackFilterCompleter::complete(std::string_view text,
                                                                     std::size_t cursor,
                                                                     std::size_t limit)
  {
    if (cursor > text.size() || limit == 0)
    {
      return std::nullopt;
    }

    if (detail::isExplicitTrackFilterExpression(text))
    {
      return _expressionCompleter.complete(text, cursor, limit);
    }

    auto const optToken = detail::analyzeQuickFilterCompletion(text, cursor);

    if (!optToken)
    {
      return std::nullopt;
    }

    auto items = _quickMatcher.complete(optToken->prefix, limit);

    if (items.empty())
    {
      return std::nullopt;
    }

    return rt::CompletionResult{
      .replaceBegin = optToken->replaceBegin,
      .replaceEnd = optToken->replaceEnd,
      .items = std::move(items),
    };
  }
} // namespace ao::uimodel
